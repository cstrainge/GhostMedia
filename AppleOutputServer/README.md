# GhostMedia for Mac

The Mac app is the server. It plays the paired Windows PC's sound, and lets that PC use the
Mac's microphone and camera when the owner allows it. It lives in the menu bar and has a
window for pairing and permissions, described in [MACOS_UX.md](MACOS_UX.md).

There is no iPhone or iPad app. [ARCHITECTURE.md](ARCHITECTURE.md) describes the modules.

## Build and test

You need Xcode 26 or later. From the repository root:

```sh
xcrun swift test
xcrun swift run GhostMediaRuntimeTests
```

Build the app, `dist/GhostMedia.app`, for the kind of Mac you build on:

```sh
tools/build-macos-app.sh
```

Set `GM_SIGN_IDENTITY` to a code-signing identity so that macOS recognizes the app after a
rebuild. Without it the app is signed ad hoc, and macOS may ask again for the Keychain, the
microphone and the camera.

To share the app, build `dist/GhostMedia-<version>.dmg` instead:

```sh
tools/build-macos-dmg.sh
```

It is not notarised, so macOS blocks a downloaded copy until its owner allows it under System
Settings > Privacy & Security. An Apple Development certificate puts your email address in
the app, so the script refuses to use one unless you set `GM_ALLOW_EMAIL_IN_SIGNATURE=1`.

## Pairing and permissions

The app accepts only the PC paired in its window, and opens no ports until then. To pair,
enter each computer's ID on the other, compare all 52 characters, and approve on both.

Pairing allows sound only. The microphone and the camera each have their own switch, off by
default. macOS also asks for each one the first time.

Letting the PC's mouse and keyboard control the Mac is in development. It has its own switch, also off by
default, and macOS needs GhostMedia to be allowed under Accessibility. Using the Mac's own
mouse or keyboard takes control back, and GhostMedia's window ignores the PC's clicks
and keys. The PC's Control key works as Command, and its Windows key as Control.

Identity and trust are stored in the login keychain. That keeps them encrypted and out of
iCloud, but a backup or Mac migration can copy them. The data-protection keychain that
[document 02](../docs/02-discovery-and-security.md) section 4 calls for needs a provisioning
profile.

## Ports

The app listens on TCP 51837 for control, video and input, and on UDP 51838 for audio, on every IPv4
interface. It announces itself with Bonjour as `_ghostmedia._tcp`.

## Known gaps

- It does not react to losing a network interface, or end a session after 12 hours.
- `status.get` is always refused.
- If the app crashes while the PC holds a key or button, `GhostMediaInputGuard` lets go of it.
  Whether macOS still allows that once the app is gone has not been tested.
- It serves one PC at a time, over IPv4 only.

## Logs

The app logs session changes, and audio and video totals once a minute, but never content:

```sh
log show --last 10m --predicate 'subsystem == "com.ghostmedia.output-server"'
```

## Command-line tools

These are for development. `--phase3-test` uses identities that are public in this repository,
so use it only on a network you trust.

| Tool | What it does |
| --- | --- |
| `GhostMediaAudioProbe --tone 440 --seconds 5` | Plays a tone without a network. `--silence` plays nothing audible |
| `GhostMediaReceiverTool --listen 51837 --phase3-test` | Plays one PC's stream. `--mute` keeps the timing but plays silence |
| `GhostMediaHeldProbe` | Checks that a locked pointer never goes home. It needs Accessibility too |
| `GhostMediaPointerProbe` | Checks what injected mouse events do. It needs Accessibility, so put it in an app bundle in Applications |
| `GhostMediaAppleHarness` | Checks the protocol code with fixed inputs. `--phase2-vectors` checks the encryption |
| `GhostMediaAppleHarness --listen 51837 --phase3-test` | Receives eight test packets for [the Windows test](../WinDevice/PHASE3_TEST.md) |

Run one with `xcrun swift run <tool>`. `tools/build-macos-dist.sh` runs the Swift tests, then
puts the harness, the runtime tests and the Windows control probe in `dist/` with the OpenSSL
framework that they need.
