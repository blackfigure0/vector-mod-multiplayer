[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Sdk,
    [Parameter(Mandatory, ParameterSetName='Prepared')][string]$Assets,
    [Parameter(Mandatory, ParameterSetName='Inventory')][switch]$UseClientInventory,
    [string]$ProductVersion,
    [string]$CMake = 'cmake',
    [string]$CTest = 'ctest',
    [string]$QuicArchive,
    [Parameter(Mandatory)][string]$MasterUrl,
    [string]$TestServer,
    [string]$WorkDirectory
)

& (Join-Path $PSScriptRoot 'Build-Package.ps1') @PSBoundParameters