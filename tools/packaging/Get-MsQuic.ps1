[CmdletBinding()]
param([string]$Archive, [string]$WorkDirectory)

$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$directory = if ($WorkDirectory) { $WorkDirectory } else { Join-Path $project 'out/quic-sdk' }
$version = '2.6.4'
$digest = '370BAF73845AC516A7ACB53394EBF889CA947F7826A0E74F8F8C332B3627ADB5'
$package = "microsoft.native.quic.msquic.openssl.$version.nupkg"
New-Item -ItemType Directory -Force -Path $directory | Out-Null
if (-not $Archive) {
    $Archive = Join-Path $directory "msquic-openssl-$version.nupkg"
    if (-not (Test-Path -LiteralPath $Archive -PathType Leaf)) {
        $url = "https://api.nuget.org/v3-flatcontainer/microsoft.native.quic.msquic.openssl/$version/$package"
        $incoming = "$Archive.download"
        Invoke-WebRequest -Uri $url -OutFile $incoming -TimeoutSec 45 -UseBasicParsing
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $incoming).Hash -ne $digest) {
            throw 'The downloaded MsQuic package has a different SHA-256.'
        }
        Move-Item -LiteralPath $incoming -Destination $Archive
    }
}
$Archive = (Resolve-Path -LiteralPath $Archive).Path
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $Archive).Hash -ne $digest) {
    throw 'MsQuic package SHA-256 does not match the pinned release.'
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($Archive)
$out = Join-Path $directory 'native'
try {
    $files = @(
        'build/native/include/msquic.h',
        'build/native/include/msquic_winuser.h',
        'build/native/lib/x64/msquic.lib',
        'build/native/bin/x64/msquic.dll',
        'LICENSE',
        'THIRD-PARTY-NOTICES'
    )
    foreach ($file in $files) {
        $entry = $zip.GetEntry($file)
        if (-not $entry) { throw "MsQuic package is missing $file" }
        $target = Join-Path $out $file
        New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)
    }
} finally {
    $zip.Dispose()
}
Write-Output $out