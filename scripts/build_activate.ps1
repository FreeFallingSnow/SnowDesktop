[CmdletBinding()]
param([ValidatePattern('^[a-f0-9]{32}$')][string]$ArtifactRun,
    [ValidatePattern('^[a-f0-9]{32}$')][string]$RollbackFrom,
    [string]$RepositoryRoot='')

# Activation only arranges a saved runtime. It does not compile live source,
# join the editing barrier, or wait for test acceptance.
function Initialize-BuildActivationControl {
    if('SnowDesktop.Build.ActivationControl' -as [type]){return}
    Add-Type @'
using System;
using System.Runtime.InteropServices;
namespace SnowDesktop.Build {
 public static class ActivationControl {
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls,string title);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr parent,IntPtr after,string cls,string title);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window,out uint pid);
  [DllImport("user32.dll",SetLastError=true)] public static extern bool PostMessage(IntPtr window,uint message,IntPtr w,IntPtr l);
 }
}
'@
}
function Initialize-IsolatedAcceptance {
    if('SnowDesktop.Build.IsolatedAcceptance' -as [type]){return}
    Add-Type -TypeDefinition @"
using System;
using System.Diagnostics;
using System.Threading.Tasks;
using System.Runtime.InteropServices;
namespace SnowDesktop.Build {
 public static class IsolatedAcceptance {
  [DllImport("advapi32.dll",SetLastError=true)] static extern bool OpenProcessToken(IntPtr h,uint access,out IntPtr token);
  [DllImport("advapi32.dll",SetLastError=true)] static extern bool GetTokenInformation(IntPtr token,int kind,IntPtr data,int size,out int required);
  [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthorityCount(IntPtr sid);
  [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthority(IntPtr sid,int index);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  public static int Integrity(Process process) {
   IntPtr token;
   if(!OpenProcessToken(process.Handle,8,out token)) throw new System.ComponentModel.Win32Exception();
   try {
    int size;
    GetTokenInformation(token,25,IntPtr.Zero,0,out size);
    if(size <= 0 || size > 65536) throw new System.ComponentModel.Win32Exception();
    IntPtr data=Marshal.AllocHGlobal(size);
    try {
     if(!GetTokenInformation(token,25,data,size,out size)) throw new System.ComponentModel.Win32Exception();
     IntPtr sid=Marshal.ReadIntPtr(data);
     int index=Marshal.ReadByte(GetSidSubAuthorityCount(sid))-1;
     if(index<0) throw new InvalidOperationException("Missing integrity label.");
     return Marshal.ReadInt32(GetSidSubAuthority(sid,index));
    } finally {Marshal.FreeHGlobal(data);}
   } finally {CloseHandle(token);}
  }
  public static Task<Process> Launch(ProcessStartInfo info) {
   return Task.Run(() => Process.Start(info));
  }
 }
}
"@
}
function Assert-AcceptancePeer($Process,[int]$ControlPid) {
    Initialize-IsolatedAcceptance
    $client=Get-Process -Id $ControlPid -ErrorAction Stop
    if($Process.HasExited -or $client.HasExited -or $Process.SessionId -ne $client.SessionId){
        throw 'Host and control process must be live in the same Windows session.'
    }
    $level=[SnowDesktop.Build.IsolatedAcceptance]::Integrity($Process)
    $clientLevel=[SnowDesktop.Build.IsolatedAcceptance]::Integrity($client)
    if($level -ne $clientLevel){throw "Integrity mismatch: host $level, controller $clientLevel. Do not retry with a different trust boundary."}
    return $level
}
function Start-ActivatedApplication([string]$Executable,[string]$Arguments,[switch]$ManagedActivation,
        [ValidateRange(1,120)][int]$TimeoutSeconds=15,[int]$ControlPid=$PID) {
    if(-not $ManagedActivation){
        # An isolated acceptance launch has no authority to replace the live
        # installation. A timed-out CreateProcess may still return later.
        Initialize-IsolatedAcceptance
        $path=[IO.Path]::GetFullPath($Executable)
        $info=[Diagnostics.ProcessStartInfo]::new($path,$Arguments)
        $info.WorkingDirectory=[IO.Path]::GetDirectoryName($path)
        $info.UseShellExecute=$false
        $info.CreateNoWindow=$true
        $info.WindowStyle='Hidden'
        foreach($key in 'SNOWDESKTOP_EXECUTION_TOKEN','SNOWDESKTOP_RUN_ID'){$info.EnvironmentVariables.Remove($key)}
        $null=Assert-AcceptancePeer (Get-Process -Id $PID) $ControlPid
        $launch=[SnowDesktop.Build.IsolatedAcceptance]::Launch($info)
        if(-not $launch.Wait($TimeoutSeconds*1000)){
            throw "Creation timed out after $TimeoutSeconds s. A late start is possible. Inspect the exact isolated path before retrying: $path"
        }
        $child=$launch.GetAwaiter().GetResult()
        if(-not $child -or $child.HasExited -or $child.Path -ne $path){throw 'Isolated startup identity is unavailable. Recheck the instance before input.'}
        $null=Assert-AcceptancePeer $child $ControlPid
        return $child
    }
    # The desktop application must outlive the build Job and must not inherit
    # its execution credential or cancellation identity.
    $saved=@{}
    foreach($name in @('SNOWDESKTOP_EXECUTION_TOKEN','SNOWDESKTOP_RUN_ID')){
        $saved[$name]=[Environment]::GetEnvironmentVariable($name,'Process')
        [Environment]::SetEnvironmentVariable($name,$null,'Process')
    }
    try{
        $options=@{FilePath=$Executable;WorkingDirectory=[IO.Path]::GetDirectoryName($Executable);WindowStyle='Hidden';PassThru=$true}
        if($Arguments){$options.ArgumentList=$Arguments}
        return Start-Process @options
    }finally{foreach($name in $saved.Keys){[Environment]::SetEnvironmentVariable($name,$saved[$name],'Process')}}
}
function Find-ActivationOwner([string]$Executable) {
    foreach($name in 'SnowDesktopControlWindow','SnowDesktopExtremeGameControl'){
        $handle=[IntPtr]::Zero
        $title=if($name -eq 'SnowDesktopControlWindow'){'SnowDesktopControl'}else{$null}
        while($true){
            $handle=[SnowDesktop.Build.ActivationControl]::FindWindowEx([IntPtr]::Zero,$handle,$name,$title)
            if($handle -eq [IntPtr]::Zero){break}
            [uint32]$ownerId=0
            [void][SnowDesktop.Build.ActivationControl]::GetWindowThreadProcessId($handle,[ref]$ownerId)
            $owner=Get-Process -Id $ownerId -ErrorAction SilentlyContinue
            if($owner -and $owner.Path -eq $Executable -and -not $owner.HasExited){
                return [pscustomobject]@{process=$owner;window=$handle;className=$name}
            }
        }
    }
}
function Test-ActivationImageBusy([string]$Executable) {
    foreach($instance in @(Get-Process SnowDesktop -ErrorAction SilentlyContinue)){
        if(-not $instance.HasExited -and (-not $instance.Path -or $instance.Path -eq $Executable)){return $true}
    }
    return $false
}
function Wait-ActivationHandoff([string]$Executable,$Started,[string]$Digest) {
    if(-not $Started.WaitForExit(3000)){return $Started.Id}
    $clock=[Diagnostics.Stopwatch]::StartNew()
    do{
        $owner=Find-ActivationOwner $Executable
        if($owner -and $owner.process.Id -ne $Started.Id -and (Get-FileDigest $Executable) -eq $Digest -and -not $owner.process.HasExited){
            return $owner.process.Id
        }
        Start-Sleep -Milliseconds 200
    }while($clock.Elapsed.TotalSeconds -lt 5)
    throw ('Startup process exited ('+$Started.ExitCode+'). No handoff to the installed control window was confirmed.')
}
function Get-ActivationWidgetDrift([string]$Root,[string]$TargetRoot,$Current,$Changes) {
    $widgets=@($Changes|Where-Object {$_.path.Replace('\','/') -like 'widgets/*'})
    if(-not $widgets.Count -or -not $Current){return}
    $previous=Read-CandidateArtifact $Root $Current.runId $Current.artifactDigest -ManifestOnly
    $hashes=@{}
    foreach($item in $previous.manifest.files){$hashes[$item.path]=$item.sha256}
    foreach($file in $widgets){
        $target=Resolve-CandidatePath $TargetRoot $file.path
        if(-not [IO.File]::Exists($target)){continue}
        $installed=Get-FileDigest $target
        if($hashes[$file.path] -eq $installed){continue}
        $source=Resolve-CandidatePath $Root $file.path
        [pscustomobject]@{path=$file.path;installed=$installed;previous=$hashes[$file.path];incoming=$file.sha256;
            lastWriteUtc=[IO.File]::GetLastWriteTimeUtc($target).ToString('o')
            matchesCheckout=([IO.File]::Exists($source) -and (Get-FileDigest $source) -eq $installed)}
    }
}
function Invoke-BuiltRuntimeActivation([string]$Root,$Artifact,[scriptblock]$CheckCancellation={},[string]$RollbackFrom='') {
    if(-not $Artifact.manifest.productRuntime -or $Artifact.manifest.configuration -ne 'Release'){
        return [pscustomobject]@{status='not-product-release';runId=$Artifact.manifest.runId}
    }
    $targetRoot=Resolve-CandidatePath $Root '.build/Release'
    $executable=Resolve-CandidatePath $targetRoot 'SnowDesktop.exe'
    $stateRoot=Resolve-CandidatePath $Root '.build/collaboration'
    $lease=$null;$rollbackStaging=$null;$rollbackId=$null;$removed=@()
    $result=[pscustomobject]@{schemaVersion=1;runId=$Artifact.manifest.runId;candidate=$Artifact.manifest.candidate;
        artifactDigest=$Artifact.digest;sourceCapturedUtc=$Artifact.manifest.capturedUtc;artifactCreatedUtc=$Artifact.manifest.createdUtc;
        status='pending';path=$executable;oldPid=$null;newPid=$null;sha256=$null;replacedFiles=0;backup=$null;
        previousRunId=$null;previousArtifactDigest=$null;latestSourceCapturedUtc=$Artifact.manifest.capturedUtc;
        dataDirectory=(Join-Path $targetRoot 'data');completedUtc=$null;error=''}
    try{
        Import-Module (Join-Path $PSScriptRoot 'deployment_payload.psm1') -Force
        if(-not $RollbackFrom){$null=Read-SnowDesktopDeploymentManifest -BuildOutput $Artifact.runtime}
        $clock=[Diagnostics.Stopwatch]::StartNew()
        while(-not $lease){
            & $CheckCancellation
            $transaction=Open-EntryStateTransaction $Root
            try{
                try{$lease=[IO.File]::Open((Join-Path $stateRoot 'build.lock'),'OpenOrCreate','ReadWrite','None')}
                catch{if(-not (Test-EntrySharingViolation $_.Exception)){throw}}
            }finally{$transaction.Dispose()}
            if(-not $lease){if($clock.Elapsed.TotalSeconds -ge 15){throw 'Runtime output is busy; activation did not change the running application.'};Start-Sleep -Milliseconds 100}
        }
        # This narrower lease permits runtime arrangement while editors work.
        # It never issues a configure/build credential for the live checkout.
        if(-not $lease.CanWrite -or $lease.Name -ne (Join-Path $stateRoot 'build.lock')){throw 'Runtime activation lost its output lease.'}
        $current=Read-EntryJson (Join-Path $stateRoot 'activation-current.json')
        $currentHighWater=Get-Field $current 'latestSourceCapturedUtc' (Get-Field $current 'sourceCapturedUtc')
        if($currentHighWater -and (ConvertTo-UtcTimestamp $currentHighWater) -gt (ConvertTo-UtcTimestamp $result.sourceCapturedUtc)){
            if(-not $RollbackFrom){$result.status='superseded';return $result}
            $result.latestSourceCapturedUtc=$currentHighWater
        }
        if($current -and $current.runId -ne $result.runId){
            $result.previousRunId=$current.runId
            $result.previousArtifactDigest=$current.artifactDigest
        }
        if($RollbackFrom){
            if(-not $current -or $current.runId -ne $RollbackFrom -or $current.runId -eq $result.runId){throw 'Rollback requires the currently installed Run and a different prior Run.'}
            if((Get-Field $current 'previousRunId') -and
                ($current.previousRunId -ne $result.runId -or $current.previousArtifactDigest -ne $Artifact.digest)){
                throw 'The target does not match the activation receipt for the previous Run.'
            }
            $live=Read-CandidateArtifact $Root $RollbackFrom $current.artifactDigest -ManifestOnly
            if(-not $live.manifest.productRuntime -or $live.manifest.configuration -ne 'Release'){throw 'Current activation has no matching Release product manifest.'}
            foreach($file in $live.manifest.files){
                $installed=Resolve-CandidatePath $targetRoot $file.path
                if(-not [IO.File]::Exists($installed) -or (Get-FileDigest $installed) -ne $file.sha256){throw "Installed file differs from the current activation: $($file.path)"}
            }
            $backupName=[IO.Path]::GetFileName([string](Get-Field $current 'backup'))
            $backupRoot=$null
            if($backupName -match ('^'+$RollbackFrom+'-[a-f0-9]{32}$')){
                $backupRoot=Resolve-CandidatePath $Root ('.build/activation-backups/'+$backupName)
            }
            $rollbackId=[Guid]::NewGuid().ToString('N')
            $rollbackStaging=Resolve-CandidatePath $stateRoot ('rollback-staging/'+$rollbackId)
            [void][IO.Directory]::CreateDirectory($rollbackStaging)
            foreach($file in $Artifact.manifest.files){
                & $CheckCancellation
                $sources=@((Resolve-CandidatePath $targetRoot $file.path),(Resolve-CandidatePath $Artifact.runtime $file.path))
                if($backupRoot){$sources+=@(Resolve-CandidatePath $backupRoot $file.path)}
                $source=@($sources|Where-Object {[IO.File]::Exists($_) -and (Get-FileDigest $_) -eq $file.sha256}|Select-Object -First 1)
                if(-not $source.Count){throw "No retained file matches the previous Run: $($file.path)"}
                $destination=Resolve-CandidatePath $rollbackStaging $file.path
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
                [IO.File]::Copy($source[0],$destination,$false)
                if((Get-FileDigest $destination) -ne $file.sha256){throw 'A rollback input changed while being copied.'}
            }
            $Artifact.runtime=$rollbackStaging
            $null=Read-SnowDesktopDeploymentManifest -BuildOutput $Artifact.runtime
            $previousPaths=@($Artifact.manifest.files|ForEach-Object path)
            $removed=@($live.manifest.files|Where-Object {$_.path -notin $previousPaths}|ForEach-Object {[pscustomobject]@{path=$_.path;remove=$true}})
            Set-Field $result 'rollbackFrom' $RollbackFrom
        }
        Initialize-BuildActivationControl
        $process=$null;$controlClock=[Diagnostics.Stopwatch]::StartNew()
        do{
            $control=Find-ActivationOwner $executable
            if($control){
                $process=$control.process;$window=$control.window;$className=$control.className;$ownerId=$process.Id
            }
            $waitingForControl=-not $process -and (Test-ActivationImageBusy $executable)
            if(-not $waitingForControl -or $controlClock.Elapsed.TotalSeconds -ge 4){break}
            & $CheckCancellation
            Start-Sleep -Milliseconds 200
        }while($true)
        $retry='scripts/build_activate.ps1 -ArtifactRun '+$result.runId
        if($RollbackFrom){$retry+=' -RollbackFrom '+$RollbackFrom}
        $arguments=''
        if($process){
            $result.oldPid=$ownerId
            if($className -eq 'SnowDesktopExtremeGameControl'){
                $arguments='--restore-extreme-game-mode'
            }else{
                $command=(Get-CimInstance Win32_Process -Filter ('ProcessId = '+$ownerId) -ErrorAction Stop).CommandLine
                $launch=[regex]::Match($command,'^\s*(?:"(?<exe>[^"]+)"|(?<exe>\S+))(?<args>.*)$')
                if(-not $launch.Success -or [IO.Path]::GetFullPath($launch.Groups['exe'].Value) -ne $executable){throw 'Cannot preserve the running application arguments.'}
                $arguments=$launch.Groups['args'].Value.Trim()
                # Internal handoff arguments describe the previous launch only.
                $arguments=([regex]::Replace($arguments,'(^|\s)--(?:(?:wait-for-pid|watch-process-handle)=\d+|restore-extreme-game-mode)(?=\s|$)',' ')).Trim()
            }
        }elseif($waitingForControl){
            throw 'The target application is running without its control window or its identity is unavailable. Runtime retained.'
        }
        $changes=@($Artifact.manifest.files|Where-Object{
            $target=Resolve-CandidatePath $targetRoot $_.path
            -not [IO.File]::Exists($target) -or (Get-FileDigest $target) -ne $_.sha256
        })+$removed
        if(-not $changes.Count){
            $null=Read-SnowDesktopDeploymentManifest -BuildOutput $targetRoot
            $result.status='already-current';$result.newPid=$result.oldPid;$result.sha256=Get-FileDigest $executable
            if($current -and $current.runId -eq $result.runId){
                $result.backup=Get-Field $current 'backup'
                $result.previousRunId=Get-Field $current 'previousRunId'
                $result.previousArtifactDigest=Get-Field $current 'previousArtifactDigest'
            }
            return $result
        }
        if(-not $RollbackFrom){
            $drift=@(Get-ActivationWidgetDrift $Root $targetRoot $current $changes)
            if($drift.Count){
                Set-Field $result 'widgetDrift' $drift
                [Console]::Error.WriteLine('Activation would replace locally modified widgets: '+(($drift|ForEach-Object path) -join ', '))
                if(@($drift|Where-Object matchesCheckout).Count){throw 'Installed widget changes match the checkout but differ from the candidate. Local runtime retained. Review a newer candidate before activation.'}
            }
        }
        $backup=Resolve-CandidatePath $Root ('.build/activation-backups/'+$result.runId+'-'+[Guid]::NewGuid().ToString('N'))
        [void][IO.Directory]::CreateDirectory($backup);$result.backup=$backup
        & $CheckCancellation
        if($process){
            $confirmed=Find-ActivationOwner $executable
            if(-not $confirmed -or $confirmed.window -ne $window -or $confirmed.process.Id -ne $ownerId -or $process.HasExited){throw 'Control owner changed before graceful exit. Runtime retained.'}
            if(-not [SnowDesktop.Build.ActivationControl]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero)){throw 'Graceful application exit request failed. Runtime retained.'}
            if(-not $process.WaitForExit(15000)){throw 'Application did not exit gracefully; runtime was retained.'}
        }
        if(Test-ActivationImageBusy $executable){throw 'Another process took over the installed application during exit. Runtime retained.'}
        $replaced=[Collections.Generic.List[object]]::new()
        try{
            foreach($file in $changes){
                if($file.path.Replace('\','/').Split('/')[0] -in 'data','data.debug','.snowdesktop'){throw 'User data cannot be installed as a runtime.'}
                $target=Resolve-CandidatePath $targetRoot $file.path
                $saved=Resolve-CandidatePath $backup $file.path
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($saved))
                $hadOld=[IO.File]::Exists($target)
                # A mapped Hook may remain loaded in Explorer. Retain its old
                # image by rename; no unrelated process is stopped.
                if($hadOld){[IO.File]::Move($target,$saved)}
                $replaced.Add([pscustomobject]@{target=$target;backup=$saved;hadOld=$hadOld})
                if(-not (Get-Field $file 'remove' $false)){
                    [IO.File]::Copy((Resolve-CandidatePath $Artifact.runtime $file.path),$target,$false)
                    if((Get-FileDigest $target) -ne $file.sha256){throw 'Installed runtime hash differs from the saved build.'}
                }
            }
            $null=Read-SnowDesktopDeploymentManifest -BuildOutput $targetRoot
            if($process){
                $started=Start-ActivatedApplication $executable $arguments -ManagedActivation
                Set-Field $result 'startupPid' $started.Id
                $expected=@($Artifact.manifest.files|Where-Object path -eq 'SnowDesktop.exe')[0].sha256
                $result.newPid=Wait-ActivationHandoff $executable $started $expected
            }
            $result.sha256=Get-FileDigest $executable
            $result.replacedFiles=$changes.Count;$result.status=if($process){'activated'}else{'installed'}
        }catch{
            $installError=$_
            if(Test-ActivationImageBusy $executable){
                throw "Restoration withheld because a live image may still be in use. Backup retained. $($installError.Exception.Message)"
            }
            for($index=$replaced.Count-1;$index -ge 0;$index--){
                $item=$replaced[$index]
                if([IO.File]::Exists($item.target)){[IO.File]::Move($item.target,$item.backup+'.failed')}
                if($item.hadOld){[IO.File]::Move($item.backup,$item.target)}
            }
            if($process){
                $restored=Start-ActivatedApplication $executable $arguments -ManagedActivation
                $result.newPid=$restored.Id
            }
            $result.status='restored-after-failure'
            throw $installError
        }
        return $result
    }catch{
        $result.error=$_.Exception.Message
        if($result.status -eq 'pending'){$result.status='failed'}
        if((Get-Variable retry -Scope Local -ErrorAction SilentlyContinue) -and -not (Get-Field $result 'widgetDrift')){
            Set-Field $result 'retry' $retry
            $result.error+=" After checking process identity, reuse the saved files with $retry"
        }
        return $result
    }
    finally{
        $result.completedUtc=[DateTime]::UtcNow.ToString('o')
        if($lease){
            try{
                if($RollbackFrom){
                    if(-not $rollbackId){$rollbackId=[Guid]::NewGuid().ToString('N')}
                    Write-CandidateJson $result (Join-Path $stateRoot ($rollbackId+'.rollback.json')) -Immutable
                }else{Write-CandidateJson $result (Join-Path $stateRoot ($result.runId+'.activation.json'))}
                if($result.status -in 'activated','installed','already-current'){Write-CandidateJson $result (Join-Path $stateRoot 'activation-current.json')}
            }finally{
                $lease.Dispose()
            }
        }
        if($rollbackStaging){
            try{Remove-CandidateRetiredDirectory (Resolve-CandidatePath $stateRoot 'rollback-staging') $rollbackId}
            catch{[Console]::Error.WriteLine('Rollback staging cleanup deferred: '+$_.Exception.Message)}
        }
    }
}
function Invoke-CandidateRuntimeActivation([string]$Root,[string]$Run,[scriptblock]$CheckCancellation={},[string]$RollbackFrom='') {
    $runtimeLease=Open-CandidateRuntimeLease $Root
    $activation=$null
    try {
    $artifact=Read-CandidateArtifact $Root $Run -VerifyFiles:(-not $RollbackFrom) -ManifestOnly:([bool]$RollbackFrom)
    # Order by source capture, not completion time: a slow older build must
    # never replace a newer build that is already running.
    $snapshot=Read-CandidateManifest $Root $artifact.manifest.candidate
    Set-Field $artifact.manifest 'capturedUtc' $snapshot.manifest.capturedUtc
    $activation=Invoke-BuiltRuntimeActivation $Root $artifact $CheckCancellation $RollbackFrom
    return $activation
    } finally {
        $runtimeLease.Dispose()
        if($activation -and $activation.status -in 'activated','installed','already-current'){
            try {$null=Invoke-CandidateRuntimeRetention $Root}
            catch {[Console]::Error.WriteLine('Runtime cleanup deferred: '+$_.Exception.Message)}
        }
    }
}
if($MyInvocation.InvocationName -eq '.'){return}
$ErrorActionPreference='Stop'
if(-not $ArtifactRun){throw 'Specify the successful product build Run with -ArtifactRun.'}
$activationRoot=if($RepositoryRoot){[IO.Path]::GetFullPath($RepositoryRoot)}else{[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))}
. (Join-Path $PSScriptRoot 'build_entry.ps1')
. (Join-Path $PSScriptRoot 'build_protocol.ps1')
. (Join-Path $PSScriptRoot 'build_inputs.ps1')
. (Join-Path $PSScriptRoot 'build_candidate.ps1')
. (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
$activation=Invoke-CandidateRuntimeActivation $activationRoot $ArtifactRun -RollbackFrom $RollbackFrom
$activation|ConvertTo-Json -Depth 8
if($activation.status -in 'failed','restored-after-failure'){exit 2}
