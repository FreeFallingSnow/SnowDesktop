Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'deployment_payload.psm1')

$timestampServer = 'http://time.certum.pl'

function Get-SnowDesktopSigningSetting([string]$Name) {
    $value = [Environment]::GetEnvironmentVariable($Name, 'Process')
    if ($null -eq $value) {
        $value = [Environment]::GetEnvironmentVariable($Name, 'User')
    }
    return $value
}

function Get-SnowDesktopPayloadSigner {
    if ((Get-SnowDesktopSigningSetting 'SNOWDESKTOP_SIGNING_ENABLED') -ne '1') {
        return
    }
    $configuredThumbprint = [string](Get-SnowDesktopSigningSetting 'SNOWDESKTOP_SIGNING_THUMBPRINT')
    $thumbprint = ($configuredThumbprint -replace '\s', '').ToUpperInvariant()
    if ($thumbprint -notmatch '^[0-9A-F]{40}$') {
        throw 'SNOWDESKTOP_SIGNING_THUMBPRINT must be a 40-digit SHA-1 certificate thumbprint.'
    }
    $certificate = Get-ChildItem -Path 'Cert:\CurrentUser\My' -CodeSigningCert |
        Where-Object Thumbprint -EQ $thumbprint
    if (-not $certificate -or -not $certificate.HasPrivateKey) {
        throw "Code signing certificate $thumbprint with a private key is unavailable in Cert:\CurrentUser\My. Connect the Certum token or sign in to SimplySign Desktop."
    }
    $now = Get-Date
    if ($now -lt $certificate.NotBefore -or $now -ge $certificate.NotAfter) {
        throw "Code signing certificate $thumbprint is outside its validity period."
    }

    [pscustomobject]@{
        Thumbprint = $thumbprint
        SignTool = Find-SnowDesktopWindowsSdkTool -Name 'signtool.exe'
    }
}

function Get-SnowDesktopSigningStatus {
    $enabled = (Get-SnowDesktopSigningSetting 'SNOWDESKTOP_SIGNING_ENABLED') -eq '1'
    $state = 'Payload signing is disabled.'
    try {
        $signer = Get-SnowDesktopPayloadSigner
        if ($signer) {
            $state = 'Configured certificate is visible with a private key. A signing operation is required to verify key access.'
        }
    }
    catch {
        $state = $_.Exception.Message
    }

    [pscustomobject]@{
        SignTool = Find-SnowDesktopWindowsSdkTool -Name 'signtool.exe'
        MakeAppx = Find-SnowDesktopWindowsSdkTool -Name 'makeappx.exe'
        MakePri = Find-SnowDesktopWindowsSdkTool -Name 'makepri.exe'
        ManifestTool = Find-SnowDesktopWindowsSdkTool -Name 'mt.exe'
        TimestampServer = $timestampServer
        Enabled = $enabled
        CertificateState = $state
        Certificates = @(Get-ChildItem -Path 'Cert:\CurrentUser\My' -CodeSigningCert |
            Select-Object Subject, Issuer, Thumbprint, HasPrivateKey, NotAfter)
    }
}

function Protect-SnowDesktopPackageExecutables {
    param(
        [Parameter(Mandatory = $true)]$Signer,
        [Parameter(Mandatory = $true)][string[]]$Paths
    )

    foreach ($file in (Get-Item -LiteralPath $Paths -ErrorAction Stop)) {
        if ($file.PSIsContainer -or $file.Extension -notin @('.exe', '.dll') -or
            ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Expected a staged EXE or DLL: $($file.FullName)"
        }
    }
    & $Signer.SignTool sign /s My /sha1 $Signer.Thumbprint /fd SHA256 `
        /tr $timestampServer /td SHA256 @Paths | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "SignTool payload signing failed (exit $LASTEXITCODE)."
    }
    & $Signer.SignTool verify /pa /all /tw @Paths | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "SignTool payload verification failed (exit $LASTEXITCODE)."
    }
    foreach ($path in $Paths) {
        $signature = Get-AuthenticodeSignature -LiteralPath $path
        if ($signature.Status -ne 'Valid' -or
            $signature.SignatureType -ne 'Authenticode' -or
            $signature.SignerCertificate.Thumbprint -ne $Signer.Thumbprint -or
            -not $signature.TimeStamperCertificate) {
            throw "Expected a valid timestamped signature from $($Signer.Thumbprint): $path"
        }
    }
}

Export-ModuleMember -Function Get-SnowDesktopPayloadSigner, Get-SnowDesktopSigningStatus, Protect-SnowDesktopPackageExecutables
