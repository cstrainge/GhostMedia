<#
.SYNOPSIS
Builds GhostMedia-<version>-x64.msi in out\installer. Installs nothing.
.DESCRIPTION
Needs the Release build, the signed driver package, and WiX with its extensions:
  dotnet tool install --global wix --version 4.0.6
  wix extension add -g WixToolset.UI.wixext/4.0.6
  wix extension add -g WixToolset.Util.wixext/4.0.6
  wix extension add -g WixToolset.Firewall.wixext/4.0.6
#>
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$build = "$root\out\build\windows-msvc"
$package = "$root\out\driver\Release\package"
$out = "$root\out\installer"
$stage = "$out\stage"
$version = (Get-Content "$root\vcpkg.json" -Raw | ConvertFrom-Json).'version-string'
if (Test-Path $stage) { Remove-Item $stage -Recurse }
New-Item -ItemType Directory -Force "$stage\driver", "$stage\licenses" | Out-Null

Copy-Item "$build\WinDevice\app\Release\GhostMedia.exe", "$build\WinDevice\app\Release\libcrypto-3-x64.dll",
    "$build\WinDevice\app\Release\libssl-3-x64.dll",
    "$build\WinDevice\installer\Release\GhostMediaSetup.exe", "$build\WinDevice\camera\Release\GhostMediaCamera.dll",
    "$build\WinDevice\lockscreen\Release\GhostMediaLockScreen.exe",
    "$root\assets\icon\ghostmedia.ico" $stage

# The C++ runtime that Visual Studio lets programs carry with them.
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$redist = (Get-Content "$vs\VC\Auxiliary\Build\Microsoft.VCRedistVersion.default.txt" -Raw).Trim()
$runtime = (Get-Item "$vs\VC\Redist\MSVC\$redist\x64\Microsoft.VC*.CRT").FullName
Copy-Item "$runtime\msvcp140.dll", "$runtime\vcruntime140.dll", "$runtime\vcruntime140_1.dll" $stage

# The driver, with the public half of the certificate that signed it.
Copy-Item "$package\GhostMediaAudio.inf", "$package\GhostMediaAudio.sys", "$package\GhostMediaAudio.cat" "$stage\driver"
$signers = 'GhostMediaAudio.sys', 'GhostMediaAudio.cat' | ForEach-Object {
    $signature = Get-AuthenticodeSignature "$stage\driver\$_"
    if ($signature.Status -ne 'Valid') { throw "$_ has no valid signature: $($signature.Status)" }
    $signature.SignerCertificate
}
if ($signers[0].Thumbprint -ne $signers[1].Thumbprint) { throw 'The driver and its catalog have different signers.' }
[IO.File]::WriteAllBytes("$stage\driver\GhostMediaTest.cer", $signers[0].Export('Cert'))

Copy-Item "$root\LICENSE" "$stage\licenses\GhostMedia.txt"
Copy-Item "$build\vcpkg_installed\x64-windows\share\openssl\copyright" "$stage\licenses\OpenSSL.txt"
# The license page needs RTF, which writes other characters as numbers.
$text = -join ((Get-Content "$root\LICENSE" -Raw).Trim().ToCharArray() | ForEach-Object {
        if ($_ -in '\', '{', '}') { "\$_" } elseif ([int]$_ -gt 127) { "\u$([int]$_)?" } else { $_ }
    })
$text = ($text -replace "`r", '' -replace "`n`n", '\par\par ' -replace "`n", ' ')
Set-Content "$stage\license.rtf" "{\rtf1\ansi\deff0{\fonttbl{\f0 Segoe UI;}}\fs18 $text\par}" -Encoding ascii -NoNewline

$msi = "$out\GhostMedia-$version-x64.msi"
& wix build "$PSScriptRoot\GhostMedia.wxs" -loc "$PSScriptRoot\GhostMedia.wxl" -arch x64 -culture en-US `
    -ext WixToolset.UI.wixext -ext WixToolset.Util.wixext -ext WixToolset.Firewall.wixext -d "Version=$version" -d "Stage=$stage" -d "Art=$PSScriptRoot" -pdbtype none -o $msi
if ($LASTEXITCODE -ne 0) { throw 'WiX could not build the installer.' }
"$msi"
"SHA-256 $((Get-FileHash $msi).Hash)"
