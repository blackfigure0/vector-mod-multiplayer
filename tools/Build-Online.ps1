[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Sdk,
    [Parameter(Mandatory)][string]$Assets,
    [string]$ProductVersion,
    [string]$CMake = 'cmake',
    [string]$CTest = 'ctest',
    [string]$QuicArchive,
    [Parameter(Mandatory)][string]$MasterUrl,
    [string]$TestServer,
    [string]$WorkDirectory
)

& (Join-Path $PSScriptRoot 'Build-Package.ps1') @PSBoundParameters