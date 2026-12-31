# Side-effect-free plan/check helpers; called only inside the coordinator's
# existing state transaction when changing registration or freezing a plan.
function Get-Field($Object, [string]$Name, $Default = $null) {
    if ($null -ne $Object -and $Object.PSObject.Properties[$Name]) { return $Object.$Name }
    return $Default
}
function Set-Field($Object, [string]$Name, $Value) {
    $Object | Add-Member -NotePropertyName $Name -NotePropertyValue $Value -Force
}
function Get-VerificationTextDigest([string]$Text) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try {return [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))).Replace('-','').ToLowerInvariant()}
    finally {$sha.Dispose()}
}
# ConvertFrom-Json returns strings in Windows PowerShell and can return typed
# dates in PowerShell 7. Never stringify a typed date: that drops its UTC kind.
function ConvertTo-UtcTimestamp($Value) {
    if ($Value -is [DateTimeOffset]) { return $Value.UtcDateTime }
    if ($Value -is [DateTime]) {
        if ($Value.Kind -eq [DateTimeKind]::Unspecified) { throw 'Timestamp has no time zone.' }
        return $Value.ToUniversalTime()
    }
    if ($Value -isnot [string] -or $Value -notmatch '(Z|[+-][0-9]{2}:[0-9]{2})$') { throw 'Timestamp requires an explicit time zone.' }
    return [DateTimeOffset]::Parse($Value, [Globalization.CultureInfo]::InvariantCulture).UtcDateTime
}
function Get-TimestampAge($Value) {
    return [Math]::Max(0, ([DateTime]::UtcNow - (ConvertTo-UtcTimestamp $Value)).TotalSeconds)
}

# Investigation presence and durable messages share the coordinator's atomic
# state transaction. Neither grants editing authority nor joins its barrier.
function Get-TaskLedger($State) {
    $ledger = Get-Field $State 'taskLedger'
    if (-not $ledger) {
        $ledger = [pscustomobject]@{schemaVersion=1; sequence=[long]0; tasks=@(); events=@()}
        Set-Field $State 'taskLedger' $ledger
    }
    if ($ledger.schemaVersion -ne 1) { throw 'Unknown task ledger version; preserve state.' }
    return $ledger
}
function Find-VisibleTask($Ledger, [string]$Id) {
    $found = @($Ledger.tasks | Where-Object id -eq $Id)
    if ($found.Count -ne 1) { throw 'Task is not registered. Use task-open before investigation.' }
    return $found[0]
}
function Assert-TaskRevision($Task, [long]$Expected) {
    if ($Expected -lt 0 -or $Task.revision -ne $Expected) { throw "Stale/missing task revision; current revision is $($Task.revision). Read task-list and re-evaluate." }
}
function Open-VisibleTask($Ledger, [string]$Id, [string]$Name, [string]$Adapter, [string]$Origin) {
    $found = @($Ledger.tasks | Where-Object id -eq $Id)
    if ($found.Count) {
        if ($found[0].phase -in 'completed','cancelled') { throw 'Task ID is closed; use a new ID for a new task.' }
        return $found[0]
    }
    if ([string]::IsNullOrWhiteSpace($Name)) { $Name=$Id }
    $now=[DateTime]::UtcNow.ToString('o')
    $task=[pscustomobject]@{id=$Id; displayName=$Name; phase='investigating'; revision=[long]0; requirementsRevision=[long]0;
        openedUtc=$now; lastHeartbeatUtc=$now; lastProgressUtc=$now; progress=''; blocker=''; closedUtc=$null;
        registrationOrigin=$Origin; adapter=$Adapter; hostParticipation='host';
        capabilities=[pscustomobject]@{taskRegistration=$true; beforeWriteGate=$false; boundedWait=$false; liveProgress=$false; activeTurnSteering=$false; idleWake=$false}}
    $Ledger.tasks=@($Ledger.tasks)+@($task)
    return $task
}
function Set-TaskHostParticipation($State,$Task,[string]$Participation) {
    if((Get-Field $Task 'hostParticipation' 'host') -eq $Participation){return}
    $batches=@($(if($State.current){$State.current});@(Get-Field $State 'activeCandidates' @()))
    if(@($batches|Where-Object {@($_.participants|Where-Object {$_.id -eq $Task.id -and $_.state -ne 'withdrawn'}).Count}).Count){
        throw 'Host participation cannot change while the task belongs to an active batch. Finish/retire it or recover only your stopped editing registration first.'
    }
    Set-Field $Task 'hostParticipation' $Participation
}
function Assert-IndependentTaskPath([string]$Relative) {
    $path=Normalize-OwnedPath $Relative
    if(@($path.Split('/')|Where-Object {$_ -ieq '.git'}).Count){throw 'Independent task paths cannot target Git metadata.'}
    $top=$path.Split('/')[0]
    $external=$top -in 'website','SnowDesktop_Website','SnowDesktop_SteamAssets','SnowDesktop_Marketing','SnowDesktop-Marketing'
    $community=$path -ieq 'developer_assets/workshop_widgets' -or $path.StartsWith('developer_assets/workshop_widgets/',[StringComparison]::OrdinalIgnoreCase)
    $document=-not $path.Contains('/') -and $path -ine 'AGENTS.md' -and [IO.Path]::GetExtension($path) -in '.md','.txt','.csv','.pdf','.docx','.xlsx','.pptx' -and -not (Test-BuildInputPath $path)
    if(-not ($external -or $community -or $document)){
        throw "Independent tasks cannot write host/shared inputs: $path. Select host participation, then begin and claim before writing."
    }
    return $path
}
function Set-TaskCapabilities($Task,[string]$Names) {
    $supported=@('beforeWriteGate','boundedWait','liveProgress','activeTurnSteering','idleWake')
    $declared=@($Names.Split(',')|Where-Object {$_}|Sort-Object -Unique)
    if(-not $declared.Count -or ($declared -contains 'none' -and $declared.Count -ne 1) -or
        @($declared|Where-Object {$_ -ne 'none' -and $_ -cnotin $supported}).Count){throw 'Capabilities must be supported literal names or none.'}
    $value=[ordered]@{taskRegistration=$true}
    foreach($name in $supported){$value[$name]=$declared -ccontains $name}
    # Adapter declarations are metadata, never an edit grant or message receipt.
    $Task.capabilities=[pscustomobject]$value
}
function New-VisibleTask($Ledger,[string]$PreviousId,[string]$Name) {
    $previous=Find-VisibleTask $Ledger $PreviousId
    if($previous.phase -notin 'completed','cancelled'){throw 'Finish the current task before task-new; use task-stage to rename an active task.'}
    if([string]::IsNullOrWhiteSpace($Name) -or $Name -match '[\r\n]'){throw 'task-new requires a specific, nonempty single-line TaskName.'}
    $root=Get-Field $previous 'continuationRoot' $previous.id
    $generation=[long](Get-Field $previous 'generation' 1)
    if(@($Ledger.tasks|Where-Object {(Get-Field $_ 'continuationRoot') -eq $root -and (Get-Field $_ 'generation' 1) -gt $generation}).Count){throw 'A later task already exists in this task series; read task-list and use its current ID.'}
    $task=Open-VisibleTask $Ledger ('task-'+[Guid]::NewGuid().ToString('N')) $Name.Trim() $previous.adapter 'task-new'
    Set-Field $task 'previousTask' $previous.id
    Set-Field $task 'continuationRoot' $root
    Set-Field $task 'generation' ($generation+1)
    return $task
}
# Admission is decided under state.lock. The first ready member owns both
# limits. Reopening, withdrawing and adding members never extends either.
function Start-BatchAdmission($Batch) {
    if((Get-Field $Batch 'protocolVersion' 1) -lt 4 -or (Get-Field $Batch 'membershipSealed' $false) -or (Get-Field $Batch 'admission')){return}
    $now=[DateTime]::UtcNow
    Set-Field $Batch 'admission' ([pscustomobject]@{
        firstReadyUtc=$now.ToString('o'); untilUtc=$now.AddMinutes(5).ToString('o')
        remaining=3; graceUntilUtc=$null
    })
}
function Test-BatchSealed($Batch) {
    if($Batch.phase -ne 'editing' -or (Get-Field $Batch 'membershipSealed' $false)){return $true}
    $window=Get-Field $Batch 'admission'
    if(-not $window){return $false}
    $now=[DateTime]::UtcNow
    return ($window.remaining -le 0 -or $now -ge (ConvertTo-UtcTimestamp $window.untilUtc) -or
        ($window.graceUntilUtc -and $now -ge (ConvertTo-UtcTimestamp $window.graceUntilUtc)))
}
function Get-JoinIntent($State,$Batch,[string]$Directory) {
    if(-not (Get-Field $Batch 'admission') -or (Test-BatchSealed $Batch)){return}
    $live=@{}
    $pending=Join-Path $Directory 'joining'
    if([IO.Directory]::Exists($pending)){
        foreach($file in [IO.Directory]::EnumerateFiles($pending,'*.joining')){
            if([IO.Path]::GetFileName($file) -match '^([a-z0-9._-]+)\.[0-9a-f]{32}\.joining$'){$live[$Matches[1]]=$true}
        }
    }
    $ids=@($Batch.participants | ForEach-Object id)
    foreach($task in (Get-TaskLedger $State).tasks){
        if(-not $task.PSObject.Properties['joinUntilUtc'] -and -not $live.ContainsKey($task.id)){continue}
        $until=Get-Field $task 'joinUntilUtc'
        if(-not $live.ContainsKey($task.id) -and (-not $until -or (ConvertTo-UtcTimestamp $until) -le [DateTime]::UtcNow)){continue}
        if($task.id -notin $ids -and $task.phase -in 'investigating','editing','waiting' -and
            (Get-Field $task 'hostParticipation' 'host') -eq 'host' -and -not (Get-Field $task 'closedUtc')){return $task.id}
    }
}

function Get-CompactBatch($Batch,[string]$Participant) {
    if(-not $Batch){return $null}
    $members=@($Batch.participants)
    $own=@($members|Where-Object id -eq $Participant|Select-Object -First 1)
    $member=$null
    if($own.Count){
        $entry=$own[0];$files=@(Get-Field $entry 'ownedFiles' @())
        $member=[pscustomobject]@{id=$entry.id;state=$entry.state;editRevision=(Get-EditRevision $entry);
            ownedFiles=@($files|Select-Object -First 32);ownedFileCount=$files.Count;ownedFilesTruncated=($files.Count -gt 32);
            checkStatus=(Get-Field (Get-Field $entry 'check') 'status');waiterStatus=(Get-Field (Get-Field $entry 'waiter') 'status');
            independentResult=(Get-Field $entry 'independentResult')}
    }
    return [pscustomobject]@{id=$Batch.id;phase=$Batch.phase;runId=(Get-Field $Batch 'runId');participant=$member;
        membershipSealed=(Test-BatchSealed $Batch);admission=(Get-Field $Batch 'admission')
        participantCount=$members.Count;participants=@($members|Select-Object -First 32|ForEach-Object {[pscustomobject]@{id=$_.id;state=$_.state;editRevision=(Get-EditRevision $_);independentResult=(Get-Field $_ 'independentResult')}});
        participantsTruncated=($members.Count -gt 32)}
}
function Get-CompactCollaborationStatus($State,[string]$Participant,$Current,$Result,$TaskRecord) {
    $ledger=Get-Field $State 'taskLedger'
    $candidates=@(Get-Field $State 'activeCandidates' @())
    $events=@(Get-TaskEvents $ledger $Participant)
    $recent=@($events|Select-Object -Last 8|ForEach-Object {
        [pscustomobject]@{sequence=$_.sequence;sender=$_.sender;kind=$_.kind;importance=$_.importance;
            text=$_.text.Substring(0,[Math]::Min(400,$_.text.Length));textTruncated=($_.text.Length -gt 400);createdUtc=$_.createdUtc;
            agentAcknowledged=(@($_.receipts|Where-Object {$_.task -eq $Participant -and $_.level -eq 'agent'}).Count -gt 0)}
    })
    $task=$null
    if($TaskRecord){
        $entry=$TaskRecord
        $task=[pscustomobject]@{id=$entry.id;displayName=$entry.displayName;phase=$entry.phase;revision=$entry.revision;requirementsRevision=$entry.requirementsRevision;hostParticipation=(Get-Field $entry 'hostParticipation' 'host');
            lastHeartbeatUtc=$entry.lastHeartbeatUtc;lastProgressUtc=$entry.lastProgressUtc;progress=$entry.progress;blocker=$entry.blocker;closedUtc=$entry.closedUtc;
            previousTask=(Get-Field $entry 'previousTask');continuationRoot=(Get-Field $entry 'continuationRoot');generation=(Get-Field $entry 'generation' 1);
            deferredBatchIds=@(Get-Field $entry 'deferredBatchIds' @()|Select-Object -First 32)}
    }
    return [pscustomobject]@{schemaVersion=1;detail='compact';taskId=$Participant;task=$task;
        current=(Get-CompactBatch $Current $Participant);activeCandidates=@($candidates|Select-Object -Last 8|ForEach-Object {Get-CompactBatch $_ $Participant});
        activeCandidateCount=$candidates.Count;activeCandidatesTruncated=($candidates.Count -gt 8);recentEvents=$recent;recentEventsTruncated=($events.Count -gt 8);
        result=$(if($Result){[pscustomobject]@{batchId=$Result.batchId;outcome=$Result.outcome;exitCode=$Result.exitCode;runId=(Get-Field $Result 'runId');recovery=(Get-Field $Result 'recovery')}}else{$null});
        observation='Atomic read-only summary; use status -FullResult for full details, event-read for event text. Reading does not acknowledge events.'}
}
function Get-CompactBatchResult($Result,[string]$ResultPath) {
    $coverage=Get-Field $Result 'coverage';$completed=@(Get-Field $coverage 'completed' @())
    $product=Get-Field $Result 'productBuild'
    $activation=Get-Field $Result 'activation'
    $productFailed=$product -and $null -ne $product.exitCode -and $product.exitCode -ne 0
    $errorText=Get-Field $Result 'error' ''
    $logPath=Get-Field $Result 'logPath'
    if($productFailed){
        $logPath=Get-Field $product 'logPath' $logPath
        if($errorText -notmatch '^Product build failed'){
            $errorText="Product build failed (exit $($product.exitCode)). See the product build log."+$(if($errorText){" Additional diagnostic: $errorText"})
        }
    }
    $failures=@($completed|Where-Object {$_.status -in 'failed','invalidated','interrupted','cancelled'}|ForEach-Object name)
    $selectedCount=@(Get-Field $coverage 'selected' @()).Count
    $referencesCount=@(Get-Field $coverage 'references' @()).Count
    return [pscustomobject]@{schemaVersion=1;detail='compact';batchId=$Result.batchId;runId=(Get-Field $Result 'runId');
        outcome=$Result.outcome;exitCode=$Result.exitCode;error=$errorText;resultPath=$ResultPath;logPath=$logPath;
        productBuild=$(if($product){[pscustomobject]@{exitCode=$product.exitCode;logPath=(Get-Field $product 'logPath');sharedFromRun=(Get-Field $product 'sharedFromRun')}});
        activation=$(if($activation){[pscustomobject]@{status=(Get-Field $activation 'status');error=(Get-Field $activation 'error')}});
        inputCheck=(Get-Field $Result 'inputCheck');recovery=(Get-Field $Result 'recovery');
        selectedCount=$selectedCount;completedCount=$completed.Count;
        passedCount=@($completed|Where-Object status -eq 'passed').Count;failedCount=$failures.Count;
        notRunCount=(@($completed|Where-Object status -eq 'not-run').Count+[Math]::Max(0,$selectedCount-$completed.Count-$referencesCount));
        failedTests=@($failures|Select-Object -First 16);failedTestsTruncated=($failures.Count -gt 16);
        referencesCount=$referencesCount;
        observation='Full immutable plan, evidence and logs are retained at resultPath. -FullResult opts into full CLI output; compact output does not change execution or evidence.'}
}
function Get-TaskEvents($Ledger, [string]$Id, [long]$After=0, [switch]$UrgentUnacknowledged) {
    if(-not $Ledger){return @()}
    return @($Ledger.events | Where-Object {
        $_.sequence -gt $After -and $_.recipients -contains $Id -and
        (-not $UrgentUnacknowledged -or ($_.importance -eq 'urgent' -and @($_.receipts | Where-Object { $_.task -eq $Id -and $_.level -eq 'agent' }).Count -eq 0))
    })
}
function Get-EditRevision($Entry) { return [long](Get-Field $Entry 'editRevision' 0) }
function Assert-EditRevision($Entry, [long]$Expected) {
    $actual = Get-EditRevision $Entry
    if (($Expected -lt 0 -and $actual -gt 0) -or ($Expected -ge 0 -and $Expected -ne $actual)) {
        throw "Stale/missing edit revision. Current revision is $actual; use the revision returned by begin."
    }
}
function Reopen-Entry($Entry) {
    Set-Field $Entry 'editRevision' ((Get-EditRevision $Entry) + 1)
    $Entry.state = 'editing'; $Entry.finishedUtc = $null
    $Entry.PSObject.Properties.Remove('independentResult')
    $Entry.PSObject.Properties.Remove('inheritedCheckpoint')
    Set-Field $Entry 'reopenedUtc' ([DateTime]::UtcNow.ToString('o'))
    $check = Get-Field $Entry 'check'
    if ($check) { $check.status = 'invalidated'; Set-Field $check 'reason' 'Registration reopened; evidence belongs to an older edit revision.' }
}
function Get-RepairSources($Batch) {
    $sources=@(Get-Field $Batch 'repairSources' @())
    if($sources.Count){return $sources}
    $parent=Get-Field $Batch 'repairOf'
    if($parent){return @([pscustomobject]@{parentBatchId=$parent;logicalBatchId=(Get-Field $Batch 'logicalBatchId' $parent);attempt=(Get-Field $Batch 'attempt' 2);reason=(Get-Field $Batch 'repairReason' '')})}
    return @()
}
function Find-RepairBatches($State,[string]$Parent) {
    return @(@($State.current)+@(Get-Field $State 'activeCandidates' @())|Where-Object {
        $_ -and @(Get-RepairSources $_|Where-Object parentBatchId -eq $Parent).Count
    })
}
function Get-EffectiveTaskPlan($Entry) {
    $primary=Get-Field $Entry 'testPlan'
    if(-not $primary){$primary=Default-TaskPlan $Entry}
    $extra=@(Get-Field $Entry 'repairRequirements' @())
    if(-not $extra.Count){return $primary}
    # Keep the live registration/claim/revision intact. Other parents add
    # obligations rather than replacing that member's own declared plan.
    $plan=$primary|ConvertTo-Json -Depth 20|ConvertFrom-Json
    $requirements=@($primary)+@($extra|ForEach-Object {$_.requirement})
    $plan.tests=@($requirements|ForEach-Object {$_.tests}|Sort-Object -Unique)
    $plan.suites=@($requirements|ForEach-Object {$_.suites}|Sort-Object -Unique)
    if($plan.suites.Count -gt 1){$plan.suites=@($plan.suites|Where-Object {$_ -ne 'none'})}
    $plan.inputs=@(if(-not @($requirements|Where-Object {@($_.inputs).Count -eq 0}).Count){$requirements|ForEach-Object {$_.inputs}|Sort-Object -Unique})
    $plan.scope=if(@($requirements|Where-Object {$_.scope -notin 'docs','component','tool','test'}).Count){'module'}elseif(@($requirements|Where-Object scope -eq 'tool').Count){'tool'}elseif(@($requirements|Where-Object scope -eq 'test').Count){'test'}else{'component'}
    $plan.source='repair-carried';$plan.requiredFull=$plan.suites -contains 'full'
    $plan.PSObject.Properties.Remove('independent')
    Set-Field $plan 'mergedRepairRequirements' $extra
    $requirementsRevision=Get-Field $plan 'requirementsRevision'
    if($null -ne $requirementsRevision){
        $retention=$requirements | Where-Object {
            (Get-Field $_ 'requirementsRevision') -eq $requirementsRevision
        } | ForEach-Object { Get-Field $_ 'acceptanceRetentionHours' 0 } | Measure-Object -Maximum
        if($retention.Maximum){Set-Field $plan 'acceptanceRetentionHours' ([int]$retention.Maximum)}
    }
    $resources=@($requirements|Where-Object {$_.suites -notcontains 'none'}|ForEach-Object {Get-Field $_ 'projectResources'}|Where-Object {$_})
    $selected=@($requirements|Where-Object {$_.suites -notcontains 'none'})
    if($resources.Count -ne $selected.Count){$plan.PSObject.Properties.Remove('projectResources')}
    elseif($resources.Count){
        $first=$resources[0]
        if(@($resources|Where-Object {$_.policy -ne $first.policy -or $_.policyHash -ne $first.policyHash -or $_.commonGitDirectory -ne $first.commonGitDirectory}).Count){throw 'Merged repair resource policies differ; update the affected plans.'}
        $binding=$first|ConvertTo-Json -Depth 8|ConvertFrom-Json
        $binding.cpuSlots=[int](($resources|Measure-Object cpuSlots -Maximum).Maximum)
        $binding.memoryMiB=[int](($resources|Measure-Object memoryMiB -Maximum).Maximum)
        $binding.reservedMemoryMiB=[int]([Math]::Ceiling($binding.memoryMiB/256.0)*256)
        if(@($resources|Where-Object compatibilityMode -ne 'shared').Count){$binding.compatibilityMode='exclusive'}
        Set-Field $plan 'projectResources' $binding
    }
    return $plan
}
function Add-RepairSource($Current,$Result,[string]$Parent,[string]$Requester,[string]$Reason) {
    $known=@(Get-RepairSources $Current)
    if(@($known|Where-Object parentBatchId -eq $Parent).Count){return}
    if($Current.phase -ne 'editing'){throw 'Repair attempt is frozen. Observe it; no edit permission granted.'}
    if((Get-Field $Current 'protocolVersion' 1) -lt (Get-Field $Result 'protocolVersion' 1)){throw 'An older active protocol cannot import a newer failed batch; wait for its editing window to close.'}
    if(@($Current.participants|Where-Object id -eq $Requester).Count){throw 'This requester already has another active registration; use its current batch/revision instead of reopening it from another parent.'}
    $now=[DateTime]::UtcNow.ToString('o')
    $sourceMembers=@($Result.participants|Where-Object {$_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')})
    if(-not @($sourceMembers|Where-Object id -eq $Requester).Count){throw 'An independently completed member cannot request repair of the common Run.'}
    foreach($old in $sourceMembers){
        $previous=Get-EffectiveTaskPlan $old
        $plan=$previous|ConvertTo-Json -Depth 20|ConvertFrom-Json
        $plan.PSObject.Properties.Remove('independent')
        $existing=@($Current.participants|Where-Object id -eq $old.id)
        if($existing.Count){
            $entry=$existing[0]
            if($entry.state -eq 'withdrawn'){throw 'A withdrawn registration cannot be silently restored by another repair source.'}
            if(Get-Field $entry 'independentResult'){throw 'Repair would replace an independent completion. Reopen its member explicitly or wait for the next editing window.'}
            $requirements=@(Get-Field $entry 'repairRequirements' @())+@([pscustomobject]@{parentBatchId=$Parent;editRevision=(Get-EditRevision $old);requirement=$plan})
            Set-Field $entry 'repairRequirements' $requirements
            # Supersede any in-flight check by replacing its operation record.
            # Its late completion cannot publish against the new obligations.
            if($entry.state -eq 'finished'){
                Set-Field $entry.testPlan 'inputIdentity' $null
                Set-Field $entry 'check' ([pscustomobject]@{status='pending';source='builtin-basic';editRevision=(Get-EditRevision $entry);reason='Another repair source added requirements; check the merged inputs.'})
            }
        }else{
            $entry=[pscustomobject]@{id=$old.id;state='finished';editRevision=((Get-EditRevision $old)+1);registeredUtc=$now;finishedUtc=$now;withdrawalReason=$null;carriedFrom=$Parent;repairRequested=$false}
            # A carried member may save its original unchanged bytes. This
            # gives no new ownership, edit permission or validation evidence.
            $checkpoint=Get-Field $old 'inheritedCheckpoint'
            if((Get-Field $old 'commitIdentity') -and (Get-Field $old 'ownershipSequence')){
                $checkpoint=[pscustomobject]@{ownedFiles=$old.ownedFiles;ownershipSequence=$old.ownershipSequence;commitIdentity=$old.commitIdentity}
            }
            if($checkpoint){Set-Field $entry 'inheritedCheckpoint' $checkpoint}
            $plan.source='repair-carried';$plan.editRevision=Get-EditRevision $entry;$plan.inputIdentity=$null
            $plan.requiredFull=$plan.suites -contains 'full'
            Set-Field $plan 'originalRequirement' (Get-Field $previous 'originalRequirement' $previous)
            Set-Field $entry 'testPlan' $plan
            Set-Field $entry 'check' ([pscustomobject]@{status='pending';source='builtin-basic';editRevision=(Get-EditRevision $entry);reason='Prior ready evidence is not reused for repaired inputs.'})
            $Current.participants=@($Current.participants)+@($entry)
        }
    }
    $source=[pscustomobject]@{parentBatchId=$Parent;logicalBatchId=(Get-Field $Result 'logicalBatchId' $Parent);attempt=([int](Get-Field $Result 'attempt' 1)+1);reason=$Reason}
    Set-Field $Current 'repairSources' @($known+@($source))
    if(-not $known.Count){
        Set-Field $Current 'repairOf' $Parent;Set-Field $Current 'logicalBatchId' $source.logicalBatchId
        Set-Field $Current 'attempt' $source.attempt;Set-Field $Current 'repairReason' $Reason
    }
}
function Assert-TestOnlyPlan($Plan) {
    if((Get-Field $Plan 'scope' 'unknown') -ne 'test'){return}
    $suites=@(Get-Field $Plan 'suites' @())
    $inputs=@(Get-Field $Plan 'inputs' @())
    if($suites.Count -ne 1 -or $suites[0] -ne 'selected' -or -not @(Get-Field $Plan 'tests' @()).Count){
        throw 'Test-only plans require an explicit nonempty selected test set.'
    }
    if(-not $inputs.Count -or @($inputs|Where-Object {$_ -cne 'tests' -and -not $_.StartsWith('tests/',[StringComparison]::Ordinal)}).Count){
        throw 'Test-only plans require reviewed inputs within tests/; product or build input changes keep their normal scope.'
    }
}
function Get-BatchSubmitterSelectors {
    $selectors=[ordered]@{}
    foreach($name in @('CMAKE_GENERATOR','CMAKE_GENERATOR_PLATFORM','CMAKE_GENERATOR_TOOLSET','CMAKE_GENERATOR_INSTANCE',
        'CMAKE_TOOLCHAIN_FILE','CC','CXX','VCINSTALLDIR','VCToolsInstallDir','WindowsSdkDir','WindowsSDKVersion')){
        $selectors[$name]=Get-VerificationTextDigest ([string][Environment]::GetEnvironmentVariable($name,'Process'))
    }
    return [pscustomobject]$selectors
}
function Assert-PlannedRequirements($Plan,$Ledger) {
    $stale=@(foreach($request in $Plan.tasks){
        $required=Get-Field $request.requirement 'requirementsRevision'
        if($null -eq $required){continue}
        $actual=(Find-VisibleTask $Ledger $request.participant).requirementsRevision
        if($required -ne $actual){
            "$($request.participant) edit $($request.editRevision), planned $required, current $actual. Reopen with scripts/build.bat begin $($request.participant) and update plan with the returned revision"
        }
    })
    if($stale.Count){throw ("Stale requirements in batch $($Plan.batchId): "+($stale -join ' | '))}
}
function Assert-BatchSubmitterSelectors($Plan) {
    $actual=Get-BatchSubmitterSelectors
    foreach($member in $Plan.tasks){
        $expected=Get-Field $member.requirement 'submitterSelectors'
        if(-not $expected){continue}
        $changed=@($actual.PSObject.Properties|Where-Object {(Get-Field $expected $_.Name) -ne $_.Value}|ForEach-Object Name)
        if($changed.Count){
            throw ('Current waiting process does not match the toolchain declared by '+$member.participant+': '+($changed -join ', ')+'. Continue from a matching waiting context or reopen and align the affected plans.')
        }
    }
}
function Write-BatchBuildAdvice($Plan,$InputStart) {
    if(-not $Plan.buildRequired){return}
    foreach($source in @($Plan.repairSources)){
        $failed=Read-Result $source.parentBatchId
        $previous=Get-Field $failed 'originalInputStart' (Get-Field $failed 'inputStart')
        $product=Get-Field $failed 'productBuild'
        if($previous -and $previous.digest -eq $InputStart.digest -and $product -and $product.exitCode -ne 0){
            [Console]::Error.WriteLine('Build advice: repair '+$source.parentBatchId+' still has the same checkout inputs as its failed product build. Inspect '+$product.logPath+' and confirm the failed dependency or toolchain changed.')
        }
    }
    $active=Read-EntryJson (Join-Path $stateRoot 'activation-current.json')
    $id=Get-Field $active 'runId'
    if($id -notmatch '^[a-f0-9]{32}$'){return}
    $saved=Read-EntryJson (Join-Path $stateRoot ('runs/'+$id+'.json'))
    $binding=Get-Field $saved 'candidateBinding'
    $product=Get-Field $saved 'productBuild'
    if((Get-Field $binding 'originalInputDigest') -eq $InputStart.digest -and $product -and $product.exitCode -eq 0 -and
        [IO.File]::Exists((Join-Path $repositoryRoot ('.build/candidate-artifacts/'+$id+'/runtime/SnowDesktop.exe')))){
        [Console]::Error.WriteLine('Build advice: active Run '+$id+' already built matching checkout inputs. Verify its toolchain, saved product and requested test binaries before considering no-build verification; the declared plan is unchanged.')
    }
}
function Get-TestSlotAdvice([string]$Root,$Plan,[int]$Slots) {
    # This generated inventory is advisory. Only the executed candidate's
    # CTest inventory can authorize a test under a resource reservation.
    $path=Join-Path $Root '.build/CTestTestfile.cmake'
    $weights=@{}
    if([IO.File]::Exists($path)){
        foreach($line in [IO.File]::ReadLines($path)){
            if($line -notmatch '^\s*set_tests_properties\(\[=\[([A-Za-z0-9_-]+)\]=\]\s+PROPERTIES\s+'){continue}
            $name=$Matches[1]
            if($name -notin $Plan.tests){continue}
            $weight=if($line -match '\sPROCESSORS\s+"([0-9]+)"'){[int]$Matches[1]}else{1}
            $weights[$name]=[Math]::Max([int]$weights[$name],$weight)
        }
    }
    $minimum=if($weights.Count){[int](($weights.Values|Measure-Object -Maximum).Maximum)}
    $unknown=@($Plan.tests|Where-Object {-not $weights.ContainsKey($_)})
    $incomplete=$unknown.Count -gt 0 -or $Plan.suites -contains 'full' -or $Plan.suites -contains 'fast' -or $Plan.suites -contains 'core'
    $state=if($minimum -gt $Slots){'below-declared-weight'}elseif($incomplete -or -not $minimum){'unknown'}else{'fits-recorded-weights'}
    if($minimum -gt $Slots){[Console]::Error.WriteLine("Configured tests declare at least $minimum CPU slots. Requested $Slots. Review the plan before ready.")}
    return [pscustomobject]@{status=$state;configuredMinimum=$minimum;unknownTests=$unknown;incomplete=$incomplete;source=$path}
}
function New-TaskPlan($Entry, [string]$Scope, [string]$Suites, [string]$Tests, [string]$Inputs, [string]$Reason,[string]$TemporaryVerification='') {
    $suiteList = @($Suites.Split(',') | Where-Object { $_ } | Sort-Object -Unique)
    if ($suiteList.Count -eq 0 -or @($suiteList | Where-Object { $_ -notin 'full','core','fast','tools','selected','none' }).Count) { throw 'Suites must be full/core/fast/tools/selected/none.' }
    if ($suiteList -contains 'tools') { throw 'Tool tests have been removed; use task-scoped temporary verification instead.' }
    $names = @($Tests.Split(',') | Where-Object { $_ } | Sort-Object -Unique)
    foreach ($name in $names) { if ($name -notmatch '^[A-Za-z0-9][A-Za-z0-9_-]{0,99}$') { throw 'Tests must be literal CTest names; shell syntax and regex are not accepted.' } }
    $paths = @($Inputs.Split(',') | Where-Object { $_ } | ForEach-Object {$_.Replace('\','/').TrimEnd('/')} | Sort-Object -Unique)
    foreach ($path in $paths) {
        if ($path -eq '.' -or [IO.Path]::IsPathRooted($path) -or $path -match '(^|[\\/])\.\.([\\/]|$)|[:*?"<>|]' -or $path -match '^(\.git|\.build|\.codex-probes)([\\/]|$)') { throw 'Inputs must be literal repository-relative paths, outside generated/state directories.' }
    }
    $temporaryOnly=$Scope -in 'module','public' -and -not [string]::IsNullOrWhiteSpace($TemporaryVerification)
    if($TemporaryVerification -and -not $temporaryOnly){
        throw 'TemporaryVerification describes a separate observation for a module or public plan. Select existing tests normally or use -Suites none.'
    }
    if ($suiteList -contains 'none' -and ($suiteList.Count -ne 1 -or $names.Count -gt 0 -or ($Scope -notin 'docs','component','tool' -and -not $temporaryOnly))) {
        throw 'No CTest suite is allowed for docs/component/tool, or for module/public with explicit -TemporaryVerification, and cannot be mixed with test names.'
    }
    if (($suiteList -contains 'selected') -and $names.Count -eq 0) { throw 'Selected tests must not be empty.' }
    if ([string]::IsNullOrWhiteSpace($Reason) -or $paths.Count -eq 0) { throw 'A plan requires Inputs and a reason/dependency mapping (or exemption basis); full also requires the concrete need for whole-product coverage.' }
    # Scope describes impact, not permission to expand the selected tests.
    # Whole-product coverage must be requested explicitly with its necessity
    # reviewed in Reason; unknown impact is resolved before declaring a plan.
    $requiredFull = $suiteList -contains 'full'
    $plan=[pscustomobject]@{ schemaVersion=1; scope=$Scope; suites=$suiteList; tests=$names; inputs=$paths;
        reason=$Reason; editRevision=(Get-EditRevision $Entry); source='task-declared'; lightChecks=@('builtin-basic'); requiredFull=$requiredFull;
        escalationReason=$(if($requiredFull){$Reason}else{''}); inputIdentity=$null }
    if($temporaryOnly){Set-Field $plan 'temporaryVerification' $TemporaryVerification.Trim()}
    Assert-TestOnlyPlan $plan
    return $plan
}
function Assert-IndependentPlan($Plan,$Entry) {
    $suites=@(Get-Field $Plan 'suites' @())
    if((Get-Field $Plan 'source') -ne 'task-declared' -or (Get-Field $Plan 'scope') -notin 'docs','component','tool' -or
        $suites.Count -ne 1 -or $suites[0] -ne 'none' -or @(Get-Field $Plan 'tests' @()).Count -or
        @(Get-Field $Entry 'repairRequirements' @()).Count -or (Get-Field $Entry 'carriedFrom') -or
        (Get-Field $Plan 'acceptanceRetentionHours') -or (Get-Field $Plan 'projectResources')){
        throw 'Independent completion requires a fresh docs, component or tool plan that explicitly exempts host build/tests and has no inherited requirements, retention or resources.'
    }
    $paths=@(Get-Field $Plan 'inputs' @()|ForEach-Object {Normalize-OwnedPath $_}|Sort-Object -Unique)
    if(-not $paths.Count){throw 'Independent completion requires explicit literal input paths.'}
    $languageFiles=@(Get-SharedResourcePaths)
    foreach($path in $paths){
        if(@($languageFiles|Where-Object {$_ -ieq $path -or $_.StartsWith($path+'/',[StringComparison]::OrdinalIgnoreCase) -or $path.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count){
            throw "Independent completion cannot include shared language input: $path"
        }
    }
    foreach($ownedPath in @(Get-Field $Entry 'ownedFiles' @())){
        $path=Normalize-OwnedPath $ownedPath
        if(-not @($paths|Where-Object {$path -ieq $_ -or $path.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count){
            throw "Independent plan inputs do not cover claimed path: $path"
        }
    }
    Set-Field $Plan 'inputs' $paths
}
function Default-TaskPlan($Entry) {
    throw "Missing test plan for $($Entry.id) at edit revision $(Get-EditRevision $Entry). Declare inputs, impact and selected tests with plan before ready/finish. Inherited obligations remain in place."
}
function Get-TaskIdentity($Plan,[switch]$WithFileDigests) {
    $paths = @(Get-Field $Plan 'inputs' @())
    if ($paths.Count -eq 0) { return Get-BuildInputIdentity $repositoryRoot }
    $listing = Invoke-InputGit $repositoryRoot 'ls-files -z --cached --others --exclude-standard'
    if ($listing.code -ne 0) { throw 'Cannot enumerate declared task inputs.' }
    $selected = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
    foreach ($declared in $paths) {
        $declared = $declared.Replace('\','/').TrimEnd('/')
        [void]$selected.Add($declared) # also records missing/deleted files
        foreach ($file in $listing.output.Split([char]0)) {
            if ($file -eq $declared -or $file.StartsWith($declared + '/', [StringComparison]::OrdinalIgnoreCase)) { [void]$selected.Add($file) }
        }
    }
    $sha = [Security.Cryptography.SHA256]::Create(); $text = New-Object Text.StringBuilder
    $files=[Collections.Generic.List[object]]::new()
    try {
        foreach ($path in @($selected | Sort-Object)) {
            $absolute = [IO.Path]::GetFullPath((Join-Path $repositoryRoot $path))
            if (-not $absolute.StartsWith($repositoryRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Task input escaped repository.' }
            $digest='missing'
            if ([IO.File]::Exists($absolute)) {
                $stream=[IO.File]::Open($absolute,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
                try { $digest=[BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant() } finally { $stream.Dispose() }
            } elseif ([IO.Directory]::Exists($absolute)) { $digest='directory' }
            if($WithFileDigests){$files.Add([pscustomobject]@{path=$path;digest=$digest})}
            [void]$text.Append($path).Append([char]0).Append($digest).Append("`n")
        }
        $digest=[BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text.ToString()))).Replace('-','').ToLowerInvariant()
    } finally { $sha.Dispose() }
    $identity=[pscustomobject]@{ algorithm='sha256-declared-paths-v1'; digest=$digest; fileCount=$selected.Count }
    if($WithFileDigests){Set-Field $identity 'files' $files.ToArray()}
    return $identity
}
function Invoke-LightCheck($Plan,[switch]$WholeCheckout) {
    # No build, shared artifacts, host startup or arbitrary user command.
    $issues=New-Object 'System.Collections.Generic.List[string]'
    $allowed=@(Get-Field $Plan 'inputs' @())
    $pathspecs=''
    if(-not $WholeCheckout -and (Get-Field $Plan 'source') -ne 'repair-carried'){
        if(-not $allowed.Count){throw 'Light check requires explicit literal input paths.'}
        $pathspecs=($allowed|ForEach-Object {'":(literal,icase)'+(Normalize-OwnedPath $_)+'"'}) -join ' '
    }
    $diff=Invoke-InputGit $repositoryRoot ('diff --check HEAD -- '+$pathspecs)
    if ($diff.code -ne 0) { $issues.Add(('git diff --check: ' + $diff.output + $diff.error).Trim()) }
    $changed=Invoke-InputGit $repositoryRoot ('diff --name-only -z HEAD -- '+$pathspecs)
    $untracked=Invoke-InputGit $repositoryRoot ('ls-files -z --others --exclude-standard -- '+$pathspecs)
    if ($changed.code -ne 0 -or $untracked.code -ne 0) { throw 'Cannot determine lightweight check scope.' }
    $newFiles=@($untracked.output.Split([char]0) | Where-Object { $_ })
    $candidates=@(($changed.output + $untracked.output).Split([char]0) | Where-Object { $_ } | Sort-Object -Unique)
    $checked=New-Object 'System.Collections.Generic.List[string]'
    foreach ($relative in $candidates) {
        $absolute=Join-Path $repositoryRoot $relative
        if (-not [IO.File]::Exists($absolute)) { continue }
        if($relative -in $newFiles){
            $normalized=Normalize-OwnedPath $relative
            $newDiff=Invoke-InputGit $repositoryRoot ('diff --no-index --check -- /dev/null "'+$normalized+'"')
            if($newDiff.output -or $newDiff.code -notin 0,1){
                $issues.Add(("git diff --check (${relative}): "+$newDiff.output+$newDiff.error).Trim())
            }
        }
        if ($relative.EndsWith('.ps1',[StringComparison]::OrdinalIgnoreCase)) {
            $tokens=$null; $parseErrors=$null
            [void][Management.Automation.Language.Parser]::ParseFile($absolute,[ref]$tokens,[ref]$parseErrors)
            $checked.Add($relative)
            foreach ($errorItem in @($parseErrors)) { $issues.Add("${relative}:$($errorItem.Extent.StartLineNumber): $($errorItem.Message)") }
        } elseif ($relative -in 'CMakePresets.json','CMakeUserPresets.json','version.json','packaging/steam-identity.json') {
            $checked.Add($relative)
            try { [IO.File]::ReadAllText($absolute) | ConvertFrom-Json | Out-Null } catch { $issues.Add("${relative}: invalid JSON") }
        }
    }
    return [pscustomobject]@{ source='builtin-basic'; description='Read-only diff whitespace, changed PowerShell syntax and selected build JSON syntax; not native compilation or semantic review.'; files=@($checked); issues=@($issues); passed=($issues.Count -eq 0) }
}
function Checks-BlockFreeze($Current) {
    return @($Current.participants | Where-Object {
        $check=Get-Field $_ 'check'
        $_.state -eq 'finished' -and -not (Get-Field $_ 'independentResult') -and $check -and $check.status -in 'pending','running','failed','invalidated','interrupted'
    }).Count -gt 0
}
function New-FrozenPlan($Current) {
    $tasks=@(); $full=$false; $build=$false; $testing=$false;$resources=@();$exclusive=$false
    foreach ($entry in $Current.participants) {
        if ($entry.state -eq 'withdrawn' -or (Get-Field $entry 'independentResult')) { continue }
        # Recheck original obligations, not the merged repair input union:
        # docs/tool exemptions can join a test-only repair, while any product
        # obligation must still require its normal complete product build.
        $declared=@((Get-Field $entry 'testPlan'))+@(Get-Field $entry 'repairRequirements' @()|ForEach-Object {$_.requirement})
        foreach($requirement in $declared){
            Assert-TestOnlyPlan $requirement
            if(Get-Field $requirement 'temporaryVerification'){$build=$true;$exclusive=$true}
        }
        $plan=Get-EffectiveTaskPlan $entry
        if ($plan.editRevision -ne (Get-EditRevision $entry)) { throw "Plan is stale for $($entry.id); reopen/update plan before ready." }
        if ($plan.source -eq 'task-declared' -and $plan.inputIdentity -and (Get-TaskIdentity $plan).digest -ne $plan.inputIdentity.digest) { throw "Declared inputs changed after ready for $($entry.id); reopen and update plan." }
        $check=Get-Field $entry 'check'
        if($check -and $check.status -eq 'passed' -and (Get-TaskIdentity $plan).digest -ne $check.inputEnd.digest){throw "Check evidence is stale for $($entry.id); run scripts/build.bat check $($entry.id) -Batch $($Current.id) -Revision $(Get-EditRevision $entry) then resume ready-and-wait, or reopen before edits."}
        # Old plans may carry a scope-derived requiredFull flag. Only an
        # explicit full suite can select whole-product coverage now.
        $plan.requiredFull = $plan.suites -contains 'full'
        if ($plan.requiredFull) { $full=$true }
        if ($plan.suites -notcontains 'none') {
            $testing=$true
            $request=Get-Field $plan 'projectResources'
            if($request){$resources+=@($request)}else{$exclusive=$true}
            # Test selection and a complete host build are distinct needs.
            # Targeted test builds still use the inventory's real dependencies.
            if((Get-Field $plan 'scope' 'unknown') -notin 'docs','component','tool','test'){$build=$true}
        }
        $tasks += [pscustomobject]@{ participant=$entry.id; editRevision=(Get-EditRevision $entry); requirement=$plan }
    }
    $names=@($tasks | ForEach-Object { $_.requirement.tests } | Sort-Object -Unique)
    $suites=@($tasks | ForEach-Object { $_.requirement.suites } | Where-Object { $_ -ne 'none' } | Sort-Object -Unique)
    $result=[pscustomobject]@{ schemaVersion=1; batchId=$Current.id; configuration='Release'; tasks=$tasks; tests=$names; suites=$suites; buildRequired=$build;
        mode=$(if($full){'full'}elseif($testing){'selected'}else{'skipped'}); createdUtc=[DateTime]::UtcNow.ToString('o') }
    Set-Field $result 'repairSources' @(Get-RepairSources $Current)
    if($resources.Count -and -not $exclusive){
        $first=$resources[0]
        if(@($resources|Where-Object {$_.policy -ne 'project-weighted-v1' -or $_.policyHash -ne $first.policyHash -or $_.commonGitDirectory -ne $first.commonGitDirectory}).Count){throw 'Participant resource policies differ; reopen and update the affected plans.'}
        # The aggregate pipeline has one CPU ceiling and one committed-memory
        # ceiling. Use the largest member need, not additive nested budgets.
        $binding=($first|ConvertTo-Json -Depth 8)|ConvertFrom-Json
        if($build -or @($resources|Where-Object compatibilityMode -ne 'shared').Count){$binding.compatibilityMode='exclusive'}
        $binding.cpuSlots=[int](($resources|Measure-Object cpuSlots -Maximum).Maximum)
        $binding.memoryMiB=[int](($resources|Measure-Object memoryMiB -Maximum).Maximum)
        $binding.reservedMemoryMiB=[int]([Math]::Ceiling($binding.memoryMiB/256.0)*256)
        Set-Field $result 'projectResources' $binding
    }
    return $result
}
function Resolve-PlanTests($Plan, $Inventory) {
    $selected=New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
    $available=@($Inventory | ForEach-Object { $_.name })
    foreach ($name in @($Plan.tests)) {
        if ($name -notmatch '^[A-Za-z0-9][A-Za-z0-9_-]{0,99}$' -or $available -notcontains $name) { throw "Declared test not in configured inventory: $name" }
        [void]$selected.Add($name)
    }
    foreach ($test in $Inventory) {
        $labels=@($test.properties | Where-Object name -eq 'LABELS' | ForEach-Object { $_.value })
        if ($labels -contains 'manual' -or $labels -contains 'temporary') { continue } # explicit names above remain
        if ($labels -contains 'tools') {
            if ($Plan.suites -contains 'tools') { [void]$selected.Add($test.name) }
            continue
        }
        if ($Plan.mode -eq 'full' -or ($Plan.suites -contains 'core' -and $labels -contains 'core') -or ($Plan.suites -contains 'fast' -and $labels -notcontains 'integration')) { [void]$selected.Add($test.name) }
    }
    if ($Plan.mode -ne 'skipped' -and $selected.Count -eq 0) { throw 'Required test plan matched zero tests.' }
    foreach ($task in @($Plan.tasks)) {
        $request=$task.requirement
        if ($request.suites -contains 'none') { continue }
        $single=[pscustomobject]@{ tests=$request.tests; suites=$request.suites; mode=$(if($request.requiredFull -or $request.suites -contains 'full'){'full'}else{'selected'}); tasks=@() }
        if (@(Resolve-PlanTests $single $Inventory).Count -eq 0) { throw "Empty test requirement for $($task.participant)." }
    }
    return @($selected | Sort-Object)
}

function Get-FileDigest([string]$Path) {
    $sha=[Security.Cryptography.SHA256]::Create();$stream=$null
    try {
        $stream=[IO.File]::Open($Path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant()
    } finally {if($stream){$stream.Dispose()};$sha.Dispose()}
}
