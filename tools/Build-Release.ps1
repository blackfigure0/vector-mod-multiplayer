[CmdletBinding()]
param(
    [string]$Workspace,
    [string]$Assets,
    [string]$QuicArchive,
    [Parameter(Mandatory)][string]$MasterUrl,
    [string]$Game,
    [string]$CMake = 'cmake',
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
if (-not $Workspace) {
    $parent = Split-Path $project
    $Workspace = if (Test-Path -LiteralPath (Join-Path $parent 'vector-mod-platform/CMakeLists.txt')) {
        $parent
    } else {
        Split-Path $parent
    }
}
$workspacePath = (Resolve-Path -LiteralPath $Workspace).Path
$platform = Join-Path $workspacePath 'vector-mod-platform'
$appearance = Join-Path $workspacePath 'vector-mod-appearance'
$mods = @('vector-mod-controls', 'vector-mod-appearance', 'vector-mod-tweaks')
foreach ($repo in @('vector-mod-platform') + $mods) {
    if (-not (Test-Path -LiteralPath (Join-Path $workspacePath "$repo/CMakeLists.txt") -PathType Leaf)) {
        throw "Could not find $repo in $workspacePath. Pass the directory with the C++ repositories as -Workspace."
    }
}
$cmakePath = (Get-Command $CMake -CommandType Application).Source
$ctest = Join-Path (Split-Path $cmakePath) 'ctest.exe'
$preset = $Configuration.ToLowerInvariant()
$sdk = Join-Path $project "out/release-sdk-$Configuration"
$vmod = Join-Path $sdk 'bin/vmod.exe'
$sdkConfig = Join-Path $sdk 'lib/cmake/vmod'
$preview = Join-Path $appearance 'resources/preview.bin'

function Invoke-Native([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$program failed with exit code $LASTEXITCODE" }
}

function Build-Win32([string]$repo, [string[]]$options) {
    Push-Location -LiteralPath $repo
    try {
        Invoke-Native $cmakePath (@('--preset', 'windows-x86', '-DVECTOR_PERSONAL_DEBUG=OFF') + $options)
        Invoke-Native $cmakePath @('--build', '--preset', $preset, '--parallel', '2')
        Invoke-Native $ctest @('--preset', $preset)
    } finally {
        Pop-Location
    }
}

if (Test-Path -LiteralPath $preview) {
    throw 'Build from a clean Appearance tree without a generated preview.'
}

Build-Win32 $platform @()
Invoke-Native $cmakePath @('--install', (Join-Path $platform 'out/windows-x86'), '--config', $Configuration,
    '--prefix', $sdk)
foreach ($name in $mods) {
    $options = @("-Dvmod_DIR=$sdkConfig")
    if ($name -eq 'vector-mod-appearance') {
        $gamePath = if ($Game) { (Resolve-Path -LiteralPath $Game).Path }
        $options += "-DAPPEARANCE_TEST_GAME=$gamePath"
    }
    Build-Win32 (Join-Path $workspacePath $name) $options
}

$packageArguments = @{ Sdk = $sdk; CMake = $cmakePath; CTest = $ctest; MasterUrl = $MasterUrl; Configuration = $Configuration }
if ($Assets) { $packageArguments.Assets = (Resolve-Path -LiteralPath $Assets).Path }
if ($QuicArchive) { $packageArguments.QuicArchive = (Resolve-Path -LiteralPath $QuicArchive).Path }
& (Join-Path $PSScriptRoot 'Build-Package.ps1') @packageArguments

$version = (Get-Content -Raw -LiteralPath (Join-Path $project 'mod.json') | ConvertFrom-Json).version
$timestamp = (Get-Date).ToUniversalTime().ToString('yyyyMMdd-HHmmssfff')
$bundle = Join-Path $project "dist/VectorMod-$Configuration-$timestamp"
$packageDir = Join-Path $bundle 'packages'
$profileDir = Join-Path $bundle 'data'
New-Item -ItemType Directory -Path $bundle, $packageDir | Out-Null
Copy-Item -LiteralPath (Join-Path $sdk 'bin') -Destination $bundle -Recurse
Copy-Item -LiteralPath (Join-Path $sdk 'share/vmod/licenses') -Destination $bundle -Recurse
Copy-Item -LiteralPath "$appearance/out/windows-x86/$Configuration/appearance-prepare-preview.exe" -Destination "$bundle/bin"
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Start-Mod.cmd') -Destination $bundle
Copy-Item -LiteralPath (Join-Path $project "dist/vector.multiplayer-$version-$Configuration.vmod") -Destination $packageDir
foreach ($name in $mods) {
    $repo = Join-Path $workspacePath $name
    $id = (Get-Content -Raw -LiteralPath (Join-Path $repo 'mod.json') | ConvertFrom-Json).id
    Invoke-Native $vmod @('pack', $repo, '--dll', (Join-Path $repo "out/windows-x86/$Configuration/mod.dll"),
        '--output', (Join-Path $packageDir "$id.vmod"))
}
foreach ($package in Get-ChildItem -LiteralPath $packageDir -Filter '*.vmod' -File) {
    Invoke-Native $vmod @('--data', $profileDir, 'install', $package.FullName)
}
Write-Output $bundle