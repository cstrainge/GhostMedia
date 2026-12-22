<#
.SYNOPSIS
Builds the GhostMedia virtual audio driver package. It does not sign, install or load it.
.DESCRIPTION
Needs Visual Studio's C++ tools and the Windows Driver Kit. The driver is built apart
from the CMake project because kernel code needs different compiler and linker settings.
#>
param(
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Release',
    [switch]$Analyze
)
$ErrorActionPreference = 'Stop'
$source = $PSScriptRoot
$out = Join-Path (Resolve-Path "$source\..\..").Path "out\driver\$Configuration"
$package = Join-Path $out 'package'
New-Item -ItemType Directory -Force $package | Out-Null

function Invoke-Tool([string]$Name, [string]$Path, [string[]]$Arguments) {
    & $Path @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE" }
}
function Find-Newest([string]$Pattern) {
    $found = Get-Item $Pattern -ErrorAction Ignore | Sort-Object FullName | Select-Object -Last 1
    if (-not $found) { throw "Not found: $Pattern. Is the Windows Driver Kit installed?" }
    $found.FullName
}

$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $installer -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$msvcVersion = (Get-Content "$vs\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt" -Raw).Trim()
$msvc = "$vs\VC\Tools\MSVC\$msvcVersion"
$kit = "${env:ProgramFiles(x86)}\Windows Kits\10"
$version = Split-Path (Split-Path (Split-Path (Find-Newest "$kit\Include\*\km\portcls.h"))) -Leaf
$env:INCLUDE = "$kit\Include\$version\km\crt;$kit\Include\$version\km;$kit\Include\$version\shared"
$env:LIB = "$msvc\lib\x64;$kit\Lib\$version\km\x64"

$defines = '/D_AMD64_', '/DAMD64', '/D_WIN64', '/D_WIN32_WINNT=0x0A00', '/DWINVER=0x0A00',
    '/DNTDDI_VERSION=0x0A000008', '/DUNICODE', '/D_UNICODE'
$defines += if ($Configuration -eq 'Debug') { '/DDBG=1' } else { '/DNDEBUG' }
$optimize = if ($Configuration -eq 'Debug') { '/Od' } else { '/O2' }
$compile = '/nologo', '/c', '/kernel', '/std:c++20', '/Zc:wchar_t', '/Zi', '/W4', '/WX', '/GS', '/guard:cf',
    '/Gy', '/Gz', '/GF', '/Zp8', $optimize, "/Fo$out\", "/Fd$out\compile.pdb"
# Checks our code but not the kit's own headers, which do not pass. C28251 only asks
# for annotations to be repeated where the interface declarations already have them.
if ($Analyze) { $compile += '/analyze', '/analyze:external-', '/external:env:INCLUDE', '/external:W3', '/wd28251' }
$files = 'driver', 'topology', 'wave'
Invoke-Tool 'Compiler' "$msvc\bin\Hostx64\x64\cl.exe" ($compile + $defines + ($files | ForEach-Object { "$source\$_.cpp" }))
Invoke-Tool 'Linker' "$msvc\bin\Hostx64\x64\link.exe" (@(
    '/nologo', '/DRIVER', '/SUBSYSTEM:NATIVE,10.00', '/ENTRY:GsDriverEntry', '/NODEFAULTLIB', '/MACHINE:X64',
    '/DEBUG', '/OPT:REF', '/OPT:ICF', '/RELEASE', '/GUARD:CF', '/NXCOMPAT', '/DYNAMICBASE', '/WX',
    "/OUT:$package\GhostMediaAudio.sys", "/PDB:$out\GhostMediaAudio.pdb"
) + ($files | ForEach-Object { "$out\$_.obj" }) + @(
    'BufferOverflowFastFailK.lib', 'ntoskrnl.lib', 'hal.lib', 'portcls.lib', 'ks.lib', 'ksguid.lib', 'libcntpr.lib'))

Copy-Item "$source\GhostMediaAudio.inf" $package
Invoke-Tool 'InfVerif' (Find-Newest "$kit\Tools\*\x64\infverif.exe") @('/v', '/w', "$package\GhostMediaAudio.inf")
Invoke-Tool 'Inf2Cat' (Find-Newest "$kit\bin\*\x86\inf2cat.exe") @("/driver:$package", '/os:10_VB_X64')
Write-Host "Unsigned driver package: $package"
