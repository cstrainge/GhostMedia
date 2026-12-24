# Apple output-server architecture

## Goals

- Build and test the Apple code without opening Xcode.
- Compile the authoritative portable C++ core directly into Apple products.
- Share orchestration, models, protocol bridging, and suitable SwiftUI views
  between macOS and iOS.
- Keep lifecycle, identity storage, listener policy, and audio behind explicit
  platform adapters.
- Keep platform audio callbacks independent from SwiftUI, networking, decoding,
  allocation, and locks.

## Current modules

Each target depends on those to its right, where the names leave out `GhostMedia`.

| Target | Depends on |
| --- | --- |
| `GhostMediaMac`, the app | `AppleUI`, `Receiver`, `Input`, `Video`, `AppleCore` |
| `GhostMediaInputGuard`, a helper | `Input`, `ProtocolBridge` |
| `GhostMediaReceiver` | `Audio`, `Video`, `Input`, `AppleSecurity`, `ProtocolBridge`, `Runtime`, `AppleCore` |
| `GhostMediaAppleUI` | `AppleCore` |
| `GhostMediaAudio` | `AudioRealtime`, `ProtocolBridge` |
| `GhostMediaInput` | `Cursor`, `ProtocolBridge` |
| `GhostMediaAppleSecurity` | `ProtocolBridge`, `Runtime` |
| `GhostMediaProtocolBridge`, `GhostMediaRuntime` | `Core` |
| `GhostMediaVideo`, `GhostMediaAppleCore`, `GhostMediaAudioRealtime`, `GhostMediaCursor` | None of ours |

`GhostMediaCore` compiles the same C++ sources consumed by the Windows CMake
build. Its public surface is the C ABI in `shared/include/ghostmedia/gm_core.h`.

`GhostMediaProtocolBridge` owns Swift lifetime, buffer, string, and error mapping
around that C ABI. Other Swift targets should not call the raw C API directly.

`GhostMediaRuntime` is the shared C++ userspace runtime. It owns
portable TCP and UDP socket operations, OpenSSL TLS 1.3, pinned Ed25519 peer validation,
certificates, exporters, and AES-256-GCM. It is separate from `GhostMediaCore` so deterministic
protocol logic remains free of I/O and third-party crypto dependencies.

`GhostMediaAppleSecurity` owns Apple Keychain persistence for the server ID,
PKCS#8 identity material, and trust records. Cryptographic operations delegate to
`GhostMediaRuntime`; Apple code does not maintain a second TLS or AES provider.

`GhostMediaAppleCore` contains types describing the Apple host, application state,
and output-service boundary, and the DNS-SD advertisement. It must not parse control JSON, construct media
packets, or duplicate protocol state transitions.

`GhostMediaAppleUI` contains reusable Apple UI. Views consume snapshots and send
user intent to an injected service. They do not own sockets, Keychain records,
audio units, or protocol state.

`GhostMediaMac` is the macOS composition root. It creates macOS-specific adapters
and injects them into shared layers. It has the menu bar icon and the window.

`GhostMediaAppleHarness` is a command-line fixture from the first phases, and the app does
not use it. It feeds
deterministic control and media fixtures through `GhostMediaProtocolBridge` and
prints the resulting typed values. Its `--phase2-vectors` mode checks identity,
exporter-context, AES-GCM, and an in-memory pinned mutual-TLS 1.3 handshake. Its explicit
`--listen ... --allow-plaintext` mode provides the one-shot TCP endpoint required
by the first Windows probe. Its explicit `--listen ... --phase3-test` mode adds
pinned mutual TLS, exporter-derived AES-GCM UDP path validation, and an ordered
synthetic PCM discard sink using test-only identities. It has no DNS-SD or Apple
audio-output path.

`GhostMediaAudioRealtime` is the C++ PCM ring and Core Audio render callback. The
callback runs no Swift and never allocates, locks, logs, or waits.

`GhostMediaAudio` owns `AppleAudioOutput`, the macOS adapter that plays through the
system-default output and reopens when that device or its sample rate changes. Each
route has an epoch and sample rate; writes for an earlier epoch are rejected, so the
producer must reprime. `PlayoutEngine` runs on one worker: it pulls from the shared
jitter buffer, resamples to the device rate with a drift correction of at most 300
ppm, and tops up the ring. `PlayoutMixer` adds up what several engines write, each at the pace
of its own sender, and turns the sum down if it is too loud. `AppleMicrophoneCapture` records the microphone.

`GhostMediaVideo` captures the camera and encodes it as H.264.

`GhostMediaInput` lets the client control the pointer and keyboard. `InputTarget` decides what to do and
what to release, without a thread, clock or connection of its own. `MacInputEvents` builds and
posts the macOS events, and `MacInputDesk` watches the screens, the lock and this Mac's own
mouse and keyboard. `MacKey` turns HID usages into macOS keys. `GuardedInput`
tells `GhostMediaInputGuard`, a separate process that the app starts, what is held, so that it
can release it if the app crashes. `MacInputDesk` tells that a game has locked the pointer by nudging
it, and `PointerPicture` notices one hidden behind an empty picture. `GhostMediaCursor` makes one C call that Swift cannot make.

`GhostMediaReceiver` is the live server that the app runs through `LiveOutputServer`.
`ReceiverServer` serves the pinned clients over TLS, one session each, and answers control
requests. `ConnectionAcceptor` lets them open their video and input connections during a
session. `LiveMicrophone`, `LiveCamera` and `LiveInput` apply the owner's permission. The microphone
and the camera are opened once and serve every session that starts them; the camera is opened at the
largest size in use, and each session has its own encoder. Every session may keep its input
connection open, and `LiveInput` gives control to one at a time and refuses the others when they
enter. `LiveClipboard` shares the clipboard with every
session, and `ClipboardGroup` decides whose copy is the newest. `LocalPairing` keeps the
identity and the pairing. `MediaHub` owns the UDP
socket and `PlayoutMixer` on one real-time thread, which also runs a `MediaWorker` for each
session. The worker owns its session's `PlayoutEngine`, answers path challenges, and sends
feedback.
It does not yet react to interface loss or enforce the 12-hour session limit.
`GhostMediaReceiverTool` runs it from the command line with the public test identities.

`GhostMediaAudioProbe` plays a local tone or silence through `AppleAudioOutput` and
prints its counters.

## Planned adapter targets

| Target | Responsibility | Expected portability |
| --- | --- | --- |
| `GhostMediaAudio` (extend) | iOS output adapter | Shared primitives; separate macOS/iOS output adapters |
| `GhostMediaDiagnostics` | Typed local metrics and privacy-safe support data | macOS and iOS |

The package graph points toward the shared contracts and protocol bridge. Platform
hosts may depend on adapters; shared core and UI never depend on a platform host.

## Adding the iOS host

Create a thin `GhostMediaIOS` application target that imports the existing shared
targets, then supplies iOS implementations for foreground/background lifecycle,
local-network permission, Keychain access, listener publication, route handling,
and audio-session behavior. Socket, TLS, identity, and media cryptography remain
in `GhostMediaRuntime`; the host must not fork schemas, packet validation,
cryptography, transport mechanics, or protocol state transitions.

When iOS cannot continue its listener or audio output under system lifecycle rules,
the host withdraws discovery and stops the active stream as required by the
protocol. The architecture permits an iOS host without assuming macOS lifecycle
behavior applies to it.

## Build boundaries

Swift Package Manager is the source-of-truth build graph for the shared modules and
command-line verification. `tools/build-macos-app.sh` puts the app bundle together and signs
it; there is no Xcode project.

The release `.app` MUST embed the matching `OpenSSL.framework` in
`GhostMedia.app/Contents/Frameworks/` and sign it with the application, as that script does.
The command-line tools have the framework beside them instead. Nothing is notarised yet.
