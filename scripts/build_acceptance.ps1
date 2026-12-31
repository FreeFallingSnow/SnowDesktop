# Manual acceptance shares the coordinator transaction but has no editing or
# execution authority. Its outcome never changes a build/test result.
function Get-AcceptanceClock {
    $ticks=[Diagnostics.Stopwatch]::GetTimestamp().ToString();$utc=[DateTime]::UtcNow.ToString('o')
    try {
        $boot=(Get-CimInstance -ClassName Win32_OperatingSystem -Property LastBootUpTime -OperationTimeoutSec 3 -ErrorAction Stop).LastBootUpTime
        return [pscustomobject]@{ticks=$ticks;utc=$utc;frequency=[Diagnostics.Stopwatch]::Frequency.ToString();
            bootUtc=(ConvertTo-UtcTimestamp $boot).ToString('o');available=$true}
    } catch {return [pscustomobject]@{ticks=$null;utc=$utc;frequency=$null;bootUtc=$null;available=$false}}
}
function Assert-DesktopInputAvailable($Ledger,[int]$Session) {
    foreach($entry in Get-AcceptanceRecords $Ledger){
        $target=Get-Field $entry 'desktopInput'
        if($target -and $entry.status -eq 'running' -and $target.session -eq $Session){
            throw "Desktop input in use by $($entry.task), acceptance $($entry.id), $($target.profile) PID $($target.processId). Wait for its owner to complete or cancel."
        }
    }
}
function Get-DesktopInputTarget($Entry,[int]$ProcessId,[string]$Profile) {
    . (Join-Path $PSScriptRoot 'build_activate.ps1')
    $instance=Get-Process -Id $ProcessId -ErrorAction Stop
    $integrity=Assert-AcceptancePeer $instance $PID
    $exe=@($Entry.artifacts|Where-Object {[IO.Path]::GetFileName($_.file) -ieq 'SnowDesktop.exe'})
    if($exe.Count -ne 1 -or [IO.Path]::GetFileName($instance.Path) -ine 'SnowDesktop.exe' -or
        (Get-FileDigest $instance.Path) -ne $exe[0].sha256 -or $instance.HasExited){
        throw 'Include SnowDesktop.exe and specify the live PID matching this acceptance candidate.'
    }
    return [pscustomobject]@{processId=$ProcessId;session=$instance.SessionId;profile=$Profile;
        integrity=$integrity;startTicks=$instance.StartTime.ToUniversalTime().Ticks.ToString();pathDigest=(Get-VerificationTextDigest $instance.Path)}
}
function Get-AcceptanceRecords($Ledger) {
    if(-not $Ledger.PSObject.Properties['acceptances']){Set-Field $Ledger 'acceptances' @()}
    return @($Ledger.acceptances)
}
function Get-AcceptanceArtifacts([string]$Root,[string]$Files) {
    $paths=@($Files.Split(',')|Where-Object {$_}|Sort-Object -Unique)
    if($paths.Count -eq 0 -or $paths.Count -gt 64){throw 'Acceptance requires1 to64 explicitly identified runtime artifact files.'}
    $records=@()
    foreach($relative in $paths){
        if([IO.Path]::IsPathRooted($relative)){throw 'Acceptance artifacts must be repository-relative files.'}
        $absolute=[IO.Path]::GetFullPath((Join-Path $Root $relative))
        if(-not $absolute.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase) -or -not [IO.File]::Exists($absolute)){throw 'Acceptance artifact is missing or outside the checkout.'}
        for($part=$absolute;$part.Length -gt $Root.Length;$part=[IO.Path]::GetDirectoryName($part)){
            if(([IO.File]::GetAttributes($part) -band [IO.FileAttributes]::ReparsePoint) -ne 0){throw 'Linked acceptance artifacts are not supported.'}
        }
        $records+=@([pscustomobject]@{file=$absolute.Substring($Root.Length+1).Replace('\','/');sha256=(Get-FileDigest $absolute)})
    }
    return $records
}
function Start-TaskAcceptance([string]$Root,$State,$Task,$Result,[long]$EditRevision,[string]$Criterion,[string]$Files,$SourceTask=$Task,[switch]$Historical) {
    if([string]::IsNullOrWhiteSpace($Criterion)){throw 'Acceptance requires an observable criterion.'}
    $memberOnly=$Historical -and $Result.outcome -eq 'failed' -and (Get-Field $Result 'protocolVersion' 1) -ge 4 -and
        (Get-Field (Get-Field $Result 'productBuild') 'exitCode' -1) -eq 0 -and
        @(Get-Field (Get-Field $Result 'coverage') 'tasks' @()|Where-Object {$_.participant -eq $SourceTask.id -and $_.status -eq 'passed'}).Count -eq 1
    if(($Result.outcome -ne 'passed' -and -not $memberOnly) -or $Result.inputCheck -ne 'stable'){throw 'Acceptance requires stable inputs and a passed batch. A historical member observation needs a successful product and passed member coverage.'}
    $member=@($Result.participants|Where-Object { $_.id -eq $SourceTask.id -and $_.state -eq 'finished' -and -not (Get-Field $_ 'independentResult') })
    if($member.Count -ne 1){throw 'Acceptance task does not belong to this common candidate.'}
    Assert-EditRevision $member[0] $EditRevision
    $requirement=Get-Field (Get-Field $member[0] 'testPlan') 'requirementsRevision'
    if($null -eq $requirement -or $requirement -ne $SourceTask.requirementsRevision){throw 'Candidate requirements are missing or stale; do not infer manual acceptance.'}
    if((Get-Field $Result 'protocolVersion' 1) -ge 4){
        . (Join-Path $PSScriptRoot 'build_candidate.ps1')
        . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
        $runId=Get-Field $Result 'runId'
        $request=Read-EntryJson (Join-Path $Root ('.build/collaboration/runs/'+$runId+'.request.json'))
        $run=Read-EntryJson (Join-Path $Root ('.build/collaboration/runs/'+$runId+'.json'))
        $artifact=Get-RunAcceptanceArtifact $Root $request $run $runId -Historical:$Historical -MemberOnly:$memberOnly
        if($request.batch -ne $Result.batchId -or $artifact.manifest.sourceDigest -ne $Result.inputEnd.digest -or
            $Result.artifact.manifestDigest -ne $artifact.digest){throw 'Saved runtime does not belong to the accepted batch.'}
        $runtimeFiles=(@($Files.Split(',')|ForEach-Object {
            $relative=$_.Replace('\','/')
            if($relative.StartsWith('.build/Release/',[StringComparison]::OrdinalIgnoreCase)){$relative.Substring(15)}else{$relative}
        }) -join ',')
        $record=New-SavedRuntimeAcceptance $Root $State $Task $artifact $runId $Criterion $runtimeFiles $Result.batchId $EditRevision $SourceTask -Historical:$Historical
        Set-Field $record 'batchOutcome' $Result.outcome
        if($memberOnly){Set-Field $record 'observationOnly' $true}
        return $record
    }
    $current=Get-BuildInputIdentity $Root
    if($current.digest -ne $Result.inputEnd.digest){throw 'Candidate inputs differ from current inputs.'}
    $ledger=Get-TaskLedger $State;$records=@(Get-AcceptanceRecords $ledger)
    if($records.Count -ge 4096){throw 'Acceptance ledger is full; preserve its history.'}
    if(@($records|Where-Object {$_.task -eq $Task.id -and $_.status -eq 'running'}).Count){throw 'This task already has an open acceptance interval.'}
    $artifacts=@(Get-AcceptanceArtifacts $Root $Files)
    $listing=Invoke-InputGit $Root 'ls-files -z --cached --others --exclude-standard'
    if($listing.code -ne 0){throw 'Cannot verify acceptance artifact association.'}
    $inputs=@($listing.output.Split([char]0)|ForEach-Object {$_.Replace('\','/')})
    foreach($artifact in $artifacts){
        $association=$null
        if($inputs -contains $artifact.file -and (Test-BuildInputPath $artifact.file)){$association='candidate input'}
        $built=Get-Field $Result 'binaryEvidence'
        if((Get-Field $built 'buildStagePassed' $false) -and @((Get-Field $built 'executables' @())|Where-Object {('.build/Release/'+$_.file).Equals($artifact.file,[StringComparison]::OrdinalIgnoreCase) -and $_.sha256 -eq $artifact.sha256}).Count){$association='candidate build output'}
        if(@((Get-Field (Get-Field $Result 'coverage') 'testExecutablesBeforeRun' @())|Where-Object {$_.executable.Replace('\','/').Equals($artifact.file,[StringComparison]::OrdinalIgnoreCase) -and $_.sha256 -eq $artifact.sha256}).Count){$association='candidate test output'}
        if(-not $association){throw 'Runtime artifact has no verified association with this candidate; existing output alone is insufficient.'}
        Set-Field $artifact 'sourceAssociation' $association
    }
    $clock=if(-not $Historical){Get-AcceptanceClock}
    $entry=[pscustomobject]@{id=[Guid]::NewGuid().ToString('N');task=$Task.id;requirementsRevision=$Task.requirementsRevision;editRevision=$EditRevision;
        batchId=$Result.batchId;runId=(Get-Field $Result 'runId');sourceDigest=$Result.inputEnd.digest;criterion=$Criterion;
        artifacts=$artifacts;status='running';startedUtc=$(if($clock){$clock.utc});completedUtc=$null;
        clock=$clock;elapsedSeconds=$null;durationStatus='running';reporter=$null;reference=$null;notes=$null}
    Set-Field $entry 'candidateTask' $SourceTask.id
    Set-Field $entry 'candidateRequirementsRevision' $SourceTask.requirementsRevision
    Set-Field $ledger 'acceptances' (@($records)+@($entry))
    return $entry
}
function Get-RunAcceptanceArtifact([string]$Root,$Request,$Run,[string]$Id,[switch]$Historical,[switch]$MemberOnly) {
    $eligible=if($Historical -and $MemberOnly){$Request.action -eq 'batch' -and $Run.status -eq 'failed' -and $Run.exitCode -ne 0}
        else{$Run.status -eq 'passed' -and $Run.exitCode -eq 0}
    if(-not $Request -or -not $Run -or $Request.id -ne $Id -or $Run.id -ne $Id -or
        $Request.repositoryRoot -ne $Root -or $Run.repositoryRoot -ne $Root -or $Request.nonce -ne $Run.nonce -or
        $Request.action -notin 'candidate','batch' -or -not $eligible -or -not $Run.completedUtc -or
        -not $Run.inputStart -or -not $Run.inputEnd -or $Run.inputStart.digest -ne $Run.inputEnd.digest){throw 'Acceptance requires its passed stable candidate Run.'}
    $summary=Get-Field $Run 'artifact';$context=Get-Field $Run 'candidateExecution'
    if($Request.action -eq 'batch'){
        if(-not (Get-Field $Request 'candidateBatch' $false)){throw 'This batch did not save an independent candidate runtime.'}
        . (Join-Path $PSScriptRoot 'build_candidate_batch.ps1')
        $binding=Read-CandidateBatchBinding $Root $Request;$snapshot=$binding.snapshot;$manifestDigest=$binding.manifestDigest
    }else{$snapshot=$Request.snapshot;$manifestDigest=$Request.snapshotManifestDigest}
    if(-not $summary -or -not $context -or $context.runId -ne $Id -or $context.nonce -ne $Request.nonce -or
        $summary.id -ne $Id -or $context.snapshot -ne $snapshot -or $summary.candidate -ne $snapshot){throw 'Candidate Run has no saved runtime binding.'}
    $retired=$false
    if($Historical){
        $directory=Get-CandidateArtifactDirectory $Root $Id
        $receipt=Read-EntryJson (Resolve-CandidatePath $directory 'retention.json')
        $retired=(Get-Field $receipt 'runId') -eq $Id -and (Get-Field $receipt 'runtimeRemoved') -eq $true -and
            -not [IO.Directory]::Exists((Resolve-CandidatePath $directory 'runtime'))
    }
    $artifact=Read-CandidateArtifact $Root $Id $summary.manifestDigest -VerifyFiles:(-not $retired) -ManifestOnly:$retired
    Set-Field $artifact 'retired' $retired
    if($MemberOnly -and -not $artifact.manifest.productRuntime){throw 'Member observations require the saved product manifest.'}
    if($artifact.manifest.candidate -ne $snapshot -or $artifact.manifest.sourceManifestDigest -ne $manifestDigest -or
        $artifact.manifest.sourceDigest -ne $Run.inputEnd.digest -or $artifact.manifest.contextDigest -eq '' -or
        $artifact.manifest.configuration -ne $Request.configuration -or $summary.runtime -ne $artifact.runtime -or
        $summary.manifest -ne $artifact.path -or $summary.profile -ne $artifact.manifest.profile){throw 'Candidate Run and saved runtime disagree.'}
    return $artifact
}
function Start-RunAcceptance([string]$Root,$State,$Task,[string]$Id,$Request,$Run,[string]$Criterion,[string]$Files,$SourceTask=$Task,[switch]$Historical) {
    if([string]::IsNullOrWhiteSpace($Criterion)){throw 'Acceptance requires an observable criterion.'}
    if((Get-Field $Request 'action') -eq 'batch'){
        throw ('A common Run must be accepted through its member checkpoint: -Batch '+$Request.batch+' -Revision <member edit revision>.')
    }
    if(-not $Request -or $Request.task -ne $SourceTask.id -or -not $Request.PSObject.Properties['requirementsRevision'] -or
        $Request.requirementsRevision -ne $SourceTask.requirementsRevision){throw 'Candidate requirements are missing or stale; do not infer manual acceptance.'}
    . (Join-Path $PSScriptRoot 'build_candidate.ps1')
    . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
    $artifact=Get-RunAcceptanceArtifact $Root $Request $Run $Id -Historical:$Historical
    return New-SavedRuntimeAcceptance $Root $State $Task $artifact $Id $Criterion $Files $null $null $SourceTask -Historical:$Historical
}
function Get-CandidateInputAcceptance([string]$Root,$Artifact,[string]$Relative) {
    $snapshot=Read-CandidateManifest $Root $Artifact.manifest.candidate
    if($snapshot.digest -ne $Artifact.manifest.sourceManifestDigest -or $snapshot.manifest.sourceDigest -ne $Artifact.manifest.sourceDigest){throw 'Acceptance candidate input binding changed.'}
    $matches=@($snapshot.manifest.files|Where-Object {$_.path -eq $Relative.Replace('\','/') -and $_.state -eq 'present'})
    if($matches.Count -ne 1){throw 'Acceptance file is neither a saved runtime nor a present candidate input.'}
    $file=$matches[0]
    $object=Resolve-CandidatePath $snapshot.store.root ('objects/'+$file.sha256)
    if(-not [IO.File]::Exists($object) -or (Get-Item -LiteralPath $object).Length -ne $file.bytes -or (Get-FileDigest $object) -ne $file.sha256){throw 'Acceptance candidate input object changed.'}
    $current=@(Get-AcceptanceArtifacts $Root $file.path)[0]
    if($current.sha256 -ne $file.sha256){throw 'Loaded candidate input differs from the saved candidate.'}
    return [pscustomobject]@{file=$file.path;sha256=$file.sha256;sourceAssociation='candidate input'}
}
function New-SavedRuntimeAcceptance([string]$Root,$State,$Task,$Artifact,[string]$Id,[string]$Criterion,[string]$Files,$BatchId=$null,$EditRevision=$null,$SourceTask=$Task,[switch]$Historical) {
    $ledger=Get-TaskLedger $State;$records=@(Get-AcceptanceRecords $ledger)
    if($records.Count -ge 4096){throw 'Acceptance ledger is full; preserve its history.'}
    if(@($records|Where-Object {$_.task -eq $Task.id -and $_.status -eq 'running'}).Count){throw 'This task already has an open acceptance interval.'}
    $paths=@($Files.Split(',')|Where-Object {$_}|Sort-Object -Unique)
    if($paths.Count -eq 0 -or $paths.Count -gt 64){throw 'Acceptance requires1 to64 explicitly identified runtime artifact files.'}
    $selected=@()
    foreach($relative in $paths){
        if([IO.Path]::IsPathRooted($relative) -or $relative.Replace('\','/').StartsWith('.build/Release/',[StringComparison]::OrdinalIgnoreCase)){
            throw 'Use runtime-relative paths for saved artifacts, for example -Files SnowDesktop.exe.'
        }
        $null=Resolve-CandidatePath $artifact.runtime $relative
        $matches=@($artifact.manifest.files|Where-Object path -eq $relative.Replace('\','/'))
        if($matches.Count -ne 1){
            # Preserve the pre-v4 input-acceptance contract for linked tools.
            $selected+=@(Get-CandidateInputAcceptance $Root $Artifact $relative)
            continue
        }
        $selected+=@([pscustomobject]@{file=$matches[0].path;sha256=$matches[0].sha256;
            sourceAssociation=$(if($artifact.manifest.productRuntime){'saved product runtime'}else{'saved test output'})})
    }
    $clock=if(-not $Historical){Get-AcceptanceClock}
    $entry=[pscustomobject]@{id=[Guid]::NewGuid().ToString('N');task=$Task.id;requirementsRevision=$Task.requirementsRevision;
        editRevision=$EditRevision;batchId=$BatchId;runId=$Id;sourceDigest=$artifact.manifest.sourceDigest;criterion=$Criterion;
        candidate=$artifact.manifest.candidate;artifactManifestDigest=$artifact.digest;artifactRuntime=$artifact.runtime;
        artifacts=$selected;status='running';startedUtc=$(if($clock){$clock.utc});completedUtc=$null;clock=$clock;
        elapsedSeconds=$null;durationStatus='running';reporter=$null;reference=$null;notes=$null}
    Set-Field $entry 'candidateTask' $SourceTask.id
    Set-Field $entry 'candidateRequirementsRevision' $SourceTask.requirementsRevision
    if($Historical){
        $retired=Get-Field $Artifact 'retired' $false
        Set-Field $entry 'runtimeEvidence' $(if($retired){'retired-manifest'}else{'verified-files'})
        Set-Field $entry 'observationOnly' $retired
    }else{Set-Field $entry 'runtimeRetainUntilUtc' (Get-SavedRuntimeAcceptanceDeadline $entry).ToString('o')}
    Set-Field $ledger 'acceptances' (@($records)+@($entry));return $entry
}
function Complete-TaskAcceptance([string]$Root,$State,$Task,[string]$Id,[string]$Outcome,[string]$Reporter,[string]$Reference,[string]$Notes) {
    if([string]::IsNullOrWhiteSpace($Reference) -or [string]::IsNullOrWhiteSpace($Notes)){throw 'Acceptance completion requires the actual observation/reference and notes.'}
    $records=@(Get-AcceptanceRecords (Get-TaskLedger $State));$found=@($records|Where-Object id -eq $Id)
    if($found.Count -ne 1 -or $found[0].task -ne $Task.id){throw 'Acceptance record does not belong to this task.'}
    $entry=$found[0]
    if($entry.status -ne 'running'){throw 'Acceptance is already closed; its outcome is immutable.'}
    if(Get-Field $entry 'observationOnly' $false){
        if($entry.clock -or $Outcome -notin 'passed','failed'){throw 'Historical observations require the reported pass or failure.'}
        Set-Field $entry 'reportedOutcome' $Outcome
        $Outcome='reported'
    }
    if($Outcome -eq 'passed'){
        $target=Get-Field $entry 'desktopInput'
        if($target){
            $observed=Get-DesktopInputTarget $entry $target.processId $target.profile
            if($observed.startTicks -ne $target.startTicks -or $observed.pathDigest -ne $target.pathDigest -or $observed.integrity -ne $target.integrity){
                throw 'Desktop instance changed. Record the interruption or cancel, then bind the new instance.'
            }
        }
        if($entry.requirementsRevision -ne $Task.requirementsRevision){throw 'Requirements changed during acceptance; open a new acceptance for the new candidate.'}
        if($entry.PSObject.Properties['artifactManifestDigest']){
            . (Join-Path $PSScriptRoot 'build_candidate.ps1')
            . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
            $saved=Read-CandidateArtifact $Root $entry.runId $entry.artifactManifestDigest -VerifyFiles
            if($saved.manifest.candidate -ne $entry.candidate -or $saved.manifest.sourceDigest -ne $entry.sourceDigest -or $saved.runtime -ne $entry.artifactRuntime){throw 'Acceptance saved runtime binding changed.'}
            foreach($artifact in $entry.artifacts){
                if($artifact.sourceAssociation -eq 'candidate input'){
                    $current=Get-CandidateInputAcceptance $Root $saved $artifact.file
                    if($current.sha256 -ne $artifact.sha256){throw 'Acceptance candidate input changed during observation.'}
                    continue
                }
                $matches=@($saved.manifest.files|Where-Object {$_.path -eq $artifact.file -and $_.sha256 -eq $artifact.sha256})
                if($matches.Count -ne 1){throw 'Acceptance runtime artifact changed; the pass would refer to a different program.'}
            }
        }else{
            if((Get-BuildInputIdentity $Root).digest -ne $entry.sourceDigest){throw 'Inputs changed during acceptance; a pass cannot verify the changed candidate.'}
            foreach($artifact in $entry.artifacts){
                $current=@(Get-AcceptanceArtifacts $Root $artifact.file)[0]
                if($current.sha256 -ne $artifact.sha256){throw 'Acceptance runtime artifact changed; the pass would refer to a different program.'}
            }
        }
    }
    $end=Get-AcceptanceClock;$entry.durationStatus=if($null -eq $entry.clock){'unknown-start'}else{'unavailable'}
    if($entry.clock -and $entry.clock.available -and $end.available -and $entry.clock.frequency -eq $end.frequency -and
        (ConvertTo-UtcTimestamp $entry.clock.bootUtc) -eq (ConvertTo-UtcTimestamp $end.bootUtc) -and [long]$end.ticks -ge [long]$entry.clock.ticks){
        $entry.elapsedSeconds=([long]$end.ticks-[long]$entry.clock.ticks)/[double]$end.frequency;$entry.durationStatus='monotonic'
    }
    $entry.status=$Outcome;$entry.completedUtc=$end.utc;$entry.reporter=$Reporter;$entry.reference=$Reference;$entry.notes=$Notes
    return $entry
}
function Get-AcceptanceSourceTask($State,$Task,[string]$SourceTask) {
    if(-not $SourceTask -or $SourceTask -eq $Task.id){return $Task}
    $ledger=Get-TaskLedger $State
    $ancestor=$Task
    $remaining=@($ledger.tasks).Count
    while($remaining -gt 0 -and (Get-Field $ancestor 'previousTask')){
        $remaining--
        $ancestor=Find-VisibleTask $ledger $ancestor.previousTask
        if($ancestor.id -eq $SourceTask -and $ancestor.phase -eq 'completed'){return $ancestor}
    }
    throw 'SourceTask must be a completed predecessor in this task-new chain.'
}
