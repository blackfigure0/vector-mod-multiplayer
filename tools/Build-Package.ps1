[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Sdk,
    [string]$Assets,
    [switch]$UseClientInventory,
    [string]$Legacy,
    [string]$QuicArchive,
    [Parameter(Mandatory)][string]$MasterUrl,
    [string]$TestServer,
    [string]$CTest = 'ctest',
    [string]$ProductVersion,
    [string]$CMake = 'cmake',
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [string]$WorkDirectory
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'packaging/Package-Contract.ps1')
. (Join-Path $PSScriptRoot 'packaging/Package-Staging.ps1')

$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$sdkPath = (Resolve-Path -LiteralPath $Sdk).Path
if ($MasterUrl -cnotmatch '^https://[a-zA-Z0-9.-]+(:[0-9]+)?/?$' -or
    -not [Uri]::IsWellFormedUriString($MasterUrl, 'Absolute')) { throw 'MasterUrl must be an HTTPS origin.' }
if ($UseClientInventory) {
    if ($Assets -or $Legacy -or $TestServer) { throw 'Inventory builds cannot use assets or a test server.' }
    $simulation = $true
} else {
    if ($Legacy) {
        if ($Assets) { throw 'Choose -Assets or -Legacy.' }
        $Assets = Join-Path (Resolve-Path -LiteralPath $Legacy).Path 'src/phantom/assets'
    }
    if (-not $Assets) {
        $Assets = Join-Path $project 'resources/input'
    }
    if (-not (Test-Path -LiteralPath $Assets -PathType Container)) {
        throw 'Provide the prepared motion and Hunter resources with -Assets. See docs/development.md.'
    }
    $assetPath = (Resolve-Path -LiteralPath $Assets).Path
    $simulation = Test-Path -LiteralPath (Join-Path $assetPath 'simulation/manifest.json') -PathType Leaf
}
$contract = Get-PackageContract $project -Online -Simulation:$simulation -ProductVersion $ProductVersion
$prepared = $null
$motion = $hunter = ''
if (-not $UseClientInventory) {
    $prepared = Get-PreparedPackageResources $assetPath $contract
    $motion = Split-Path $prepared['motion/catalog.json']
    $hunter = Split-Path $prepared['worker/hunter_geometry.json']
}
$version = (Get-Content -Raw -LiteralPath (Join-Path $project 'mod.json') | ConvertFrom-Json).version

$workPath = if ($WorkDirectory) { $WorkDirectory } else { Join-Path $project 'out' }
$work = (New-Item -ItemType Directory -Force -Path $workPath).FullName
$dist = if ($WorkDirectory) { Join-Path $work 'dist' } else { Join-Path $project 'dist' }
$destination = Join-Path $dist "vector.multiplayer-$version-$Configuration.vmod"
$lock = Lock-PackageWorkspace $work
try {
    $quic = & (Join-Path $PSScriptRoot 'packaging/Get-MsQuic.ps1') -Archive $QuicArchive -WorkDirectory (Join-Path $work 'quic-sdk')
    $workerBuild = Join-Path $work 'windows-x64'
    $modBuild = Join-Path $work 'windows-x86'
    $worker = Join-Path $workerBuild "$Configuration/vector-multiplayer-worker.exe"
    Invoke-PackageTool $CMake @('-S', $project, '-B', $workerBuild, '-G', 'Visual Studio 17 2022', '-A', 'x64',
        '-DMULTIPLAYER_ONLINE=ON', '-DVECTOR_PERSONAL_DEBUG=OFF', '-DMULTIPLAYER_BUILD_SERVER=OFF', '-DMULTIPLAYER_BUILD_CLIENT=ON',
        "-DMULTIPLAYER_PRODUCT_VERSION=$ProductVersion", "-DMULTIPLAYER_SIMULATION=$simulation", "-DMULTIPLAYER_QUIC_DIR=$quic/build/native")
    Assert-WorkerContract $workerBuild $contract
    Invoke-PackageTool $CMake @('--build', $workerBuild, '--config', $Configuration, '--parallel', '2')
    Invoke-PackageTool $CMake @('-S', $project, '-B', $modBuild, '-G', 'Visual Studio 17 2022', '-A', 'Win32',
        '-DVECTOR_PERSONAL_DEBUG=OFF', '-DMULTIPLAYER_BUILD_SERVER=OFF', '-DMULTIPLAYER_BUILD_CLIENT=ON',
        "-DMULTIPLAYER_SIMULATION=$simulation", "-DMULTIPLAYER_MASTER_URL=$MasterUrl", "-Dvmod_DIR=$sdkPath/lib/cmake/vmod", "-DMULTIPLAYER_TEST_WORKER=$worker", "-DMULTIPLAYER_TEST_SERVER=$TestServer",
        "-DMULTIPLAYER_TEST_MOTION=$motion",
        "-DMULTIPLAYER_TEST_HUNTER=$hunter")
    Invoke-PackageTool $CMake @('--build', $modBuild, '--config', $Configuration, '--parallel', '2')
    $testPorts = [Threading.Mutex]::new($false, 'Global\VectorMultiplayerPackageTests')
    $testPortsAcquired = $false
    try {
        try {
            $testPortsAcquired = $testPorts.WaitOne([TimeSpan]::FromMinutes(10))
        } catch [Threading.AbandonedMutexException] {
            $testPortsAcquired = $true
        }
        if (-not $testPortsAcquired) { throw 'Timed out waiting for the Multiplayer package test ports.' }
        Invoke-PackageTool $CTest @('--test-dir', $workerBuild, '-C', $Configuration, '--output-on-failure')
        Invoke-PackageTool $CTest @('--test-dir', $modBuild, '-C', $Configuration, '--output-on-failure')
    } finally {
        if ($testPortsAcquired) { $testPorts.ReleaseMutex() }
        $testPorts.Dispose()
    }
    Assert-WorkerContract $workerBuild $contract
    Publish-MultiplayerPackage -Project $project -Work $work -Destination $destination -Vmod "$sdkPath/bin/vmod.exe" `
        -Dll "$modBuild/$Configuration/mod.dll" -Worker $worker -Prepared $prepared -Contract $contract `
        -Quic $quic -EffectiveContract "$workerBuild/online-contract.json"
} finally {
    $lock.Dispose()
}