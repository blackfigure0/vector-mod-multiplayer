function Assert-ContractConstant([string]$Source, [string]$Name, [string]$Value) {
    $pattern = '(?m)^inline constexpr (?:unsigned|std::string_view) ' + $Name +
        '\s*=\s*' + [regex]::Escape($Value) + '\s*;'
    if ($Source -cnotmatch $pattern) {
        throw "Release contract mismatch for $Name (expected $Value)."
    }
}

function Get-PackageContract([string]$Project, [switch]$Online, [switch]$Simulation, [string]$ProductVersion) {
    $declaration = Join-Path $Project 'online-contract.json'
    $contract = Get-Content -Raw -LiteralPath $declaration | ConvertFrom-Json
    foreach ($name in 'api', 'protocol', 'capacity') {
        $value = $contract.$name
        if (($value -isnot [int] -and $value -isnot [long]) -or $value -lt 1) {
            throw "Invalid release contract number for $name."
        }
    }
    $protocol = Get-Content -Raw -LiteralPath (Join-Path $Project 'shared/protocol/protocol.hpp')
    Assert-ContractConstant $protocol 'protocol_version' $contract.protocol
    Assert-ContractConstant $protocol 'server_capacity_limit' $contract.capacity
    Assert-ContractConstant $protocol 'motion_catalog' ('"' + $contract.files.'motion/catalog.json' + '"')

    if ($Online) {
        if ($contract.build -cnotmatch '^[a-f0-9]{64}$' -or $contract.build -match '^0+$') {
            throw 'Invalid Online build digest.'
        }
        $onlineSource = Get-Content -Raw -LiteralPath (Join-Path $Project 'shared/protocol/online_wire.hpp')
        Assert-ContractConstant $onlineSource 'online_alpn' ('"vector-online-v' + $contract.api + '"')
        $master = Join-Path $Project 'server/master/VectorMaster.csproj'
        $masterProject = [xml](Get-Content -Raw -LiteralPath $master)
        $embedded = @($masterProject.SelectNodes("//EmbeddedResource[@LogicalName='online-contract.json']"))
        if ($embedded.Count -ne 1 -or
            [IO.Path]::GetFullPath((Join-Path (Split-Path $master) $masterProject.Project.PropertyGroup.OnlineContractFile.'#text')) -ne $declaration -or
            $embedded[0].Include -cne '$(OnlineContractFile)') {
            throw 'VectorMaster must embed the shared Online contract.'
        }
        $masterSource = Get-Content -Raw -LiteralPath (Join-Path $Project 'server/master/PlayerEndpoints.cs')
        $workerSource = Get-Content -Raw -LiteralPath (Join-Path $Project 'client/worker/master_client.cpp')
        $masterRoutes = [regex]::Matches($masterSource, 'app\.MapPost\(\s*"([^"]+)"')
        $workerRoutes = [regex]::Matches($workerSource, 'post\(\s*request\s*,\s*url\s*,\s*invite\s*,\s*"([^"]+)"')
        $registeredRoutes = @($masterRoutes | ForEach-Object { $_.Groups[1].Value })
        if (-not $workerRoutes.Count) { throw 'No Online worker request routes found.' }
        foreach ($match in $workerRoutes) {
            $route = $match.Groups[1].Value
            if (-not $route.StartsWith("/v$($contract.api)/") -or $route -cnotin $registeredRoutes) {
                throw "Online worker and master route mismatch for $route."
            }
        }
    }

    $resourceHashes = [ordered]@{}
    foreach ($path in 'motion/catalog.json', 'motion/clips.bin', 'worker/hunter_geometry.json', 'worker/hunter_immunity.json') {
        $hash = $contract.files.$path
        if ($hash -cnotmatch '^[a-f0-9]{64}$') {
            throw "Missing or invalid release digest for $path."
        }
        $resourceHashes[$path] = $hash
    }
    if (@($contract.files.PSObject.Properties).Count -ne $resourceHashes.Count) {
        throw 'The release contract declares an unexpected prepared resource.'
    }
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes(($resourceHashes | ConvertTo-Json -Compress))
        $digest = [BitConverter]::ToString($sha256.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha256.Dispose()
    }
    if ($contract.resources -cne $digest) {
        throw "Release resource inventory digest mismatch (expected $digest)."
    }
    if ($Simulation) {
        $pin = Get-Content -Raw -LiteralPath (Join-Path $Project 'simulation/package.json') | ConvertFrom-Json
        $contract.build = $pin.build
        Add-Member -InputObject $contract -NotePropertyName SimulationManifest -NotePropertyValue $pin.manifest
    }
    if ($ProductVersion) {
        if ($ProductVersion -cnotmatch '^[0-9]+[.][0-9]+[.][0-9]+$') { throw 'Invalid product version.' }
        $sha = [Security.Cryptography.SHA256]::Create()
        try {
            $inputBytes = [Text.Encoding]::UTF8.GetBytes("$($contract.build):vector-release:$ProductVersion")
            $contract.build = [BitConverter]::ToString($sha.ComputeHash($inputBytes)).Replace('-', '').ToLowerInvariant()
        } finally {
            $sha.Dispose()
        }
    }
    return $contract
}

function Assert-WorkerContract([string]$Build, $Contract) {
    $header = Get-Content -Raw -LiteralPath (Join-Path $Build 'generated/online_contract.hpp')
    Assert-ContractConstant $header 'online_api' $Contract.api
    Assert-ContractConstant $header 'online_protocol' $Contract.protocol
    Assert-ContractConstant $header 'online_build' ('"' + $Contract.build + '"')
    Assert-ContractConstant $header 'online_resources' ('"' + $Contract.resources + '"')
    Assert-ContractConstant $header 'online_motion_catalog' ('"' + $Contract.files.'motion/catalog.json' + '"')
    Assert-ContractConstant $header 'online_motion_clips' ('"' + $Contract.files.'motion/clips.bin' + '"')
    Assert-ContractConstant $header 'online_hunter_geometry' ('"' + $Contract.files.'worker/hunter_geometry.json' + '"')
    Assert-ContractConstant $header 'online_hunter_immunity' ('"' + $Contract.files.'worker/hunter_immunity.json' + '"')
}

function Get-PreparedPackageResources([string]$Assets, $Contract, [switch]$ServerOnly) {
    $prepared = [ordered]@{}
    $worker = Join-Path $Assets 'worker'
    $hunterRoot = if (Test-Path -LiteralPath $worker -PathType Container) { $worker } else { $Assets }
    foreach ($resource in $Contract.files.PSObject.Properties) {
        if ($ServerOnly -and $resource.Name.StartsWith('motion/')) { continue }
        $source = Join-Path $Assets $resource.Name
        if ($resource.Name.StartsWith('worker/')) {
            $source = Join-Path $hunterRoot (Split-Path -Leaf $resource.Name)
        }
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            throw "Missing prepared resource $source."
        }
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash -ine $resource.Value) {
            throw "Prepared resource digest mismatch for $($resource.Name)."
        }
        $prepared[$resource.Name] = $source
    }
    if ($Contract.SimulationManifest) {
        $manifest = Join-Path $Assets 'simulation/manifest.json'
        if ((Get-FileHash -LiteralPath $manifest -Algorithm SHA256).Hash -ine $Contract.SimulationManifest) {
            throw 'Incompatible simulation content manifest.'
        }
        $prepared['simulation/manifest.json'] = $manifest
        $files = (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json).files
        foreach ($file in $files.PSObject.Properties) {
            $path = "simulation/$($file.Name)"
            $inputFile = Join-Path $Assets $path
            if ((Get-FileHash -LiteralPath $inputFile -Algorithm SHA256).Hash -ine $file.Value) {
                throw "Simulation digest mismatch for $path."
            }
            $prepared[$path] = $inputFile
        }
    }
    return $prepared
}