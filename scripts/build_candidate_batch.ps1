# v4 batches keep immutable execution attempts outside the live editing window.
# Capturing needs the original output lease; queuing/building use a private slot.
function Read-CandidateBatchBinding([string]$Root,$Request) {
    $path=Join-Path $Root ('.build/collaboration/runs/'+$Request.id+'.candidate-binding.json')
    $binding=Read-EntryJson $path
    if(-not $binding -or $binding.schemaVersion -ne 1 -or $binding.repositoryRoot -ne $Root -or
        $binding.runId -ne $Request.id -or $binding.nonce -ne $Request.nonce -or $binding.batchId -ne $Request.batch -or
        $binding.planHash -ne $Request.planHash -or $binding.snapshot -notmatch '^[a-f0-9]{32}$' -or
        $binding.manifestDigest -notmatch '^[a-f0-9]{64}$' -or $binding.sourceDigest -notmatch '^[a-f0-9]{64}$'){
        throw 'The candidate batch has no matching immutable source binding.'
    }
    if((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne [IO.File]::ReadAllText($path+'.sha256').Trim()){throw 'Candidate batch source binding changed.'}
    return $binding
}
function Get-PreviousProductFailure([string]$Root,$Request,$Prepared,$Identity) {
    $previous=Get-Field $Prepared 'previousSnapshot'
    if(-not $previous -or -not $Identity.digest){return}
    $dir=Join-Path $Root '.build/collaboration/runs'
    # Look back only at the previous materialization in this compiler slot.
    # Equality of a single source file is insufficient to infer dependency reuse.
    foreach($path in @(Get-ChildItem -LiteralPath $dir -Filter '*.candidate-binding.json' -File|Sort-Object LastWriteTimeUtc -Descending|Select-Object -First 12)){
        $binding=Read-EntryJson $path.FullName
        if($binding.snapshot -ne $previous -or $binding.runId -notmatch '^[a-f0-9]{32}$' -or
            $binding.batchId -eq $Request.batch -or $binding.batchId -notmatch '^[a-f0-9]{32}$'){continue}
        $prior=Read-EntryJson (Join-Path $dir ($binding.runId+'.json'))
        $product=Get-Field $prior 'productBuild'
        if($product -and $null -ne $product.exitCode -and $product.exitCode -ne 0 -and
            $prior.id -eq $binding.runId -and $prior.nonce -eq $binding.nonce -and $prior.inputStart.digest -eq $binding.sourceDigest){
            $same=$binding.sourceDigest -eq $Identity.digest
            $advice='Identical captured sources and context.'
            if(-not $same){
                $log=Join-Path $Root ('.build/collaboration/'+$binding.batchId+'.log.product.log')
                if($product.logPath -ne $log -or -not [IO.File]::Exists($log)){return}
                $files=(Read-CandidateManifest $Root $previous).manifest.files
                $prefix=$Prepared.source.TrimEnd('\','/')+'\'
                $line=[IO.File]::ReadLines($log)|Where-Object {$_ -match '\(\d+(,\d+)?\)\s*:\s*(fatal )?error C\d+'}|Select-Object -First 1
                if(-not $line -or $line.Trim() -notmatch ('^'+[regex]::Escape($prefix)+'(.+?)\(\d+(,\d+)?\)\s*:\s*(?:fatal )?error (C\d+)')){return}
                $relative=$Matches[1].Replace('\','/');$diagnostic=$Matches[3]
                $source=@($files|Where-Object {$_.path -eq $relative -and $_.state -eq 'present'})
                if($source.Count -ne 1 -or (Get-FileDigest (Resolve-CandidatePath $Prepared.source $relative)) -ne $source[0].sha256){return}
                $advice="Same reported file $relative ($diagnostic), other inputs differ. Check shared dependencies."
            }
            return [pscustomobject]@{runId=$prior.id;batchId=$binding.batchId;logPath=$product.logPath;sourceDigest=$binding.sourceDigest;
                identical=$same;advice="Previous product build failed in $($binding.batchId). $advice Coordinate repair before another submission. No checks were waived."}
        }
    }
}
function New-CandidateBatchCapture([string]$Root,$Request,$Record,[scriptblock]$CheckCancellation) {
    # Enter-BatchRun has already fenced cooperating editors and installed the
    # Run-owned original-checkout credential. No heavy capacity is held here.
    $tree=Get-Field $Request 'communityTree' ''
    $before=Get-BuildInputIdentity $Root $tree
    if($before.digest -ne $Request.batchInputDigest){throw 'Frozen batch inputs changed before source capture.'}
    $snapshot=New-CandidateSnapshot $Root $Request.task $Request.requirementsRevision 'Release' '' $before.digest $CheckCancellation -CommunityTree $tree
    Assert-CandidateToolset (Read-CandidateManifest $Root $snapshot.id) $Request.runnerRuntime
    $binding=[pscustomobject]@{schemaVersion=1;repositoryRoot=$Root;batchId=$Request.batch;runId=$Request.id;nonce=$Request.nonce;
        planHash=$Request.planHash;snapshot=$snapshot.id;manifestDigest=$snapshot.manifestDigest;sourceDigest=$snapshot.sourceDigest;
        originalInputDigest=$before.digest;communityTree=$tree;createdUtc=[DateTime]::UtcNow.ToString('o')}
    # Subscribe while a product is still in flight. Only this immutable
    # binding can authorize sharing. A historical digest match cannot.
    $live=Read-EntryJson (Join-Path $Root '.build/collaboration/state.json')
    foreach($peer in @(Get-Field $live 'activeCandidates' @())){
        $other=Get-Field $peer 'candidateBinding'
        if(-not $other -or $other.sourceDigest -ne $binding.sourceDigest -or
            $other.originalInputDigest -ne $before.digest -or -not $peer.testingPlan.buildRequired -or
            $other.runId -notmatch '^[a-f0-9]{32}$' -or (Get-Field $other 'joinProduct')){continue}
        $producer=Read-EntryJson (Join-Path $Root ('.build/collaboration/runs/'+$other.runId+'.json'))
        if($producer -and $producer.id -eq $other.runId -and $producer.nonce -eq $other.nonce -and
            $producer.status -in 'queued','running' -and -not (Get-Field $producer 'productBuild')){
            Set-Field $binding 'joinProduct' ([pscustomobject]@{runId=$other.runId;batchId=$other.batchId;snapshot=$other.snapshot;requestedUtc=[DateTime]::UtcNow.ToString('o')})
            break
        }
    }
    $path=Join-Path $Root ('.build/collaboration/runs/'+$Request.id+'.candidate-binding.json')
    Write-CandidateJson $binding $path -Immutable
    [IO.File]::WriteAllText($path+'.sha256',(Get-FileDigest $path),[Text.UTF8Encoding]::new($false))
    & $CheckCancellation
    $metadata=Open-EntryStateTransaction $Root
    try{
        $state=Read-EntryJson (Join-Path $Root '.build/collaboration/state.json');$batch=$state.current
        if(-not $batch -or $batch.id -ne $Request.batch -or $batch.runId -ne $Request.id -or $batch.protocolVersion -ne 4 -or
            $batch.phase -ne 'building' -or $batch.owner.pid -ne $PID -or $batch.owner.startTicks -ne $Record.owner.startTicks){throw 'Candidate batch capture lost its original reservation.'}
        $active=@(Get-Field $state 'activeCandidates' @())
        if($active.Count -ge 32 -or @($active|Where-Object id -eq $batch.id).Count){throw 'Candidate attempt registry is full or already contains this batch.'}
        Set-Field $batch 'candidateBinding' $binding
        Set-Field $batch 'capturedUtc' $binding.createdUtc
        Set-Field $state 'activeCandidates' (@($active)+@($batch));$state.current=$null
        Write-RunJson $state (Join-Path $Root '.build/collaboration/state.json')
    }finally{$metadata.Dispose()}
    Set-Field $Record 'candidateBinding' $binding
    return $binding
}
function Get-CandidateBatchExecutionRequest([string]$Root,$Request) {
    $binding=Read-CandidateBatchBinding $Root $Request
    $execution=$Request|ConvertTo-Json -Depth 16|ConvertFrom-Json
    Set-Field $execution 'snapshot' $binding.snapshot
    Set-Field $execution 'snapshotManifestDigest' $binding.manifestDigest
    Set-Field $execution 'candidateSlot' 'batches'
    return $execution
}
function Get-JoinedProduct($Root,$Binding,$Context,$Record,$Plan) {
    $join=Get-Field $Binding 'joinProduct'
    if(-not $join -or $Plan.mode -eq 'full' -or $join.runId -notmatch '^[a-f0-9]{32}$' -or
        $join.batchId -notmatch '^[a-f0-9]{32}$' -or $join.runId -eq $Context.runId){return}
    # The producer must be the immediately preceding materialization in
    # this checkout. Never borrow another slot or copy an archived binary.
    $prepared=$Record.materialization
    if($prepared.previousSnapshot -ne $join.snapshot -or $prepared.copied -or $prepared.removed -or
        $prepared.configurationResetWritten -or $prepared.compilerContextChanged){return}
    $dir=Join-Path $Root '.build/collaboration'
    $request=Read-EntryJson (Join-Path $dir ('runs/'+$join.runId+'.request.json'))
    if(-not $request -or $request.id -ne $join.runId -or $request.batch -ne $join.batchId -or $request.repositoryRoot -ne $Root){return}
    $prior=Read-CandidateBatchBinding $Root $request
    # The producer retires its batch just after releasing the output lease.
    # Wait only for publication, never for a producer still queued behind us.
    $publication=[Diagnostics.Stopwatch]::StartNew()
    do{
        $run=Read-EntryJson (Join-Path $dir ('runs/'+$join.runId+'.json'))
        $saved=Read-EntryJson (Join-Path $dir ($join.batchId+'.json'))
        if(-not $run -or $run.status -ne 'running' -or -not (Get-Field $run 'productBuild') -or $publication.Elapsed.TotalSeconds -ge 8){break}
        Start-Sleep -Milliseconds 200
    }while($true)
    if(-not $run -or -not $saved -or $run.id -ne $join.runId -or $run.nonce -ne $prior.nonce -or
        $run.repositoryRoot -ne $Root -or $saved.repositoryRoot -ne $Root -or $saved.runId -ne $run.id -or
        $saved.batchId -ne $join.batchId -or $saved.inputCheck -ne 'stable' -or
        $prior.snapshot -ne $join.snapshot -or $prior.sourceDigest -ne $Binding.sourceDigest -or
        $prior.originalInputDigest -ne $Binding.originalInputDigest -or $saved.candidateBinding.manifestDigest -ne $prior.manifestDigest -or
        $run.inputStart.digest -ne $Binding.sourceDigest -or $run.inputEnd.digest -ne $Binding.sourceDigest -or
        $Record.inputStart.digest -ne $Binding.sourceDigest -or $run.candidateExecution.output -ne $Context.output -or
        $run.candidateExecution.source -ne $Context.source -or $run.candidateExecution.configuration -ne 'Release' -or
        -not $run.productBuild -or (Get-Field $run.productBuild 'sharedFromRun') -or
        (ConvertTo-UtcTimestamp $join.requestedUtc) -gt (ConvertTo-UtcTimestamp $run.productBuild.completedUtc)){return}
    if($run.status -ne 'passed' -or $saved.outcome -ne 'passed' -or $saved.testingPlan.mode -ne $Plan.mode -or
        -not $saved.testingPlan.buildRequired -or $run.productBuild.exitCode -ne 0 -or
        $saved.productBuild.exitCode -ne 0 -or $saved.artifact.manifestDigest -ne $run.artifact.manifestDigest -or
        $run.activation.status -notin 'installed','activated','already-current'){return}
    $artifact=Read-CandidateArtifact $Root $run.id $run.artifact.manifestDigest -ManifestOnly
    $manifest=$artifact.manifest
    if(-not $manifest.productRuntime -or $manifest.candidate -ne $prior.snapshot -or
        $manifest.sourceDigest -ne $Binding.sourceDigest -or $manifest.sourceManifestDigest -ne $prior.manifestDigest){return}
    $selection=Get-CandidateRuntimeFiles $Context 'release'
    if($selection.files.Count -ne $manifest.files.Count){return}
    $expected=@{}
    foreach($item in $manifest.files){$expected[$item.path]=$item.sha256}
    foreach($path in $selection.files){
        if(-not $expected.ContainsKey($path) -or (Get-FileDigest (Resolve-CandidatePath $selection.root $path)) -ne $expected[$path]){return}
    }
    return [pscustomobject]@{runId=$run.id;batchId=$prior.batchId;completedUtc=$run.productBuild.completedUtc;
        expected=$expected;artifactDigest=$artifact.digest;planHash=$prior.planHash}
}
function Invoke-CandidateBatchPipeline([string]$Root,$Request,$Context,$Record) {
    $binding=Read-CandidateBatchBinding $Root $Request
    $planPath=Join-Path $Root ('.build/collaboration/'+$Request.batch+'.plan.json')
    if((Get-FileDigest $planPath) -ne $Request.planHash.ToLowerInvariant()){throw 'Frozen candidate plan changed.'}
    $plan=Read-EntryJson $planPath
    if($plan.schemaVersion -ne 1 -or $plan.batchId -ne $Request.batch -or $plan.configuration -ne 'Release'){throw 'Invalid candidate batch plan.'}
    $privatePlan=Join-Path $Context.output ('collaboration/'+$Request.batch+'.plan.json')
    # Both phases bind the same frozen byte stream, including its JSON encoding.
    [IO.File]::Copy($planPath,$privatePlan,$false)
    if((Get-FileDigest $privatePlan) -ne $Request.planHash){throw 'Private frozen plan copy differs from the Run request.'}
    if(-not ('SnowDesktop.Build.Job' -as [type])){Add-Type -Path (Join-Path $PSScriptRoot 'build_job.cs')}
    Set-EntryRunControl $Context.source
    $log=Join-Path $Root ('.build/collaboration/'+$Request.batch+'.log')
    $previousNodeReuse=[Environment]::GetEnvironmentVariable('MSBUILDDISABLENODEREUSE','Process')
    try{
        [Environment]::SetEnvironmentVariable('MSBUILDDISABLENODEREUSE','1','Process')
        $code=0
        if($plan.buildRequired){$code=Invoke-EntryPreflight $Context.source $false $false 'Release' $log}
        if($code -eq 0 -and $plan.buildRequired){
            $productLog=$log+'.product.log'
            $shared=$null
            if(Get-Field $binding 'joinProduct'){
                try{
                    . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
                    $shared=Get-JoinedProduct $Root $binding $Context $Record $plan
                }catch{[Console]::Error.WriteLine('Shared product unavailable; performing planned build: '+$_.Exception.Message)}
            }
            if($shared){
                [IO.File]::WriteAllText($productLog,"Product built by overlapping Run $($shared.runId). Verified current slot payload. This Run retains its own tests and activation receipt.")
            }else{
                $code=[SnowDesktop.Build.Job]::RunLeasedCommand($Context.source,$productLog,'call scripts\build.bat')
            }
            if($Record){
                Set-Field $Record 'productBuild' ([pscustomobject]@{exitCode=$code;completedUtc=[DateTime]::UtcNow.ToString('o');logPath=$productLog})
                if($shared){
                    Set-Field $Record.productBuild 'sharedFromRun' $shared.runId
                    Set-Field $Record.productBuild 'sharedFromBatch' $shared.batchId
                    Set-Field $Record.productBuild 'sharedPlanHash' $shared.planHash
                    Set-Field $Record.productBuild 'sourceArtifactDigest' $shared.artifactDigest
                    Set-Field $Record.productBuild 'completedUtc' $shared.completedUtc
                }
                Set-Field $Record.productBuild 'resources' (Read-EntryJson (Join-Path $Root ('.build/collaboration/runs/'+$Request.id+'.resources.json')))
                Write-RunRecord $Record
            }
            if($code -eq 0 -and -not [SnowDesktop.Build.Job]::RunWasCancelled){
                if((Get-BuildInputIdentity $Context.source).digest -ne $Record.inputStart.digest){throw 'Candidate source changed before build activation.'}
                . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
                . (Join-Path $PSScriptRoot 'build_activate.ps1')
                $published=Publish-CandidateRuntime $Context 'release' {
                    if(Run-CancellationRequested $Request){throw [OperationCanceledException]::new('Product publication cancelled.')}
                }
                if($shared){
                    $copy=Read-CandidateArtifact $Root $Context.runId $published.manifestDigest -ManifestOnly
                    if($copy.manifest.files.Count -ne $shared.expected.Count -or
                        @($copy.manifest.files | Where-Object {$shared.expected[$_.path] -ne $_.sha256}).Count){
                        throw 'Shared product changed during publication. No activation performed.'
                    }
                }
                Set-Field $Record 'artifact' $published
                # Persist a usable build before activation or any later test.
                Write-RunRecord $Record
                $activation=Invoke-CandidateRuntimeActivation $Root $Request.id {
                    if(Run-CancellationRequested $Request){throw [OperationCanceledException]::new('Runtime activation cancelled.')}
                }
                Set-Field $Record 'activation' $activation
                Write-RunRecord $Record
            }
        }
        if($code -eq 0 -and -not [SnowDesktop.Build.Job]::RunWasCancelled){
            $code=[SnowDesktop.Build.Job]::RunBatch($Context.source,$log,$Request.batch,$false,$false,$false)
        }
        return [int]$code
    }finally{[Environment]::SetEnvironmentVariable('MSBUILDDISABLENODEREUSE',$previousNodeReuse,'Process')}
}
function Save-CandidateBatchPending([string]$Root,$Request,$Record,$Context) {
    $state=Read-EntryJson (Join-Path $Root '.build/collaboration/state.json')
    $batch=if($state.current -and $state.current.id -eq $Request.batch){$state.current}else{@(Get-Field $state 'activeCandidates' @()|Where-Object id -eq $Request.batch)|Select-Object -First 1}
    if(-not $batch -or $batch.runId -ne $Request.id -or $batch.owner.pid -ne $PID -or $batch.owner.startTicks -ne $Record.owner.startTicks){throw 'Candidate result lost its frozen attempt owner.'}
    $inputCheck=if($Record.inputStart -and $Record.inputEnd){if($Record.inputStart.digest -eq $Record.inputEnd.digest){'stable'}else{'changed'}}else{'not-run'}
    $outcome=if($Record.status -eq 'passed' -and -not $batch.testingPlan.buildRequired -and $batch.testingPlan.mode -eq 'skipped'){'skipped'}else{$Record.status}
    $result=[pscustomobject]@{schemaVersion=1;protocolVersion=4;batchId=$batch.id;repositoryRoot=$Root;
        logicalBatchId=(Get-Field $batch 'logicalBatchId' $batch.id);attempt=(Get-Field $batch 'attempt' 1);repairOf=(Get-Field $batch 'repairOf');repairSources=@(Get-RepairSources $batch);
        testingPlan=$batch.testingPlan;outcome=$outcome;exitCode=$Record.exitCode;error=$Record.error;createdUtc=$batch.createdUtc;
        buildStartedUtc=$batch.buildStartedUtc;capturedUtc=(Get-Field $batch 'capturedUtc');completedUtc=[DateTime]::UtcNow.ToString('o');
        participants=@($batch.participants);runId=$Request.id;logPath=$batch.logPath;
        commands=@('Captured scripts/build.bat and scripts/build_batch_tests.ps1 in the private candidate output');
        inputStart=$Record.inputStart;inputEnd=$Record.inputEnd;inputCheck=$inputCheck;pipelineExitCode=$Record.exitCode;
        originalInputStart=$batch.inputStart;candidateBinding=(Get-Field $batch 'candidateBinding');artifact=(Get-Field $Record 'artifact');
        productBuild=(Get-Field $Record 'productBuild');activation=(Get-Field $Record 'activation')}
    if(Get-Field $result.productBuild 'sharedFromRun'){
        $result.commands=@(('Verified shared product from '+$result.productBuild.sharedFromRun),'Captured scripts/build_batch_tests.ps1 in the private candidate output')
    }
    if($Context){
        Set-Field $result 'candidateExecution' $Context
        $coveragePath=Join-Path $Context.output ('collaboration/'+$Request.batch+'.coverage.json')
        if([IO.File]::Exists($coveragePath)){
            $coverage=Read-EntryJson $coveragePath
            if($coverage.batchId -ne $Request.batch){throw 'Candidate test coverage belongs to another attempt.'}
            Write-CandidateJson $coverage (Join-Path $Root ('.build/collaboration/'+$Request.batch+'.coverage.json')) -Immutable
            Set-Field $result 'coverage' $coverage
        }
        $retryPath=Join-Path $Context.output ('collaboration/'+$Request.batch+'.retry.json')
        if([IO.File]::Exists($retryPath)){
            $retry=Read-EntryJson $retryPath
            if($retry.batchId -ne $Request.batch){throw 'Candidate retry history belongs to another batch.'}
            Write-CandidateJson $retry (Join-Path $Root ('.build/collaboration/'+$Request.batch+'.retry.json')) -Immutable
            Set-Field $result 'testRetry' $retry
        }
        $stage=Read-EntryJson (Join-Path $Context.output ('collaboration/'+$Request.batch+'.stage.json'))
        $buildPassed=$stage -and $stage.batchId -eq $Request.batch -and $stage.hostBuildPassed
        $binary=& {
            param($PrivateRoot,$Selected,$Passed)
            $repositoryRoot=$PrivateRoot
            . (Join-Path $PSScriptRoot 'build_ownership.ps1')
            Get-BinaryEvidence $Selected $Passed
        } $Context.source $batch ([bool]$buildPassed)
        Set-Field $result 'binaryEvidence' $binary
        Set-Field $result 'evidence' (New-BatchTestEvidence $Context.source $result)
    }
    if($outcome -in 'failed','interrupted','invalidated'){Set-Field $result 'responsibility' 'unassigned; preserve original coverage and use issue for handoff.'}
    Write-CandidateJson $result (Join-Path $Root ('.build/collaboration/'+$Request.batch+'.pending-result.json')) -Immutable
}
function Complete-CandidateBatchCoverage($Context) {
    $coverage=Read-EntryJson (Join-Path $Context.output ('collaboration/'+$Context.batchId+'.coverage.json'))
    if(-not $coverage -or $coverage.mode -eq 'skipped'){return}
    $executed=@(Get-Field $coverage 'executedSelection' @($coverage.selected))
    $references=@(Get-Field $coverage 'references' @())
    $union=@($executed)+@($references|ForEach-Object test)
    if($coverage.batchId -ne $Context.batchId -or $coverage.status -notin 'passed','passed-after-retry','fulfilled' -or @($coverage.selected).Count -eq 0 -or
        $union.Count -ne @($coverage.selected).Count -or @($union|Sort-Object -Unique).Count -ne $union.Count -or
        @((Compare-Object @($union|Sort-Object) @($coverage.selected|Sort-Object))).Count -or
        @($coverage.completed).Count -ne $executed.Count -or @($coverage.completed|Where-Object status -notin 'passed','passed-after-retry').Count){throw 'No final fulfilled candidate test coverage is available.'}
    if($references.Count){Assert-CompiledTestReferences $Context.source $coverage}
    $directory=Join-Path $Context.runRoot '.build/collaboration/runs'
    if($executed.Count){
        if(-not $coverage.report){throw 'Executed tests require their original JUnit report.'}
        $suffix=Get-VerificationTextDigest $coverage.report
        $final=Read-EntryJson (Join-Path $directory ($Context.runId+'.candidate-tests.'+$suffix+'.json'))
        if(-not $final -or $final.runId -ne $Context.runId -or $final.candidate -ne $Context.snapshot -or
            $final.report -ne $coverage.report -or $final.reportSha256 -ne (Get-FileDigest $coverage.report) -or
            (@($final.selected|Sort-Object) -join ',') -cne (@($executed|Sort-Object) -join ',')){throw 'Final candidate test report binding changed.'}
    }else{
        if($coverage.report -or -not $references.Count){throw 'Reference-only coverage must not create an execution report.'}
        $final=[pscustomobject]@{schemaVersion=1;candidate=$Context.snapshot;runId=$Context.runId;sourceDigest=(Get-CandidateExecutionInputIdentity $Context.source).digest;
            report=$null;reportSha256=$null;binaries=@();runtimeFiles=@();exitCode=0;reuseAllowed=$false}
    }
    $attempts=@()
    if($coverage.status -eq 'passed-after-retry'){
        $retry=Read-EntryJson (Join-Path $Context.output ('collaboration/'+$Context.batchId+'.retry.json'))
        if(-not $retry -or $retry.batchId -ne $Context.batchId -or $retry.status -ne 'passed-after-retry'){throw 'Passing retry aggregate has no matching preserved ledger.'}
        foreach($test in $retry.tests.PSObject.Properties){foreach($attempt in $test.Value.attempts){
            if(-not $attempt.report -or -not [IO.File]::Exists($attempt.report)){throw 'Candidate retry report is missing.'}
            $attempts+=@([pscustomobject]@{test=$test.Name;attempt=$attempt.attempt;status=$attempt.status;exitCode=$attempt.exitCode;report=$attempt.report;sha256=(Get-FileDigest $attempt.report)})
        }}
    }elseif($final.exitCode -ne 0){throw 'Final initial test report failed without a passing retry ledger.'}
    Set-Field $final 'initialExitCode' $final.exitCode
    Set-Field $final 'exitCode' 0
    Set-Field $final 'resultKind' $(if($references.Count){'batch-fulfillment'}else{'batch-aggregate'})
    Set-Field $final 'selected' @($coverage.selected)
    Set-Field $final 'executedSelection' $executed
    Set-Field $final 'references' $references
    Set-Field $final 'aggregateStatus' $coverage.status
    Set-Field $final 'retryAttempts' $attempts
    Write-CandidateJson $final (Join-Path $directory ($Context.runId+'.candidate-tests.json')) -Immutable
}
