# WinDevice

Windows implementation home: persistent virtual audio driver, user-mode streaming
service, and Windows configuration support. No implementation is included yet.

Start with the [protocol design](../docs/README.md) and the
[driver/service boundary](../docs/06-windows-driver-boundary.md).

## Current scaffold

The initial Windows userspace target is `GhostMediaStreamSvc` under `service/`.
It links the shared `gm_core` static library and currently acts as a console
starter for the future service host. The WaveRT driver project is intentionally
not scaffolded yet; the protocol core and userspace vertical slice should build
and pass tests before WDK driver work begins.

`GhostMediaRuntime` under `runtime/` is the cross-platform userspace provider used
by Windows and Apple. It owns OpenSSL 3 AES-256-GCM, Ed25519/X.509, pinned mutual
TLS 1.3, exporters, and portable socket I/O while relying on `gm_core` for wire
layout, replay, epoch, policy, and exporter-context validation. Windows protected
Production identity/trust persistence and service orchestration remain separate work.

The Windows preset uses vcpkg manifest mode through `VCPKG_ROOT`. Visual Studio's
bundled vcpkg is sufficient:

```powershell
$env:VCPKG_ROOT = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"
cmake --preset windows-msvc
```

Phase 2 local smoke:

```powershell
$ctest = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe"
& $ctest --preset windows-msvc -R '^(gm_phase2_vectors_tests|runtime_security_tests)$' --output-on-failure
```

## First Mac interop probe

`GhostMediaWinControlProbe` under `tools/control_probe/` is the Windows-side
command-line harness for first Mac communication tests. It uses `gm_core` to build
and validate control frames, then drives the initial `session.hello`,
`transport.bind`, and `stream.open` sequence. It also validates the expected
Windows-to-Apple `PATH_CHALLENGE` and Apple-to-Windows `PATH_RESPONSE` header
directions. Its TCP I/O comes from `GhostMediaRuntime`, but it does not send
encrypted UDP media yet.

Local dry-run:

```powershell
.\out\build\windows-msvc\WinDevice\tools\control_probe\Debug\GhostMediaWinControlProbe.exe --dry-run
```

Pre-TLS framed TCP test against a Mac CLI harness:

```powershell
.\out\build\windows-msvc\WinDevice\tools\control_probe\Debug\GhostMediaWinControlProbe.exe --connect <mac-host> <port> --allow-plaintext
```

The `--allow-plaintext` flag is deliberate. This probe is for first interop only;
the v1 protocol still requires mutually pinned TLS before real conformance testing.

For the secured Phase 3 synthetic-media fixture, see
[PHASE3_TEST.md](PHASE3_TEST.md). It uses `--phase3-test` to select pinned mutual
TLS, TLS-exporter keys, protected UDP path validation, and a deterministic PCM sender.
Use `--expect-server-id <uuid>` once the Mac harness has a stable test server ID so
the Windows probe rejects an unexpected peer identity during `session.hello`.


## Continuous streaming

`GhostMediaWinStreaming` under `streaming/` runs one continuous, secured 48 kHz
stereo PCM stream: 5 ms pacing, path refresh, pings, and a clean restart after
120 ms of dropped audio. `GhostMediaStreamClient` under `tools/stream_client/`
drives it from the command line. It needs an Apple receiver that accepts a
continuous stream; the Phase 3 harness stops after 8 packets.

```powershell
.\out\build\windows-msvc\WinDevice\tools\stream_client\Debug\GhostMediaStreamClient.exe --connect <apple-ipv4> 51837 --source system
```

`--source system` captures the default output device through WASAPI loopback and
follows changes of default device. Choose **Speakers (GhostMedia)** as the Windows
output to hear sound only on the Mac; any other output keeps playing too. `--source tone` (the
default) sends a 440 Hz tone. Press Ctrl+C to stop.

The client replaces its media keys every 28 minutes without interrupting the audio;
`--rekey-seconds` shortens that for tests. Without `--seconds` it runs until stopped
and reconnects by itself whenever the stream ends.

`--microphone` also feeds the Mac's microphone to **Microphone (GhostMedia)**, which
needs the driver below. The Mac captures only while an app on this PC records, and only
if its owner allows it. If the Mac refuses, the client asks again when the next
recording starts or its owner allows it; the speakers keep playing either way.

The client connects only to the paired Mac. `--phase3-test` selects the public Phase 3
test identities instead; use that only on a private network.

## Tray app

`app/` builds `GhostMedia.exe`, which does the same as
`GhostMediaStreamClient --source system --microphone` without a terminal. Its icon next
to the clock shows the state; its menu has **Start when I sign in**, **Open log** and
**Quit**. Pair first, then install it for the current user, without an administrator:

```powershell
cmake --build --preset windows-msvc --config Release --target GhostMediaApp
./WinDevice/app/Install-App.ps1 -Connect <apple-ipv4>   # the address is remembered
```

If the Mac stops answering at that address, the app looks for `_ghostmedia._tcp` on the
local network and tries what it finds. Only the paired Mac passes the TLS check, and the
app then remembers its new address. The log is `%LOCALAPPDATA%\GhostMedia\ghostmedia.log`.

## Camera

`camera/` shows the Mac's camera to Windows apps as **GhostMedia (Windows Virtual
Camera)**, 720p at 30 fps. It uses the virtual cameras of Windows 11, not a driver. An
administrator registers one DLL, and again whenever that DLL changes:

```powershell
cmake --build --preset windows-msvc --config Release --target GhostMediaCamera
./WinDevice/camera/Install-Camera.ps1            # -Remove uninstalls it
```

The Windows camera service loads that DLL, which only passes on finished pictures. The
tray app receives and decodes the video, and offers the camera while it runs. The Mac's
camera is on only while a Windows app uses it, and only with its owner's permission.

The app holds each picture back by 110 ms, because the voice takes that much longer to
arrive. To measure it again, clap in front of the Mac while `GhostMediaWinSyncRecorder
<folder> <seconds>` records the camera and microphone on this PC, then compare the times
in its files.

`GhostMediaWinCameraTests show` offers the camera with a test picture instead. Quit the
tray app first. `live` also reads it back as an app would.

## Installer

`installer/Build-Installer.ps1` makes `out/installer/GhostMedia-<version>-x64.msi` from the
Release build and the signed driver package. It holds the app, the pairing tool, the
camera and the driver, and its version comes from `vcpkg.json`.

This is a developer preview: Microsoft has not signed the driver, so the installer refuses
a PC that is not in Windows test mode, and it never changes boot settings itself. It adds
the public half of the test certificate to the PC's trusted certificates, and says so first.
`GhostMediaSetup.exe` does that and installs the driver. Uninstalling removes the driver,
and the certificate too if the installer added it.

To see what happened, install with `msiexec /i GhostMedia-<version>-x64.msi /l*v install.log`.

## Pairing

Run `GhostMediaPair` (in `tools/pair/`) once, in a terminal. It shows this PC's ID, asks
for the Mac's ID, and saves the Mac as trusted after you compare the ID and approve it.
Enter this PC's ID on the Mac as well. Later connections need no approval.
`GhostMediaPair show` prints both IDs. `GhostMediaPair forget` removes the pairing, and
a running client stops within a second or so.

`GhostMediaWinPairing` under `pairing/` keeps this PC's private key and the pairing in
`%LOCALAPPDATA%\GhostMedia`, encrypted with DPAPI for the current Windows user. A
damaged file is an error; it is never replaced silently.

CTest covers streaming and the capture queue. To check capture on the real output
device, run `GhostMediaWinCaptureTests device`, which plays a near-silent tone.

## Virtual audio driver

`driver/` contains the GhostMedia output device: a 48 kHz stereo 16-bit WaveRT
render endpoint with no hardware behind it. Windows shows it as **Speakers
(GhostMedia)**. It also contains **Microphone (GhostMedia)**, a 48 kHz mono recording
endpoint. `MicrophoneDevice` in `streaming/` supplies its audio through the driver's
properties in `driver/microphone_interface.h`; it records silence when nothing is
supplied. For now any local program can supply it. It keeps real time by itself and never waits for the network. For
now `GhostMediaStreamClient --source system` captures its audio through WASAPI
loopback when it is the default output; the private bridge in
`docs/06-windows-driver-boundary.md` is not implemented yet.

Building needs the Windows Driver Kit
(`winget install Microsoft.WindowsWDK.10.0.28000`):

```powershell
./WinDevice/driver/Build-Driver.ps1             # add -Analyze for code analysis
```

This writes an **unsigned** package to `out/driver/Release/package` and changes
nothing in Windows. To load it on a development PC, from an administrator
PowerShell:

```powershell
./WinDevice/driver/Setup-TestSigning.ps1 -Backup <file.pfx>   # once, then restart
./WinDevice/driver/Install-TestDriver.ps1                     # after every build
./WinDevice/driver/Remove-TestDriver.ps1                      # undoes both
```

Setup trusts a test certificate on that PC and turns on Windows test-signing mode,
which needs Secure Boot to be off. The clock and buffer arithmetic is checked by the `win_driver_render_clock`
CTest. With the driver installed, `GhostMediaWinEndpointTests [seconds]` plays a tone
into the endpoint, captures it back and checks the samples and the clock, and
`GhostMediaWinEndpointTests microphone [seconds]` checks the microphone the same way.
Run that one without a client that uses `--microphone`, which would supply audio too.
