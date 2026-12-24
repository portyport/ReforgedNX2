# Copies files and folders to the console's SD card over USB (MTP): port/switch2/tools/deploy-switch2.ps1 -Path build\switch2\reforged.nro
# They go to switch/<Folder>, which is made when missing. A program is replaced and a file of the same size is kept; nothing
# else is touched, so the older build in switch/reforged and every save stay as they are. -Check compares sizes and writes nothing.
param(
    [Parameter(Mandatory=$true)][string[]]$Path,
    [ValidatePattern('^[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*$')][string]$Folder = 'reforged-nx',
    [switch]$Check
)
$ErrorActionPreference = 'Stop'
$Files = @($Path | ForEach-Object { (Resolve-Path $_).Path })
Add-Type -Path (Join-Path $PSScriptRoot 'SwitchCopy.cs')
[WpdDeploy]::Deploy($Files, $Folder, [bool]$Check)
