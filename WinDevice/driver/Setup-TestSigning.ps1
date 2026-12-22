#Requires -RunAsAdministrator
<#
.SYNOPSIS
Prepares this PC to load test builds of the GhostMedia driver. For development PCs only.
.DESCRIPTION
Creates a code-signing certificate, saves a password-protected backup of it, trusts it on
this PC and turns on Windows test-signing mode, which takes effect after a restart. If
BitLocker protects the system drive, it is paused until that restart.
Remove-TestDriver.ps1 undoes all of this.
.PARAMETER Backup
Where to write the encrypted backup of the certificate and its key. Keep it out of the
repository, and keep its password somewhere else.
#>
param([Parameter(Mandatory)][string]$Backup)
$ErrorActionPreference = 'Stop'
$subject = 'CN=GhostMedia Test Signing'
$store = 'Cert:\LocalMachine\My'
if (Get-ChildItem $store | Where-Object Subject -eq $subject) {
    throw 'A GhostMedia test certificate already exists. Run Remove-TestDriver.ps1 first to replace it.'
}
if (Test-Path $Backup) { throw "Not overwriting the existing file $Backup" }

Write-Host 'Choose a password for the backup of the signing key. You need it to restore the key.'
do {
    $password = Read-Host 'Password' -AsSecureString
    $again = Read-Host 'Same password again' -AsSecureString
    $same = [Net.NetworkCredential]::new('', $password).Password -ceq [Net.NetworkCredential]::new('', $again).Password
    $usable = $same -and $password.Length -gt 0
    if (-not $usable) { Write-Host 'Those did not match, or were empty. Try again.' }
} until ($usable)

$created = New-SelfSignedCertificate -Type CodeSigningCert -Subject $subject -CertStoreLocation $store `
    -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -KeyExportPolicy Exportable -NotAfter (Get-Date).AddYears(1)
try {
    Export-PfxCertificate -Cert $created -FilePath $Backup -Password $password -CryptoAlgorithmOption AES256_SHA256 | Out-Null
} finally {
    Remove-Item "$store\$($created.Thumbprint)" -DeleteKey
}
# Restoring from the backup proves that it works, and leaves a key that cannot be exported.
$certificate = Import-PfxCertificate -FilePath $Backup -CertStoreLocation $store -Password $password

$public = Join-Path ([IO.Path]::GetTempPath()) "$($certificate.Thumbprint).cer"
Export-Certificate -Cert $certificate -FilePath $public | Out-Null
foreach ($trusted in 'Root', 'TrustedPublisher') {
    Import-Certificate -FilePath $public -CertStoreLocation "Cert:\LocalMachine\$trusted" | Out-Null
}
Remove-Item $public

# Changing boot settings can make BitLocker ask for its recovery key, so pause it for one restart.
$volume = Get-CimInstance -Namespace root\CIMV2\Security\MicrosoftVolumeEncryption -ClassName Win32_EncryptableVolume `
    -Filter "DriveLetter='$env:SystemDrive'" -ErrorAction Ignore
if ($volume -and $volume.ProtectionStatus -ne 0) {
    manage-bde.exe -protectors -disable $env:SystemDrive -RebootCount 1
    if ($LASTEXITCODE -ne 0) { throw 'Could not pause BitLocker, so test-signing mode was left off.' }
}
bcdedit.exe /set testsigning on
if ($LASTEXITCODE -ne 0) { throw 'Windows refused to turn on test-signing mode.' }
Write-Host "Done. Backup: $Backup"
Write-Host 'Restart Windows, then run Install-TestDriver.ps1.'
