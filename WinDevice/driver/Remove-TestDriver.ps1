#Requires -RunAsAdministrator
<#
.SYNOPSIS
Removes the GhostMedia driver, its test certificate and key, and turns test-signing mode off.
.DESCRIPTION
Uses only tools that come with Windows, so it can also be tried in Safe Mode. It keeps going
if a step fails, and does not touch the backup of the signing key.
.PARAMETER DriverOnly
Removes only the driver, keeping the certificate and test-signing mode.
#>
param([switch]$DriverOnly)
$ErrorActionPreference = 'Continue'
Get-PnpDevice -Class MEDIA -ErrorAction Ignore | Where-Object { $_.HardwareID -contains 'ROOT\GhostMediaAudio' } |
    ForEach-Object { pnputil.exe /remove-device $_.InstanceId }
Get-ChildItem "$env:windir\INF\oem*.inf" | Where-Object { Select-String -Path $_ -Pattern 'ROOT\GhostMediaAudio' -SimpleMatch -Quiet } |
    ForEach-Object { pnputil.exe /delete-driver $_.Name /uninstall /force }

if (-not $DriverOnly) {
    foreach ($store in 'My', 'Root', 'TrustedPublisher') {
        Get-ChildItem "Cert:\LocalMachine\$store" | Where-Object Subject -eq 'CN=GhostMedia Test Signing' | ForEach-Object {
            if ($_.HasPrivateKey) { Remove-Item $_.PSPath -DeleteKey } else { Remove-Item $_.PSPath }
        }
    }
    # Changing boot settings can make BitLocker ask for its recovery key, so pause it for one restart.
    $volume = Get-CimInstance -Namespace root\CIMV2\Security\MicrosoftVolumeEncryption -ClassName Win32_EncryptableVolume `
        -Filter "DriveLetter='$env:SystemDrive'" -ErrorAction Ignore
    if ($volume -and $volume.ProtectionStatus -ne 0) {
        manage-bde.exe -protectors -disable $env:SystemDrive -RebootCount 1
    }
    bcdedit.exe /set testsigning off
}
Write-Host 'Finished. Check above for errors, then restart Windows.'
