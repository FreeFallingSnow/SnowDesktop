# Archive publication runs under the coordinator's existing state lock. The
# archive is durable before any state.json entry can reference it.
function Get-TaskArchivePath([string]$Root, [string]$ArchiveId) {
    if($ArchiveId -cnotmatch '^[a-f0-9]{32}$'){throw 'Invalid task archive identity.'}
    $directory=Join-Path $Root '.build/collaboration/task-archives'
    $path=Join-Path $directory ($ArchiveId+'.json')
    foreach($item in @(Get-Item -LiteralPath $directory,$path -Force -ErrorAction SilentlyContinue)){
        if($item.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Task archive must remain in this checkout.'}
    }
    return $path
}

function Read-ArchivedTasks([string]$Root, [string]$ArchiveId) {
    $path=Get-TaskArchivePath $Root $ArchiveId
    $json=[IO.File]::ReadAllText($path)
    if((Get-VerificationTextDigest $json).Substring(0,32) -cne $ArchiveId){throw 'Task archive content does not match its identity.'}
    $archive=ConvertFrom-Json -InputObject $json
    if($archive.schemaVersion -ne 1 -or $archive.repositoryRoot -ne $Root){throw 'Task archive root/version mismatch.'}
    $records=@{}
    foreach($task in $archive.tasks){
        if($records.ContainsKey($task.id) -or $task.phase -notin 'completed','cancelled' -or -not $task.closedUtc){
            throw 'Invalid or duplicate archived task record.'
        }
        $records.Add($task.id,$task)
    }
    return $records
}

function Get-FullTaskRecord($Task, [string]$Root, [hashtable]$Archives=@{}) {
    $id=Get-Field $Task 'archiveId'
    if(-not $id){return $Task}
    if(-not $Archives.ContainsKey($id)){$Archives.Add($id,(Read-ArchivedTasks $Root $id))}
    $record=$Archives[$id][$Task.id]
    if(-not $record -or $record.revision -ne $Task.revision){throw 'Archived task record does not match the active index.'}
    return $record
}

function Get-FullTaskHistory($State) {
    $archives=@{}
    foreach($task in @(Get-Field (Get-Field $State 'taskLedger') 'tasks' @())){
        Get-FullTaskRecord $task $State.repositoryRoot $archives
    }
}

function Archive-ClosedTaskLedger($State, [string]$StatePath) {
    $ledger=Get-Field $State 'taskLedger'
    $file=[IO.FileInfo]::new($StatePath)
    if(-not $file.Exists -or $file.Length -lt 4MB){
        $ledger.PSObject.Properties.Remove('archiveStatus')
        return
    }
    $underPressure=$file.Length -ge 6MB
    $tasks=@(Get-Field $ledger 'tasks' @())
    # Preserve the recent 200 full entries displayed by the dashboard. Group
    # older tasks so steady-state closures do not create one file per task.
    $olderCount=$tasks.Count-200
    $protected=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($batch in @($State.current)+@(Get-Field $State 'activeCandidates' @())){
        foreach($member in @(Get-Field $batch 'participants' @())){[void]$protected.Add($member.id)}
    }
    foreach($acceptance in @(Get-Field $ledger 'acceptances' @())){
        if($acceptance.status -eq 'running'){[void]$protected.Add($acceptance.task)}
    }
    $closed=@(for($i=0;$i -lt $olderCount;$i++){
        $task=$tasks[$i]
        if($task.phase -in 'completed','cancelled' -and $task.closedUtc -and -not (Get-Field $task 'archiveId') -and
            -not $protected.Contains($task.id) -and -not @(Get-Field (Get-Field $task 'sourceChanges') 'pending' @()).Count){$task}
    })
    if(-not $underPressure -and $closed.Count -lt 64){
        $ledger.PSObject.Properties.Remove('archiveStatus')
        return
    }
    $status=[pscustomobject]@{status='deferred';stateBytes=$file.Length;eligibleCount=$closed.Count;archivedCount=0;error=''}
    Set-Field $ledger 'archiveStatus' $status
    if(-not $closed.Count){return}

    $json=ConvertTo-Json -InputObject ([pscustomobject]@{schemaVersion=1;repositoryRoot=$State.repositoryRoot;tasks=$closed}) -Depth 20 -Compress
    $archiveId=(Get-VerificationTextDigest $json).Substring(0,32)
    $path=Get-TaskArchivePath $State.repositoryRoot $archiveId
    if([IO.File]::Exists($path)){
        if([IO.File]::ReadAllText($path) -cne $json){throw 'Conflicting immutable task archive.'}
    }else{
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        $temporary=$path+'.'+[Guid]::NewGuid().ToString('N')+'.tmp'
        try{
            $bytes=[Text.Encoding]::UTF8.GetBytes($json)
            $stream=[IO.File]::Open($temporary,'CreateNew','Write','None')
            try{$stream.Write($bytes,0,$bytes.Length);$stream.Flush($true)}finally{$stream.Dispose()}
            [IO.File]::Move($temporary,$path)
        }finally{
            if([IO.File]::Exists($temporary)){[IO.File]::Delete($temporary)}
        }
    }

    $ids=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($task in $closed){[void]$ids.Add($task.id)}
    $ledger.tasks=@(foreach($task in $tasks){
        if(-not $ids.Contains($task.id)){$task;continue}
        $entry=[ordered]@{archiveId=$archiveId}
        foreach($name in @('id','displayName','phase','closedUtc','revision','requirementsRevision','adapter','hostParticipation',
            'previousTask','continuationRoot','generation','deferredBatchIds')){
            if($task.PSObject.Properties[$name]){$entry[$name]=$task.$name}
        }
        [pscustomobject]$entry
    })
    $status.status='archived'
    $status.archivedCount=$closed.Count
}
