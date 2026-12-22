#Requires -RunAsAdministrator
<#
.SYNOPSIS
Signs the built driver package with the test certificate and installs or updates it.
#>
param([ValidateSet('Debug', 'Release')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$hardwareId = 'ROOT\GhostMediaAudio'
$package = Join-Path (Resolve-Path "$PSScriptRoot\..\..").Path "out\driver\$Configuration\package"
$kit = "${env:ProgramFiles(x86)}\Windows Kits\10"
function Find-Newest([string]$Pattern) {
    $found = Get-Item $Pattern -ErrorAction Ignore | Sort-Object FullName | Select-Object -Last 1
    if (-not $found) { throw "Not found: $Pattern. Is the Windows Driver Kit installed?" }
    $found.FullName
}

$options = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions
if ($options -notmatch 'TESTSIGNING') { throw 'Test-signing mode is not active. Run Setup-TestSigning.ps1 and restart.' }
$certificate = Get-ChildItem Cert:\LocalMachine\My | Where-Object Subject -eq 'CN=GhostMedia Test Signing'
if (@($certificate).Count -ne 1) { throw 'Expected exactly one GhostMedia test certificate. Run Setup-TestSigning.ps1.' }

$signtool = Find-Newest "$kit\bin\*\x64\signtool.exe"
foreach ($file in 'GhostMediaAudio.sys', 'GhostMediaAudio.cat') {
    & $signtool sign /sm /s My /sha1 $certificate.Thumbprint /fd SHA256 "$package\$file"
    if ($LASTEXITCODE -ne 0) { throw "Could not sign $file. Run Build-Driver.ps1 first." }
}

$devcon = Find-Newest "$kit\Tools\*\x64\devcon.exe"
$present = Get-PnpDevice -Class MEDIA -ErrorAction Ignore | Where-Object { $_.HardwareID -contains $hardwareId }
$action = if ($present) { 'update' } else { 'install' }
& $devcon $action "$package\GhostMediaAudio.inf" $hardwareId
switch ($LASTEXITCODE) {
    0 { }
    1 { Write-Host 'Windows needs a restart to finish.' }
    default { throw "Driver $action failed with exit code $LASTEXITCODE. Details: C:\Windows\INF\setupapi.dev.log" }
}
Get-PnpDevice -Class MEDIA | Where-Object { $_.HardwareID -contains $hardwareId } |
    Format-List FriendlyName, Status, Problem, InstanceId
