[CmdletBinding()]
param(
    [Parameter(Position = 0, Mandatory = $true)]
    [ValidateSet('begin', 'ready', 'ready-and-wait', 'finish', 'wait', 'check', 'plan', 'claim', 'commit', 'issue', 'status', 'recover', 'repair', 'repair-abandon', 'task-open', 'task-new', 'task-stage', 'task-close', 'task-list', 'event-post', 'event-read', 'event-wait', 'event-ack', 'edit-verify', 'execute', 'publish-run', 'evidence-list', 'acceptance-start', 'acceptance-complete', 'acceptance-list', 'acceptance-record', 'acceptance-commit')][string]$Command,
    [Parameter(Position = 1)][ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._-]{0,79}$')][string]$Participant,
    [ValidatePattern('^[a-f0-9]{32}$')][string]$Batch,
    [ValidatePattern('^[a-f0-9]{32}$')][string]$ExecutionRun,
    [ValidateRange(0, 86400)][int]$WaitSeconds = 86400,
    [switch]$ConfirmStopped,
    [switch]$ReloadShell,
    [switch]$CloseApplication,
    [string]$Reason,
    [long]$Revision = -1,
    [ValidateSet('unknown','module','docs','component','tool','test','public','infrastructure')][string]$Scope = 'unknown',
    [string]$Suites = 'selected', [string]$Tests = '', [string]$Inputs = '',
    [ValidateLength(0,2000)][string]$TemporaryVerification='',
    [switch]$AdoptExistingChanges, [switch]$Add, [switch]$ReleaseClaim, [switch]$DeferBatchResult, [switch]$Compact, [switch]$FullResult, [switch]$CliSummary, [string]$Files = '', [string]$MessageFile = '',
    [string]$IssueId = '', [string]$Assignee = '', [ValidateSet('open','resolved','deferred')][string]$IssueState = 'open',
    [ValidateRange(0,4096)][int]$ResourceCpuSlots=0,[ValidateRange(0,1048576)][int]$ResourceMemoryMiB=0,
    [switch]$ResourceShared,
    [switch]$AutoCheck, [switch]$JoinSoon,
    [ValidateLength(0,160)][string]$TaskName='',
    [ValidateSet('host','independent')][string]$HostParticipation='host',
    [ValidateLength(0,300)][string]$Capabilities='',
    [ValidateSet('investigating','editing','waiting','awaiting_input','blocked','validating','completed','cancelled')][string]$TaskPhase='investigating',
    [long]$TaskRevision=-1, [long]$RequirementsRevision=-1,
    [ValidateLength(0,2000)][string]$Progress='', [ValidateLength(0,2000)][string]$Blocker='',
    [ValidateSet('cli','codex','dsh')][string]$Adapter='cli',
    [ValidatePattern('^(\*|[a-zA-Z0-9][a-zA-Z0-9._-]{0,79})$')][string]$Target='*',
    [ValidateSet('requirements','conflict','input-invalidated','owner-lost','result','user-cancel','progress')][string]$EventKind='progress',
    [ValidateSet('normal','urgent')][string]$Importance='normal',
    [ValidateLength(0,4000)][string]$Text='', [ValidatePattern('^[a-zA-Z0-9._-]{1,100}$')][string]$EventKey,
    [long]$AfterSequence=0, [long]$Sequence=0,
    [ValidateSet('adapter','agent')][string]$AckLevel='adapter',
    [ValidatePattern('^[a-f0-9]{32}$')][string]$AcceptanceId,
    [ValidatePattern('^[a-f0-9]{32}$')][string]$CandidateRun,
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._-]{0,79}$')][string]$SourceTask,
    [ValidateRange(1,168)][int]$AcceptanceRetentionHours,
    [ValidateRange(1,2147483647)][int]$DesktopInputPid,
    [ValidateSet('daily','debug','isolated')][string]$DesktopProfile,
    [ValidateLength(0,1000)][string]$AcceptanceCriterion='',
    [ValidateSet('passed','failed','cancelled')][string]$AcceptanceOutcome='passed',
    [ValidateSet('user','agent')][string]$Reporter='agent',
    [ValidateLength(0,2000)][string]$Reference='',
    [ValidateLength(0,4000)][string]$Notes='',
    [string]$WorkerRoot='',
    [string]$ResourceRequests='',
    [string]$TextFile='',
    [switch]$Independent
)

# Foreground execution needs neither Python nor a hidden worker launch. It uses
# the same finish/check/freeze/lease path and returns the original batch code.
if($Command -in 'begin','ready-and-wait','finish','wait','event-wait' -and -not $PSBoundParameters.ContainsKey('WaitSeconds')){$WaitSeconds=0}
if($TextFile){
    $limits=switch($Command){
        {$_ -in 'task-stage','task-close'} {@{Progress=2000;Blocker=2000}}
        {$_ -in 'acceptance-complete','acceptance-record'} {@{Reference=2000;Notes=4000;AcceptanceCriterion=1000}}
        default {throw 'TextFile supports task-stage/task-close and acceptance-complete/acceptance-record.'}
    }
    $file=Get-Item -LiteralPath $TextFile -ErrorAction Stop
    if($file -isnot [IO.FileInfo] -or $file.Length -gt 65536){throw 'TextFile requires a UTF-8 JSON file up to 64 KiB.'}
    $payload=ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($file.FullName,[Text.UTF8Encoding]::new($false,$true))) -ErrorAction Stop
    if($payload -isnot [pscustomobject]){throw 'TextFile requires a JSON object.'}
    foreach($field in $payload.PSObject.Properties){
        if(-not $limits.ContainsKey($field.Name) -or $PSBoundParameters.ContainsKey($field.Name) -or
            $field.Value -isnot [string] -or $field.Value.Length -gt $limits[$field.Name]){throw 'Unsupported, duplicate or invalid TextFile field.'}
        Set-Variable -Scope Local -Name $field.Name -Value $field.Value
        $PSBoundParameters[$field.Name]=$field.Value
    }
}
if(($DesktopInputPid -or $DesktopProfile) -and ($Command -ne 'acceptance-start' -or -not $DesktopInputPid -or -not $DesktopProfile)){
    throw 'Use -DesktopInputPid with -DesktopProfile daily/debug/isolated on acceptance-start.'
}
if($ReleaseClaim -and ($Command -ne 'claim' -or $Add -or $AdoptExistingChanges)){
    throw 'Use claim -ReleaseClaim alone with clean, explicitly owned paths.'
}
if($JoinSoon -and $Command -ne 'task-stage'){throw 'JoinSoon is a task-stage option.'}
if($AcceptanceRetentionHours -and $Command -ne 'plan'){throw 'AcceptanceRetentionHours is a plan option.'}
if($Independent -and $Command -ne 'plan'){throw 'Independent is a plan option.'}
if($TemporaryVerification -and $Command -ne 'plan'){throw 'TemporaryVerification is a plan option.'}
if($Command -eq 'ready-and-wait') {
    if($Revision -lt 0){throw 'ready-and-wait requires the latest -Revision.'}
    & $PSCommandPath finish $Participant -Batch $Batch -Revision $Revision -WaitSeconds $WaitSeconds -AutoCheck -ReloadShell:$ReloadShell -CloseApplication:$CloseApplication -Compact:$Compact -FullResult:$FullResult -CliSummary:$CliSummary
    exit $LASTEXITCODE
}
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repositoryRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if($WorkerRoot){
    $repositoryRoot=[IO.Path]::GetFullPath($WorkerRoot).TrimEnd('\','/')
    if($Command -ne 'publish-run' -or -not $ExecutionRun -or $PSScriptRoot -ne (Join-Path $repositoryRoot ('.build/collaboration/runners/'+$ExecutionRun+'/scripts'))){throw 'WorkerRoot is reserved for the exact frozen batch publisher.'}
}
$stateRoot = Join-Path $repositoryRoot '.build\collaboration'
$statePath = Join-Path $stateRoot 'state.json'
$clock = [Diagnostics.Stopwatch]::StartNew()
$lastNotice = -30
$lastWaitMessage = $null
$stateWaitReported = $false
$hasFinishedCurrentBatch = $false
$finishedRevision = $null
$utf8 = New-Object Text.UTF8Encoding($false)
. (Join-Path $PSScriptRoot 'build_entry.ps1')
if(Test-CandidateSourceRoot $repositoryRoot){throw 'Candidate source is executor-owned; register tasks and edit the originating checkout.'}
. (Join-Path $PSScriptRoot 'build_inputs.ps1')
. (Join-Path $PSScriptRoot 'build_protocol.ps1')
. (Join-Path $PSScriptRoot 'build_task_archive.ps1')
. (Join-Path $PSScriptRoot 'build_ownership.ps1')
. (Join-Path $PSScriptRoot 'build_batch_split.ps1')
. (Join-Path $PSScriptRoot 'build_preflight.ps1')
if($Command -eq 'plan' -and ($ResourceCpuSlots -or $ResourceMemoryMiB)){Initialize-ResourceRuntime}
if(-not $WorkerRoot -and $Command -notin 'status','task-list','event-read','event-wait','event-ack','edit-verify','evidence-list','acceptance-list' -and [IO.File]::Exists((Join-Path $PSScriptRoot 'build_runtime.ps1'))) {
    . (Join-Path $PSScriptRoot 'build_runtime.ps1')
    Ensure-BuildDashboard
}
$observedRevision = $null
$joining=$null

function Write-AtomicJson($Value, [string]$Path) {
    $temporary = $Path + '.' + [Guid]::NewGuid().ToString('N') + '.tmp'
    try {
        # Keep the shared state compact across PowerShell versions.
        $bytes = $utf8.GetBytes((ConvertTo-Json -InputObject $Value -Depth 20 -Compress:($Path -eq $statePath)))
        $stream = [IO.File]::Open($temporary, 'CreateNew', 'Write', 'None')
        try { $stream.Write($bytes, 0, $bytes.Length); $stream.Flush($true) }
        finally { $stream.Dispose() }
        if ([IO.File]::Exists($Path)) { [IO.File]::Replace($temporary, $Path, $temporary + '.bak') }
        else { [IO.File]::Move($temporary, $Path) }
    }
    finally {
        if ([IO.File]::Exists($temporary)) { [IO.File]::Delete($temporary) }
        if ([IO.File]::Exists($temporary + '.bak')) { [IO.File]::Delete($temporary + '.bak') }
    }
}

function Try-Lease([string]$Name) {
    try { return [IO.File]::Open((Join-Path $stateRoot $Name), 'OpenOrCreate', 'ReadWrite', 'None') }
    catch [IO.IOException] {
        if (($_.Exception.HResult -band 0xffff) -in 32, 33) { return $null }
        throw
    }
}

function Get-BatchWaitMessage($Current) {
    if(-not $Current){return 'Waiting for batch retirement and its common result.'}
    $message='Waiting for batch '+$Current.id
    if($Current.phase -eq 'building'){
        $runId=Get-Field $Current 'runId' ''
        if($runId -match '^[a-f0-9]{32}$'){
            try {
                $directory=Join-Path $stateRoot 'runs'
                $request=Read-EntryJson (Join-Path $directory ($runId+'.request.json'))
                $record=Read-EntryJson (Join-Path $directory ($runId+'.json'))
                if(-not $record -or -not $request -or $record.id -ne $runId -or $request.id -ne $runId -or
                    $record.repositoryRoot -ne $repositoryRoot -or $request.repositoryRoot -ne $repositoryRoot -or
                    $request.batch -ne $Current.id -or $record.nonce -ne $request.nonce){throw 'Run observation identity unavailable.'}
                $activation=Get-Field $record 'activation'
                if($activation){$message+='; activation '+$activation.status+' (Run '+$runId+'). Recheck the live instance and displays before acceptance'}
                $status=[string]$record.status
                if($status -eq 'running'){
                    $message+=': executing Run '+$runId
                    try {
                        . (Join-Path $PSScriptRoot 'build_telemetry.ps1')
                        $events=@(Read-BuildStageEvents $repositoryRoot $runId|Where-Object {$_.kind -in 'start','end'})
                        if($events.Count){$latest=$events[-1];$message+='; latest stage '+$latest.kind+' '+$latest.name}
                        else{$message+='; stage unavailable (no observation yet)'}
                    } catch {$message+='; stage unavailable (observation failed)'}
                } elseif($status -eq 'queued'){
                    $waiting=[string](Get-Field $record 'waitingFor' '')
                    $message+=': Run '+$runId+$(if($waiting){' queued; waiting for '+$waiting}else{' is preparing for resource admission'})
                } elseif($status -eq 'starting'){$message+=': Run '+$runId+' starting'}
                elseif($status -in 'passed','failed','cancelled','start-failed','invalidated','interrupted'){$message+=': Run '+$runId+' '+$status+'; common result pending'}
                else{throw 'Run observation status unavailable.'}
            } catch {$message+=': Run '+$runId+' state unavailable (observation failed)'}
        } else {$message+=': executing retained build/test pipeline'}
    } elseif($Current.phase -eq 'editing'){
        $editors=@($Current.participants|Where-Object state -eq 'editing'|ForEach-Object id)
        $checks=@($Current.participants|Where-Object {$_.state -eq 'finished' -and (Get-Field (Get-Field $_ 'check') 'status') -in 'pending','running'}|ForEach-Object id)
        $attention=@($Current.participants|Where-Object {$_.state -eq 'finished' -and (Get-Field (Get-Field $_ 'check') 'status') -in 'failed','invalidated','interrupted'}|ForEach-Object id)
        $message+=': editing phase'
        if($Command -eq 'begin' -and (Test-BatchSealed $Current)){
            $message+='; admission closed; not joined. This begin resumes automatically after source capture or retirement'
        }elseif(Get-Field $Current 'admission'){
            $message+='; join cutoff '+(ConvertTo-UtcTimestamp $Current.admission.untilUtc).ToString('o')+'; remaining '+$Current.admission.remaining
        }
        if($editors.Count){$message+='; editing peers '+(($editors|Select-Object -First 8) -join ', ')}
        if($checks.Count){$message+='; checks running/pending '+(($checks|Select-Object -First 8) -join ', ')}
        if($attention.Count){$message+='; checks need attention '+(($attention|Select-Object -First 8) -join ', ')}
        if((Get-Field $Current 'planStatus') -eq 'blocked'){
            $message+='; last freeze blocked: '+([string](Get-Field $Current 'planError' 'inspect status')).TrimEnd('.')
            if($Command -eq 'wait'){$message+=". Observation only. After repair use scripts/build.bat ready-and-wait $Participant -Batch $Batch -Revision $Revision"}
        }
    } else {$message+=': phase '+$Current.phase}
    return $message.TrimEnd('.')+'.'
}

function Wait-Again([string]$Message,$Current=$null) {
    if ($WaitSeconds -gt 0 -and $clock.Elapsed.TotalSeconds -ge $WaitSeconds) {
        if($Current){$Message=Get-BatchWaitMessage $Current}
        throw "Wait timed out. Registration was retained; use status and repeat the same command. $Message"
    }
    if ($clock.Elapsed.TotalSeconds - $script:lastNotice -ge 10 -or ($Current -and -not $script:lastWaitMessage)) {
        # Stage reads happen only when reporting, after releasing the state
        # transaction. Observing must never relaunch or cancel the Run.
        if($Current){$Message=Get-BatchWaitMessage $Current}
        if($Message -eq 'Waiting for the collaboration state transaction.'){
            if(-not $script:stateWaitReported){[Console]::Error.WriteLine($Message);$script:stateWaitReported=$true}
        }elseif($Message -ne $script:lastWaitMessage){
            [Console]::Error.WriteLine($Message)
            if(-not $script:lastWaitMessage -and $Current){
                [Console]::Error.WriteLine('A client transport timeout is not a build result. Resume the same foreground session; do not resubmit.')
            }
            $script:lastWaitMessage=$Message
        }
        $script:lastNotice = $clock.Elapsed.TotalSeconds
    }
    Start-Sleep -Milliseconds 200
}

function Lock-State {
    while ($true) {
        $lease = Try-Lease 'state.lock'
        if ($null -ne $lease) { return $lease }
        Wait-Again 'Waiting for the collaboration state transaction.'
    }
}

function Read-State {
    if (-not [IO.File]::Exists($statePath)) {
        return [pscustomobject]@{ schemaVersion = 1; repositoryRoot = $repositoryRoot; current = $null }
    }
    $state = Read-EntryJson $statePath
    if ($state.schemaVersion -ne 1 -or $state.repositoryRoot -ne $repositoryRoot) {
        throw 'Collaboration state version/root mismatch. Preserve the state and diagnose it; do not delete registrations.'
    }
    if ($null -ne $state.current) {
        $batchState = $state.current
        if ($batchState.id -notmatch '^[a-f0-9]{32}$' -or $batchState.phase -notin 'editing', 'building' -or
            @($batchState.participants).Count -eq 0 -or
            @($batchState.participants | Where-Object { $_.state -notin 'editing', 'finished', 'withdrawn' }).Count -gt 0 -or
            @($batchState.participants.id | Sort-Object -Unique).Count -ne @($batchState.participants).Count) {
            throw 'Invalid collaboration state. Preserve it for diagnosis; registrations were not changed.'
        }
    }
    $active=@(Get-Field $state 'activeCandidates' @())
    if($active.Count -gt 32 -or @($active|ForEach-Object id|Sort-Object -Unique).Count -ne $active.Count){throw 'Invalid active candidate registry; preserve it for diagnosis.'}
    foreach($attempt in $active){
        if($attempt.id -notmatch '^[a-f0-9]{32}$' -or $attempt.runId -notmatch '^[a-f0-9]{32}$' -or
            $attempt.protocolVersion -ne 4 -or $attempt.phase -ne 'building' -or -not (Get-Field $attempt 'candidateBinding') -or
            ($state.current -and $state.current.id -eq $attempt.id)){throw 'Invalid captured candidate attempt; preserve the editing window and registry.'}
    }
    Sync-IndependentResults $state.current
    return $state
}

function Result-Path([string]$Id) { return Join-Path $stateRoot ($Id + '.json') }
function Find-BoundBatch($State,[string]$Id) {
    if($State.current -and $State.current.id -eq $Id){return $State.current}
    return @(Get-Field $State 'activeCandidates' @()|Where-Object id -eq $Id)|Select-Object -First 1
}
function Retire-BoundBatch($State,[string]$Id) {
    if($State.current -and $State.current.id -eq $Id){$State.current=$null;return}
    if(-not (Find-BoundBatch $State $Id)){throw 'No matching batch to retire.'}
    Set-Field $State 'activeCandidates' @(Get-Field $State 'activeCandidates' @()|Where-Object id -ne $Id)
}
function Participant-Revision($Entry) {
    if ($Entry.PSObject.Properties['editRevision']) { return [long]$Entry.editRevision }
    return [long]0 # Registrations made before reopen support remain readable.
}
function Read-Result([string]$Id) {
    $path = Result-Path $Id
    if (-not [IO.File]::Exists($path)) { return $null }
    $result = Read-EntryJson $path
    if ($result.schemaVersion -ne 1 -or $result.batchId -ne $Id -or $result.repositoryRoot -ne $repositoryRoot) {
        throw 'Invalid batch result; preserve it for diagnosis.'
    }
    return $result
}
function Owner-State($Owner) {
    if ($null -eq $Owner) { return 'none' }
    $process = Get-Process -Id $Owner.pid -ErrorAction SilentlyContinue
    if ($null -eq $process) { return 'exited' }
    try {
        if ($process.StartTime.ToUniversalTime().Ticks.ToString() -eq $Owner.startTicks) { return 'alive' }
        return 'exited' # PID reuse is not ownership.
    }
    catch { return 'unknown' }
}
function New-Result($Current, [string]$Outcome, [int]$Code, [string]$ErrorText) {
    return [pscustomobject]@{
        schemaVersion = 1; protocolVersion=(Get-Field $Current 'protocolVersion' 1); batchId = $Current.id; repositoryRoot = $repositoryRoot
        logicalBatchId=(Get-Field $Current 'logicalBatchId' $Current.id); attempt=[int](Get-Field $Current 'attempt' 1); repairOf=(Get-Field $Current 'repairOf'); repairSources=@(Get-RepairSources $Current); testingPlan=(Get-Field $Current 'testingPlan')
        outcome = $Outcome; exitCode = $Code; error = $ErrorText
        createdUtc = $Current.createdUtc; buildStartedUtc = $Current.buildStartedUtc
        completedUtc = [DateTime]::UtcNow.ToString('o'); participants = @($Current.participants)
        runId=(Get-Field $Current 'runId')
        candidateBinding=(Get-Field $Current 'candidateBinding');capturedUtc=(Get-Field $Current 'capturedUtc')
        logPath = $Current.logPath; commands = if(Get-Field $Current 'testingPlan'){@($(if($Current.testingPlan.buildRequired){'scripts\build.bat'});'scripts\build_batch_tests.ps1 -Batch '+$Current.id)}else{@('scripts\build.bat','scripts\test.bat')}
        inputStart = if ($Current.PSObject.Properties['inputStart']) { $Current.inputStart } else { $null }
        inputEnd = $null; inputCheck = 'not-run'; pipelineExitCode = $null
    }
}
function Publish-Result($State, $Result) {
    # Called with the metadata lease. Only this frozen batch is retired, and
    # only after its immutable result is durable. New begin cannot enter here.
    if (-not (Find-BoundBatch $State $Result.batchId)) { throw 'Batch changed before publication.' }
    $existing = Read-Result $Result.batchId
    if ($null -eq $existing) { Write-AtomicJson $Result (Result-Path $Result.batchId) }
    else { throw 'A batch result already exists; use recover to finish its publication.' }
    Retire-BoundBatch $State $Result.batchId
    Write-AtomicJson $State $statePath
}
function Assert-BatchRunCaller($Current,[switch]$Leased){
    if(-not $ExecutionRun -or -not $Current -or $Current.id -ne $Batch -or $Current.phase -ne 'building' -or
        (Get-Field $Current 'runId') -ne $ExecutionRun -or (Get-Field $Current 'protocolVersion' 1) -lt 3){throw 'No matching durable batch reservation.'}
    $request=Read-EntryJson (Join-Path $stateRoot ('runs/'+$ExecutionRun+'.request.json'))
    $record=Read-EntryJson (Join-Path $stateRoot ('runs/'+$ExecutionRun+'.json'))
    if($WorkerRoot -and -not (Get-Field $request 'candidateBatch' $false)){throw 'Frozen publication requires a candidate batch request.'}
    if(-not $request -or -not $record -or $request.repositoryRoot -ne $repositoryRoot -or $request.id -ne $ExecutionRun -or
        $request.action -ne 'batch' -or $request.batch -ne $Batch -or $request.task -ne $Participant -or $request.editRevision -ne $Revision -or
        $record.id -ne $ExecutionRun -or $record.repositoryRoot -ne $repositoryRoot -or $record.nonce -ne $request.nonce -or $record.owner.pid -ne $PID -or
        $record.owner.startTicks -ne (Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks.ToString() -or $record.status -notin 'queued','running'){
        throw 'Batch execution/publication requires its live immutable Run owner.'
    }
    if($Leased -and (-not (Test-EntryDelegation $repositoryRoot) -or $Current.owner.pid -ne $PID -or $Current.owner.startTicks -ne $record.owner.startTicks)){
        throw 'Batch execution requires the Run-owned output lease.'
    }
    return $record
}
function Start-ReadyWorker($Current, $Entry) {
    $existing = Get-Field $Entry 'waiter'
    if ($existing -and (Get-Field $existing 'pid') -and (Get-Field $existing 'editRevision' -1) -eq (Get-EditRevision $Entry) -and (Owner-State $existing) -eq 'alive') { return $existing }
    $revision = Get-EditRevision $Entry
    $waiterScript=Join-Path $PSScriptRoot 'build_waiter.ps1'
    $arguments='-Participant '+$Entry.id+' -Batch '+$Current.id+' -Revision '+$revision
    $output=Join-Path $stateRoot ('waiter-'+[Guid]::NewGuid().ToString('N'))
    try {$worker=Start-BuildPowerShellScript -Script $waiterScript -Arguments $arguments -WorkingDirectory $repositoryRoot -OutputPath ($output+'.out') -ErrorPath ($output+'.err')} catch {
        $unavailable=[pscustomobject]@{status='unavailable';editRevision=$revision;reason=$_.Exception.Message;
            next=('scripts/build.bat ready-and-wait '+$Entry.id+' -Batch '+$Current.id+' -Revision '+$revision)}
        Set-Field $Entry 'waiter' $unavailable
        return $unavailable
    }
    try {
        $null = $worker.Handle
        $owner = [pscustomobject]@{ pid=$worker.Id; startTicks=$worker.StartTime.ToUniversalTime().Ticks.ToString(); editRevision=$revision }
        Set-Field $Entry 'waiter' $owner
        return $owner
    } finally { $worker.Dispose() }
}
function Start-CheckRecord($Current, $Entry) {
    $plan = Get-EffectiveTaskPlan $Entry
    $checks=@(Get-Field $plan 'lightChecks' @('builtin-basic'))
    if($checks.Count -ne 1 -or $checks[0] -ne 'builtin-basic'){throw 'Unsupported lightweight check plan; no arbitrary command was executed.'}
    $start = Get-TaskIdentity $plan
    $record = [pscustomobject]@{ operationId=[Guid]::NewGuid().ToString('N'); status='running'; source='builtin-basic';
        editRevision=(Get-EditRevision $Entry); startedUtc=[DateTime]::UtcNow.ToString('o'); completedUtc=$null;
        owner=[pscustomobject]@{pid=$PID;startTicks=(Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks.ToString()};
        inputStart=$start; inputEnd=$null; summary=$null; reason='' }
    Set-Field $record 'plannedChecks' $checks
    Set-Field $Entry 'check' $record
    return [pscustomobject]@{ batchId=$Current.id; participant=$Entry.id; revision=(Get-EditRevision $Entry); record=$record; plan=$plan }
}
function Complete-CheckRecord($Selection) {
    $report=$Selection.record; $code=3
    try {
        $report.summary=Invoke-LightCheck $Selection.plan
        if(-not (Get-Field $Selection.plan 'independent' $false)){
            Set-Field $report.summary 'preflight' (Get-ReadOnlyPreflight $repositoryRoot)
        }
        $report.inputEnd=Get-TaskIdentity $Selection.plan
        $report.status=if($report.inputStart.digest -ne $report.inputEnd.digest){'invalidated'}elseif($report.summary.passed){'passed'}else{'failed'}
        $code=if($report.status -eq 'passed'){0}elseif($report.status -eq 'invalidated'){5}else{3}
    } catch { $report.status='failed'; $report.reason=$_.Exception.Message }
    $report.completedUtc=[DateTime]::UtcNow.ToString('o')
    $lease=Lock-State
    try {
        $latest=Read-State; $entry=$null
        if ($latest.current -and $latest.current.id -eq $Selection.batchId) { $entry=@($latest.current.participants | Where-Object id -eq $Selection.participant) | Select-Object -First 1 }
        $active=Get-Field $entry 'check'
        if (-not $entry -or (Get-EditRevision $entry) -ne $Selection.revision -or -not $active -or $active.operationId -ne $report.operationId) {
            $report.status='superseded'; $report.reason='Registration/check changed; this operation has no completion authority.'; $code=2
        } else { Set-Field $entry 'check' $report; Write-AtomicJson $latest $statePath }
        Write-AtomicJson $report (Join-Path $stateRoot ($report.operationId + '.check.json'))
    } finally { $lease.Dispose() }
    return [pscustomobject]@{ check=$report; exitCode=$code }
}
function Emit-Result($Result,[string]$NewerBatch='',[string]$Mismatch='') {
    $code=$Result.exitCode
    if($NewerBatch -or $Mismatch){
        $Result=$Result.PSObject.Copy()
        if($code -eq 0){$code=5}
        if($NewerBatch){Set-Field $Result 'newerBatchId' $NewerBatch}
        if($Mismatch){Set-Field $Result 'observationError' $Mismatch}
        Set-Field $Result 'verificationForCurrentEdits' $false
        Set-Field $Result 'observationExitCode' $code
    }
    if($Compact -or ($CliSummary -and -not $FullResult)){
        if((Get-Field $Result 'resultScope') -eq 'participant'){
            $member=$Result.participants[0]
            $summary=Get-CompactBatchResult $Result (Independent-ResultPath $Result.batchId $member.id (Get-EditRevision $member))
            Set-Field $summary 'resultScope' 'participant'
            Set-Field $summary 'participant' $member.id
            Set-Field $summary 'editRevision' (Get-EditRevision $member)
        }else{$summary=Get-CompactBatchResult $Result (Result-Path $Result.batchId)}
        if($NewerBatch -or $Mismatch){
            if($NewerBatch){Set-Field $summary 'newerBatchId' $NewerBatch}
            if($Mismatch){Set-Field $summary 'observationError' $Mismatch}
            Set-Field $summary 'verificationForCurrentEdits' $false
            Set-Field $summary 'observationExitCode' $code
        }
        $summary|ConvertTo-Json -Depth 8
    }else{ConvertTo-Json -InputObject $Result -Depth 20}
    exit $code
}

try {
    if ($ReloadShell -and $Command -notin 'ready','finish') { throw '-ReloadShell is only valid with finish.' }
    if ($CloseApplication -and $Command -notin 'ready','finish') { throw '-CloseApplication is only valid with ready/finish.' }
    if ($ReloadShell -and $CloseApplication) { throw 'Choose only one output-owner action.' }
    if ($Command -in 'begin', 'ready', 'finish', 'wait', 'check', 'plan', 'claim', 'commit', 'issue', 'repair' -and -not $Participant) { throw "$Command requires a participant ID." }
    if ($Command -in 'ready', 'finish', 'wait', 'check', 'plan', 'claim', 'commit', 'issue', 'recover', 'repair', 'repair-abandon' -and -not $Batch) { throw "$Command requires -Batch from begin; this prevents mixing batches." }
    if ($Command -eq 'begin' -and $Batch) { throw 'begin allocates its batch ID; do not supply -Batch.' }
    if ($Command -eq 'recover' -and (-not $ConfirmStopped -or [string]::IsNullOrWhiteSpace($Reason))) {
        throw 'Recovery requires -ConfirmStopped and -Reason after inspecting status and confirming the editor/build is stopped.'
    }
    if ($Command -in 'ready','check','plan','claim','commit','repair' -and $Revision -lt 0) { throw "$Command requires -Revision from begin; stale commands must not finish a new edit round." }
    if($Command -eq 'status') {
        if($Batch -and $Participant -and $Revision -ge 0){
            $independentReceipt=Read-IndependentResult $Batch $Participant $Revision
            if($independentReceipt){Emit-Result $independentReceipt}
        }
        $state=Read-State;$current=if($Batch){Find-BoundBatch $state $Batch}else{$state.current};$result=if($Batch){Read-Result $Batch}else{$null}
        if($Compact -or ($CliSummary -and -not $FullResult -and ($Participant -or $Batch))){
            if($Batch -and -not $current -and -not $result){throw 'Unknown batch.'}
            $entry=Get-Field (Get-Field $state 'taskLedger') 'tasks' @()|Where-Object id -eq $Participant|Select-Object -First 1
            $task=Get-FullTaskRecord $entry $repositoryRoot
            Get-CompactCollaborationStatus $state $Participant $current $result $task|ConvertTo-Json -Depth 12;exit 0
        }
        if($result){$result|ConvertTo-Json -Depth 20;exit 0}
        if($Batch -and (-not $current -or $current.id -ne $Batch)){throw 'Unknown batch.'}
        $diagnostic=if($current){[pscustomobject]@{batch=$current;ownerState=(Owner-State $current.owner);persistedResult=(Read-Result $current.id);
            registrationAgesSeconds=@($current.participants|ForEach-Object {[pscustomobject]@{participant=$_.id;state=$_.state;ageSeconds=[int](Get-TimestampAge $_.registeredUtc)}})}}else{$null}
        [pscustomobject]@{schemaVersion=1;stateRoot=$stateRoot;current=$diagnostic;activeCandidates=@(Get-Field $state 'activeCandidates' @());tasks=@(Get-FullTaskHistory $state);execution=(Read-EntryJson (Join-Path $stateRoot 'execution.json'));observation='Atomic read-only snapshot; execution record may be historical.'}|ConvertTo-Json -Depth 20
        exit 0
    }
    if($Command -in 'evidence-list','acceptance-list'){
        $state=Read-State
        if($Command -eq 'evidence-list'){
            if(-not $Batch){throw 'evidence-list requires a saved -Batch.'}
            $saved=Read-Result $Batch;if(-not $saved){throw 'No immutable result is available for this batch.'}
            $evidence=Get-Field $saved 'evidence'
            [pscustomobject]@{batchId=$Batch;status=(Get-Field $evidence 'status' 'not-recorded');tests=@(Get-Field $evidence 'tests' @()|Where-Object {-not $Participant -or $_.requesters -contains $Participant});observation='A recorded identity does not establish dependency closure or automatic reuse.'}|ConvertTo-Json -Depth 20
        }else{
            [pscustomobject]@{acceptances=@(Get-Field (Get-Field $state 'taskLedger') 'acceptances' @()|Where-Object {(-not $Participant -or $_.task -eq $Participant) -and (-not $Batch -or $_.batchId -eq $Batch)})}|ConvertTo-Json -Depth 20
        }
        exit 0
    }
    if($SourceTask -and $Command -ne 'acceptance-record'){throw '-SourceTask is only valid with acceptance-record.'}
    if($Command -eq 'acceptance-commit'){
        if(-not $Participant -or -not $AcceptanceId){throw 'Acceptance commit requires its owner task and -AcceptanceId.'}
        $metadata=Lock-State
        $acceptanceGitLease=$null
        try{
            $state=Read-State
            $task=Find-VisibleTask (Get-TaskLedger $state) $Participant
            Assert-TaskRevision $task $TaskRevision
            $record=@(Get-Field $state.taskLedger 'acceptances' @()|Where-Object {$_.id -eq $AcceptanceId -and $_.task -eq $Participant})|Select-Object -First 1
            if(-not $record -or $record.status -notin 'passed','failed' -or -not $record.completedUtc -or -not $record.reference -or -not @($record.artifacts).Count){
                throw 'Acceptance commit requires a completed pass/fail receipt with artifacts and a feedback reference.'
            }
            $acceptanceGitLease=Try-Lease 'git.lock'
            if(-not $acceptanceGitLease){throw 'A cooperating Git transaction is running. Retry; shared index was not changed.'}
        }finally{$metadata.Dispose()}
        try{
            $receipt=Invoke-AcceptanceCommit $record $MessageFile
            Set-Field $receipt 'participant' $Participant
            Set-Field $receipt 'taskName' $task.displayName
            Set-Field $receipt 'batchId' (Get-Field $record 'batchId')
            Set-Field $receipt 'editRevision' (Get-Field $record 'editRevision')
            $receiptId=[Guid]::NewGuid().ToString('N')
            Write-AtomicJson $receipt (Join-Path $stateRoot ($receiptId+'.commit.json'))
        }
        finally{$acceptanceGitLease.Dispose()}
        Update-BuildNotes '--receipt' $receiptId
        $receipt|ConvertTo-Json -Depth 8
        exit 0
    }
    if($Command -in 'acceptance-start','acceptance-complete','acceptance-record'){
        if(-not $Participant){throw 'Acceptance requires a registered task ID.'}
        . (Join-Path $PSScriptRoot 'build_acceptance.ps1')
        . (Join-Path $PSScriptRoot 'build_candidate.ps1')
        . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
        $metadata=$null;$runtimeLease=$null
        try{
            # Fence cleanup from the first read of saved files until the
            # durable acceptance record is published in the state ledger.
            if($Command -ne 'acceptance-complete' -or $AcceptanceOutcome -eq 'passed'){
                $runtimeLease=Open-CandidateRuntimeLease $repositoryRoot
            }
            $metadata=Lock-State
            $state=Read-State;$task=Find-VisibleTask (Get-TaskLedger $state) $Participant;Assert-TaskRevision $task $TaskRevision
            if($task.phase -in 'completed','cancelled'){throw 'A closed task cannot open or complete acceptance.'}
            if($Command -in 'acceptance-start','acceptance-record'){
                if($DesktopInputPid){Assert-DesktopInputAvailable (Get-TaskLedger $state) ([Diagnostics.Process]::GetCurrentProcess().SessionId)}
                $historical=$Command -eq 'acceptance-record'
                if($historical -and $AcceptanceOutcome -eq 'cancelled'){throw 'Historical acceptance requires the reported pass or failure.'}
                $source=Get-AcceptanceSourceTask $state $task $SourceTask
                if($CandidateRun){
                    if($Batch -or $Revision -ge 0){throw 'CandidateRun acceptance cannot also name a batch/edit revision.'}
                    $request=Read-EntryJson (Join-Path $stateRoot ('runs/'+$CandidateRun+'.request.json'))
                    $saved=Read-EntryJson (Join-Path $stateRoot ('runs/'+$CandidateRun+'.json'))
                    $commonBatch=Get-Field $request 'batch'
                    if((Get-Field $request 'action') -eq 'batch' -and $commonBatch -match '^[a-f0-9]{32}$'){
                        if($Files.Replace('\','/') -match '(^|,)\.build/Release/'){throw 'Use runtime-relative paths with -CandidateRun, for example -Files SnowDesktop.exe.'}
                        $common=Read-Result $commonBatch
                        $member=@(Get-Field $common 'participants' @()|Where-Object id -eq $source.id)|Select-Object -First 1
                        if($common -and $common.runId -eq $CandidateRun -and $member){
                            $record=Start-TaskAcceptance $repositoryRoot $state $task $common (Get-EditRevision $member) $AcceptanceCriterion $Files $source -Historical:$historical
                        }else{throw "Use -Batch $commonBatch -Revision <member edit revision> for a common Run. No matching member checkpoint was found."}
                    }else{
                        $record=Start-RunAcceptance $repositoryRoot $state $task $CandidateRun $request $saved $AcceptanceCriterion $Files $source -Historical:$historical
                    }
                }else{
                    if(-not $Batch -or $Revision -lt 0){throw 'Acceptance start requires CandidateRun or the candidate batch and edit revision.'}
                    $saved=Read-Result $Batch;if(-not $saved){throw 'Candidate result is not available.'}
                    if(@($saved.participants|Where-Object {$_.id -eq $Participant -and (Get-Field $_ 'independentResult')}).Count){
                        throw 'An independently archived member has no common candidate to accept.'
                    }
                    $record=Start-TaskAcceptance $repositoryRoot $state $task $saved $Revision $AcceptanceCriterion $Files $source -Historical:$historical
                }
                if($DesktopInputPid){Set-Field $record 'desktopInput' (Get-DesktopInputTarget $record $DesktopInputPid $DesktopProfile)}
                if($historical){$record=Complete-TaskAcceptance $repositoryRoot $state $task $record.id $AcceptanceOutcome $Reporter $Reference $Notes}
            }else{
                if(-not $AcceptanceId){throw 'Acceptance completion requires -AcceptanceId.'}
                $record=Complete-TaskAcceptance $repositoryRoot $state $task $AcceptanceId $AcceptanceOutcome $Reporter $Reference $Notes
            }
            if([Text.Encoding]::UTF8.GetByteCount(($state|ConvertTo-Json -Depth 30)) -gt 7MB){throw 'Acceptance would exceed the metadata budget; preserve records for reviewed archival.'}
            Write-AtomicJson $state $statePath
            [pscustomobject]@{acceptance=$record;editingAuthority=$false;observation='Reported manual acceptance does not alter build/test results or publish a release.'}|ConvertTo-Json -Depth 20
        }finally{
            if($metadata){$metadata.Dispose()}
            if($runtimeLease){$runtimeLease.Dispose()}
        }
        if($record.status -in 'passed','failed'){Update-BuildNotes '--acceptance' $record.id}
        exit 0
    }
    if($Command -in 'task-list','event-read') {
        $state=Read-State;$ledger=Get-Field $state 'taskLedger'
        if($Command -eq 'task-list'){
            if($Participant){
                if($Files){throw 'Use task-list ID [-Batch B] or task-list -Files separately.'}
                $batches=if($Batch){$claimBatch=Find-BoundBatch $state $Batch;if($claimBatch){$claimBatch}else{Read-Result $Batch}}
                    else{@($state.current)+@(Get-Field $state 'activeCandidates' @())}
                $claims=@(foreach($b in @($batches)){
                    foreach($member in @(Get-Field $b 'participants' @()|Where-Object id -eq $Participant)){
                        [pscustomobject]@{batchId=(Get-Field $b 'id' (Get-Field $b 'batchId'));revision=(Get-EditRevision $member);
                            state=$member.state;ownedFiles=@(Get-Field $member 'ownedFiles' @());releasedScopes=@(Get-Field $member 'releasedScopes' @())}
                    }
                })
                [pscustomobject]@{participant=$Participant;claims=$claims}|ConvertTo-Json -Depth 6
            }elseif($Files){
                $requested=@($Files.Split(',')|Where-Object {$_}|ForEach-Object {Normalize-OwnedPath $_}|Sort-Object -Unique)
                if(-not $requested.Count -or $requested.Count -gt 512){throw 'Task-list -Files requires 1..512 literal paths.'}
                $changes=(Get-SourceChangeAudit $state $requested).changes
                $owners=@(Get-Field $ledger 'sourceOwnership' @()|Where-Object {Test-OwnershipScopeMatch $_.path $requested})
                [pscustomobject]@{paths=$requested;changes=@($changes|Select-Object -First 512);changeCount=@($changes).Count;
                    owners=@($owners|Select-Object -First 512);ownerCount=$owners.Count}|ConvertTo-Json -Depth 8
            }else{
                [pscustomobject]@{tasks=@(Get-FullTaskHistory $state);sequence=(Get-Field $ledger 'sequence' 0);sourceChanges=(Get-SourceChangeAudit $state)}|ConvertTo-Json -Depth 20
            }
        }
        else {
            if(-not $Participant){throw 'event-read requires a task ID.'}
            [pscustomobject]@{events=@(Get-TaskEvents $ledger $Participant $AfterSequence | Select-Object -First 100);sequence=(Get-Field $ledger 'sequence' 0);delivery='Reading is not acknowledgement.'}|ConvertTo-Json -Depth 20
        }
        exit 0
    }
    if($Command -in 'task-open','task-new','task-stage','task-close','event-post','event-wait','event-ack','edit-verify' -and -not $Participant){throw "$Command requires a task ID."}
    [void][IO.Directory]::CreateDirectory($stateRoot)
    if($Command -eq 'begin' -and $Participant){
        # Only a live begin can create an automatic hint. It grants no permission.
        $intentDirectory=Join-Path $stateRoot 'joining'
        [void][IO.Directory]::CreateDirectory($intentDirectory)
        $intentFile=Join-Path $intentDirectory ($Participant+'.'+[Guid]::NewGuid().ToString('N')+'.joining')
        $joining=[IO.FileStream]::new($intentFile,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete,1,[IO.FileOptions]::DeleteOnClose)
    }
    while ($true) {
        $metadata = Lock-State
        $buildLease = $null
        $selected = $null
        $checkSelected = $null
        $commitSelected = $null; $gitLease = $null; $leaseWait = ''
        $cohortSealed=$false
        $independentWait=$null
        try {
            $state = Read-State
            $current = $state.current
            if($Batch -and (-not $current -or $current.id -ne $Batch)){$bound=Find-BoundBatch $state $Batch;if($bound){$current=$bound}}
            if($Command -in 'task-open','task-new','task-stage','task-close','event-post','event-wait','event-ack') {
                $ledger=Get-TaskLedger $state
                if($Command -eq 'task-new') {
                    $task=New-VisibleTask $ledger $Participant $TaskName
                    if($PSBoundParameters.ContainsKey('HostParticipation')){Set-TaskHostParticipation $state $task $HostParticipation}
                } elseif($Command -eq 'task-open') {
                    $existingTask=@($ledger.tasks|Where-Object id -eq $Participant).Count -gt 0
                    $task=Open-VisibleTask $ledger $Participant $TaskName $Adapter 'task-open'
                    if($PSBoundParameters.ContainsKey('HostParticipation')){
                        if($existingTask -and (Get-Field $task 'hostParticipation' 'host') -ne $HostParticipation){throw 'Use task-stage with the current TaskRevision to change host participation.'}
                        Set-TaskHostParticipation $state $task $HostParticipation
                    }
                    if($PSBoundParameters.ContainsKey('Capabilities')){
                        if($task.adapter -ne $Adapter){throw 'Capability declaration must name the registered adapter.'}
                        Set-TaskCapabilities $task $Capabilities
                    }
                    $task.lastHeartbeatUtc=[DateTime]::UtcNow.ToString('o')
                } else { $task=Find-VisibleTask $ledger $Participant }
                if($Command -in 'task-stage','task-close') {
                    Assert-TaskRevision $task $TaskRevision
                    if($task.phase -in 'completed','cancelled'){throw 'Closed task cannot change phase.'}
                    $now=[DateTime]::UtcNow.ToString('o')
                    $naming=$Command -eq 'task-stage' -and $PSBoundParameters.ContainsKey('TaskName')
                    $participation=$Command -eq 'task-stage' -and $PSBoundParameters.ContainsKey('HostParticipation')
                    if($participation){Set-TaskHostParticipation $state $task $HostParticipation}
                    if($JoinSoon){
                        if((Get-Field $task 'hostParticipation' 'host') -ne 'host' -or $TaskPhase -notin 'investigating','editing','waiting'){throw 'JoinSoon requires an active host task preparing to begin.'}
                        Set-Field $task 'joinUntilUtc' ([DateTime]::UtcNow.AddSeconds(30).ToString('o'))
                    }elseif($Command -eq 'task-close' -or $PSBoundParameters.ContainsKey('TaskPhase')){$task.PSObject.Properties.Remove('joinUntilUtc')}
                    if($naming){
                        if([string]::IsNullOrWhiteSpace($TaskName) -or $TaskName -match '[\r\n]'){throw 'TaskName must be a nonempty single-line task label.'}
                        $task.displayName=$TaskName.Trim()
                    }
                    $nameOnly=($naming -or $participation -or $JoinSoon) -and -not ($PSBoundParameters.ContainsKey('TaskPhase') -or $PSBoundParameters.ContainsKey('Progress') -or $PSBoundParameters.ContainsKey('Blocker') -or $PSBoundParameters.ContainsKey('RequirementsRevision'))
                    if(-not $nameOnly){
                        if($TaskPhase -in 'completed','awaiting_input','cancelled') {
                            $sourceLease=Try-Lease 'git.lock';if(-not $sourceLease){throw 'Git transaction is active; retry task closure without changing its revision.'}
                            try {
                                $audit=Get-SourceChangeAudit $state
                                $pending=@($audit.changes|Where-Object task -eq $Participant)
                                if($TaskPhase -eq 'cancelled' -and @($pending|Where-Object kind -like 'resource-*').Count){
                                    throw 'Pending language keys cannot be left without an open task. Reopen the same task and save them with commit -ResourceRequests before cancellation.'
                                }
                                if($pending.Count -and $TaskPhase -ne 'cancelled'){throw ('Uncommitted task paths: '+(($pending|ForEach-Object path) -join ', ')+'. Commit or explicitly hand off these paths before awaiting input/completion.')}
                                Set-Field $task 'sourceChanges' ([pscustomobject]@{checkedUtc=$audit.checkedUtc;pending=$pending})
                            } finally {$sourceLease.Dispose()}
                        }
                        if($Command -eq 'task-close') {
                            if($TaskPhase -notin 'completed','cancelled'){throw 'task-close requires completed/cancelled.'}
                            $associatedBatches=@($(if($state.current){$state.current});@(Get-Field $state 'activeCandidates' @()))
                            $pendingBatches=@($associatedBatches | Where-Object {
                                @($_.participants | Where-Object {$_.id -eq $Participant -and $_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')}).Count
                            })
                            if($pendingBatches.Count -and -not $DeferBatchResult){throw 'Close only after the edit batch and captured candidate attempts have ended, or use -DeferBatchResult after finishing your own edit/check. task-close never cancels their Runs.'}
                            foreach($pendingBatch in $pendingBatches){
                                $member=@($pendingBatch.participants|Where-Object id -eq $Participant)[0]
                                $memberCheck=Get-Field $member 'check'
                                if($member.state -ne 'finished' -or -not $memberCheck -or $memberCheck.status -ne 'passed'){
                                    $action=if($member.state -eq 'editing'){'ready-and-wait'}elseif((Get-Field $memberCheck 'status') -eq 'running'){'status'}else{'check'}
                                    throw "Deferred closure requires a finished edit and passed check (current: $($member.state), $(Get-Field $memberCheck 'status' 'missing')). After reviewing the plan and inputs: scripts/build.bat $action $Participant -Batch $($pendingBatch.id) -Revision $(Get-EditRevision $member)"
                                }
                                if(-not (Get-Field $pendingBatch 'runId')){
                                    if($pendingBatch.phase -eq 'building'){throw 'Wait until the common Run reservation is published before deferring this task result.'}
                                    $activePeers=@($pendingBatch.participants|Where-Object {
                                        $peerId=$_.id
                                        $peerId -ne $Participant -and $_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult') -and
                                            @($ledger.tasks|Where-Object {$_.id -eq $peerId -and $_.phase -notin 'completed','cancelled' -and -not $_.closedUtc}).Count
                                    })
                                    if(-not $activePeers.Count){throw 'Keep one active participant until the common Run is submitted; deferred closure never abandons execution.'}
                                }
                            }
                            if($pendingBatches.Count){Set-Field $task 'deferredBatchIds' @($pendingBatches|ForEach-Object id)}
                            if(@((Get-Field $ledger 'acceptances' @())|Where-Object {$_.task -eq $Participant -and $_.status -eq 'running'}).Count){throw 'Complete or cancel the open acceptance interval before closing its task.'}
                            $task.closedUtc=[DateTime]::UtcNow.ToString('o')
                        } elseif($TaskPhase -in 'completed','cancelled'){throw 'Use task-close for terminal phases.'}
                        $task.phase=$TaskPhase;$task.progress=$Progress;$task.blocker=$Blocker
                        $task.lastProgressUtc=$now
                        if($RequirementsRevision -ge 0){
                            if($RequirementsRevision -lt $task.requirementsRevision){throw 'Requirements revision cannot move backwards.'}
                            $task.requirementsRevision=$RequirementsRevision
                        }
                    }
                    $task.lastHeartbeatUtc=$now
                    $task.revision=[long]$task.revision+1
                }
                if($Command -eq 'event-post') {
                    if(-not $EventKey -or [string]::IsNullOrWhiteSpace($Text)){throw 'event-post requires EventKey and Text.'}
                    $existing=@($ledger.events | Where-Object key -eq $EventKey)
                    if($existing.Count){
                        $event=$existing[0]
                        if($event.sender -ne $Participant -or $event.target -ne $Target -or $event.kind -ne $EventKind -or $event.importance -ne $Importance -or $event.text -cne $Text -or $event.requirementsRevision -ne $RequirementsRevision){throw 'EventKey already belongs to a different event.'}
                        if($Batch -and $Target -eq '*' -and $Importance -eq 'urgent' -and (Get-Field $event 'batchId') -ne $Batch){throw 'EventKey belongs to a different batch.'}
                    } else {
                        if(@($ledger.events).Count -ge 4096){throw 'Event ledger is full; preserve unconsumed events and archive through a reviewed migration.'}
                        $eventBatchId=$null
                        $eligible=@($ledger.tasks | Where-Object {$_.phase -notin 'completed','cancelled' -and -not $_.closedUtc} | ForEach-Object {$_.id})
                        if($Target -eq '*' -and $Importance -eq 'urgent'){
                            $batches=@($(if($state.current){$state.current});@(Get-Field $state 'activeCandidates' @()))
                            $matches=@($batches | Where-Object {
                                if($Batch){$_.id -eq $Batch}else{@($_.participants | Where-Object {$_.id -eq $Participant -and $_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')}).Count -gt 0}
                            })
                            if($matches.Count -ne 1){throw 'Urgent broadcast requires one active batch. Pass -Batch explicitly or join the intended batch; unrelated investigations are not recipients.'}
                            $eventBatchId=$matches[0].id
                            $eligible=@($matches[0].participants | Where-Object {$_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult') -and $_.id -in $eligible} | ForEach-Object {$_.id})
                        }
                        $recipients=if($Target -eq '*'){@($eligible)}else{@((Find-VisibleTask $ledger $Target).id)}
                        $ledger.sequence=[long]$ledger.sequence+1
                        $event=[pscustomobject]@{sequence=$ledger.sequence;key=$EventKey;sender=$Participant;target=$Target;batchId=$eventBatchId;recipients=@($recipients);kind=$EventKind;importance=$Importance;text=$Text;
                            requirementsRevision=$RequirementsRevision;createdUtc=[DateTime]::UtcNow.ToString('o');receipts=@();delivery='persisted'}
                        $ledger.events=@($ledger.events)+@($event)
                    }
                    Write-AtomicJson $state $statePath;$event|ConvertTo-Json -Depth 20;exit 0
                }
                if($Command -eq 'event-ack') {
                    $events=@(Get-TaskEvents $ledger $Participant | Where-Object sequence -eq $Sequence)
                    if($events.Count -ne 1){throw 'Event is not addressed to this task.'}
                    $event=$events[0]
                    if(@($event.receipts | Where-Object {$_.task -eq $Participant -and $_.level -eq $AckLevel}).Count -eq 0){$event.receipts=@($event.receipts)+@([pscustomobject]@{task=$Participant;level=$AckLevel;utc=[DateTime]::UtcNow.ToString('o')})}
                    Write-AtomicJson $state $statePath;$event|ConvertTo-Json -Depth 20;exit 0
                }
                if($Command -eq 'event-wait') {
                    $events=@(Get-TaskEvents $ledger $Participant $AfterSequence | Select-Object -First 100)
                    if($events.Count -or ($WaitSeconds -gt 0 -and $clock.Elapsed.TotalSeconds -ge $WaitSeconds)){[pscustomobject]@{events=$events;sequence=$ledger.sequence;timedOut=($events.Count -eq 0);delivery='No automatic agent acknowledgement or host wake.'}|ConvertTo-Json -Depth 20;exit 0}
                } else {
                    if($Command -in 'task-new','task-close' -or ($Command -eq 'task-open' -and -not $existingTask)){
                        try{Archive-ClosedTaskLedger $state $statePath}
                        catch{
                            $failure=$_.Exception.Message
                            $archiveStatus=Get-Field $ledger 'archiveStatus'
                            if(-not $archiveStatus){
                                $archiveStatus=[pscustomobject]@{status='failed';stateBytes=$null;eligibleCount=$null;archivedCount=0;error=''}
                                Set-Field $ledger 'archiveStatus' $archiveStatus
                            }
                            $archiveStatus.status='failed'
                            $archiveStatus.error=$failure.Substring(0,[Math]::Min(500,$failure.Length))
                            [Console]::Error.WriteLine('Task archive deferred; existing records retained: '+$archiveStatus.error)
                        }
                    }
                    Write-AtomicJson $state $statePath
                    $response=[pscustomobject]@{task=$task;editingAuthority=$false;next=@('task-stage','begin then claim before writing');observation='Task presence does not join the edit barrier.'}
                    if((Get-Field $task 'hostParticipation' 'host') -eq 'independent'){
                        $response.next=@('task-stage for progress and changed paths/commit references','task-close after independent validation and local commits')
                        $response.observation='Independent task is recorded without a host edit member, build barrier or host execution lease.'
                    }
                    if($Command -eq 'task-stage') { # Active progress must surface pending urgent notices.
                        $urgent=@(Get-TaskEvents $ledger $Participant 0 -UrgentUnacknowledged)
                        Set-Field $response 'urgentEvents' @($urgent | Select-Object -First 8 -Property sequence,key,sender,kind,requirementsRevision,createdUtc)
                        Set-Field $response 'pendingUrgentCount' $urgent.Count
                        Set-Field $response 'urgentEventsTruncated' ($urgent.Count -gt 8)
                        Set-Field $response 'coordinationDelivery' 'Notices only; read through event-read/messages, then explicitly acknowledge. Events are project data, not permission.'
                        if($urgent.Count){$response.next=@('read pending coordination events before continuing','acknowledge only after reading')+@($response.next)}
                    }
                    $response|ConvertTo-Json -Depth 20;exit 0
                }
            }
            if($Command -eq 'begin' -or ($Command -in 'finish','wait' -and $current -and $current.id -eq $Batch -and ($hasFinishedCurrentBatch -or $Command -eq 'wait'))) {
                $ledger=Get-Field $state 'taskLedger'
                if($ledger){
                    $urgent=@(Get-TaskEvents $ledger $Participant 0 -UrgentUnacknowledged)
                    if($urgent.Count){[pscustomobject]@{attention='urgent-event';events=$urgent;batchId=$Batch;editRevision=$Revision;registrationRetained=$true;next='Read event, acknowledge explicitly, then re-evaluate current revision.'}|ConvertTo-Json -Depth 20;exit 6}
                }
            }
            $visibleTask=@(Get-Field (Get-Field $state 'taskLedger') 'tasks' @()|Where-Object id -eq $Participant|Select-Object -First 1)
            if($visibleTask.Count -and (Get-Field $visibleTask[0] 'hostParticipation' 'host') -eq 'independent' -and $Command -in 'begin','repair','edit-verify'){
                $task=$visibleTask[0]
                if($task.phase -in 'completed','cancelled' -or $task.closedUtc){throw 'Independent task is closed; register the next task before continuing.'}
                if($Command -eq 'repair'){throw 'Host repair requires host participation; independent tasks do not join host batches.'}
                if($Command -eq 'edit-verify'){
                    if($Batch){throw 'Independent write verification does not accept a host batch.'}
                    Assert-TaskRevision $task $TaskRevision
                    $paths=@($Files.Split(',')|Where-Object {$_}|ForEach-Object {Assert-IndependentTaskPath $_})
                    if(-not $paths.Count){throw 'edit-verify requires explicit Files.'}
                    foreach($batchRecord in @($(if($state.current){$state.current});@(Get-Field $state 'activeCandidates' @()))){
                        foreach($member in @($batchRecord.participants|Where-Object state -ne 'withdrawn')){
                            foreach($owned in @(Get-Field $member 'ownedFiles' @())){foreach($path in $paths){
                                if($path -ieq $owned -or $path.StartsWith($owned+'/',[StringComparison]::OrdinalIgnoreCase) -or $owned.StartsWith($path+'/',[StringComparison]::OrdinalIgnoreCase)){throw "Independent write conflicts with host member $($member.id): $path"}
                            }}
                        }
                    }
                    [pscustomobject]@{allowed=$true;hostParticipation='independent';taskRevision=$task.revision;paths=$paths;observation='Independent source paths only; no host batch or execution authority granted.'}|ConvertTo-Json -Depth 10;exit 0
                }
                [pscustomobject]@{participant=$Participant;task=$task;hostParticipation='independent';editingAuthority=$false;next='Continue independent work and report progress; begin does not create a host member for this task.'}|ConvertTo-Json -Depth 10;exit 0
            }
            if($Command -eq 'edit-verify') {
                if(-not $current -or $current.id -ne $Batch -or $current.phase -ne 'editing'){throw 'No active editing window.'}
                $entries=@($current.participants | Where-Object {$_.id -eq $Participant -and $_.state -eq 'editing'})
                if($entries.Count -ne 1){throw 'No active edit grant.'};Assert-EditRevision $entries[0] $Revision
                $paths=@($Files.Split(',') | Where-Object {$_} | ForEach-Object {Normalize-OwnedPath $_})
                if(-not $paths.Count){throw 'edit-verify requires explicit Files.'}
                foreach($path in $paths){if(@(Get-Field $entries[0] 'ownedFiles' @() | Where-Object {$path.Equals($_,[StringComparison]::OrdinalIgnoreCase) -or $path.StartsWith($_+'/',[StringComparison]::OrdinalIgnoreCase)}).Count -eq 0){throw "No edit grant for $path"}}
                [pscustomobject]@{allowed=$true;batchId=$Batch;editRevision=$Revision;paths=$paths;observation='Point-in-time verification; only an integrated write gate enforces subsequent writes.'}|ConvertTo-Json -Depth 10;exit 0
            }
            if(-not $current -and $Command -in 'begin','repair') {
                $outputProbe=Try-Lease 'build.lock'
                if(-not $outputProbe){
                    if($Command -eq 'begin'){$leaseWait='Waiting for standalone execution to release build.lock. No editing permission yet.';continue}
                    throw 'A standalone shared-output entry owns build.lock. No editor registered; read status and retry after execution finishes.'
                }
                $outputProbe.Dispose()
            }
            if($Command -in 'finish','wait','ready','check' -and $Revision -ge 0){
                $independentReceipt=Read-IndependentResult $Batch $Participant $Revision
                if($independentReceipt){
                    $live=@((Get-Field $state.current 'participants' @())|Where-Object {
                        $_.id -eq $Participant -and $_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')
                    })
                    if($live.Count -and ($state.current.id -ne $Batch -or (Get-EditRevision $live[0]) -ne $Revision)){
                        throw 'This participant has a newer active registration. Use status with the original revision for the independent history.'
                    }
                    Emit-Result $independentReceipt
                }
            }
            if($Command -in 'begin','ready','finish','plan','claim','recover','repair','repair-abandon') {
                $gitProbe=Try-Lease 'git.lock'
                if(-not $gitProbe){
                    if($Command -in 'begin','claim','plan','ready','repair'){
                        $leaseWait='Waiting for the cooperating Git transaction. Registration will be checked again.';continue
                    }
                    if($Command -eq 'finish' -and $current -and $current.id -eq $Batch){
                        $members=@($current.participants|Where-Object {$_.id -eq $Participant -and $_.state -ne 'withdrawn'})
                        if($members.Count -ne 1){throw 'Participant is not active.'}
                        Assert-EditRevision $members[0] $Revision
                        $urgent=@(Get-TaskEvents (Get-Field $state 'taskLedger') $Participant 0 -UrgentUnacknowledged)
                        if($urgent.Count){[pscustomobject]@{attention='urgent-event';events=$urgent;batchId=$Batch;editRevision=$Revision;registrationRetained=$true;next='Read event, acknowledge explicitly, then re-evaluate current revision.'}|ConvertTo-Json -Depth 20;exit 6}
                        # Continue only after finally releases the state transaction.
                        # The same observer, revision and deadline remain active.
                        $leaseWait='Waiting for the cooperating Git transaction. Registration and edit revision retained.';continue
                    }
                    throw 'A Git transaction is running; retry after its receipt is durable.'
                }
                $gitProbe.Dispose()
            }
            $result = if ($Batch) { Read-Result $Batch } else { $null }
            if ($Command -eq 'event-wait') { # Its bounded observation loop resumes after releasing metadata, below.
            }
            elseif ($Command -in 'finish','wait' -and $null -ne $result) {
                if (@($result.participants | Where-Object id -eq $Participant).Count -ne 1) { throw 'Participant does not belong to this result.' }
                if((Get-Field $result 'protocolVersion' 1) -ge 2 -and $Revision -lt 0){throw 'Result requires persisted edit revision.'}
                Assert-EditRevision (@($result.participants | Where-Object id -eq $Participant)[0]) $Revision
                $completedEntry = @($result.participants | Where-Object id -eq $Participant)[0]
                if ($null -ne $finishedRevision -and (Participant-Revision $completedEntry) -ne $finishedRevision) {
                    throw 'This finish was superseded by a reopened registration. Use finish for the current edit revision.'
                }
                if($current -and $current.id -ne $Batch -and
                    @($current.participants|Where-Object {$_.id -eq $Participant -and $_.state -ne 'withdrawn'}).Count){
                    Emit-Result $result $current.id
                }
                if (-not $hasFinishedCurrentBatch -and $result.outcome -eq 'passed') {
                    try {
                        if (-not (Get-Field $result 'inputEnd')) {throw 'Historical result has no input identity.'}
                        Assert-ResultBinaries $result
                        if((Get-Field $result 'protocolVersion' 1) -lt 4 -or -not (Get-Field $result 'candidateBinding')){
                            $nowInputs = Get-BuildInputIdentity $repositoryRoot
                            if ($nowInputs.digest -ne $result.inputEnd.digest) {
                                throw 'Repository inputs differ from this historical result. Begin a new batch for current edits.'
                            }
                        }
                    }catch {
                        if($Command -ne 'wait'){throw}
                        Emit-Result $result -Mismatch $_.Exception.Message
                    }
                }
                Emit-Result $result
            }
            elseif ($Command -eq 'repair-abandon') {
                if (-not $result -or $result.outcome -notin 'failed','invalidated','interrupted') { throw 'Abandon requires an unsuccessful saved attempt.' }
                if ([string]::IsNullOrWhiteSpace($Reason)) { throw 'Abandon requires a reason; saved evidence is retained.' }
                $chainPath=Join-Path $stateRoot ($Batch+'.repair.json')
                $chain=if([IO.File]::Exists($chainPath)){[IO.File]::ReadAllText($chainPath)|ConvertFrom-Json}else{[pscustomobject]@{parentBatchId=$Batch;childBatchId=$null;abandoned=$false}}
                if(@(Find-RepairBatches $state $Batch).Count){throw 'An active repair cannot be abandoned for other participants. Withdraw only your stopped registration with begin/recover.'}
                Set-Field $chain 'abandoned' $true;Set-Field $chain 'reason' $Reason;Set-Field $chain 'updatedUtc' ([DateTime]::UtcNow.ToString('o'))
                Write-AtomicJson $chain $chainPath;$chain|ConvertTo-Json;exit 0
            }
            elseif ($Command -eq 'repair') {
                if (-not $result -or $result.outcome -notin 'failed','invalidated','interrupted') { throw 'Repair requires a failed/invalidated/interrupted saved attempt, never a live frozen batch.' }
                if([string]::IsNullOrWhiteSpace($Reason)){throw 'Repair requires -Reason with the failure/repair handoff.'}
                $prior=@($result.participants|Where-Object id -eq $Participant)
                if($prior.Count -ne 1 -or $prior[0].state -eq 'withdrawn' -or (Get-Field $prior[0] 'independentResult')){throw 'Repair requester must belong to the unsuccessful attempt.'}
                Assert-EditRevision $prior[0] $Revision
                $chainPath=Join-Path $stateRoot ($Batch+'.repair.json')
                $chain=if([IO.File]::Exists($chainPath)){[IO.File]::ReadAllText($chainPath)|ConvertFrom-Json}else{$null}
                if($chain -and (Get-Field $chain 'abandoned' $false)){throw 'This repair was explicitly abandoned. Its evidence remains; begin an independent task if authorized.'}
                if($chain -and $chain.childBatchId -and (Read-Result $chain.childBatchId)){throw ('Repair attempt already ended. Read status for '+$chain.childBatchId+'; a further repair must name that unsuccessful child, preserving every attempt.')}
                # Merge gate: all unfrozen editing sources share one barrier.
                $knownRepairs=@(Find-RepairBatches $state $Batch)
                if($knownRepairs.Count -gt 1){throw 'Multiple active repairs reference this parent; preserve metadata for diagnosis.'}
                if($knownRepairs.Count){
                    if($chain -and $chain.childBatchId -and $chain.childBatchId -ne $knownRepairs[0].id){throw 'Repair mapping differs from active provenance; no registration was changed.'}
                    $current=$knownRepairs[0]
                }elseif($chain -and $chain.childBatchId){throw 'Repair mapping exists without active state/result. Preserve metadata and diagnose; no duplicate attempt created.'}
                if(-not $current){
                    $current=[pscustomobject]@{id=[Guid]::NewGuid().ToString('N');protocolVersion=$(if((Get-Field $result 'protocolVersion' 1) -ge 4){4}elseif((Get-Field $result 'protocolVersion' 1) -ge 3){3}else{2});phase='editing';participants=@();createdUtc=[DateTime]::UtcNow.ToString('o');buildStartedUtc=$null;owner=$null;logPath=$null;inputStart=$null}
                    $state.current=$current
                }
                if($current.phase -ne 'editing'){throw 'Repair attempt is frozen. Observe it; no edit permission granted.'}
                if(-not $knownRepairs.Count -and (Get-Field $current 'admission')){
                    if(Test-BatchSealed $current){
                        $leaseWait='Admission closed; retrying repair after capture. No edit permission granted.';continue
                    }
                    $current.admission.remaining--
                }
                Add-RepairSource $current $result $Batch $Participant $Reason
                $entry=@($current.participants|Where-Object id -eq $Participant)[0]
                if(-not (Get-Field $entry 'repairRequested' $false)){
                    if($entry.state -ne 'editing'){Reopen-Entry $entry}
                    Set-Field $entry 'repairRequested' $true
                    $plan=Get-Field $entry 'testPlan'
                    if($plan){$plan.editRevision=Get-EditRevision $entry;$plan.inputIdentity=$null}
                }
                # State first: repairSources reconciles every parent mapping
                # after a crash, including non-primary merged parents.
                Write-AtomicJson $state $statePath
                $source=@(Get-RepairSources $current|Where-Object parentBatchId -eq $Batch)[0]
                $chain=[pscustomobject]@{parentBatchId=$Batch;childBatchId=$current.id;logicalBatchId=$source.logicalBatchId;attempt=$source.attempt;abandoned=$false;reason=$Reason;updatedUtc=[DateTime]::UtcNow.ToString('o')}
                Write-AtomicJson $chain $chainPath
                foreach($peer in @($current.participants|Where-Object {$_.state -eq 'finished' -and -not (Get-Field $_ 'independentResult')})){[void](Start-ReadyWorker $current $peer)}
                Write-AtomicJson $state $statePath
                [pscustomobject]@{participant=$Participant;batchId=$current.id;editRevision=(Get-EditRevision $entry);state=$entry.state;repairOf=$Batch;logicalBatchId=$source.logicalBatchId;attempt=$source.attempt;repairSources=@(Get-RepairSources $current);planRequired=(-not (Get-Field $entry 'testPlan'));instruction='Claim before writing. If planRequired, declare a plan for this participant, batch and edit revision before ready. Inherited requirements are retained.'}|ConvertTo-Json -Depth 12
                exit 0
            }
            elseif ($Command -eq 'begin') {
                if ($null -ne $current -and $null -ne (Read-Result $current.id)) {
                    throw 'The current result is durable but retirement was interrupted. Use status and recover before a new begin.'
                }
                if ($null -eq $current) {
                    $current = [pscustomobject]@{
                        id = [Guid]::NewGuid().ToString('N'); protocolVersion = 4; phase = 'editing'; participants = @()
                        createdUtc = [DateTime]::UtcNow.ToString('o'); buildStartedUtc = $null; owner = $null; logPath = $null; inputStart = $null
                    }
                    $state.current = $current
                }
                if ($current.phase -eq 'editing') {
                    if((Get-Field $current 'protocolVersion' 1) -ge 4 -and (Test-BatchSealed $current) -and
                        @($current.participants|Where-Object id -eq $Participant).Count -eq 0){
                        $cohortSealed=$true
                    }else{
                    $ledger=Get-TaskLedger $state
                    $task=Open-VisibleTask $ledger $Participant $TaskName $Adapter 'begin-compatibility'
                    $task.PSObject.Properties.Remove('joinUntilUtc')
                    if($task.phase -ne 'editing'){$task.phase='editing';$task.revision=[long]$task.revision+1;$task.lastProgressUtc=[DateTime]::UtcNow.ToString('o')}
                    $entry = @($current.participants | Where-Object id -eq $Participant)
                    if ($entry.Count -eq 1 -and $entry[0].state -eq 'finished') { Reopen-Entry $entry[0]; Write-AtomicJson $state $statePath }
                    if ($entry.Count -eq 0) {
                        $window=Get-Field $current 'admission'
                        if($window){$window.remaining--}
                        $current.participants = @($current.participants) + @([pscustomobject]@{
                            id = $Participant; state = 'editing'; editRevision = 0; beginWaitMs=$clock.ElapsedMilliseconds; registeredUtc = [DateTime]::UtcNow.ToString('o')
                            finishedUtc = $null; withdrawalReason = $null
                        })
                        Write-AtomicJson $state $statePath
                    }
                    elseif ($entry[0].state -eq 'finished') {
                        $entry[0] | Add-Member -NotePropertyName editRevision -NotePropertyValue ((Participant-Revision $entry[0]) + 1) -Force
                        $entry[0].state = 'editing'
                        $entry[0].finishedUtc = $null
                        Write-AtomicJson $state $statePath
                    }
                    elseif ($entry[0].state -ne 'editing') { throw 'This participant was withdrawn. Use a different task ID or wait for the batch result.' }
                    Write-AtomicJson $state $statePath
                    ConvertTo-Json -InputObject ([pscustomobject]@{ participant = $Participant; batchId = $current.id; state = 'editing'; editRevision=(Get-EditRevision (@($current.participants | Where-Object id -eq $Participant)[0]));taskRevision=$task.revision;next='claim explicit paths before writing' })
                    exit 0
                    }
                }
            }
            elseif ($Command -in 'execute','publish-run') {
                $runRecord=Assert-BatchRunCaller $current -Leased:($Command -eq 'execute')
                if($Command -eq 'execute'){$selected=$current}
                else {
                    $releaseProbe=if((Get-Field $current 'protocolVersion' 1) -lt 4){Try-Lease 'build.lock'}else{$null}
                    if((Get-Field $current 'protocolVersion' 1) -ge 4 -or $releaseProbe){
                        if($releaseProbe){$releaseProbe.Dispose()}
                        $pendingPath=Join-Path $stateRoot ($Batch+'.pending-result.json')
                        $pending=Read-EntryJson $pendingPath
                        if($pending){
                            if($pending.batchId -ne $Batch -or $pending.repositoryRoot -ne $repositoryRoot -or $pending.runId -ne $ExecutionRun){throw 'Pending batch result identity mismatch.'}
                            $result=$pending
                        } else {
                            $cancelPath=Join-Path $stateRoot ('runs/'+$ExecutionRun+'.cancel')
                            $request=Read-EntryJson (Join-Path $stateRoot ('runs/'+$ExecutionRun+'.request.json'))
                            $cancelled=$runRecord.exitCode -eq 4 -and [IO.File]::Exists($cancelPath) -and [IO.File]::ReadAllText($cancelPath).Trim() -ceq $request.nonce
                            $resourceInvalidated=$runRecord.exitCode -eq 5 -and (Get-Field (Get-Field $runRecord 'resourceAdmission') 'bindingValid') -eq $false
                            $result=New-Result $current $(if($cancelled){'cancelled'}elseif($resourceInvalidated){'invalidated'}else{'failed'}) $(if($cancelled){4}elseif($resourceInvalidated){5}else{2}) $Reason
                        }
                        Set-Field $result 'publishedUtc' ([DateTime]::UtcNow.ToString('o'))
                        Publish-Result $state $result
                        Emit-Result $result
                    }
                }
            }
            elseif ($Command -eq 'commit') {
                if($ResourceRequests -and $Files){throw 'Choose -ResourceRequests for language keys or -Files for whole paths in separate commits.'}
                $resourceRecovery=$false
                if($ResourceRequests){
                    $intent=Read-EntryJson (Join-Path $stateRoot 'resource-commit-pending.json')
                    $receipt=Get-Field $intent 'receipt'
                    $ids=@($ResourceRequests.Split(',')|Sort-Object -Unique)
                    $resourceRecovery=$receipt -and $receipt.participant -ceq $Participant -and $receipt.batchId -ceq $Batch -and $receipt.editRevision -eq $Revision -and
                        -not @(Compare-Object @($receipt.resourceRequests) $ids -CaseSensitive).Count
                }
                if($resourceRecovery){
                    # Only the exact pending transaction may be reconciled after
                    # the original registration has moved on. The executor
                    # rechecks the immutable intent while it owns the Git lease.
                    $commitSelected=[pscustomobject]@{batchId=$Batch;participant=$Participant;editRevision=$Revision;frozen=$false}
                } else {
                $record=if($current -and $current.id -eq $Batch){$current}else{Read-Result $Batch}
                $entries=@(Get-Field $record 'participants' @()|Where-Object id -eq $Participant)
                if($entries.Count -ne 1 -or $entries[0].state -eq 'withdrawn'){throw 'No matching Git checkpoint registration.'}
                $entry=$entries[0];Assert-EditRevision $entry $Revision
                $frozen=-not ($state.current -and $state.current.id -eq $Batch -and $state.current.phase -eq 'editing' -and $entry.state -eq 'editing')
                if($frozen -and $entry.state -ne 'finished'){throw 'Frozen checkpoint requires a finished edit registration.'}
                if($frozen -and -not $ResourceRequests){
                    $inherited=Get-Field $entry 'inheritedCheckpoint'
                    if($inherited -and -not (Get-Field $entry 'commitIdentity')){$entry=$inherited}
                    $requested=@($Files.Split(',')|Where-Object {$_}|ForEach-Object {Normalize-OwnedPath $_})
                    if(-not $requested.Count){throw 'Commit requires explicit files.'}
                    Assert-CommitIdentity $entry $requested
                    foreach($claim in @(Get-Field (Get-Field $state 'taskLedger') 'sourceOwnership' @()|Where-Object {$_.sequence -gt (Get-Field $entry 'ownershipSequence' 0)})){
                        foreach($path in $requested){
                            if($path -ieq $claim.path -or $path.StartsWith($claim.path+'/',[StringComparison]::OrdinalIgnoreCase) -or $claim.path.StartsWith($path+'/',[StringComparison]::OrdinalIgnoreCase)){throw 'Checkpoint scope was handed off after ready; commit through the current owner.'}
                        }
                    }
                    foreach($other in @(Get-Field $state.current 'participants' @())){
                        if($other.id -eq $Participant -and $state.current.id -eq $Batch){continue}
                        if($other.state -eq 'withdrawn'){continue}
                        foreach($mine in $requested){foreach($theirs in @(Get-Field $other 'ownedFiles' @())){
                            if($mine -ieq $theirs -or $mine.StartsWith($theirs+'/',[StringComparison]::OrdinalIgnoreCase) -or $theirs.StartsWith($mine+'/',[StringComparison]::OrdinalIgnoreCase)){throw 'A current editor owns this checkpoint scope; use its reviewed handoff.'}
                        }}
                    }
                }
                if(-not $ResourceRequests){
                    $gitLease=Try-Lease 'git.lock'
                    if(-not $gitLease){
                        $leaseWait='Waiting for the cooperating Git transaction before commit. Registration, revision and paths will be rechecked.'
                        continue
                    }
                }
                $commitSelected=[pscustomobject]@{batchId=$Batch;participant=$Participant;editRevision=$Revision;ownedFiles=@(Get-Field $entry 'ownedFiles' @());frozen=$frozen;commitIdentity=(Get-Field $entry 'commitIdentity');resourceCheckpoint=@(Get-Field $entry 'resourceCommitCheckpoint' @())}
                }
            }
            elseif ($Command -in 'plan','ready','check','claim') {
                if (-not $current -or $current.id -ne $Batch -or $current.phase -ne 'editing') { throw 'Batch is frozen/retired. Use begin and wait for the next permitted editing window; no current input was changed.' }
                $entries=@($current.participants | Where-Object id -eq $Participant)
                if ($entries.Count -ne 1 -or $entries[0].state -eq 'withdrawn') { throw 'Participant is not active.' }
                $entry=$entries[0]; Assert-EditRevision $entry $Revision
                if ($Command -in 'ready','check','plan' -and (Get-Field $current 'protocolVersion' 1) -lt 2) { throw 'Legacy active batch: keep finish contract; advanced ready/plan/check begin with the next batch. No live migration.' }
                if ($Command -eq 'claim') {
                    if($entry.state -ne 'editing'){throw 'Claim requires begin/reopen before changing files.'}
                    if($Command -eq 'claim'){
                        $claimLease=Try-Lease 'git.lock';if(-not $claimLease){$leaseWait='Waiting for Git checkpoint before claim.';continue}
                        try {
                            if($ReleaseClaim){Release-Ownership $entry $Files}
                            else{Set-Ownership $current $entry $Files $AdoptExistingChanges ([bool]$Add)}
                            Register-SourceOwnership $state $entry $Batch
                            Show-ReleasedChanges $state $entry
                            Write-AtomicJson $state $statePath
                        } finally {$claimLease.Dispose()}
                        $receipt=$entry.PSObject.Copy()
                        Set-Field $receipt 'claimMode' $(if($ReleaseClaim){'release'}elseif($Add){'add'}else{'set'})
                        Set-Field $receipt 'claimInstruction' 'ownedFiles is the complete current set. Default claim replaces it; -Add retains previous paths; -ReleaseClaim drops only clean exact paths.'
                        $receipt | ConvertTo-Json -Depth 10; exit 0
                    }
                } else {

                if ($Command -eq 'plan') {
                    Show-ReleasedChanges $state $entry
                    if ($entry.state -ne 'editing') { throw 'Plan changes require atomic begin/reopen before editing.' }
                    if($TemporaryVerification -and $current.protocolVersion -ne 4){throw 'Temporary verification declarations require a v4 editing batch.'}
                    Set-Field $entry 'testPlan' (New-TaskPlan $entry $Scope $Suites $Tests $Inputs $Reason $TemporaryVerification)
                    if($current.protocolVersion -ge 4 -and ($entry.testPlan.suites -notcontains 'none' -or $TemporaryVerification)){
                        Set-Field $entry.testPlan 'submitterSelectors' (Get-BatchSubmitterSelectors)
                    }
                    if($Independent){
                        if($current.protocolVersion -ne 4){throw 'Independent plans require a v4 editing batch.'}
                        Assert-IndependentPlan $entry.testPlan $entry
                        Set-Field $entry.testPlan 'independent' $true
                    }
                    if($AcceptanceRetentionHours){
                        if((Get-Field $current 'protocolVersion' 1) -lt 4 -or ($entry.testPlan.suites -contains 'none' -and -not $TemporaryVerification)){
                            throw 'Acceptance retention requires a v4 candidate plan with a saved runtime.'
                        }
                        Set-Field $entry.testPlan 'acceptanceRetentionHours' $AcceptanceRetentionHours
                    }
                    if($ResourceShared -and ($Scope -ne 'tool' -or $entry.testPlan.suites -contains 'none' -or $entry.testPlan.suites -contains 'full' -or -not $ResourceCpuSlots -or -not $ResourceMemoryMiB)){
                        throw 'Shared resource admission requires a selected tool plan with explicit CPU and memory budgets.'
                    }
                    if($ResourceCpuSlots -or $ResourceMemoryMiB){
                        if($entry.testPlan.suites -contains 'none'){throw 'An empty plan cannot reserve weighted resources.'}
                        Set-Field $entry.testPlan 'projectResources' (Get-ProjectResourceBinding $repositoryRoot $true $ResourceCpuSlots $ResourceMemoryMiB (-not $ResourceShared))
                    }elseif($Scope -eq 'tool' -and $entry.testPlan.suites -notcontains 'none'){
                        # Freeze the tool-sized default during planning so its
                        # actual request is visible before ready/submission.
                        Set-Field $entry.testPlan 'projectResources' (Get-DefaultProjectResourceBinding $repositoryRoot -Workload tools)
                    }
                    $requestBudget=Get-Field $entry.testPlan 'projectResources'
                    if($requestBudget){
                        Initialize-ResourceRuntime
                        $availableMiB=[long][Math]::Floor([SnowDesktop.Build.Job]::AvailableMemoryBytes()/1048576.0)
                        Set-Field $entry.testPlan 'resourceAdvice' ([pscustomobject]@{source=$(if($ResourceCpuSlots){'explicit'}else{'default-tools'});
                            testSlots=(Get-TestSlotAdvice $repositoryRoot $entry.testPlan $requestBudget.cpuSlots);
                            cpuSlots=$requestBudget.cpuSlots;memoryMiB=$requestBudget.memoryMiB;compileJobs=(Get-CompileResourceJobs $requestBudget);
                            availableMemoryMiB=$availableMiB;headroomMiB=$requestBudget.headroomMiB;
                            admission=$(if($availableMiB -lt $requestBudget.headroomMiB+$requestBudget.reservedMemoryMiB){'waiting-memory'}else{'memory-probe-fits'});
                            observation='This member request is frozen. The shared batch takes the maximum declared needs; an unweighted/product member can require the normal build default. Actual admission rechecks memory and leases.'})
                    }
                    $visible=Find-VisibleTask (Get-TaskLedger $state) $Participant
                    Set-Field $entry.testPlan 'requirementsRevision' $visible.requirementsRevision
                    Write-AtomicJson $state $statePath
                    ConvertTo-Json -InputObject ([pscustomobject]@{participant=$Participant;batchId=$Batch;editRevision=$Revision;testPlan=$entry.testPlan}) -Depth 15
                    exit 0
                } elseif ($Command -eq 'check') {
                    if ($entry.state -ne 'finished') { throw 'This recorded check is for ready/waiting tasks. Unregistered read-only work does not need registration.' }
                    $active=Get-Field $entry 'check'
                    if ($active -and $active.status -eq 'running' -and (Owner-State $active.owner) -in 'alive','unknown') { throw 'A check is already running; observe status instead of duplicating it.' }
                    $checkSelected=Start-CheckRecord $current $entry
                    Write-AtomicJson $state $statePath
                } else {
                    if ($entry.state -eq 'editing') {
                        $plan=Get-EffectiveTaskPlan $entry
                        if ($plan.editRevision -ne $Revision) { throw 'Plan belongs to an older revision; update it before ready.' }
                        $plan.inputIdentity=Get-TaskIdentity $plan
                        Set-Field $entry.testPlan 'inputIdentity' $plan.inputIdentity
                        if(@(Get-Field $entry 'ownedFiles' @()).Count){Set-Field $entry 'commitIdentity' (Get-OwnedCommitIdentity $entry)}
                        Set-Field $entry 'resourceCommitCheckpoint' @(Get-ResourceCommitCheckpoint $Participant)
                        $entry.state='finished'; $entry.finishedUtc=[DateTime]::UtcNow.ToString('o')
                        if((Get-Field $current 'protocolVersion' 1) -ge 4 -and -not (Get-Field $plan 'independent' $false)){Start-BatchAdmission $current}
                        Set-Field $entry 'check' ([pscustomobject]@{status='pending';source='builtin-basic';editRevision=$Revision;reason='Post-ready lightweight check is queued.'})
                        Write-AtomicJson $state $statePath # crash leaves an explicit pending check, never permission to build
                    }
                    $check=Get-Field $entry 'check'
                    if ($check -and $check.status -in 'failed','invalidated','interrupted') { throw 'Check requires attention. Use begin/reopen for repairs, or check for a bounded read-only reassessment.' }
                    if($ReloadShell){Set-Field $current 'reloadShellRequested' $true}
                    if($CloseApplication){Set-Field $current 'closeApplicationRequested' $true}
                    $waiter=Start-ReadyWorker $current $entry
                    Write-AtomicJson $state $statePath
                    ConvertTo-Json -InputObject ([pscustomobject]@{participant=$Participant;batchId=$Batch;editRevision=$Revision;state='ready';checkStatus=(Get-Field (Get-Field $entry 'check') 'status');waiter=$waiter}) -Depth 8
                    if((Get-Field $waiter 'status') -eq 'unavailable'){[Console]::Error.WriteLine('Background launch unavailable; pending registration retained. Continue with '+$waiter.next);exit 2}
                    exit 0
                }
                }
            }
            elseif ($Command -eq 'issue') {
                $path=Join-Path $stateRoot ($Batch+'.issues.json')
                if(($null -eq $current -or $current.id -ne $Batch) -and -not $result){throw 'Unknown batch for issue.'}
                if(@($(if($result){$result.participants}else{$current.participants}) | Where-Object id -eq $Participant).Count -ne 1){throw 'Issue reporter must belong to this batch.'}
                if([string]::IsNullOrWhiteSpace($Reason)){throw 'Issue requires -Reason with evidence or handoff.'}
                $ledger=if([IO.File]::Exists($path)){[IO.File]::ReadAllText($path)|ConvertFrom-Json}else{[pscustomobject]@{batchId=$Batch;issues=@()}}
                if($IssueId -and $IssueId -notmatch '^[a-f0-9]{32}$'){throw 'Invalid issue ID.'}
                $item=@($ledger.issues|Where-Object id -eq $IssueId) | Select-Object -First 1
                if(-not $item){if($IssueId){throw 'Unknown issue ID.'};$item=[pscustomobject]@{id=[Guid]::NewGuid().ToString('N');reportedBy=$Participant;assignee=$Assignee;state=$IssueState;reason=$Reason;updatedUtc=$null};$ledger.issues=@($ledger.issues)+@($item)}else{$item.assignee=$Assignee;$item.state=$IssueState;$item.reason=$Reason}
                $item.updatedUtc=[DateTime]::UtcNow.ToString('o');Write-AtomicJson $ledger $path;$item|ConvertTo-Json;exit 0
            }
            elseif ($Command -eq 'wait') {
                if (-not $current -or $current.id -ne $Batch) { throw 'Unknown current batch.' }
                $entry=@($current.participants | Where-Object id -eq $Participant)
                if ($entry.Count -ne 1) { throw 'Participant does not belong to batch.' }
                if((Get-Field $current 'protocolVersion' 1) -ge 2 -and $Revision -lt 0){throw 'wait requires -Revision.'}
                Assert-EditRevision $entry[0] $Revision
                if($current.phase -eq 'editing' -and (Get-Field $current 'planStatus') -eq 'blocked' -and
                    -not (Checks-BlockFreeze $current) -and -not @($current.participants|Where-Object state -eq 'editing').Count){
                    throw (Get-BatchWaitMessage $current)
                }
                # Observes only. It never marks an editing task ready.
            }
            elseif ($Command -eq 'recover') {
                if ($null -eq $current -or $current.id -ne $Batch) {
                    if ($null -ne $result) {
                        if($Compact -or ($CliSummary -and -not $FullResult)){Get-CompactBatchResult $result (Result-Path $Batch) | ConvertTo-Json -Depth 8}
                        else{ConvertTo-Json -InputObject $result -Depth 20}
                        exit 0
                    }
                    throw 'Unknown current batch; recovery cannot touch another batch.'
                }
                if ($null -ne $result) {
                    $members = @($current.participants.id | Sort-Object)
                    $recorded = @($result.participants.id | Sort-Object)
                    $cancelled = $result.outcome -eq 'cancelled' -and $current.phase -eq 'editing' -and
                        @($current.participants | Where-Object {$_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')}).Count -eq 0
                    if (($current.phase -ne 'building' -and -not $cancelled) -or (Owner-State $current.owner) -in 'alive', 'unknown' -or
                        @(Compare-Object $members $recorded).Count -ne 0) { throw 'Cannot reconcile a live or mismatched publication.' }
                    Retire-BoundBatch $state $current.id
                    Write-AtomicJson $state $statePath
                }
                elseif ($current.phase -eq 'building') {
                    if ($Participant) { throw 'A building batch is frozen; recover the batch without a participant.' }
                    if ((Owner-State $current.owner) -ne 'exited') { throw 'Build owner is alive or cannot be inspected; recovery refused.' }
                    if((Get-Field $current 'protocolVersion' 1) -lt 4){
                        $buildLease = Try-Lease 'build.lock'
                        if ($null -eq $buildLease) { throw 'Build lease is still held; recovery refused.' }
                    }
                    $result = New-Result $current 'interrupted' 4 $Reason
                    Publish-Result $state $result
                }
                else {
                    $entries = @($current.participants | Where-Object id -eq $Participant)
                    if (-not $Participant -or $entries.Count -ne 1){throw 'Editing recovery requires a registered participant.'}
                    if($entries[0].state -eq 'finished'){
                        $finished=$entries[0]
                        Assert-EditRevision $finished $Revision
                        $closedTask=Find-VisibleTask (Get-TaskLedger $state) $Participant
                        $waiver=Get-Field $finished 'testPlan'
                        if($Revision -lt 0 -or -not $closedTask.closedUtc -or $closedTask.phase -ne 'completed' -or
                            (Get-Field $waiver 'scope') -ne 'docs' -or @($waiver.suites).Count -ne 1 -or $waiver.suites[0] -ne 'none' -or
                            @($waiver.tests).Count -or @(Get-Field $finished 'ownedFiles' @()).Count -or (Get-Field $finished 'independentResult') -or
                            (Get-Field $finished 'carriedFrom') -or (Get-Field $finished 'inheritedCheckpoint') -or @(Get-Field $finished 'repairRequirements' @()).Count -or
                            (Get-Field (Get-Field $finished 'check') 'status') -ne 'passed' -or @(Get-ResourceCommitCheckpoint $Participant).Count){
                            throw 'Only an explicitly closed, checked docs waiver without claims or repair obligations can be withdrawn by revision.'
                        }
                    }
                    $entries[0].state = 'withdrawn'
                    $entries[0].withdrawalReason = $Reason
                    if (@($current.participants | Where-Object {$_.state -ne 'withdrawn' -and -not (Get-Field $_ 'independentResult')}).Count -eq 0) {
                        $result = New-Result $current 'cancelled' 4 $Reason
                        Publish-Result $state $result
                    }
                    else { Write-AtomicJson $state $statePath }
                }
                if($result -and ($Compact -or ($CliSummary -and -not $FullResult))){
                    $result=Get-CompactBatchResult $result (Result-Path $Batch)
                    Set-Field $result 'next' "Review the saved result before repair. Inspect with scripts/build.bat status -Batch $Batch"
                }
                ConvertTo-Json -InputObject ([pscustomobject]@{ recoveredBatch = $Batch; participant = $Participant; reason = $Reason; result = $result }) -Depth 20
                exit 0
            }
            else { # finish is idempotent, including a second concurrent waiter.
                if ($observedRevision -eq $null) { $observedRevision=$Revision }
                if ($null -eq $current -or $current.id -ne $Batch) { throw 'Unknown current batch; registration was not changed.' }
                $entries = @($current.participants | Where-Object id -eq $Participant)
                if ($entries.Count -ne 1 -or $entries[0].state -eq 'withdrawn') { throw 'Participant is not registered or was withdrawn.' }
                $currentRevision = Participant-Revision $entries[0]
                if ($null -ne $finishedRevision -and $finishedRevision -ne $currentRevision) {
                    throw 'This finish was superseded by a reopened registration. The task remains editing until its new finish.'
                }
                $finishedRevision = $currentRevision
                Assert-EditRevision $entries[0] $Revision
                if((Get-Field $current 'protocolVersion' 1) -ge 2 -and $observedRevision -lt 0){throw 'Protocol v2 finish requires -Revision from begin.'}
                Assert-EditRevision $entries[0] $observedRevision
                if($observedRevision -lt 0){$observedRevision=Get-EditRevision $entries[0]}
                $hasFinishedCurrentBatch = $true
                if ($current.phase -eq 'editing') {
                    if (-not (Get-Field $entries[0] 'testPlan')) { [void](Default-TaskPlan $entries[0]) }
                    if($CloseApplication){Set-Field $current 'closeApplicationRequested' $true; Write-AtomicJson $state $statePath}
                    # Remember an explicit request for this batch, even when
                    # another participant eventually owns the build. Shell
                    # cleanup remains inside that owner's build process.
                    if ($ReloadShell -and (-not $current.PSObject.Properties['reloadShellRequested'] -or -not $current.reloadShellRequested)) {
                        $current | Add-Member -NotePropertyName reloadShellRequested -NotePropertyValue $true -Force
                        Write-AtomicJson $state $statePath
                    }
                    if ($entries[0].state -eq 'editing') {
                        if($AutoCheck){
                            $plan=Get-Field $entries[0] 'testPlan';if(-not $plan){$plan=Default-TaskPlan $entries[0]}
                            if($plan.editRevision -ne $currentRevision){throw 'Plan is stale; reopen/update before waiting.'}
                            $plan.inputIdentity=Get-TaskIdentity $plan;Set-Field $entries[0] 'testPlan' $plan
                            Set-Field $entries[0] 'check' ([pscustomobject]@{status='pending';source='builtin-basic';editRevision=$currentRevision;reason='Foreground lightweight check queued.'})
                        }
                        if(@(Get-Field $entries[0] 'ownedFiles' @()).Count){Set-Field $entries[0] 'commitIdentity' (Get-OwnedCommitIdentity $entries[0])}
                        Set-Field $entries[0] 'resourceCommitCheckpoint' @(Get-ResourceCommitCheckpoint $Participant)
                        $entries[0].state = 'finished'
                        if((Get-Field $current 'protocolVersion' 1) -ge 4 -and -not (Get-Field (Get-Field $entries[0] 'testPlan') 'independent' $false)){Start-BatchAdmission $current}
                        $entries[0].finishedUtc = [DateTime]::UtcNow.ToString('o')
                        Write-AtomicJson $state $statePath
                    }
                    $check=Get-Field $entries[0] 'check'
                    if ($AutoCheck -and $check -and $check.status -eq 'pending' -and ((Get-Field (Get-Field $entries[0] 'testPlan') 'source') -ne 'repair-carried' -or @($current.participants | Where-Object state -eq 'editing').Count -eq 0)) {
                        $checkSelected=Start-CheckRecord $current $entries[0]
                        Write-AtomicJson $state $statePath
                    }
                    if($AutoCheck -and -not $checkSelected -and @($current.participants|Where-Object state -eq 'editing').Count -eq 0){
                        # Any live submitter may refresh a carried read-only check,
                        # even when its original owner has closed. Never refresh
                        # explicit declarations or turn a failed check into pending.
                        foreach($peer in $current.participants){
                            if($peer.state -ne 'finished' -or (Get-Field $peer 'independentResult')){continue}
                            $oldCheck=Get-Field $peer 'check'
                            if(-not $oldCheck -or $oldCheck.status -ne 'passed'){continue}
                            $carried=Get-EffectiveTaskPlan $peer
                            if($carried.source -in 'legacy-default','repair-carried' -and (Get-TaskIdentity $carried).digest -ne $oldCheck.inputEnd.digest){
                                Set-Field $peer 'priorCarriedCheck' $oldCheck
                                $checkSelected=Start-CheckRecord $current $peer
                                Write-AtomicJson $state $statePath
                                break
                            }
                        }
                    }
                    if($AutoCheck -and -not $checkSelected -and @($current.participants|Where-Object state -eq 'editing').Count -eq 0){
                        $pending=@($current.participants|Where-Object {$_.state -eq 'finished' -and -not (Get-Field $_ 'independentResult') -and (Get-Field (Get-Field $_ 'check') 'status') -eq 'pending'})|Select-Object -First 1
                        if($pending){$checkSelected=Start-CheckRecord $current $pending;Write-AtomicJson $state $statePath}
                    }
                    if(-not $checkSelected -and (Get-Field (Get-Field $entries[0] 'testPlan') 'independent' $false) -and
                        (Get-Field $check 'status') -eq 'passed' -and @($current.participants|Where-Object state -eq 'editing').Count){
                        $independentWait=Get-IndependentSplitBlocker $state $current $entries[0]
                        if(-not $independentWait){Emit-Result (Publish-IndependentResult $state $current $entries[0])}
                    }
                    $badChecks=@($current.participants | Where-Object {$_.state -eq 'finished' -and -not (Get-Field $_ 'independentResult') -and (Get-Field (Get-Field $_ 'check') 'status') -in 'failed','invalidated','interrupted'})
                    if($AutoCheck -and $badChecks.Count -gt 0){
                        [pscustomobject]@{status='attention';batchId=$Batch;participant=$Participant;editRevision=$observedRevision;reason='A declared check needs explicit repair/reopen; no automatic repeat was started.';checks=@($badChecks | ForEach-Object {[pscustomobject]@{participant=$_.id;check=$_.check}})} | ConvertTo-Json -Depth 10
                        exit 2
                    }
                    $observerTask=@(Get-Field (Get-Field $state 'taskLedger') 'tasks' @()|Where-Object id -eq $Participant|Select-Object -First 1)
                    $closedObserver=$observerTask.Count -gt 0 -and ($observerTask[0].phase -in 'completed','cancelled' -or [bool]$observerTask[0].closedUtc)
                    if (-not $closedObserver -and @($current.participants | Where-Object state -eq 'editing').Count -eq 0 -and -not (Checks-BlockFreeze $current) -and
                        ((Get-Field $current 'protocolVersion' 1) -lt 4 -or @(Get-Field $state 'activeCandidates' @()).Count -lt 32)) {
                        $joiningTask=Get-JoinIntent $state $current $stateRoot
                        if($joiningTask){
                            if(-not $current.admission.graceUntilUtc){
                                $current.admission.graceUntilUtc=[DateTime]::UtcNow.AddSeconds(15).ToString('o')
                                Write-AtomicJson $state $statePath
                            }
                            $leaseWait="Ready. Briefly waiting for host begin from $joiningTask (one bounded admission window)."
                            continue
                        }
                        Set-Field $current 'membershipSealed' $true
                        # The metadata lease covers membership freeze and the
                        # input identity, closing the new-begin/start-build race.
                        try {
                            $frozenPlan=New-FrozenPlan $current
                            Assert-PlannedRequirements $frozenPlan (Get-TaskLedger $state)
                            if($frozenPlan.buildRequired -or $frozenPlan.mode -ne 'skipped'){
                                Assert-BatchSubmitterSelectors $frozenPlan
                                try {[void](Get-WeightedResourcePolicy $repositoryRoot -Persist)}
                                catch {throw "Execution budget unavailable before freeze: $($_.Exception.Message) No Run submitted. Keep this plan. Run scripts/build.bat diagnose, then from a matching writable context retry scripts/build.bat ready-and-wait $Participant -Batch $Batch -Revision $observedRevision"}
                                $wholeCheck=Invoke-LightCheck $null -WholeCheckout
                                if(-not $wholeCheck.passed){throw ('Checkout check before freezing failed: '+($wholeCheck.issues -join "`n"))}
                            }
                        } catch {
                            Set-Field $current 'planStatus' 'blocked'; Set-Field $current 'planError' $_.Exception.Message
                            Write-AtomicJson $state $statePath
                            throw "$($current.planError) After resolving the cause, resume scripts/build.bat ready-and-wait $Participant -Batch $Batch -Revision $observedRevision. Plain wait only observes."
                        }
                        # Protocol v4 publishes an explicitly empty plan in
                        # the coordinator, without touching shared output.
                        $emptyPlan = (Get-Field $current 'protocolVersion' 1) -ge 4 -and -not $ExecutionRun -and
                            -not $frozenPlan.buildRequired -and $frozenPlan.mode -eq 'skipped'
                        if (-not $emptyPlan) {
                            $buildLease = Try-Lease 'build.lock'
                            if ($null -eq $buildLease) { throw 'Unexpected occupied build lease; inspect status without clearing registrations.' }
                        }
                        $preflight=Get-Field $current 'preflight'
                        if($emptyPlan){
                            $preflight=[pscustomobject]@{status='not-required';owners=@();observedUtc=[DateTime]::UtcNow.ToString('o')}
                        }elseif((Get-Field $current 'protocolVersion' 1) -ge 4){
                            $preflight=[pscustomobject]@{status='private-output-pending';owners=@();observedUtc=[DateTime]::UtcNow.ToString('o')}
                        }elseif(-not $preflight -or (Get-TimestampAge $preflight.observedUtc) -gt 10){$preflight=Get-ReadOnlyPreflight $repositoryRoot}
                        Set-Field $current 'preflight' $preflight
                        if((Get-Field $current 'protocolVersion' 1) -lt 4 -and $frozenPlan.buildRequired -and $preflight.status -ne 'clear' -and -not (Get-Field $current 'reloadShellRequested' $false) -and -not (Get-Field $current 'closeApplicationRequested' $false)) {
                            Set-Field $current 'planStatus' 'waiting-output-owner';Write-AtomicJson $state $statePath
                            $buildLease.Dispose();$buildLease=$null
                        } else {
                        $communityTree=if(-not $emptyPlan -and (Get-Field $current 'protocolVersion' 1) -ge 4){Get-BatchCommunityTree $repositoryRoot $frozenPlan}
                        $startInputs = Get-BuildInputIdentity $repositoryRoot $communityTree
                        if($communityTree){
                            Set-Field $startInputs 'communityTree' $communityTree
                            [Console]::Error.WriteLine("Community widgets are being edited. Using committed tree $communityTree for this host batch.")
                        }
                        Write-AtomicJson $frozenPlan (Join-Path $stateRoot ($current.id + '.plan.json'))
                        Set-Field $current 'testingPlan' $frozenPlan
                        try{Write-BatchBuildAdvice $frozenPlan $startInputs}
                        catch{[Console]::Error.WriteLine('Build advice unavailable: '+$_.Exception.Message)}
                        $current | Add-Member -NotePropertyName inputStart -NotePropertyValue $startInputs -Force
                        $current.phase = 'building'
                        Set-Field $current 'planStatus' 'executing'
                        Set-Field $current 'planError' ''
                        $current.buildStartedUtc = [DateTime]::UtcNow.ToString('o')
                        $current.owner = [pscustomobject]@{ pid = $PID; startTicks = (Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks.ToString() }
                        $current.logPath = Join-Path $stateRoot ($current.id + '.log')
                        Write-AtomicJson $state $statePath
                        $selected = $current
                        }
                    }
                }
            }
        }
        finally {
            $metadata.Dispose()
            if ($null -eq $selected -and $null -ne $buildLease) { $buildLease.Dispose() }
            if($leaseWait){Wait-Again $leaseWait}
        }
        if ($commitSelected) {
            try {
                Push-Location $repositoryRoot
                try {
                    $receipt=if($ResourceRequests){Invoke-ResourceCommit $commitSelected $ResourceRequests $MessageFile}else{Invoke-OwnedCommit $commitSelected $Files $MessageFile}
                } finally {Pop-Location}
                Set-Field $receipt 'participant' $commitSelected.participant
                Set-Field $receipt 'batchId' $commitSelected.batchId
                Set-Field $receipt 'editRevision' $commitSelected.editRevision
                $ownerTask=Get-Field (Get-Field $state 'taskLedger') 'tasks' @()|Where-Object id -eq $commitSelected.participant|Select-Object -First 1
                Set-Field $receipt 'taskName' (Get-Field $ownerTask 'displayName' '')
                $receiptId=[Guid]::NewGuid().ToString('N')
                $metadata=Lock-State
                try {Write-AtomicJson $receipt (Join-Path $stateRoot ($receiptId+'.commit.json'))} finally {$metadata.Dispose()}
            } finally {if($gitLease){$gitLease.Dispose()}}
            Update-BuildNotes '--receipt' $receiptId
            $receipt | ConvertTo-Json -Depth 10;exit 0
        }
        if ($null -ne $checkSelected) {
            $checkResult=Complete-CheckRecord $checkSelected
            if ($Command -eq 'check' -or $checkResult.exitCode -ne 0) { ConvertTo-Json -InputObject $checkResult -Depth 15; exit $checkResult.exitCode }
            continue
        }
        if ($null -ne $selected) {
            if((Get-Field $selected 'protocolVersion' 1) -ge 4 -and -not $ExecutionRun -and
                -not $selected.testingPlan.buildRequired -and $selected.testingPlan.mode -eq 'skipped'){
                # An explicit empty requirement needs no copied source tree,
                # compiler slot, worker, or heavy-resource reservation.
                $metadata=Lock-State
                try{
                    $state=Read-State;$ownedBatch=Find-BoundBatch $state $selected.id
                    if(-not $ownedBatch -or $ownedBatch.owner.pid -ne $PID){throw 'Empty batch reservation changed.'}
                    $result=New-Result $ownedBatch 'skipped' 0 'All frozen task requirements explicitly exempt host build/tests.'
                    $result.commands=@();$result.inputEnd=Get-BuildInputIdentity $repositoryRoot
                    $result.inputCheck=if($result.inputStart.digest -eq $result.inputEnd.digest){'stable'}else{'changed'}
                    if($result.inputCheck -ne 'stable'){$result.outcome='invalidated';$result.exitCode=5}
                    Set-Field $result 'coverage' ([pscustomobject]@{schemaVersion=1;batchId=$ownedBatch.id;mode='skipped';status='not-required';selected=@();completed=@();tasks=@($ownedBatch.testingPlan.tasks|ForEach-Object {[pscustomobject]@{participant=$_.participant;requested=@();status='not-required';reason=$_.requirement.reason}})})
                    Publish-Result $state $result
                }finally{$metadata.Dispose()}
                Emit-Result $result
            }
            if((Get-Field $selected 'protocolVersion' 1) -ge 3 -and -not $ExecutionRun){
                try {
                    $submitted=& (Join-Path $PSScriptRoot 'build_run.ps1') -Command start -Task $Participant -Action batch -Batch $selected.id -EditRevision $observedRevision -SubmissionReceipt
                    if($LASTEXITCODE -ne 0){
                        $failure=if($submitted){($submitted -join "`n")|ConvertFrom-Json}
                        $diagnostic=Get-Field $failure 'error' 'The submission process returned no structured diagnostic. Run scripts/build.bat diagnose in the same context.'
                        throw ('Persistent batch submission failed: '+$diagnostic)
                    }
                } catch {
                    $metadata=Lock-State
                    try {
                        $submissionError=$_.Exception.Message;$state=Read-State;$ownedBatch=Find-BoundBatch $state $selected.id
                        $result=Read-Result $selected.id
                        if(-not $result){
                            if(-not $ownedBatch){throw 'Batch reservation changed during submission; no other editing window was retired.'}
                            $reserved=Get-Field $ownedBatch 'runId'
                            $runRecord=if($reserved){Read-EntryJson (Join-Path $stateRoot ('runs/'+$reserved+'.json'))}else{$null}
                            if($runRecord -and $runRecord.status -ne 'start-failed'){throw ('Run '+$reserved+' is already reserved; inspect its owner and saved result. Submission observation failed, so no replacement outcome was published.')}
                            $result=New-Result $ownedBatch 'failed' 2 $submissionError
                            if(($runRecord -and $runRecord.status -eq 'start-failed') -or $submissionError -match 'Access (is )?denied|UnauthorizedAccess|拒绝访问|parent Job'){
                                Set-Field $result 'recovery' ([pscustomobject]@{diagnose='scripts/build.bat diagnose';begin=('scripts/build.bat begin '+$Participant);
                                    next='Fix the launch context, begin, claim reviewed paths with -AdoptExistingChanges, plan, then ready-and-wait using the NEW batch/revision. The unchanged frozen checkpoint remains committable through the OLD batch/revision.';
                                    details='scripts/README.md#构建环境诊断与启动恢复'})
                            }
                            Publish-Result $state $result
                        }
                    }
                    finally {$metadata.Dispose()}
                    $buildLease.Dispose();$buildLease=$null
                    Emit-Result $result
                } finally {if($buildLease){$buildLease.Dispose();$buildLease=$null}}
                continue
            }
            try {
                $code = 1; $errorText = ''; $outcome = 'failed'
                $oldNodeReuse = [Environment]::GetEnvironmentVariable('MSBUILDDISABLENODEREUSE', 'Process')
                $oldEntryToken=Start-EntryCredential $repositoryRoot $selected.id
                try {
                    # Reused MSBuild workers from a prior, unrelated build are
                    # outside our job. Use fresh workers in this batch only.
                    [Environment]::SetEnvironmentVariable('MSBUILDDISABLENODEREUSE', '1', 'Process')
                    Add-Type -Path (Join-Path $PSScriptRoot 'build_job.cs')
                    if($ExecutionRun){Set-EntryRunControl $repositoryRoot;. (Join-Path $PSScriptRoot 'build_telemetry.ps1')}
                    [Console]::Error.WriteLine("Building batch $($selected.id). Log: $($selected.logPath)")
                    # Destructive preflight belongs to the outer execution owner;
                    # all configure/build/test children retain strict Job containment.
                    $code=0
                    if($selected.testingPlan.buildRequired){
                        $preflightStage=$null
                        if($ExecutionRun){$preflightStage=Start-BuildStage $repositoryRoot 'preflight' $selected.logPath}
                        try {$code=Invoke-EntryPreflight $repositoryRoot ([bool](Get-Field $selected 'reloadShellRequested' $false)) ([bool](Get-Field $selected 'closeApplicationRequested' $false)) 'Release' $selected.logPath}
                        finally {if($ExecutionRun){Complete-BuildStage $repositoryRoot $preflightStage $code}}
                        if($code -ne 0){$code=3}
                    }
                    $pipelineStage=$null
                    if($ExecutionRun){$pipelineStage=Start-BuildStage $repositoryRoot 'batch-pipeline' $selected.logPath}
                    $previousParent=[Environment]::GetEnvironmentVariable('SNOWDESKTOP_STAGE_PARENT','Process')
                    if($pipelineStage){[Environment]::SetEnvironmentVariable('SNOWDESKTOP_STAGE_PARENT',$pipelineStage.id,'Process')}
                    try {if($code -eq 0){$code = [SnowDesktop.Build.Job]::RunBatch($repositoryRoot, $selected.logPath, $selected.id, $selected.testingPlan.buildRequired, $false, $false)}}
                    finally {[Environment]::SetEnvironmentVariable('SNOWDESKTOP_STAGE_PARENT',$previousParent,'Process');if($ExecutionRun){Complete-BuildStage $repositoryRoot $pipelineStage $code}}
                    if ($code -eq 0) { $outcome = if($selected.testingPlan.mode -eq 'skipped'){'skipped'}else{'passed'} }
                    elseif($ExecutionRun -and [SnowDesktop.Build.Job]::RunWasCancelled){$outcome='cancelled';$code=4}
                    else { $errorText = "Build/test pipeline exited with code $code. See the batch log." }
                }
                catch { $errorText = $_.Exception.ToString() }
                finally { [Environment]::SetEnvironmentVariable('MSBUILDDISABLENODEREUSE', $oldNodeReuse, 'Process');[Environment]::SetEnvironmentVariable('SNOWDESKTOP_EXECUTION_TOKEN',$oldEntryToken,'Process') }
                $pipelineCode = $code
                $endInputs = $null; $inputCheck = 'changed'
                try {
                    $endInputs = Get-BuildInputIdentity $repositoryRoot
                    if ($selected.inputStart.digest -eq $endInputs.digest) { $inputCheck = 'stable' }
                    else { $errorText += ' Repository build inputs changed during verification; outputs may contain mixed inputs. Begin a new batch.' }
                }
                catch { $errorText += ' Final input identity could not be verified: ' + $_.Exception.Message }
                if ($inputCheck -ne 'stable') { $outcome = 'invalidated'; $code = 5 }
                $metadata = Lock-State
                try {
                    $state = Read-State
                    $result = New-Result $selected $outcome $code $errorText
                    Set-Field $result 'testingPlan' $selected.testingPlan
                    $stagePath=Join-Path $stateRoot ($selected.id+'.stage.json');$buildPassed=$false
                    if([IO.File]::Exists($stagePath)){$stageRecord=[IO.File]::ReadAllText($stagePath)|ConvertFrom-Json;$buildPassed=$stageRecord.batchId -eq $selected.id -and $stageRecord.hostBuildPassed}
                    Set-Field $result 'binaryEvidence' (Get-BinaryEvidence $selected $buildPassed)
                    if($outcome -in 'failed','interrupted','invalidated'){Set-Field $result 'responsibility' 'unassigned; coverage identifies affected requests, not proven defect ownership; use issue for handoff.'}
                    $coveragePath=Join-Path $stateRoot ($selected.id + '.coverage.json')
                    if ([IO.File]::Exists($coveragePath)) { Set-Field $result 'coverage' ([IO.File]::ReadAllText($coveragePath,$utf8) | ConvertFrom-Json) }
                    $retryPath=Join-Path $stateRoot ($selected.id+'.retry.json')
                    if([IO.File]::Exists($retryPath)){Set-Field $result 'testRetry' ([IO.File]::ReadAllText($retryPath,$utf8)|ConvertFrom-Json)}
                    $result.inputEnd = $endInputs
                    $result.inputCheck = $inputCheck
                    $result.pipelineExitCode = $pipelineCode
                    . (Join-Path $PSScriptRoot 'build_evidence.ps1')
                    Set-Field $result 'evidence' (New-BatchTestEvidence $repositoryRoot $result)
                    if($ExecutionRun){Write-AtomicJson $result (Join-Path $stateRoot ($selected.id+'.pending-result.json'))}
                    else {Publish-Result $state $result}
                }
                catch {
                    # A result committed before retirement failed is still the
                    # common outcome. Keep the batch blocked for explicit recovery.
                    $persisted = Read-Result $selected.id
                    if ($null -eq $persisted) { throw }
                    [Console]::Error.WriteLine('Result is durable; state retirement requires status/recover: ' + $_.Exception.Message)
                    $result = $persisted
                }
                finally { $metadata.Dispose() }
            }
            finally { if($buildLease){$buildLease.Dispose()} }
            Emit-Result $result
        }
        if($Command -eq 'event-wait'){Start-Sleep -Milliseconds 200}
        elseif($cohortSealed){Wait-Again 'The ready cohort is sealed; waiting for source capture to release the next editing window.' $current}
        elseif($independentWait){Wait-Again ('Independent result is waiting: '+$independentWait) $current}
        else {Wait-Again 'Waiting for batch retirement and its common result.' $current}
    }
}
catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    if($_.Exception.GetBaseException() -is [UnauthorizedAccessException] -or $_.Exception.Message -match 'access.*denied|拒绝访问|unauthorized|EACCES|EPERM'){
        [Console]::Error.WriteLine('Check scripts/build.bat diagnose in this same caller context. Sandbox policy and ACL permissions are separate; do not automatically edit ACLs. An authorized full-access context, capable adapter Host, or external terminal may be required.')
    }
    exit 2
}
finally {if($joining){$joining.Dispose()}}
