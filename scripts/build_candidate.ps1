[CmdletBinding()]
param(
    [Alias('Verb')][ValidateSet('candidate')][string]$CandidateVerb='candidate',
    [Alias('Command')][ValidateSet('inspect','materialize','repair','artifact','paths')][string]$CandidateCommand='inspect',
    [Alias('Snapshot')][ValidatePattern('^[a-f0-9]{32}$')][string]$CandidateSnapshot,
    [Alias('Task')][ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._-]{0,79}$')][string]$CandidateTask,
    [Alias('Artifact')][ValidatePattern('^[a-f0-9]{32}$')][string]$CandidateArtifact,
    [Alias('Slot')][ValidatePattern('^[a-z0-9][a-z0-9-]{0,31}$')][string]$CandidateSlotName='default',
    [string]$ExecutionSlot='workspace'
)

# Snapshot content is separate from Git's index and from mutable build output.
# This foundation deliberately does not grant an executor or release a batch.
function Get-CandidateRelativePath([string]$Relative) {
    $relative=$Relative.Replace('\','/')
    if(-not $relative -or [IO.Path]::IsPathRooted($relative) -or $relative -match '[:*?"<>|\x00-\x1f]' -or
        @($relative.Split('/')|Where-Object {$_ -in '', '.', '..' -or $_.EndsWith('.') -or $_.EndsWith(' ') -or $_ -match '^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)'}).Count){throw 'Unsafe candidate relative path.'}
    return $relative
}
function Resolve-CandidatePath([string]$Base,[string]$Relative) {
    $relative=Get-CandidateRelativePath $Relative
    $basePath=[IO.Path]::GetFullPath($Base).TrimEnd('\','/')
    $path=[IO.Path]::GetFullPath((Join-Path $basePath $relative))
    if(-not $path.StartsWith($basePath+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Candidate path escaped its root.'}
    $cursor=$path
    while($cursor){
        try{
            $attributes=[IO.File]::GetAttributes($cursor)
            if($attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Candidate paths cannot traverse a reparse point.'}
        }catch{
            if($_.Exception -isnot [IO.FileNotFoundException] -and $_.Exception -isnot [IO.DirectoryNotFoundException] -and
                $_.Exception.InnerException -isnot [IO.FileNotFoundException] -and $_.Exception.InnerException -isnot [IO.DirectoryNotFoundException]){throw}
        }
        $parent=[IO.Path]::GetDirectoryName($cursor)
        if($parent -eq $cursor){break};$cursor=$parent
    }
    return $path
}
function Test-CandidateSourcePath([string]$Relative) {
    return $Relative.Replace('\','/').Split('/')[0] -notin '.git','.build','.build_debug','.codex-probes','.codex-remote-attachments','collaboration-backups',
        '.tmp','.vs','.vscode','.remotion','artifacts','out','build','bin','obj','release','TestResults','website','SnowDesktop_SteamAssets','SnowDesktop_Website','SnowDesktop_Marketing','SnowDesktop-Marketing'
}
function Get-CandidateStore([string]$Root,[switch]$Create) {
    $query=Invoke-InputGit $Root 'rev-parse --path-format=absolute --git-common-dir'
    if($query.code -ne 0 -or -not [IO.Path]::IsPathRooted($query.output.Trim())){
        $diagnostic=([string]$query.error).Trim()
        if(-not $diagnostic){$diagnostic='No absolute common directory returned.'}
        throw "Candidate Git resource scope is unavailable. git rev-parse --git-common-dir in $Root exited $($query.code). $diagnostic"
    }
    $common=[IO.Path]::GetFullPath($query.output.Trim())
    $store=Resolve-CandidatePath $common 'snowdesktop-candidates'
    # Stable paths keep CMake/FileTracker caches warm across snapshots. Do not
    # create one checkout per digest, or use AppData/TEMP compiler exclusions.
    $parent=if([IO.Path]::GetFileName($common) -eq '.git'){[IO.Path]::GetDirectoryName($common)}else{$Root}
    $slots=Resolve-CandidatePath $parent '.build/candidate-slots'
    if($Create){
        foreach($path in @($store,(Join-Path $store 'objects'),(Join-Path $store 'manifests'))){[void][IO.Directory]::CreateDirectory($path)}
    }
    return [pscustomobject]@{root=$store;commonGitDirectory=$common;slots=$slots;
        workspace=(Resolve-CandidatePath $parent '.build/build-workspace');
        workspaceBinding=(Resolve-CandidatePath $parent '.build/candidate-workspace.json')}
}
function Get-CandidateWorkspaceDirectory($Store,[ref]$BindingSha256) {
    # One stable compiler workspace for the common Git resource. A migration
    # binding may retain an existing warm directory without relocating caches.
    if(-not [IO.File]::Exists($Store.workspaceBinding)){return $Store.workspace}
    $binding=if($BindingSha256){
        Read-CandidateJson $Store.workspaceBinding -RequireObject -Sha256 $BindingSha256
    }else{Read-CandidateJson $Store.workspaceBinding -RequireObject}
    $properties=$binding.PSObject.Properties
    $version=$properties['schemaVersion']
    $boundGitDirectory=$properties['commonGitDirectory']
    $boundDirectory=$properties['directory']
    if(-not $version -or ($version.Value -isnot [int] -and $version.Value -isnot [long]) -or $version.Value -ne 1 -or
        -not $boundGitDirectory -or $boundGitDirectory.Value -isnot [string] -or $boundGitDirectory.Value -ne $Store.commonGitDirectory -or
        -not $boundDirectory -or $boundDirectory.Value -isnot [string] -or -not [IO.Path]::IsPathRooted($boundDirectory.Value)){
        throw 'Invalid compiler workspace binding.'
    }
    $directory=[IO.Path]::GetFullPath($boundDirectory.Value)
    if($directory -eq $Store.workspace){return Resolve-CandidatePath ([IO.Path]::GetDirectoryName($directory)) ([IO.Path]::GetFileName($directory))}
    $name=[IO.Path]::GetFileName($directory)
    if([IO.Path]::GetDirectoryName($directory) -ne $Store.slots -or $name -notmatch '^[a-f0-9]{16}-[a-z0-9][a-z0-9-]{0,31}$'){throw 'Compiler workspace escaped its fixed output scope.'}
    return Resolve-CandidatePath $Store.slots $name
}
function Get-CandidateExecutionDirectory($Store,[string]$Key) {
    if($Key -eq 'workspace'){return Get-CandidateWorkspaceDirectory $Store}
    # Historical records keep their original paths; they never allocate space.
    if($Key -notmatch '^[a-f0-9]{16}-[a-z0-9][a-z0-9-]{0,31}$'){throw 'Invalid historical compiler directory.'}
    return Resolve-CandidatePath $Store.slots $Key
}
function Get-CandidatePathProjection([string]$Root,$Store,[string]$Key) {
    $bindingSha256=$null
    $directory=if($Key -eq 'workspace'){Get-CandidateWorkspaceDirectory $Store ([ref]$bindingSha256)}else{Get-CandidateExecutionDirectory $Store $Key}
    return [pscustomobject]@{schemaVersion=1;checkoutRoot=$Root;commonGitDirectory=$Store.commonGitDirectory;slot=$Key;
        directory=$directory;bindingSha256=$bindingSha256}
}
function Write-CandidateJson($Value,[string]$Path,[switch]$Immutable) {
    $temp=$Path+'.'+[Guid]::NewGuid().ToString('N')+'.tmp';$backup=$temp+'.bak'
    try {
        $bytes=[Text.UTF8Encoding]::new($false).GetBytes(($Value|ConvertTo-Json -Depth 16 -Compress))
        $stream=[IO.File]::Open($temp,'CreateNew','Write','None')
        try{$stream.Write($bytes,0,$bytes.Length);$stream.Flush($true)}finally{$stream.Dispose()}
        if(-not $Immutable -and [IO.File]::Exists($Path)){[IO.File]::Replace($temp,$Path,$backup)}else{[IO.File]::Move($temp,$Path)}
    } finally {
        foreach($file in @($temp,$backup)){if([IO.File]::Exists($file)){[IO.File]::Delete($file)}}
    }
}
function Read-CandidateJson([string]$Path,[ref]$Sha256,[switch]$RequireObject) {
    $share=if($Sha256){[IO.FileShare]::Read}else{[IO.FileShare]::ReadWrite}
    $stream=[IO.File]::Open($Path,'Open','Read',($share -bor [IO.FileShare]::Delete))
    try{
        if($stream.Length -gt 16MB){throw 'Candidate metadata exceeds its byte budget.'}
        if($Sha256){
            $sha=[Security.Cryptography.SHA256]::Create()
            try{$Sha256.Value=[BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant()}
            finally{$sha.Dispose()}
            $stream.Position=0
        }
        $reader=[IO.StreamReader]::new($stream,[Text.Encoding]::UTF8)
        try{
            $text=$reader.ReadToEnd()
            if($RequireObject -and -not $text.TrimStart().StartsWith('{')){throw 'Expected candidate metadata object.'}
            return $text|ConvertFrom-Json
        }finally{$reader.Dispose()}
    }finally{$stream.Dispose()}
}
function Get-CandidatePaths([string]$Root,[string]$ExtraInputs='',[string]$CommunityTree='') {
    $listing=Invoke-InputGit $Root 'ls-files -z --cached --others --exclude-standard'
    if($listing.code -ne 0){throw 'Cannot enumerate candidate files.'}
    $paths=[Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $windowsPaths=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($extra in @($ExtraInputs.Split(',')|Where-Object {$_})){
        $absolute=Resolve-CandidatePath $Root $extra
        if(-not (Test-CandidateSourcePath $extra)){throw 'Generated candidate inputs must be outside build/output/state directories.'}
        if(-not [IO.File]::Exists($absolute)){throw 'An explicitly declared candidate input must be an existing file.'}
    }
    $localPreset=if([IO.File]::Exists((Join-Path $Root 'CMakeUserPresets.json'))){@('CMakeUserPresets.json')}else{@()}
    foreach($item in @($listing.output.Split([char]0))+@($ExtraInputs.Split(','))+@($localPreset)){
        if(-not $item){continue};$item=$item.Replace('\','/')
        if($CommunityTree -and $item -like 'developer_assets/workshop_widgets/*'){continue}
        if(-not (Test-CandidateSourcePath $item)){
            if($ExtraInputs.Split(',') -contains $item){throw 'Generated candidate inputs must be outside build/output/state directories.'}
            continue
        }
        $null=Resolve-CandidatePath $Root $item
        if($paths.Contains($item)){continue}
        if(-not $windowsPaths.Add($item)){throw 'Candidate contains case-colliding Windows paths.'}
        [void]$paths.Add($item)
    }
    if($paths.Count -gt 16384){throw 'Candidate file budget exceeded.'}
    [string[]]$ordered=@($paths);[Array]::Sort($ordered,[StringComparer]::Ordinal)
    return $ordered
}
function Get-CandidateCompilerTools {
    $resolved=[ordered]@{}
    foreach($name in @('cl.exe','link.exe','clang-cl.exe','clang.exe','clang++.exe','gcc.exe','g++.exe','cc.exe','c++.exe',
        'ninja.exe','nmake.exe','make.exe','MSBuild.exe','rc.exe')){
        $tool=Get-Command $name -CommandType Application -ErrorAction SilentlyContinue|Select-Object -First 1
        $resolved[$name]=if($tool){[pscustomobject]@{path=$tool.Source;sha256=(Get-FileDigest $tool.Source)}}else{$null}
    }
    $pathSensitiveSelectors=[ordered]@{}
    foreach($name in @('CC','CXX','RC','CMAKE_MAKE_PROGRAM')){
        $selector=[Environment]::GetEnvironmentVariable($name,'Process')
        if(-not $selector){continue}
        $tool=Get-Command $selector -CommandType Application -ErrorAction SilentlyContinue|Select-Object -First 1
        if($tool){$resolved['selector:'+ $name]=[pscustomobject]@{path=$tool.Source;sha256=(Get-FileDigest $tool.Source)}}
        else {
            # A wrapper/command with arguments cannot be resolved as one literal
            # executable. Keep PATH sensitivity until its identity is known.
            $pathSensitiveSelectors[$name]=Get-VerificationTextDigest ([string][Environment]::GetEnvironmentVariable('PATH','Process'))
        }
    }
    return [pscustomobject]@{schemaVersion=1;resolved=$resolved;pathSensitiveSelectors=$pathSensitiveSelectors}
}
function Get-CandidateContext($Files,[string]$Configuration,[string]$CheckoutRoot='') {
    $environment=[ordered]@{}
    foreach($name in @('CMAKE_GENERATOR','CMAKE_GENERATOR_PLATFORM','CMAKE_GENERATOR_TOOLSET','PATH','INCLUDE','LIB','LIBPATH',
        'SNOWDESKTOP_STEAMWORKS_SDK_ROOT','SNOWDESKTOP_STEAMWORKS_SDK_PATH','VCToolsInstallDir','WindowsSdkDir','WindowsSDKVersion',
        'CC','CXX','RC','CFLAGS','CXXFLAGS','RCFLAGS','LDFLAGS','CL','_CL_','LINK','_LINK_',
        'CMAKE_GENERATOR_INSTANCE','CMAKE_TOOLCHAIN_FILE','CMAKE_MAKE_PROGRAM','CMAKE_PREFIX_PATH','CMAKE_INCLUDE_PATH','CMAKE_LIBRARY_PATH')){
        $environment[$name]=Get-VerificationTextDigest ([string][Environment]::GetEnvironmentVariable($name,'Process'))
    }
    $tools=[ordered]@{}
    foreach($name in @('cmake.exe','ctest.exe','git.exe')){
        $tool=Get-Command $name -CommandType Application -ErrorAction SilentlyContinue|Select-Object -First 1
        $tools[$name]=if($tool){[pscustomobject]@{path=$tool.Source;sha256=(Get-FileDigest $tool.Source)}}else{$null}
    }
    $runtime=Get-BuildPowerShell
    $tools['powershell']=[pscustomobject]@{path=$runtime;sha256=(Get-FileDigest $runtime)}
    $presets=@($Files|Where-Object {$_.path -in 'CMakePresets.json','CMakeUserPresets.json'}|Select-Object path,state,sha256)
    $binding=[pscustomobject]@{schemaVersion=1;configuration=$Configuration;presets=$presets;environment=$environment;tools=$tools;
        compilerTools=(Get-CandidateCompilerTools)}
    if($CheckoutRoot){Set-Field $binding 'checkoutRoot' ([IO.Path]::GetFullPath($CheckoutRoot).TrimEnd('\','/').ToLowerInvariant())}
    return [pscustomobject]@{digest=(Get-VerificationTextDigest ($binding|ConvertTo-Json -Depth 10 -Compress));binding=$binding;
        externalDependenciesClosed=$false;scope='Observed configuration, tools and build environment; external SDK/package contents are not yet closed.'}
}
function Get-CandidateSourceDigest($Files,[string]$ContextDigest) {
    $text=[Text.StringBuilder]::new();[void]$text.Append("sha256-candidate-source-v1`n").Append($ContextDigest).Append("`n")
    foreach($file in $Files){[void]$text.Append($file.path).Append([char]0).Append($file.state).Append([char]0).Append($file.sha256).Append([char]0).Append($file.bytes).Append("`n")}
    return Get-VerificationTextDigest $text.ToString()
}
function Copy-CandidateContextFields($Observed,[string]$Exclude='') {
    # Live bindings contain ordered dictionaries, stored manifests contain objects.
    $copy=[ordered]@{}
    if($Observed -is [Collections.IDictionary]){
        foreach($name in $Observed.Keys){if($name -ne $Exclude){$copy[$name]=$Observed[$name]}}
    }else{
        foreach($property in $Observed.PSObject.Properties){if($property.Name -ne $Exclude){$copy[$property.Name]=$property.Value}}
    }
    return $copy
}
function Get-CandidateCompilerContextDigest($Context,[switch]$LegacyPowerShellPath) {
    # Configuration and checkout identity remain in the snapshot, but a
    # multi-config compiler tree does not need a new cache for either alone.
    # PATH remains part of the complete snapshot identity. Cache invalidation
    # follows the actual resolved tools; unrelated launcher PATH entries must
    # not discard configuration. Unknown explicit selectors retain PATH above.
    $environment=Copy-CandidateContextFields $Context.binding.environment 'PATH'
    $tools=$Context.binding.tools
    # Normal configure refreshes generated commands with the current launcher.
    # Moving the identical engine alone does not require cmake --fresh.
    if(-not $LegacyPowerShellPath -and $tools){
        $tools=Copy-CandidateContextFields $tools
        if($tools['powershell']){
            $engine=Copy-CandidateContextFields $tools['powershell'] 'path'
            if($engine['sha256'] -is [string] -and $engine['sha256'] -match '^[0-9a-f]{64}\z'){$tools['powershell']=$engine}
        }
    }
    return Get-VerificationTextDigest ([pscustomobject]@{presets=$Context.binding.presets;
        environment=$environment;tools=$tools;compilerTools=(Get-Field $Context.binding 'compilerTools')}|ConvertTo-Json -Depth 10 -Compress)
}
function Add-CommittedWidgets([string]$Root,[string]$Tree,$Opened,[scriptblock]$CheckCancellation) {
    if($Tree -cnotmatch '^[0-9a-f]{40}$'){throw 'Invalid community tree identity.'}
    $list=Invoke-InputGit $Root "ls-tree -rz $Tree"
    if($list.code -ne 0){throw 'Committed community tree unavailable.'}
    $start=[Diagnostics.ProcessStartInfo]::new((Get-Command git.exe).Source,'cat-file --batch')
    $start.WorkingDirectory=$Root;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $start.RedirectStandardInput=$true;$start.RedirectStandardOutput=$true
    $git=[Diagnostics.Process]::Start($start)
    try{
        $output=$git.StandardOutput.BaseStream
        $bytes=0L
        $seen=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach($row in $list.output.Split([char]0)){
            if(-not $row){continue}
            & $CheckCancellation
            if($row -cnotmatch '^100(644|755) blob ([0-9a-f]{40})\t(.+)$'){throw 'Community inputs must be ordinary Git files.'}
            $oid=$Matches[2];$path=Get-CandidateRelativePath ('developer_assets/workshop_widgets/'+$Matches[3])
            if(-not $seen.Add($path) -or $Opened.Count -ge 16384){throw 'Invalid community file set.'}
            $git.StandardInput.Write($oid+"`n");$git.StandardInput.Flush()
            $header=''
            while(($ch=$output.ReadByte()) -ne 10){
                if($ch -lt 0 -or $header.Length -gt 100){throw 'Incomplete Git blob header.'}
                $header+=[char]$ch
            }
            if($header -cnotmatch "^$oid blob ([0-9]+)$"){throw 'Community blob identity mismatch.'}
            $size=[long]$Matches[1];$bytes+=$size
            if($bytes -gt 256MB){throw 'Committed community inputs exceed the in-memory capture limit.'}
            $buffer=[byte[]]::new($size);$offset=0
            while($offset -lt $size){
                $length=$output.Read($buffer,$offset,$size-$offset)
                if(-not $length){throw 'Truncated community blob.'}
                $offset+=$length
            }
            if($output.ReadByte() -ne 10){throw 'Invalid Git blob delimiter.'}
            $Opened.Add([pscustomobject]@{path=$path;stream=[IO.MemoryStream]::new($buffer,$false);ticks=[DateTime]::UtcNow.Ticks.ToString()})
        }
        $git.StandardInput.Close();$git.WaitForExit()
        if($git.ExitCode -ne 0 -or -not $seen.Count){throw 'Committed community inputs unavailable.'}
    }finally{
        if(-not $git.HasExited){$git.StandardInput.Close();$git.StandardOutput.Close()}
        $git.Dispose()
    }
    return $bytes
}
function New-CandidateSnapshot([string]$Root,[string]$TaskId,[long]$RequirementsRevision,[string]$Configuration,[string]$ExtraInputs,[string]$ExpectedDigest,[scriptblock]$CheckCancellation,[string]$CommunityTree='') {
    Assert-EntryExecutionOwner $Root
    $clock=[Diagnostics.Stopwatch]::StartNew();$store=Get-CandidateStore $Root -Create
    $lease=[IO.File]::Open((Join-Path $store.root 'store.lock'),'OpenOrCreate','ReadWrite','None')
    $opened=[Collections.Generic.List[object]]::new();$temporary=@()
    try {
        $paths=@(Get-CandidatePaths $Root $ExtraInputs $CommunityTree);$files=@();$total=0L;$reused=0
        if($CommunityTree){$total=Add-CommittedWidgets $Root $CommunityTree $opened $CheckCancellation}
        if($paths.Count+$opened.Count -gt 16384){throw 'Candidate file budget exceeded.'}
        $buffer=New-Object byte[] 1048576
        foreach($path in $paths){
            & $CheckCancellation
            $absolute=Resolve-CandidatePath $Root $path
            if([IO.Directory]::Exists($absolute)){throw 'Nested repositories/submodules and directory inputs require an explicit snapshot adapter.'}
            if([IO.File]::Exists($absolute)){
                # Keep every present input open at once before reading bytes;
                # deny cooperating/external writes, deletion and replacement.
                $stream=[IO.File]::Open($absolute,'Open','Read',[IO.FileShare]::Read)
                $opened.Add([pscustomobject]@{path=$path;stream=$stream;ticks=[IO.File]::GetLastWriteTimeUtc($absolute).Ticks.ToString()})
                $total+=$stream.Length;if($total -gt 4GB){throw 'Candidate source byte budget exceeded.'}
            }else{$opened.Add([pscustomobject]@{path=$path;stream=$null;ticks=$null})}
        }
        # All present files remain locked through publication. Recheck the
        # name set and endpoint identity; no TTL or heartbeat is a write fence.
        if((@((Get-CandidatePaths $Root $ExtraInputs $CommunityTree)) -join "`n") -cne ($paths -join "`n")){throw 'Candidate file set changed during capture.'}
        if((Get-BuildInputIdentity $Root $CommunityTree).digest -ne $ExpectedDigest){throw 'Candidate inputs changed before capture acquired its file handles.'}
        foreach($entry in $opened){
            & $CheckCancellation
            if(-not $entry.stream){$files+=@([pscustomobject]@{path=$entry.path;state='deleted';sha256=$null;bytes=0L;lastWriteTicks=$null});continue}
            $sha=[Security.Cryptography.SHA256]::Create()
            try{$digest=[BitConverter]::ToString($sha.ComputeHash($entry.stream)).Replace('-','').ToLowerInvariant()}finally{$sha.Dispose()}
            $object=Resolve-CandidatePath $store.root ('objects/'+$digest)
            if([IO.File]::Exists($object)){
                if((Get-FileDigest $object) -ne $digest){throw 'Candidate content object is corrupt; preserve it for investigation.'};$reused++
            }else{
                $temp=$object+'.'+[Guid]::NewGuid().ToString('N')+'.tmp';$temporary+=@($temp)
                $destination=[IO.File]::Open($temp,'CreateNew','Write','None')
                try{
                    $entry.stream.Position=0
                    while(($count=$entry.stream.Read($buffer,0,$buffer.Length)) -gt 0){& $CheckCancellation;$destination.Write($buffer,0,$count)}
                    $destination.Flush($true)
                }finally{$destination.Dispose()}
                [IO.File]::Move($temp,$object)
            }
            $files+=@([pscustomobject]@{path=$entry.path;state='present';sha256=$digest;bytes=$entry.stream.Length;lastWriteTicks=$entry.ticks})
        }
        if((@((Get-CandidatePaths $Root $ExtraInputs $CommunityTree)) -join "`n") -cne ($paths -join "`n") -or (Get-BuildInputIdentity $Root $CommunityTree).digest -ne $ExpectedDigest){throw 'Candidate inputs changed before publication.'}
        & $CheckCancellation
        $context=Get-CandidateContext $files $Configuration $Root;$id=[Guid]::NewGuid().ToString('N')
        $head=Invoke-InputGit $Root 'rev-parse --verify HEAD'
        $manifest=[pscustomobject]@{schemaVersion=1;id=$id;sourceRoot=$Root;commonGitDirectory=$store.commonGitDirectory;task=$TaskId;requirementsRevision=$RequirementsRevision;
            capturedUtc=[DateTime]::UtcNow.ToString('o');head=$(if($head.code -eq 0){$head.output.Trim()}else{$null});buildInputDigest=$ExpectedDigest;
            sourceDigest=(Get-CandidateSourceDigest $files $context.digest);context=$context;extraInputs=$ExtraInputs;communityTree=$CommunityTree;files=$files;captureComplete=$true;
            executionReady=$false;boundary='Registered writers are fenced by the output lease; open file handles deny writes/replacement during capture. No arbitrary-filesystem-editor or external SDK closure claim.'}
        $manifestPath=Resolve-CandidatePath $store.root ('manifests/'+$id+'.json')
        # Publish checksum first, manifest last. Readers enumerate only complete
        # JSON manifests. Unique temporary/orphan checksum files are not results.
        $json=$manifest|ConvertTo-Json -Depth 16 -Compress
        $manifestDigest=Get-VerificationTextDigest $json
        [IO.File]::WriteAllText($manifestPath+'.sha256',$manifestDigest,[Text.UTF8Encoding]::new($false))
        Write-CandidateJson $manifest $manifestPath -Immutable
        return [pscustomobject]@{schemaVersion=1;id=$id;manifest=$manifestPath;manifestDigest=$manifestDigest;sourceDigest=$manifest.sourceDigest;
            sourceRoot=$Root;fileCount=$files.Count;presentFiles=@($files|Where-Object state -eq 'present').Count;deletedFiles=@($files|Where-Object state -eq 'deleted').Count;
            bytes=$total;objectsReused=$reused;captureSeconds=$clock.Elapsed.TotalSeconds;snapshotReady=$true;executionReady=$false;externalDependenciesClosed=$false}
    } finally {
        foreach($entry in $opened){if($entry.stream){$entry.stream.Dispose()}}
        foreach($temp in $temporary){if([IO.File]::Exists($temp)){[IO.File]::Delete($temp)}}
        $lease.Dispose()
    }
}
function Read-CandidateManifest([string]$Root,[string]$Id,[switch]$VerifyObjects,$StoreContext=$null) {
    if($Id -notmatch '^[a-f0-9]{32}$'){throw 'Candidate snapshot ID is required.'}
    $store=if($StoreContext){$StoreContext}else{Get-CandidateStore $Root}
    $path=Resolve-CandidatePath $store.root ('manifests/'+$Id+'.json')
    $expected=[IO.File]::ReadAllText($path+'.sha256').Trim()
    if($expected -notmatch '^[a-f0-9]{64}$' -or (Get-FileDigest $path) -cne $expected){throw 'Candidate manifest integrity check failed.'}
    $manifest=Read-CandidateJson $path
    if($manifest.schemaVersion -ne 1 -or $manifest.id -ne $Id -or -not $manifest.captureComplete -or $manifest.commonGitDirectory -ne $store.commonGitDirectory -or
        @($manifest.files).Count -gt 16384 -or (Get-CandidateSourceDigest $manifest.files $manifest.context.digest) -ne $manifest.sourceDigest){throw 'Invalid candidate manifest identity.'}
    $seen=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach($file in $manifest.files){
        # Metadata requires a valid relative name, not filesystem access to an
        # unrelated hypothetical validation/source directory. Every real file
        # access still resolves its actual path and checks reparse ancestors.
        $null=Get-CandidateRelativePath $file.path
        if(-not (Test-CandidateSourcePath $file.path) -or -not $seen.Add($file.path) -or $file.state -notin 'present','deleted'){throw 'Invalid candidate file identity.'}
        if($file.state -eq 'present'){
            if($file.sha256 -notmatch '^[a-f0-9]{64}$' -or $file.bytes -lt 0 -or $file.lastWriteTicks -notmatch '^[0-9]{1,19}$'){throw 'Invalid candidate object identity.'}
            if($VerifyObjects){
                $object=Resolve-CandidatePath $store.root ('objects/'+$file.sha256)
                if((Get-Item -LiteralPath $object).Length -ne $file.bytes -or (Get-FileDigest $object) -ne $file.sha256){throw 'Candidate content object integrity check failed.'}
            }
        }
    }
    return [pscustomobject]@{manifest=$manifest;path=$path;digest=$expected;store=$store}
}
function Enter-CandidateSlot($Snapshot,[string]$Name) {
    if($Name -notmatch '^[a-z0-9][a-z0-9-]{0,31}$'){throw 'Invalid candidate slot name.'}
    # The legacy Name argument is accepted for captured callers only. It no
    # longer selects or creates a compiler directory.
    $key='workspace'
    $directory=Get-CandidateWorkspaceDirectory $Snapshot.store
    [void][IO.Directory]::CreateDirectory($directory)
    try{$lease=[IO.File]::Open((Join-Path $directory 'slot.lock'),'OpenOrCreate','ReadWrite','None')}
    catch [IO.IOException]{throw 'Candidate slot is busy; existing materialization/executor retains its files.'}
    return [pscustomobject]@{key=$key;directory=$directory;source=(Join-Path $directory 'source');output=(Join-Path $directory 'output');state=(Join-Path $directory 'materialization.json');lease=$lease}
}
function Get-CandidateContextMismatch($Expected,$Observed) {
    $changed=@()
    $expectedEnvironment=$Expected.binding.environment
    foreach($name in $Observed.binding.environment.Keys){
        $before=if($expectedEnvironment -is [Collections.IDictionary]){$expectedEnvironment[$name]}else{Get-Field $expectedEnvironment $name}
        if($before -ne $Observed.binding.environment[$name]){$changed+=@($name)}
    }
    foreach($name in @('tools','compilerTools','presets','configuration','checkoutRoot')){
        $before=Get-Field $Expected.binding $name
        $after=Get-Field $Observed.binding $name
        if((ConvertTo-Json -InputObject $before -Depth 12 -Compress) -cne (ConvertTo-Json -InputObject $after -Depth 12 -Compress)){$changed+=@($name)}
    }
    $detail=if($changed.Count){' Changed fields: '+($changed -join ', ')+'.'}else{''}
    return ('Candidate observed tools/environment changed; capture a new context.'+$detail)
}
function Get-CandidateConfigurationReset([string]$ResetPath,$CompilerContext,$PreviousContext,$Previous,[string]$Archive='') {
    $unchanged=$PreviousContext -and (Get-CandidateCompilerContextDigest $PreviousContext) -eq $CompilerContext
    $fresh=[pscustomobject]@{schemaVersion=1;compilerContextDigest=$CompilerContext;configured=@()}
    if(-not $unchanged -and -not $Archive){return $fresh}
    if(-not [IO.File]::Exists($ResetPath)){
        if($unchanged){return}
        return $fresh
    }
    $reset=$null
    try{$reset=Read-CandidateJson $ResetPath -RequireObject}catch{if(-not $Archive){throw}}
    $digest=Get-Field $reset 'compilerContextDigest' ''
    $valid=(Get-Field $reset 'schemaVersion' 0) -eq 1 -and $digest -is [string]
    if($valid -and $digest -eq $CompilerContext){
        if($unchanged){return}
        return $fresh
    }
    # Migrate only a marker bound to the verified old snapshot. Keep
    # configured keys exactly as recorded, including pending resets.
    if($valid -and $unchanged -and $digest -eq (Get-Field $Previous 'compilerContextDigest') -and
        $digest -eq (Get-CandidateCompilerContextDigest $PreviousContext -LegacyPowerShellPath)){
        $reset.compilerContextDigest=$CompilerContext
        return $reset
    }
    if(-not $Archive){throw 'Compiler configuration reset identity changed.'}
    [IO.File]::Copy($ResetPath,(Resolve-CandidatePath $Archive 'configuration-reset.json'),$false)
    return $fresh
}
function Write-CandidateConfigurationReset([string]$ResetPath,$Reset) {
    if(-not $Reset){return}
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($ResetPath))
    Write-CandidateJson $Reset $ResetPath
}
function Set-CandidateSlotSource($Snapshot,$Lease) {
    if(-not $Lease.lease -or -not $Lease.lease.CanWrite){throw 'A live candidate slot lease is required.'}
    $manifest=$Snapshot.manifest
    $actual=Get-CandidateContext $manifest.files $manifest.context.binding.configuration $(if(Get-Field $manifest.context.binding 'checkoutRoot'){$manifest.sourceRoot}else{''})
    if($actual.digest -ne $manifest.context.digest){throw (Get-CandidateContextMismatch $manifest.context $actual)}
    $old=if([IO.File]::Exists($Lease.state)){Read-CandidateJson $Lease.state}else{$null}
    if($old -and ($old.source -ne $Lease.source -or $old.output -ne $Lease.output)){throw 'Compiler workspace provenance changed.'}
    [void][IO.Directory]::CreateDirectory($Lease.source);[void][IO.Directory]::CreateDirectory($Lease.output)
    $compilerContext=Get-CandidateCompilerContextDigest $manifest.context
    $resetPath=Resolve-CandidatePath $Lease.output 'collaboration/configuration-reset.json'
    $reset=$null
    $previous=@{}
    if($old){
        $oldSnapshot=Read-CandidateManifest $manifest.sourceRoot $old.snapshot -VerifyObjects -StoreContext $Snapshot.store
        if($old.manifestDigest -ne $oldSnapshot.digest){throw 'Candidate slot provenance changed.'}
        $reset=Get-CandidateConfigurationReset $resetPath $compilerContext $oldSnapshot.manifest.context $old
        foreach($file in $oldSnapshot.manifest.files){$previous[$file.path]=$file}
    }
    $next=@{};foreach($file in $manifest.files){$next[$file.path]=$file}
    $copied=0;$kept=0;$removed=0;$changedHeaders=@()
    # Validate every old managed input before any mutation. Never clean the
    # output tree or overwrite an unrecorded/manual change in a stable slot.
    foreach($file in $previous.Values){
        $path=Resolve-CandidatePath $Lease.source $file.path
        if($file.state -eq 'present' -and (-not [IO.File]::Exists($path) -or (Get-FileDigest $path) -ne $file.sha256)){throw 'Candidate slot source was modified outside its lease.'}
        if($file.state -eq 'deleted' -and (Test-Path -LiteralPath $path)){throw 'Candidate slot deleted input was recreated outside its lease.'}
    }
    foreach($file in $manifest.files){
        $path=Resolve-CandidatePath $Lease.source $file.path
        if(-not $previous.ContainsKey($file.path) -and (Test-Path -LiteralPath $path)){throw 'Candidate slot has an unmanaged input collision.'}
    }
    foreach($file in $previous.Values){
        if($file.state -eq 'present' -and (-not $next.ContainsKey($file.path) -or $next[$file.path].state -eq 'deleted')){
            $path=Resolve-CandidatePath $Lease.source $file.path
            [IO.File]::Delete($path);$removed++
            if($file.path -match '\.(h|hpp|inl)$'){$changedHeaders+=$file.path}
        }
    }
    foreach($file in $manifest.files){
        if($file.state -ne 'present'){continue}
        $path=Resolve-CandidatePath $Lease.source $file.path
        if($previous.ContainsKey($file.path) -and $previous[$file.path].state -eq 'present' -and $previous[$file.path].sha256 -eq $file.sha256){$kept++;continue}
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        $object=Resolve-CandidatePath $Snapshot.store.root ('objects/'+$file.sha256)
        [IO.File]::Copy($object,$path,$true)
        if((Get-FileDigest $path) -ne $file.sha256){throw 'Candidate copied content failed integrity verification.'}
        # A newer candidate may have been edited while its predecessor was
        # compiling. Its captured timestamp can predate that predecessor's
        # objects. Mark changed bytes as materialized now so timestamp-based
        # generators rebuild them; unchanged managed inputs keep their times.
        [IO.File]::SetLastWriteTimeUtc($path,[DateTime]::UtcNow);$copied++
        if($file.path -match '\.(h|hpp|inl)$'){$changedHeaders+=$file.path}
    }
    Write-CandidateConfigurationReset $resetPath $reset
    $record=[pscustomobject]@{schemaVersion=1;slot=$Lease.key;snapshot=$manifest.id;manifestDigest=$Snapshot.digest;contextDigest=$manifest.context.digest;compilerContextDigest=$compilerContext;
        sourceDigest=$manifest.sourceDigest;source=$Lease.source;output=$Lease.output;files=$manifest.files;materializedUtc=[DateTime]::UtcNow.ToString('o')}
    Write-CandidateJson $record $Lease.state
    return [pscustomobject]@{snapshot=$manifest.id;slot=$Lease.key;source=$Lease.source;output=$Lease.output;sourceDigest=$manifest.sourceDigest;
        copied=$copied;kept=$kept;removed=$removed;executionReady=$false;externalDependenciesClosed=$false;
        previousSnapshot=(Get-Field $old 'snapshot');configurationResetWritten=($null -ne $reset);
        compilerContextChanged=($old -and (Get-CandidateCompilerContextDigest $oldSnapshot.manifest.context) -ne $compilerContext);
        changedHeaders=@($changedHeaders|Select-Object -First 32);changedHeaderCount=$changedHeaders.Count;
        observation='Prepared cache only. The CLI releases its slot lease on return; an executor must retain a lease and revalidate the source before use.'}
}

if($MyInvocation.InvocationName -eq '.'){return}
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
. (Join-Path $PSScriptRoot 'build_entry.ps1')
. (Join-Path $PSScriptRoot 'build_protocol.ps1')
. (Join-Path $PSScriptRoot 'build_inputs.ps1')
try {
    if($CandidateCommand -eq 'paths'){
        Get-CandidatePathProjection $root (Get-CandidateStore $root) $ExecutionSlot|ConvertTo-Json -Depth 4
        exit 0
    }
    if($CandidateCommand -eq 'artifact'){
        . (Join-Path $PSScriptRoot 'build_candidate_artifacts.ps1')
        $artifact=Read-CandidateArtifact $root $CandidateArtifact -VerifyFiles
        $artifact.manifest|ConvertTo-Json -Depth 16;exit 0
    }
    $snapshotRecord=Read-CandidateManifest $root $CandidateSnapshot -VerifyObjects
    if($CandidateCommand -eq 'inspect'){$snapshotRecord.manifest|ConvertTo-Json -Depth 16;exit 0}
    $state=Read-EntryJson (Join-Path $root '.build/collaboration/state.json')
    if(-not $CandidateTask -or -not $state -or @((Get-Field (Get-Field $state 'taskLedger') 'tasks' @())|Where-Object {$_.id -eq $CandidateTask -and -not $_.closedUtc}).Count -ne 1){throw 'Materialization requires an active registered Task.'}
    $slotLease=Enter-CandidateSlot $snapshotRecord $CandidateSlotName
    try{
        if($CandidateCommand -eq 'repair'){
            . (Join-Path $PSScriptRoot 'build_candidate_recovery.ps1')
            Repair-CandidateWorkspace $snapshotRecord $slotLease|ConvertTo-Json -Depth 8
        }else{Set-CandidateSlotSource $snapshotRecord $slotLease|ConvertTo-Json -Depth 8}
    }finally{$slotLease.lease.Dispose()}
    exit 0
}catch{[Console]::Error.WriteLine($_.Exception.Message);exit 2}
