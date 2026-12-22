#requires -Version 7.2
using namespace System.IO
using namespace System.IO.Compression
using namespace System.Security.Cryptography

# CheckOnly and Verify never open the private key. Packaging never publishes.
[CmdletBinding(DefaultParameterSetName = 'Check')]
param(
    [string]$Exe = "$PSScriptRoot/../build/release/Release/MdReader.exe",
    [Parameter(ParameterSetName = 'Check')][switch]$CheckOnly,
    [Parameter(Mandatory, ParameterSetName = 'Verify')][string]$Verify,
    [Parameter(Mandatory, ParameterSetName = 'Package')][string]$Notes,
    [Parameter(ParameterSetName = 'Package')][string]$OutputDirectory,
    [switch]$RequireAuthenticode
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'Use PowerShell 7.2+ on Windows.' }
$root = Split-Path -Parent $PSScriptRoot
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$algorithm = [HashAlgorithmName]::SHA256
$format = [DSASignatureFormat]::IeeeP1363FixedFieldConcatenation
$versionHeader = [File]::ReadAllText("$root/res/version.h")
if ($versionHeader -cnotmatch '(?m)^#define MDREADER_VERSION L"([0-9]+\.[0-9]+\.[0-9]+)"\r?$') {
    throw 'Missing MDREADER_VERSION in res/version.h.'
}
$version = $Matches[1]
if (([version]$version).ToString() -cne $version) { throw 'Use a canonical three-part version.' }
if ($env:GITHUB_REF_TYPE -eq 'tag' -and $env:GITHUB_REF_NAME -cne "v$version") {
    throw "Git tag must be v$version."
}
$keyHeader = [File]::ReadAllText("$root/res/update-key.h")
if ($keyHeader -cnotmatch '(?m)^#define MDREADER_UPDATE_KEY "(4543533120000000[a-f0-9]{128})"\r?$') {
    throw 'Expected a P-256 public key in res/update-key.h.'
}
$publicBlob = [Convert]::FromHexString($Matches[1])

function Assert-ReleaseBinary([string]$Path, [FileStream]$Stream) {
    if ($Stream.Length -gt 2.1MB) { throw 'Executable exceeds the 2.1 MiB release budget.' }
    $reader = [Reflection.PortableExecutable.PEReader]::new(
        $Stream, [Reflection.PortableExecutable.PEStreamOptions]::LeaveOpen)
    try {
        $headers = $reader.PEHeaders
        if ($headers.CoffHeader.Machine -ne 'Amd64' -or $headers.PEHeader.Subsystem -ne 'WindowsGui' -or
            $headers.IsDll) { throw 'Expected a Windows x64 GUI executable.' }
    } finally { $reader.Dispose() }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    if ($info.IsPrivateBuild -or $info.IsDebug -or $info.IsPreRelease) {
        throw 'Test, benchmark, debug and prerelease builds cannot be packaged.'
    }
    if ($info.ProductName -cne 'MdReader' -or $info.OriginalFilename -cne 'MdReader.exe' -or
        $info.FileVersion -cne "$version.0" -or $info.ProductVersion -cne "$version.0" -or
        $info.FileVersionRaw.ToString() -cne "$version.0" -or
        $info.ProductVersionRaw.ToString() -cne "$version.0") {
        throw "Expected MdReader.exe version $version.0. Check version.h and rebuild."
    }
    $assembly = [xml][File]::ReadAllText("$root/res/mdreader.manifest")
    if ($assembly.assembly.assemblyIdentity.version -cne "$version.0") {
        throw 'Update the assembly version in res/mdreader.manifest.'
    }
    if ($RequireAuthenticode -or $headers.PEHeader.CertificateTableDirectory.Size -gt 0) {
        $auth = Get-AuthenticodeSignature -LiteralPath $Path
        if ($auth.Status -ne 'Valid') { throw "Authenticode verification failed ($($auth.Status))." }
        Write-Host "Windows publisher $($auth.SignerCertificate.Subject)"
    } else {
        Write-Host 'No embedded Windows publisher signature.'
    }
}

function New-ManifestPayload([string]$Summary) {
    if ([string]::IsNullOrWhiteSpace($Summary) -or $Summary.Length -gt 80 -or
        $Summary -match '[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]') {
        throw 'Use one short plain-text line of at most 80 characters.'
    }
    return "MdReader-win64-v1`n$version`n$size`n$hash`n$Summary`n"
}

function Assert-Manifest([byte[]]$Bytes) {
    if ($Bytes.Length -gt 4096) { throw 'Oversized update manifest.' }
    $lines = $utf8.GetString($Bytes).Split("`n")
    if ($lines.Count -ne 7 -or $lines[6] -cne '' -or $lines[5] -cnotmatch '^[a-f0-9]{128}$') {
        throw 'Expected six LF-terminated UTF-8 lines.'
    }
    $body = New-ManifestPayload $lines[4]
    if (-not $utf8.GetString($Bytes).Equals("$body$($lines[5])`n", [StringComparison]::Ordinal)) {
        throw 'Update metadata does not match this executable.'
    }
    $payload = $utf8.GetBytes($body)
    $publicKey = [CngKey]::Import($publicBlob, [CngKeyBlobFormat]::EccPublicBlob)
    try {
        $verifier = [ECDsaCng]::new($publicKey)
        try {
            if (-not $verifier.VerifyData($payload, [Convert]::FromHexString($lines[5]), $algorithm, $format)) {
                throw 'Invalid update signature. Check the release key and manifest.'
            }
        } finally { $verifier.Dispose() }
    } finally { $publicKey.Dispose() }
}

function New-ReleaseManifest {
    $payload = New-ManifestPayload $Notes
    $key = [CngKey]::Open('MdReader.Release.v1', [CngProvider]::MicrosoftSoftwareKeyStorageProvider)
    try {
        if ($key.IsMachineKey -or $key.ExportPolicy -ne [CngExportPolicies]::None -or
            $key.Algorithm.Algorithm -cne 'ECDSA_P256' -or
            [Convert]::ToHexString($key.Export([CngKeyBlobFormat]::EccPublicBlob)) -cne [Convert]::ToHexString($publicBlob)) {
            throw 'Expected the matching non-exportable CurrentUser release key.'
        }
        $signer = [ECDsaCng]::new($key)
        try {
            $signature = $signer.SignData($utf8.GetBytes($payload), $algorithm, $format)
        } finally { $signer.Dispose() }
    } finally { $key.Dispose() }
    $hex = [Convert]::ToHexString($signature).ToLowerInvariant()
    return ,$utf8.GetBytes("$payload$hex`n")
}

$source = (Resolve-Path -LiteralPath $Exe).ProviderPath
$file = [File]::OpenRead($source)
try {
    Assert-ReleaseBinary $source $file
    $size = $file.Length
    $file.Position = 0
    $hash = [Convert]::ToHexString([SHA256]::HashData($file)).ToLowerInvariant()
    Write-Host "MdReader $version ($size bytes) SHA-256 $hash"
    if ($PSCmdlet.ParameterSetName -eq 'Check') { return }
    if ($PSCmdlet.ParameterSetName -eq 'Verify') {
        $manifest = Get-Item -LiteralPath $Verify
        if ($manifest.Length -gt 4096) { throw 'Oversized update manifest.' }
        Assert-Manifest ([File]::ReadAllBytes($manifest.FullName))
        Write-Host 'Update signature and file identity verified.'
        return
    }
    if (-not $OutputDirectory) { $OutputDirectory = "$root/dist/v$version" }
    $out = [Path]::GetFullPath($OutputDirectory, $PWD.ProviderPath)
    if (Test-Path -LiteralPath $out) { throw "Use a new output directory. Already exists: $out" }
    $manifestBytes = New-ReleaseManifest
    Assert-Manifest $manifestBytes
    $stage = "$out.partial-$([guid]::NewGuid().ToString('N'))"
    [void][Directory]::CreateDirectory($stage)
    [File]::Copy($source, "$stage/MdReader.exe")
    [File]::WriteAllBytes("$stage/update.txt", $manifestBytes)
    $archive = [ZipFile]::Open("$stage/MdReader-win64.zip", [ZipArchiveMode]::Create)
    try {
        foreach ($entry in @("$stage/MdReader.exe", "$root/LICENSE", "$root/docs/LICENSE-md4c.txt",
                             "$root/docs/PRIVACY.md", "$root/docs/QUICKSTART.md")) {
            [void][ZipFileExtensions]::CreateEntryFromFile($archive, $entry, "MdReader/$([Path]::GetFileName($entry))")
        }
    } finally { $archive.Dispose() }
    [Directory]::Move($stage, $out)
    Write-Host "Local release ready in $out"
} finally { $file.Dispose() }
