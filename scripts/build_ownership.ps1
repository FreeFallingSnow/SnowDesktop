function Get-SharedResourcePaths {
    $manifest=Join-Path $PSScriptRoot 'shared_resources.json'
    if(-not [IO.File]::Exists($manifest)){return @()}
    return @((Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json).languageFiles)
}
function Get-PendingResourceOwnership {
    $path=Join-Path $repositoryRoot '.build/collaboration/resource-ownership.json'
    if(-not [IO.File]::Exists($path)){return}
    $ledger=Read-EntryJson $path
    if(-not $ledger -or $ledger.schemaVersion -ne 1 -or -not $ledger.PSObject.Properties['entries']){throw 'Invalid language key ownership ledger; preserve it for diagnosis.'}
    return $ledger.entries
}
function Get-ResourceCommitCheckpoint([string]$Participant) {
    return @(Get-PendingResourceOwnership|Where-Object participant -eq $Participant|ForEach-Object requestId|Sort-Object -Unique)
}
function Assert-NoResourceCommitConflict([string[]]$Paths) {
    $languageFiles=@(Get-SharedResourcePaths)
    $scopes=@($Paths|Where-Object {$scope=$_;@($languageFiles|Where-Object {$_ -ieq $scope -or $_.StartsWith($scope+'/',[StringComparison]::OrdinalIgnoreCase)}).Count})
    if(-not $scopes.Count){return}
    $root=Join-Path $repositoryRoot '.build/collaboration'
    foreach($pending in @('resource-write-pending.json','resource-commit-pending.json')){
        if([IO.File]::Exists((Join-Path $root $pending))){throw 'A language operation needs recovery. Retry its original command before a whole-file language operation.'}
    }
    foreach($owner in @(Get-PendingResourceOwnership)){
        if(@($scopes|Where-Object {$owner.file -ieq $_ -or $owner.file.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count){
            throw ('Uncommitted language key belongs to '+$owner.participant+': '+$owner.file+':'+$owner.key+'. Save it first using commit -ResourceRequests.')
        }
    }
}
function Request-HandoffCheck($Current,$Other,[string]$Actor,[string]$File) {
    # An independently archived result is terminal. The new owner's source
    # claim still advances the ownership sequence and fences the old commit.
    if(Get-Field $Other 'independentResult'){return}
    $plan=Get-Field $Other 'testPlan'
    if(-not $plan){return}
    $check=Get-Field $Other 'check'
    if($check -and $check.status -in 'running','failed','interrupted'){throw 'Ready check is active/failed; diagnose it before a file handoff.'}
    if(-not (Get-Field $plan 'handoffCarried' $false)){Set-Field $plan 'sourceBeforeHandoff' $plan.source}
    # Reuse the existing deferred-check mode, including already-running ready workers.
    Set-Field $plan 'handoffCarried' $true
    Set-Field $plan 'source' 'repair-carried';Set-Field $plan 'inputIdentity' $null
    if($check){Set-Field $Other 'handoffPreviousCheck' $check;Set-Field $Other 'check' ([pscustomobject]@{status='pending';source='builtin-basic';editRevision=(Get-EditRevision $Other);reason='Ownership handed off; recheck final inputs after peer editors close.'})}
    $events=@(Get-Field $Other 'handoffs' @())+@([pscustomobject]@{file=$File;from=$Other.id;to=$Actor;utc=[DateTime]::UtcNow.ToString('o')})
    Set-Field $Other 'handoffs' @($events | Select-Object -Last 100)
    if($check){Set-Field $Other 'waiter' (Start-ReadyWorker $Current $Other)}
}
function Normalize-OwnedPath([string]$Path) {
    $path=$Path.Replace('\','/').TrimEnd('/')
    if (-not $path -or $path -eq '.' -or [IO.Path]::IsPathRooted($path) -or $path -match '(^|/)\.\.(/|$)|[:*?"<>|]' -or $path -match '^(\.git|\.build|\.codex-probes)(/|$)') { throw 'Ownership paths must be literal source paths inside this repository.' }
    $absolute=[IO.Path]::GetFullPath((Join-Path $repositoryRoot $path))
    if (-not $absolute.StartsWith($repositoryRoot+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Ownership path escaped repository.' }
    $cursor=$absolute
    while($cursor -ne $repositoryRoot) {
        if(Test-Path -LiteralPath $cursor) { if(((Get-Item -LiteralPath $cursor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0){throw 'Ownership does not follow reparse points.'} }
        $cursor=[IO.Path]::GetDirectoryName($cursor)
    }
    return $absolute.Substring($repositoryRoot.Length+1).Replace('\','/')
}
function Set-Ownership($Current,$Entry,[string]$Files,[bool]$Adopt,[bool]$Add=$false) {
    $paths=@($Files.Split(',') | Where-Object {$_} | ForEach-Object {Normalize-OwnedPath $_} | Sort-Object -Unique)
    if($paths.Count -eq 0){throw 'Claim requires at least one explicit path.'}
    if($Add){$paths=@($paths+@(Get-Field $Entry 'ownedFiles' @())|Sort-Object -Unique)}
    $shared=@(Get-SharedResourcePaths)
    Assert-NoResourceCommitConflict @($paths|Where-Object {$_ -notin $shared})
    $handoffs=@()
    foreach($other in $Current.participants) {
        if($other.id -eq $Entry.id -or $other.state -eq 'withdrawn'){continue}
        foreach($mine in $paths){foreach($theirs in @(Get-Field $other 'ownedFiles' @())){
            if($mine.Equals($theirs,[StringComparison]::OrdinalIgnoreCase) -or $mine.StartsWith($theirs+'/',[StringComparison]::OrdinalIgnoreCase) -or $theirs.StartsWith($mine+'/',[StringComparison]::OrdinalIgnoreCase)){
                if($mine -in $shared -and $theirs -in $shared){continue}
                if($other.state -eq 'finished'){$handoffs+=@([pscustomobject]@{other=$other;file=$mine});continue}
                throw "Active file edit conflicts with $($other.id): $mine / $theirs. Commit unrelated ready paths first with scripts/build.bat commit $($Entry.id) -Batch $($Current.id) -Revision $(Get-EditRevision $Entry) -Files PATHS -MessageFile FILE. After the owner saves the disputed file, use claim -ReleaseClaim -Files PATHS or become ready before handing it off. Re-read and claim before editing. Shared language keys use resource prepare/apply."
            }
        }}
    }
    if(-not $Adopt){
        Push-Location $repositoryRoot
        try {
            $newPaths=@($paths|Where-Object {
                $candidate=$_
                @((Get-Field $Entry 'ownedFiles' @())|Where-Object {$candidate -ieq $_ -or $candidate.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count -eq 0
            })
            $dirty=@()
            if($newPaths.Count){
                $dirty=@(& git.exe --literal-pathspecs status --porcelain -- @newPaths)
                if($LASTEXITCODE -ne 0){throw 'Cannot inspect claimed paths.'}
            }
            if($dirty.Count){throw 'Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.'}
        } finally {Pop-Location}
    }
    foreach($handoff in $handoffs){Request-HandoffCheck $Current $handoff.other $Entry.id $handoff.file}
    $former=@(Get-Field $Entry 'releasedScopes' @())+@(Get-Field $Entry 'ownedFiles' @())
    $released=@($former|Where-Object {
        $prior=$_
        -not @($paths|Where-Object {$prior -eq $_ -or $prior.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count
    }|Sort-Object -Unique)
    Set-Field $Entry 'releasedScopes' $released
    Set-Field $Entry 'ownedFiles' $paths
    Set-Field $Entry 'ownershipUtc' ([DateTime]::UtcNow.ToString('o'))
    Set-Field $Entry 'unclaimedPeers' @($Current.participants | Where-Object {$_.id -ne $Entry.id -and $_.state -eq 'editing' -and @(Get-Field $_ 'ownedFiles' @()).Count -eq 0} | ForEach-Object {$_.id})
}
function Release-Ownership($Entry,[string]$Files) {
    $paths=@($Files.Split(',')|Where-Object {$_}|ForEach-Object {Normalize-OwnedPath $_}|Sort-Object -Unique)
    $held=@(Get-Field $Entry 'ownedFiles' @())
    $keep=@($held|Where-Object {$_ -notin $paths})
    if(-not $paths.Count -or @($paths|Where-Object {$_ -notin $held -or (Test-OwnershipScopeMatch $_ $keep)}).Count){
        throw 'Release only exact owned scopes that do not overlap remaining claims.'
    }
    Assert-NoResourceCommitConflict $paths
    $dirty=@(& git.exe -C $repositoryRoot --literal-pathspecs status --porcelain --untracked-files=all -- @paths)
    if($LASTEXITCODE -ne 0 -or $dirty.Count){throw 'Save or review the requested files before release. All claims retained.'}
    Set-Field $Entry 'releasedScopes' @(@(Get-Field $Entry 'releasedScopes' @())+$paths|Sort-Object -Unique)
    Set-Field $Entry 'ownedFiles' $keep
    Set-Field $Entry 'ownershipUtc' ([DateTime]::UtcNow.ToString('o'))
}

function Register-SourceOwnership($State,$Entry,[string]$BatchId) {
    $ledger=Get-TaskLedger $State
    $sequence=[long](Get-Field $ledger 'ownershipSequence' 0)+1
    Set-Field $ledger 'ownershipSequence' $sequence
    Set-Field $Entry 'ownershipSequence' $sequence
    $records=@(Get-Field $ledger 'sourceOwnership' @())
    foreach($path in @(Get-Field $Entry 'ownedFiles' @())) {
        $records=@($records|Where-Object {$_.path -ine $path})+@([pscustomobject]@{
            path=$path;task=$Entry.id;sequence=$sequence;batchId=$BatchId;editRevision=(Get-EditRevision $Entry)})
    }
    Set-Field $ledger 'sourceOwnership' $records
}
function Test-OwnershipScopeMatch([string]$Path,[string[]]$Scopes) {
    foreach($scope in $Scopes){
        if($Path -ieq $scope -or $Path.StartsWith($scope+'/',[StringComparison]::OrdinalIgnoreCase) -or
            $scope.StartsWith($Path+'/',[StringComparison]::OrdinalIgnoreCase)){return $true}
    }
    return $false
}
function Get-SourceChangeAudit($State,[string[]]$Paths=@()) {
    # NUL records retain spaces, Unicode and rename endpoints without relying
    # on Git's quoted display names. This is observation, never staging.
    $arguments='--no-optional-locks status --porcelain=v1 -z --untracked-files=all'
    if($Paths.Count){$arguments+=' -- '+(($Paths|ForEach-Object {'":(literal,icase)'+$_+'"'}) -join ' ')}
    $status=Invoke-InputGit $repositoryRoot $arguments
    if($status.code -ne 0){throw 'Cannot inspect outstanding source changes; no task was closed.'}
    $ownership=@(Get-Field (Get-Field $State 'taskLedger') 'sourceOwnership' @())
    $changes=@();$records=$status.output.Split([char]0)
    for($i=0;$i -lt $records.Length;$i++) {
        $record=$records[$i];if(-not $record){continue}
        $kind=$record.Substring(0,2);$paths=@($record.Substring(3))
        if($kind -match '[RC]'){$i++;$paths+= $records[$i]}
        foreach($path in $paths) {
            $owner=@($ownership|Where-Object {$path -ieq $_.path -or $path.StartsWith($_.path+'/',[StringComparison]::OrdinalIgnoreCase)}|Sort-Object sequence -Descending|Select-Object -First 1)
            $changes+= [pscustomobject]@{path=$path;kind=$kind;task=$(if($owner.Count){$owner[0].task}else{$null})}
        }
    }
    $resourceRoot=Join-Path $repositoryRoot '.build/collaboration'
    $pendingWrite=Read-EntryJson (Join-Path $resourceRoot 'resource-write-pending.json')
    if($pendingWrite){
        if($pendingWrite.requestId -cnotmatch '^[a-f0-9]{32}$'){throw 'Invalid interrupted language write; preserve its journal.'}
        $request=Read-EntryJson (Join-Path $resourceRoot ($pendingWrite.requestId+'.resource.json'))
        if(-not $request -or $request.file -ne $pendingWrite.file){throw 'Interrupted language write has a mismatched receipt. Preserve it for diagnosis.'}
        $changes+= [pscustomobject]@{path=$request.file;kind='resource-write-pending';task=$request.participant}
    }
    $pendingCommit=Read-EntryJson (Join-Path $resourceRoot 'resource-commit-pending.json')
    if($pendingCommit){
        foreach($path in $pendingCommit.receipt.paths){$changes+= [pscustomobject]@{path=$path;kind='resource-commit-pending';task=$pendingCommit.receipt.participant}}
    }
    foreach($owner in @(Get-PendingResourceOwnership|Sort-Object -Property file,participant -Unique)){
        $changes+= [pscustomobject]@{path=$owner.file;kind='resource-keys';task=$owner.participant}
    }
    if($Paths.Count){$changes=@($changes|Where-Object {Test-OwnershipScopeMatch $_.path $Paths})}
    return [pscustomobject]@{checkedUtc=[DateTime]::UtcNow.ToString('o');changes=$changes;limitation='Ownership follows recorded claims and language key receipts; pre-upgrade and unregistered edits remain unassigned.'}
}
function Show-ReleasedChanges($State,$Entry) {
    $released=@(Get-Field $Entry 'releasedScopes' @())
    if(-not $released.Count){return}
    $lost=@((Get-SourceChangeAudit $State $released).changes|Where-Object {
        $_.task -eq $Entry.id -and $_.kind -notlike 'resource-*' -and -not (Test-OwnershipScopeMatch $_.path $Entry.ownedFiles)
    }|ForEach-Object path)
    if($lost.Count){
        [Console]::Error.WriteLine('Modified paths outside the current claim: '+($lost -join ', ')+'. Review the handoff or claim -Add -AdoptExistingChanges before ready.')
    }
}
function Get-OwnedCommitIdentity($Entry) {
    $scopes=@(Get-Field $Entry 'ownedFiles' @())
    $listing=Invoke-InputGit $repositoryRoot 'ls-files -z --cached --others --exclude-standard'
    if($listing.code -ne 0){throw 'Cannot enumerate Git checkpoint inputs.'}
    $paths=@($scopes)+@($listing.output.Split([char]0)|Where-Object {
        $file=$_;$file -and @($scopes|Where-Object {$file -ieq $_ -or $file.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count
    })
    $paths=@($paths|Sort-Object -Unique)
    $identity=Get-TaskIdentity ([pscustomobject]@{inputs=$paths}) -WithFileDigests:($paths.Count -le 512)
    # Keep explicit missing/deleted inputs even after Git updates the index.
    # New files under the owned scopes still enter the fresh identity check.
    Set-Field $identity 'paths' $paths
    return $identity
}
function Assert-CommitIdentity($Entry,[string[]]$Paths=@()) {
    $expected=Get-Field $Entry 'commitIdentity'
    if(-not $expected){throw 'This frozen registration predates Git checkpoints; begin/claim reviewed changes in a new editing window.'}
    $files=@(Get-Field $expected 'files' @())
    if($files.Count -and $Paths.Count){
        $selected=@($files|Where-Object {
            $name=$_.path
            @($Paths|Where-Object {$name -ieq $_ -or $name.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count
        })
        foreach($path in $Paths){
            if(-not @($selected|Where-Object {$_.path -ieq $path -or $_.path.StartsWith($path+'/',[StringComparison]::OrdinalIgnoreCase)}).Count){
                throw "No frozen Git checkpoint for requested path: $path"
            }
        }
        $actual=Get-TaskIdentity ([pscustomobject]@{inputs=@($selected|ForEach-Object path)+$Paths}) -WithFileDigests
        $known=@{}
        foreach($file in $selected){$known[$file.path]=$file.digest}
        foreach($file in $actual.files){
            if($known[$file.path] -ne $file.digest){throw "Requested source changed after ready: $($file.path). Reopen and claim the new revision."}
        }
        return
    }
    $actual=Get-TaskIdentity ([pscustomobject]@{inputs=@(Get-Field $Entry 'ownedFiles' @())+@(Get-Field $expected 'paths' @())})
    if($actual.digest -ne $expected.digest){throw 'Claimed source changed after ready; frozen Git checkpoint refused. Begin/claim the new revision.'}
}
function Invoke-OwnedGitChange([string[]]$Arguments) {
    # WinPS 5.1 turns stderr warnings into ErrorRecords. Capture both streams
    # without treating an advisory as failure; the native exit code decides.
    $previous=$ErrorActionPreference
    try {
        $ErrorActionPreference='Continue'
        $messages=@(& git.exe @Arguments 2>&1)
        $code=$LASTEXITCODE
    } finally {$ErrorActionPreference=$previous}
    foreach($message in $messages){[Console]::Error.WriteLine([string]$message)}
    return $code
}
function Invoke-OwnedCommit($Selection,[string]$PathText,[string]$MessageFile) {
    $paths=@($PathText.Split(',') | Where-Object {$_} | ForEach-Object {Normalize-OwnedPath $_} | Sort-Object -Unique)
    if($paths.Count -eq 0 -or -not [IO.File]::Exists($MessageFile)){throw 'Commit requires Paths and an existing UTF-8 MessageFile.'}
    if([IO.File]::Exists((Join-Path $repositoryRoot '.build/collaboration/resource-commit-pending.json'))){
        throw 'An exact-key language commit needs recovery. Retry its original command before another Git checkpoint.'
    }
    Assert-NoResourceCommitConflict $paths
    foreach($path in $paths){if(@($Selection.ownedFiles | Where-Object {$path.Equals($_,[StringComparison]::OrdinalIgnoreCase) -or $path.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count -eq 0){throw "Unclaimed commit path: $path"}}
    if(Get-Field $Selection 'frozen' $false){Assert-CommitIdentity $Selection $paths}
    $before=(& git.exe rev-parse HEAD) -join ''
    if($LASTEXITCODE -ne 0){throw 'Cannot determine commit parent.'}
    $indexBefore=@(& git.exe ls-files --stage)
    if($LASTEXITCODE -ne 0){throw 'Cannot snapshot shared index.'}
    # --only commits these paths rather than the shared staged set. Existing
    # staged files belonging to other tasks remain in the index. The lease
    # covers the entire semantic transaction, including these inspections.
    foreach($path in $paths){if(Test-Path -LiteralPath (Join-Path $repositoryRoot $path)){if((Invoke-OwnedGitChange (@('--literal-pathspecs','add','--intent-to-add','--',$path))) -ne 0){throw "Cannot prepare claimed path: $path"}}}
    if((Invoke-OwnedGitChange (@('--literal-pathspecs','diff','--check','--')+$paths)) -ne 0){throw 'Claimed patch has whitespace errors.'}
    if(Get-Field $Selection 'frozen' $false){Assert-CommitIdentity $Selection $paths}
    if((Invoke-OwnedGitChange (@('--literal-pathspecs','commit','--only','-F',$MessageFile,'--')+$paths)) -ne 0){throw 'Commit failed; no index reset or rollback was attempted.'}
    $after=(& git.exe rev-parse HEAD) -join ''
    $committed=@(& git.exe diff-tree --no-commit-id --name-only -r $after)
    foreach($file in $committed){if(@($paths|Where-Object {$file -eq $_ -or $file.StartsWith($_+'/')}).Count -eq 0){throw 'Unexpected committed paths; inspect manual Git activity.'}}
    $otherBefore=@($indexBefore | Where-Object { $name=($_ -split "`t",2)[-1];@($paths|Where-Object {$name -eq $_ -or $name.StartsWith($_+'/')}).Count -eq 0 })
    $otherAfter=@(& git.exe ls-files --stage | Where-Object { $name=($_ -split "`t",2)[-1];@($paths|Where-Object {$name -eq $_ -or $name.StartsWith($_+'/')}).Count -eq 0 })
    $indexStable=@(Compare-Object $otherBefore $otherAfter).Count -eq 0
    return [pscustomobject]@{parent=$before;commit=$after;paths=$paths;otherIndexEntriesUnchanged=$indexStable;utc=[DateTime]::UtcNow.ToString('o');limitation='Only cooperating Git callers honor the transaction lease; same-file edits still require reviewed ownership.'}
}
function Invoke-AcceptanceCommit($Record,[string]$MessageFile) {
    if(-not [IO.File]::Exists($MessageFile)){throw 'Acceptance commit requires an existing UTF-8 MessageFile.'}
    $subject=[IO.File]::ReadLines($MessageFile)|Select-Object -First 1
    if($subject -notmatch '^verify(?:\([^)]+\))?: '){throw 'An empty acceptance commit requires a verify subject.'}
    if([IO.File]::Exists((Join-Path $repositoryRoot '.build/collaboration/resource-commit-pending.json'))){
        throw 'An exact-key language commit needs recovery. Retry its original command before another Git checkpoint.'
    }
    $format='%(trailers:key=SnowDesktop-Acceptance,valueonly,separator=%x2C)'
    $previous=Invoke-InputGit $repositoryRoot ('log --format="%H '+$format+'" --fixed-strings --grep="SnowDesktop-Acceptance: '+$Record.id+'"')
    if($previous.code -ne 0){throw 'Cannot inspect acceptance commit history.'}
    $seen=@($previous.output -split '\r?\n'|Where-Object {$_ -match ('^[0-9a-f]+ '+$Record.id+'$')})
    if($seen.Count){return [pscustomobject]@{acceptanceId=$Record.id;commit=$seen[0].Split(' ')[0];reused=$true;paths=@()}}
    Push-Location $repositoryRoot
    try{
        $indexBefore=@(& git.exe ls-files --stage)
        if($LASTEXITCODE -ne 0){throw 'Cannot inspect the shared index.'}
        if((Invoke-OwnedGitChange @('commit','--only','--allow-empty','-F',$MessageFile,'--trailer',('SnowDesktop-Acceptance: '+$Record.id))) -ne 0){
            throw 'Empty acceptance commit failed; no reset was attempted.'
        }
        $commit=(& git.exe rev-parse HEAD) -join ''
        $paths=@(& git.exe diff-tree --no-commit-id --name-only -r $commit)
        $indexAfter=@(& git.exe ls-files --stage)
        if($paths.Count -or @(Compare-Object -ReferenceObject (@('index')+$indexBefore) -DifferenceObject (@('index')+$indexAfter)).Count){throw 'Unexpected tree or index change; inspect the acceptance commit.'}
        return [pscustomobject]@{acceptanceId=$Record.id;commit=$commit;reused=$false;paths=@();otherIndexEntriesUnchanged=$true}
    }finally{Pop-Location}
}
function Invoke-ResourceCommit($Selection,[string]$Requests,[string]$MessageFile) {
    if(-not [IO.File]::Exists($MessageFile)){throw 'Resource commit requires an existing UTF-8 MessageFile.'}
    $ids=@($Requests.Split(',')|Sort-Object -Unique)
    if($ids.Count -gt 128 -or @($ids|Where-Object {$_ -cnotmatch '^[a-f0-9]{32}$'}).Count){throw 'Provide 1..128 applied resource request IDs.'}
    if($Selection.frozen -and @($ids|Where-Object {$_ -cnotin $Selection.resourceCheckpoint}).Count){
        throw 'A resource request is outside this ready checkpoint. Use the edit revision that carries its current ownership.'
    }
    . (Join-Path $PSScriptRoot 'build_runtime.ps1')
    $python=Get-BuildPython
    if(-not $python.available){throw ('Resource commit requires the same Python 3.8+ as resource apply. '+$python.reason)}
    $result=@(& $python.path (Join-Path $PSScriptRoot 'build_resource_commit.py') --root $repositoryRoot --participant $Selection.participant --batch $Selection.batchId --revision $Selection.editRevision --requests ($ids -join ',') --message $MessageFile)
    if($LASTEXITCODE -ne 0){throw 'Language key commit did not complete. Review the Git or ownership diagnostic before retrying.'}
    return ($result -join "`n" | ConvertFrom-Json)
}
function Get-BinaryEvidence($Current,[bool]$BuildPassed) {
    $files=@('SnowDesktop.exe','snowwidget.exe','SnowDesktopLauncher.exe','SnowDesktopSteamBridge.exe','SnowDesktopWorkshopManager.exe')
    $root=Join-Path $repositoryRoot '.build\Release'
    $evidence=@()
    foreach($relative in $files){
        $path=Join-Path $root $relative
        if([IO.File]::Exists($path)){
            $file=Get-Item -LiteralPath $path
            $evidence += [pscustomobject]@{file=$relative;sha256=(Get-FileDigest $path);bytes=$file.Length;modifiedUtc=$file.LastWriteTimeUtc.ToString('o');sourceAssociation=$(if($BuildPassed){'batch build completed'}else{'unverified existing output'})}
        }
    }
    return [pscustomobject]@{capturedUtc=[DateTime]::UtcNow.ToString('o');buildStagePassed=$BuildPassed;executables=$evidence;limitation='File identities bind observed outputs; they do not establish runtime/visual acceptance or external SDK identity.'}
}

function Assert-ResultBinaries($Result) {
    $evidence=Get-Field $Result 'binaryEvidence'
    $coverage=Get-Field $Result 'coverage'
    $testFiles=@(Get-Field $coverage 'testExecutablesBeforeRun' @())
    $binaryRoot=$repositoryRoot
    $binding=Get-Field $Result 'candidateBinding'
    if((Get-Field $Result 'protocolVersion' 1) -ge 4 -and $binding){
        if($Result.runId -notmatch '^[a-f0-9]{32}$'){throw 'Candidate result Run identity is invalid.'}
        . (Join-Path $PSScriptRoot 'build_candidate.ps1')
        . (Join-Path $PSScriptRoot 'build_candidate_execution.ps1')
        $run=Read-EntryJson (Join-Path $repositoryRoot ('.build/collaboration/runs/'+$Result.runId+'.json'))
        $request=Read-EntryJson (Join-Path $repositoryRoot ('.build/collaboration/runs/'+$Result.runId+'.request.json'))
        $context=Get-Field $run 'candidateExecution'
        if(-not $context -or -not $request -or $run.id -cne $Result.runId -or $request.id -cne $Result.runId -or $run.nonce -cne $request.nonce -or
            $run.repositoryRoot -ne $repositoryRoot -or $context.batchId -cne $Result.batchId -or
            $request.repositoryRoot -ne $repositoryRoot -or $request.batch -cne $Result.batchId -or $context.runRoot -ne $repositoryRoot -or
            $context.runId -cne $Result.runId -or $context.snapshot -cne $binding.snapshot -or $context.manifestDigest -cne $binding.manifestDigest){throw 'Candidate result execution identity changed.'}
        $identity=Get-CandidateSourceIdentity $context.source $context
        if($identity.digest -cne $Result.inputEnd.digest){throw 'Candidate result source identity changed.'}
        $binaryRoot=$context.source
    }
    if($evidence -and $evidence.buildStagePassed){
        foreach($file in $evidence.executables){
            $path=Join-Path $binaryRoot ('.build/Release/'+$file.file)
            if(-not [IO.File]::Exists($path) -or (Get-FileDigest $path) -ne $file.sha256){throw 'Output binary differs from this historical result; use status for history and begin for current verification.'}
        }
    }
    foreach($file in $testFiles){
        $path=Join-Path $binaryRoot $file.executable
        if(-not [IO.File]::Exists($path) -or (Get-FileDigest $path) -ne $file.sha256){throw 'Test executable differs from recorded coverage; begin a new verification batch.'}
    }
}
