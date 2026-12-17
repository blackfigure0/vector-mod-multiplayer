function Add-LocalPreparation($Sources, [string]$Project, [string]$Work, [string]$Prefix, [bool]$Simulation, [string]$Assets) {
    $directory = Join-Path $Work ("prepare-" + [guid]::NewGuid().ToString('N'))
    $arguments = @('-B', "$Project/tools/stage_preparation.py", $directory, '--windows-runtime', "$Work/python-3.13.11.zip")
    if ($Simulation) { $arguments += '--simulation' }
    if ($Assets) { $arguments += @('--client-assets', $Assets) }
    elseif ($Prefix -eq 'resources/prepare') { $arguments += '--client-inventory' }
    Invoke-PackageTool 'python' $arguments
    foreach ($file in Get-ChildItem -LiteralPath $directory -File -Recurse) {
        $relative = $file.FullName.Substring($directory.Length + 1).Replace('\', '/')
        $Sources["$Prefix/$relative"] = $file.FullName
    }
}

function Invoke-PackageTool([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

function Lock-PackageWorkspace([string]$Directory) {
    try {
        return [IO.File]::Open((Join-Path $Directory '.package.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    } catch [IO.IOException] {
        throw "Cannot lock package workspace $Directory. Use a different -WorkDirectory for a concurrent build. $_"
    }
}

function Assert-PackageInventory([string]$Root, $Hashes) {
    $files = @(Get-ChildItem -LiteralPath $Root -File -Recurse -Force | ForEach-Object {
        $_.FullName.Substring($Root.Length + 1).Replace('\', '/')
    })
    $missing = @($Hashes.Keys | Where-Object { $_ -cnotin $files })
    $unexpected = @($files | Where-Object { $_ -cnotin $Hashes.Keys })
    if ($missing.Count -or $unexpected.Count) {
        throw "Invalid package inventory in $Root. Missing [$($missing -join ', ')]. Unexpected [$($unexpected -join ', ')]."
    }
    foreach ($path in $Hashes.Keys) {
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Root $path)).Hash -ine $Hashes[$path]) {
            throw "Package digest mismatch for $path in $Root."
        }
    }
}

function Publish-MultiplayerPackage(
    [string]$Project, [string]$Work, [string]$Destination, [string]$Vmod,
    [string]$Dll, [string]$Worker, $Prepared, $Contract, [Parameter(Mandatory)][string]$Quic, [string]$EffectiveContract
) {
    $manifestPath = Join-Path $Project 'mod.json'
    $manifest = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
    $sources = [ordered]@{ 'mod.json' = $manifestPath }
    foreach ($path in 'resources/ui/player.png', 'resources/ui/player-opacity.png',
            'resources/ui/discord.png', 'resources/licenses/Discord.NOTICE',
            'resources/locales/README.md') {
        $sources[$path] = Join-Path $Project $path
    }
    foreach ($locale in Get-ChildItem -LiteralPath (Join-Path $Project 'resources/locales') -File -Filter '*.json') {
        $sources["resources/locales/$($locale.Name)"] = $locale.FullName
    }
    if (-not $sources.Contains('resources/locales/eng.json')) {
        throw 'The English fallback catalogue is missing.'
    }
    $sources['resources/worker/vector-multiplayer-worker.exe'] = $Worker
    $assetRoot = if ($Prepared) { Split-Path (Split-Path $Prepared['motion/catalog.json']) } else { '' }
    Add-LocalPreparation $sources $Project $Work 'resources/prepare' ([bool]$Contract.SimulationManifest) $assetRoot
    $sources['resources/licenses/nlohmann-json.LICENSE'] = Join-Path $Project 'third_party/json/LICENSE.MIT'
    $sources['resources/licenses/VectorMultiplayer.LICENSE'] = Join-Path $Project 'LICENSE'
    $sources['resources/licenses/miniz.LICENSE'] = Join-Path $Project 'third_party/miniz/LICENSE'
    $sources['resources/licenses/cpp-httplib.LICENSE'] = Join-Path $Project 'third_party/httplib/LICENSE'
    $sources['resources/online-contract.json'] = $EffectiveContract
    $sources['resources/worker/msquic.dll'] = Join-Path $Quic 'build/native/bin/x64/msquic.dll'
    $sources['resources/licenses/MsQuic.LICENSE'] = Join-Path $Quic 'LICENSE'
    $sources['resources/licenses/MsQuic.NOTICES'] = Join-Path $Quic 'THIRD-PARTY-NOTICES'

    $invocation = [guid]::NewGuid().ToString('N')
    $scratch = (New-Item -ItemType Directory -Path (Join-Path $Work "package-$invocation")).FullName
    $pending = Join-Path (Split-Path $Destination) ".$invocation.vmod"
    try {
        $stage = (New-Item -ItemType Directory -Path (Join-Path $scratch 'stage')).FullName
        $hashes = [ordered]@{}
        foreach ($path in $sources.Keys) {
            $target = Join-Path $stage $path
            New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
            if ($path -eq 'mod.json') {
                if ($Contract.SimulationManifest) { $manifest.sdk = '>=0.1.39 <0.2.0' }
                [IO.File]::WriteAllText($target, ($manifest | ConvertTo-Json -Depth 16))
                $hashes[$path] = (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash
                continue
            }
            $hashes[$path] = (Get-FileHash -Algorithm SHA256 -LiteralPath $sources[$path]).Hash
            Copy-Item -LiteralPath $sources[$path] -Destination $target
        }
        Assert-PackageInventory $stage $hashes
        $hashes[$manifest.entry.'windows-x86'] = (Get-FileHash -Algorithm SHA256 -LiteralPath $Dll).Hash
        New-Item -ItemType Directory -Force -Path (Split-Path $Destination) | Out-Null
        Invoke-PackageTool $Vmod @('pack', $stage, '--dll', $Dll, '--output', $pending)
        $profile = Join-Path $scratch 'verify'
        Invoke-PackageTool $Vmod @('--data', $profile, 'install', $pending)
        Assert-PackageInventory (Join-Path $profile "mods/$($manifest.id)") $hashes
        if ([IO.File]::Exists($Destination)) {
            [IO.File]::Replace($pending, $Destination, [NullString]::Value)
        } else {
            [IO.File]::Move($pending, $Destination)
        }
        Write-Output $Destination
    } finally {
        if (Test-Path -LiteralPath $pending -PathType Leaf) {
            Remove-Item -LiteralPath $pending -Force
        }
        $resolvedScratch = (Resolve-Path -LiteralPath $scratch).Path
        if ((Split-Path $resolvedScratch) -eq $Work -and
            (Split-Path $resolvedScratch -Leaf) -eq "package-$invocation") {
            Remove-Item -LiteralPath $resolvedScratch -Recurse -Force
        }
    }
}