#Requires -RunAsAdministrator
<#
.SYNOPSIS
Installs the GhostMedia camera source for the Windows camera service, or removes it.
.DESCRIPTION
Copies one DLL to Program Files and registers its COM class for this PC. That alone shows
no camera: a GhostMedia program has to offer it while it runs.
#>
param([switch]$Remove, [ValidateSet('Debug', 'Release')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$class = 'HKLM:\SOFTWARE\Classes\CLSID\{6B0F3C52-9D1E-4C7A-A835-2E71D409BF16}'  # Also in camera_id.h.
$folder = Join-Path $env:ProgramFiles 'GhostMedia'
$dll = Join-Path $folder 'GhostMediaCamera.dll'

if ($Remove) {
    if (Test-Path -LiteralPath $class) { Remove-Item -LiteralPath $class -Recurse }
    if (Test-Path -LiteralPath $dll) { Remove-Item -LiteralPath $dll }
    'The GhostMedia camera is removed.'
    return
}

$built = Join-Path (Resolve-Path "$PSScriptRoot\..\..").Path "out\build\windows-msvc\WinDevice\camera\$Configuration\GhostMediaCamera.dll"
if (-not (Test-Path -LiteralPath $built)) { throw "Build GhostMediaCamera first: $built" }
New-Item -ItemType Directory -Force $folder | Out-Null
Get-ChildItem -LiteralPath $folder -Filter 'GhostMediaCamera.*.old' | Remove-Item -ErrorAction Ignore
if (Test-Path -LiteralPath $dll) {
    # The camera service may still have it open, which allows renaming but not replacing.
    Rename-Item -LiteralPath $dll "GhostMediaCamera.$([Guid]::NewGuid().ToString('N')).old"
}
Copy-Item -LiteralPath $built $dll
New-Item "$class\InprocServer32" -Force | Out-Null
Set-ItemProperty -LiteralPath $class '(default)' 'GhostMedia camera'
Set-ItemProperty -LiteralPath "$class\InprocServer32" '(default)' $dll
Set-ItemProperty -LiteralPath "$class\InprocServer32" 'ThreadingModel' 'Both'
"The GhostMedia camera is installed in $folder."
