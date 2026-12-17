[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Assets,
    [string]$ProductVersion,
    [string]$CMake = 'cmake',
    [string]$CTest = 'ctest',
    [string]$QuicArchive,
    [string]$WorkDirectory
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'packaging/Package-Contract.ps1')
. (Join-Path $PSScriptRoot 'packaging/Package-Staging.ps1')

$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$assetPath = (Resolve-Path -LiteralPath $Assets).Path
$simulation = Test-Path -LiteralPath (Join-Path $assetPath 'simulation/manifest.json') -PathType Leaf
$contract = Get-PackageContract $project -Online -Simulation:$simulation -ProductVersion $ProductVersion
$prepared = Get-PreparedPackageResources $assetPath $contract -ServerOnly
$version = (Get-Content -Raw -LiteralPath (Join-Path $project 'mod.json') | ConvertFrom-Json).version
$workPath = if ($WorkDirectory) { $WorkDirectory } else { Join-Path $project 'out/dedicated' }
$work = (New-Item -ItemType Directory -Force -Path $workPath).FullName
$dist = if ($WorkDirectory) { Join-Path $work 'dist' } else { Join-Path $project 'dist' }
$lock = Lock-PackageWorkspace $work
try {
    $quic = & (Join-Path $PSScriptRoot 'packaging/Get-MsQuic.ps1') -Archive $QuicArchive -WorkDirectory (Join-Path $work 'quic-sdk')
    $build = Join-Path $work 'windows-x64'
    Invoke-PackageTool $CMake @('-S', $project, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
        '-DMULTIPLAYER_ONLINE=ON', '-DMULTIPLAYER_BUILD_CLIENT=OFF', '-DMULTIPLAYER_BUILD_SERVER=ON',
        "-DMULTIPLAYER_PRODUCT_VERSION=$ProductVersion", "-DMULTIPLAYER_SIMULATION=$simulation", "-DMULTIPLAYER_QUIC_DIR=$quic/build/native")
    Assert-WorkerContract $build $contract
    Invoke-PackageTool $CMake @('--build', $build, '--config', 'Release', '--parallel', '3')
    Invoke-PackageTool $CTest @('--test-dir', $build, '-C', 'Release', '--output-on-failure')
    $sources = [ordered]@{
        'vector-game-server.exe' = "$build/Release/vector-game-server.exe"
        'msquic.dll' = "$quic/build/native/bin/x64/msquic.dll"
        'Start-Server.cmd' = "$project/server/dedicated/Start-Server.cmd"
        'online-contract.json' = "$build/online-contract.json"
        'licenses/VectorMultiplayer.LICENSE' = "$project/LICENSE"
        'licenses/VectorServer.LICENSE' = "$project/server/LICENSE"
        'licenses/nlohmann-json.LICENSE' = "$project/third_party/json/LICENSE.MIT"
        'licenses/MsQuic.LICENSE' = "$quic/LICENSE"
        'licenses/MsQuic.NOTICES' = "$quic/THIRD-PARTY-NOTICES"
        'README.md' = "$project/server/README.md"
        'operations.md' = "$project/server/operations.md"
    }
    Add-LocalPreparation $sources $project $work 'prepare' $simulation
    $config = Get-Content -LiteralPath "$project/server/dedicated/server.json" -Raw | ConvertFrom-Json
    if ($simulation) { Add-Member -InputObject $config -NotePropertyName simulation_directory -NotePropertyValue 'simulation' }
    [IO.File]::WriteAllText("$work/server.json", ($config | ConvertTo-Json))
    $sources['server.json'] = "$work/server.json"
    $stage = Join-Path $work ("package-" + [guid]::NewGuid().ToString("N"))
    $hashes = [ordered]@{}
    foreach ($path in $sources.Keys) {
        $target = Join-Path $stage $path
        New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
        $hashes[$path] = (Get-FileHash -Algorithm SHA256 -LiteralPath $sources[$path]).Hash
        Copy-Item -LiteralPath $sources[$path] -Destination $target -Force
    }
    Assert-PackageInventory $stage $hashes
    New-Item -ItemType Directory -Force -Path $dist | Out-Null
    $archive = Join-Path $dist "vector-dedicated-server-$version-windows-x64.zip"
    Compress-Archive -Path "$stage/*" -DestinationPath $archive -Force
    Write-Output $archive
} finally {
    $lock.Dispose()
}