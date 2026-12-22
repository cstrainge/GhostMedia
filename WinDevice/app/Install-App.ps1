<#
.SYNOPSIS
Copies the built tray app to this user's programs folder and starts it. Needs no administrator.
.PARAMETER Connect
The Mac's IPv4 address. Only needed the first time; the app remembers it.
#>
param([string]$Connect, [ValidateRange(1, 65535)][int]$Port = 51837,
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$built = Join-Path (Resolve-Path "$PSScriptRoot\..\..").Path "out\build\windows-msvc\WinDevice\app\$Configuration"
$target = Join-Path $env:LOCALAPPDATA 'Programs\GhostMedia'
if (-not (Test-Path "$built\GhostMedia.exe")) {
    throw "Build it first: cmake --build --preset windows-msvc --config $Configuration --target GhostMediaApp"
}

Add-Type -Namespace GhostMedia -Name Tray -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string type, string title);
[DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr window, uint message, IntPtr command, IntPtr detail);
'@
$running = Get-Process GhostMedia -ErrorAction Ignore | Where-Object Path -eq "$target\GhostMedia.exe"
if ($running) {
    # The same as choosing Quit, so that the Mac sees a clean disconnect.
    [void][GhostMedia.Tray]::PostMessageW([GhostMedia.Tray]::FindWindowW('GhostMediaTray', 'GhostMedia'), 0x111, 3, 0)
    if (-not $running.WaitForExit(10000)) { throw 'The running app did not quit.' }
}
New-Item -ItemType Directory -Force $target | Out-Null
$pair = $built -replace '\\app\\([^\\]+)$', '\tools\pair\$1'
Copy-Item "$built\GhostMedia.exe", "$pair\GhostMediaPair.exe", "$built\*.dll" $target
$arguments = if ($Connect) { @{ ArgumentList = '--connect', $Connect, $Port } } else { @{} }
Start-Process "$target\GhostMedia.exe" @arguments
"GhostMedia is running from $target"
