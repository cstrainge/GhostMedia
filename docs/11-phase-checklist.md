# 11. Phase checklist

Status: working checklist for protocol draft 1.0-draft.1. This document tracks
implementation progress by phase and component. The normative protocol and
platform requirements remain in documents 01-09; the delivery order and phase
definitions come from [10. Cross-platform implementation plan](10-implementation-plan.md).

## Checklist legend

- [x] Implemented or prepared in the current repository.
- [ ] Not implemented yet, or requires validation on the owning platform.
- Items marked "partial" have an initial scaffold or proof point, but do not yet
  satisfy the phase exit criteria.

## Phase 0 - baseline and toolchains

Goal: make the protocol revision, supported architectures, reproducible builds,
and fixture ownership explicit.

### Components

- [x] Root CMake project.
- [x] Initial shared C ABI library scaffold.
- [x] Windows service scaffold.
- [x] Swift package or Xcode wrapper for the Apple output-server app.
- [ ] Windows WDK driver stub and package skeleton.
- [ ] Fixture tooling and protocol change log.
- [ ] Header-size/schema linting.

### Shared core

- [x] ABI version and protocol version query surface.
- [x] Error/status registry scaffold.
- [ ] Fake clock interface.
- [ ] CSPRNG interface.
- [ ] Canonical fixture format.
- [ ] Protocol change-log workflow.

### Windows

- [x] MSVC/CMake build preset pinned for the current Windows environment.
- [x] Empty service target builds.
- [ ] Windows SDK/WDK requirements pinned in build docs or presets.
- [ ] Empty WDK driver project builds without installing a driver.
- [x] TLS feasibility spike for Ed25519 leaf-only mutual TLS 1.3 and exporter output.

### Apple output server

- [x] Apple output-server handoff directory and integration notes.
- [x] Clang module map for Swift import of the shared C ABI.
- [ ] Apple toolchains pinned.
- [x] Apple CLI receiver imports and calls the C module.
- [x] Apple TLS feasibility spike with Keychain identity storage and exporter output.

### Exit checks

- [x] Windows builds the core and service scaffold.
- [x] C ABI smoke test builds and passes on Windows.
- [x] macOS builds the core stub.
- [x] Swift calls a version function.
- [ ] Fixture reader round-trips one known fixture on both platforms.
- [x] Both TLS spikes complete the exact v1 handshake and agree on exporter output.

## Phase 1 - deterministic protocol core

Goal: implement pure protocol behavior with no socket or device dependency.

### Components

- [x] Control frame parsing and encoding.
- [x] Bounded JSON validation for v1 control messages.
- [x] Closed-schema checks for requests, results, events, and errors.
- [x] Media header encode/decode helpers.
- [x] Nonce construction helpers.
- [x] Audio profile validation.
- [x] Replay-window bookkeeping.
- [x] Phase 1 protocol state graph for the Apple output-server control side.
- [x] Deterministic queue, jitter, and freshness policy calculations.
- [x] Timing calculations for v1 packet interval, playout target, timestamp window,
  bridge capacity, and send freshness.
- [x] Typed metrics surface for Phase 1 control/session counters.
- [x] Typed core action sink for Phase 1 control transitions.
- [x] Deterministic parser/state mutation and property smoke tests.

### Shared core

- [x] Validates revised roles: Windows `win-client` and Apple `apple-output-server`.
- [x] Validates revised media direction: `win_to_apple`.
- [x] Validates revised event set.
- [x] Rejects stale Mac-client and Windows-to-Mac assumptions.
- [x] Generates deterministic state/action traces through the C ABI.
- [x] Runs fixed-buffer packet-path budget checks.

### Windows

- [x] C++ tests exercise the shared core fixtures.
- [x] Windows control probe uses shared core parsing and framing.
- [x] Dedicated Windows conformance tests record typed core actions.

### Apple output server

- [x] Swift CLI harness uses the shared C ABI without duplicating JSON semantics.
- [x] Apple harness produces byte-identical frames and traces against Windows fixtures.

### Exit checks

- [x] Fragmented/coalesced frame behavior covered by shared tests.
- [x] Malformed JSON and stale schema assumptions rejected by shared tests.
- [x] Basic C ABI smoke coverage exists.
- [x] Duplicate ID and state idempotency tests.
- [x] Queue/profile/freshness edge tests.
- [x] Deterministic parser/state mutation and fixed-budget smoke tests.

## Phase 2 - identity, TLS adapters, and cryptographic vector lock

Goal: prove authenticated transport bytes before real networking.

### Components

- [x] Crypto-layout module.
- [x] TLS exporter context and adapter boundary.
- [x] Identity and trust adapter interfaces.
- [x] Machine-readable vector corpus.
- [x] Shared OpenSSL 3 identity, TLS, exporter, and AES-256-GCM runtime.
- [x] Shared TCP socket boundary used by Windows and Apple harnesses.
- [x] Real mutual-TLS 1.3 sessions run over runtime-owned TCP sockets.
- [x] TLS handshakes enforce the five-second deadline, 32 KiB pre-authentication
  input limit, leaf-only profile, exact ALPN, and constant-time SPKI pinning.
- [x] Runtime TCP connect and accept operations enforce bounded deadlines.
- [x] Epoch lifecycle tests and vectors.
- [x] Replay/rekey grace tests and vectors.

### Shared core

- [x] Header serialization helpers.
- [x] Nonce construction helpers.
- [x] Replay logic scaffold.
- [x] Exporter-context construction.
- [x] AAD construction.
- [x] Key length and nonce length checks.
- [x] AES-GCM call boundary.
- [x] Positive and negative crypto vectors.
- [x] Current and previous-epoch rekey grace helper.

### Windows

- [ ] Client identity protected persistence.
- [x] Self-signed Ed25519 leaf certificate.
- [ ] Local trust records and revocation handling.
- [x] Shared TLS adapter enforcing TLS 1.3, leaf-only mutual authentication,
  pinned SPKI, and `ghostmedia/1`.
- [x] Shared TLS exporter output passes through the shared key-splitting boundary.
- [x] AES-256-GCM media/path provider adapter backed by OpenSSL 3.
- [x] OpenSSL 3 selected for shared Ed25519/X.509 and TLS primitives.

### Apple output server

- [x] Persistent CSPRNG server ID.
- [x] Output-server Ed25519 identity generation and device-local,
  non-synchronizing Keychain persistence.
- [x] Legacy raw Ed25519 Keychain identities migrate to PKCS#8 without changing
  the SPKI or peer ID.
- [x] Expired current-format and legacy certificates renew with the existing key
  without changing the SPKI or peer ID.
- [x] Self-signed Ed25519 leaf certificate.
- [x] Local trust records and revocation handling.
- [x] AES-256-GCM media/path provider supplied by the shared OpenSSL runtime.
- [ ] TLS listener enforcing leaf-only mutual authentication.
- [x] Shared TLS exporter output supplied to the shared core.
- [x] OpenSSL XCFramework selected for macOS and iOS Ed25519/TLS support.

### Exit checks

- [x] Bad leaf, pin, revocation, and wrong peer are rejected.
- [x] Windows and Apple use the same runtime exporter implementation, and both
  TLS peers produce identical exporter bytes.
- [x] Altered AAD, ciphertext, or tag fails in the Windows AES-GCM adapter test.
- [x] Altered AAD, ciphertext, or tag fails in the Apple AES-GCM adapter test.
- [x] Nonce construction, replay edges, and rekey grace are covered by shared tests.
- [ ] No media key is available before an authorized stream.

## Phase 3 - first transport vertical slice

Goal: demonstrate secure Windows-to-Apple UDP audio without a virtual driver or
Core Audio output.

### Components

- [x] Partial: Windows pre-TLS control probe reaches `stream.open` against the Mac harness.
- [x] Windows console control client and media sender for the explicit Phase 3 test fixture.
- [x] Apple CLI output server and media receiver with deterministic discard sink.
- [x] mDNS browse and advertisement adapters. Checked live: with a wrong saved port, the PC
  found the Mac in about 0.4 s and connected.
  - The Mac advertises while it listens, with only `v` and `caps`. Two gaps against
    `02-discovery-and-security.md` section 3: the SRV target is the Mac's own `.local`
    name, and macOS sets the record lifetimes.
- [x] Shared TCP/TLS transport adapter with encrypted loopback I/O.
- [x] IPv4 UDP media transport adapters.
- [x] Synthetic 48 kHz stereo PCM source.
- [x] Deterministic discard sink.
- [ ] Capture trace tooling.
- [ ] Network fault injection tooling.

### Shared core

- [x] Control framing and schema validation used by the Windows probe.
- [x] Media header direction validation for path challenge/response.
- [ ] Full hello, bind, open, path challenge, start, feedback, rekey, stop, and close state flow.
- [ ] Interface-loss actions.
- [ ] Metrics emitted through typed actions.

### Windows

- [x] Pre-TLS framed TCP probe with pinned `server_id` support.
- [x] Local dry-run and loopback smoke coverage for the probe.
- [x] Manual LAN addressing flow documented as authorized test mode.
- [ ] DNS-SD browse limited to an explicitly enabled private interface.
- [x] TLS-backed control connection in the explicit pinned-identity test fixture.
- [x] UDP path validation sender.
- [x] Synthetic PCM packetizer and 5 ms pacer.
- [ ] Client-side connection limits.
- [x] Sender-initiated rekey.

### Apple output server

- [x] Partial: one-shot Mac listener can satisfy the first control probe.
- [x] CLI output server accepts the real TLS control connection in the explicit test fixture.
- [x] Preapproved test-fixture trust path for the Windows client.
- [x] UDP receive, decrypt, replay, and discard-count path for ordered synthetic PCM.
- [x] Deterministic discard sink.
- [ ] Receiver loss and interface-loss behavior.

### Exit checks

- [x] Pre-TLS Windows-to-Mac control/framing probe reaches `stream.open`.
- [x] Loopback secure transport trace.
- [x] Two-host IPv4 trace.
- [ ] IPv6 link-local trace with scope handling.
- [ ] Wi-Fi loss, reorder, duplicate, and flood tests.
- [ ] Windows-initiated path expiry and retry.
- [x] Sender-initiated rekey.
- [ ] Service restart and receiver loss tests.
- [x] 30-minute epoch rollover, run live at the normal 28-minute interval. The
  connection held; the Mac's concealment count was not read.
- [ ] Local stop, revoke, and headless-mode checks.

## Phase 4 - Apple platform-audio output server

Goal: replace the discard sink with reliable audible playback.

### Components

- [x] Swift app shell.
- [x] `AppleAudioOutput` adapter for macOS.
- [x] Output AudioUnit.
- [x] Preallocated PCM ring.
- [x] Partial: system-output-route monitor, not yet tested with real route changes.
- [x] Route-change discontinuity handling.
- [x] Feedback worker.

### Shared core

- [x] Decoded PCM queue/pull API with no Core Audio types.
- [x] Jitter metrics.
- [ ] Output-underflow reporting.
- [ ] Output-running state reporting.
- [ ] Route-change discontinuity interface.

### Windows

- [ ] Continue Phase 3 synthetic source unchanged.
- [ ] Display feedback as telemetry only.

### Apple output server

- [x] Allocate rings before stream start.
- [x] Keep callback limited to ring read and silence fill.
- [x] Keep resampling, logging, Swift allocation, locks, and network work off the callback.
- [ ] Observe current Apple system route only.
- [x] Flush and reprime on route or sample-rate change.

### Exit checks

- [ ] Golden tone and silence playback.
- [ ] System-route and sample-rate changes.
- [ ] Headset removal.
- [ ] Forced underflow.
- [ ] 15 ms, 30 ms, and 120 ms target latency runs.
- [x] Drift simulation.
- [ ] Sleep/wake and app restart.
- [ ] No Apple-attached device inventory or route-selection control exposed to Windows.

## Phase 5 - Windows userspace capture pipeline

Goal: prove service conversion, pacing, freshness, and failure isolation using a
simulated bridge before kernel integration.

### Components

- [ ] Capture worker.
- [ ] Converter and resampler.
- [ ] Packet pacer.
- [ ] Bounded bridge simulator.
- [ ] Service supervisor.
- [ ] Windows configuration API.
- [ ] Windows configuration UI.

### Shared core

- [ ] Reuse profile, freshness, packetization, timestamp, and discontinuity decisions.
- [ ] Keep Windows audio types out of the ABI.

### Windows

- [ ] Simulate fixed PCM producer formats: 44.1, 48, and 96 kHz.
- [ ] Simulate mono, stereo, and surround input.
- [ ] Implement documented downmix behavior.
- [ ] Preserve 100 ms bridge queue and 50 ms freshness limit.
- [ ] Preserve 40 ms send queue and 20 ms freshness limit.
- [ ] Prove no TLS or socket work runs on the producer path.

### Apple output server

- [ ] Run Phase 4 unchanged.
- [ ] Regress conversion and discontinuity behavior.

### Exit checks

- [ ] Golden conversion and downmix files.
- [ ] 50 ms pause scenario.
- [ ] CPU saturation scenario.
- [ ] Blocked network scenario.
- [ ] Queue overflow scenario.
- [ ] Simulated bridge restart.
- [ ] Impulse-based latency report.

## Phase 6 - Windows virtual render driver and bridge

Goal: implement the persistent virtual endpoint without changing proven network or
Apple-device behavior.

### Components

- [x] Partial: WaveRT virtual render driver; loads and plays under test signing.
- [x] Partial: INF and package, test-signed only.
- [ ] Service-SID bridge IOCTLs.
- [ ] Fixed section and event bridge.
- [ ] PnP and power handling.
- [ ] ETW instrumentation.
- [ ] Driver Verifier harness.

### Shared core

- [ ] No shared-core code in the driver.
- [ ] Userspace continues using the existing shared core unchanged.

### Windows driver and device

- [ ] Preallocated blocks.
- [ ] One authorized service-SID handle.
- [ ] Read-only service mapping.
- [ ] Odd/even interlocked commit publication.
- [ ] Epoch invalidation on close, service death, PnP removal, and format change.
- [ ] No allocation, network, or wait in the render path.

### Windows userspace

- [ ] Replace bridge simulator with bridge client.
- [ ] Discard conversion/send queues on epoch change.
- [ ] Initiate documented discontinuity on epoch change.

### Apple output server

- [ ] No redesign from Phase 4/5 receiver behavior.
- [ ] Verify stop, discontinuity, and reprime behavior.
- [ ] Never play stale audio after bridge reset.

### Exit checks

- [ ] Driver Verifier.
- [ ] Applicable WDK/HLK tests.
- [ ] PnP and sleep/resume tests.
- [ ] Service kill/restart tests.
- [ ] Unauthorized attach tests.
- [ ] Stale epoch and handle race tests.
- [ ] 24-hour soak.
- [ ] Playback with no Apple output server, no network, and blocked UDP.

## Phase 7 - release hardening

Goal: produce signed, observable, maintainable platform releases.

### Components

- [ ] Installer and updater.
- [ ] Signed driver package.
- [ ] Configuration and trust UI.
- [ ] Privacy and permission flows.
- [ ] Support bundle.
- [ ] Crash handling.
- [ ] Release automation.

### Shared core

- [ ] Freeze ABI and protocol revision.
- [ ] Publish compatibility policy.
- [ ] Run fuzzing and sanitizers.
- [ ] Version fixtures.
- [ ] Test persisted-state compatibility.

### Windows

- [ ] Signing and distribution.
- [ ] Firewall lifecycle.
- [ ] Service recovery.
- [ ] Rollback.
- [ ] ETW and event policy.
- [ ] Upgrade, uninstall, and diagnostics excluding media and keys.

### Apple output server

- [ ] Signing and notarization.
- [ ] Keychain migration.
- [ ] Launch and relaunch behavior.
- [ ] Permission and output-device UX.
- [ ] Support bundles.
- [ ] Supported-version upgrade tests.

### Exit checks

- [ ] Install, upgrade, downgrade, and uninstall.
- [ ] Revocation.
- [ ] Interface and firewall changes.
- [ ] Soak and leak testing.
- [ ] Fuzz regression.
- [ ] Security review.
- [ ] Signed-package validation.
- [ ] Cross-version matrix.

## Synchronization gates

- [ ] G0 protocol: schemas, byte order, limits, errors, and state graph agree.
- [ ] G1 ABI: ownership, layout, versioning, thread rules, and error/action mapping agree.
- [ ] G2 crypto/identity: SPKI, server ID, exporter context, directions, epochs,
  nonce/AAD, tags, and path failure agree.
- [ ] G3 lifecycle: hello, bind, open, path, start, stop, rekey, close, and
  idempotency agree.
- [ ] G4 timing: timestamps, drops, discontinuity, prime, concealment, and drift
  units agree.
- [ ] G5 transport: mDNS exposure, TLS rejection, socket tuple, and interface-loss
  behavior agree.
- [ ] G6 audio: PCM conversion, channel order, callback ring, feedback, and route
  changes agree.
- [ ] G7 bridge: service SID, descriptor, epoch, memory ordering, and PnP teardown
  agree.

## Current integration checkpoint

- [x] Windows `GhostMediaWinControlProbe` built with the MSVC preset.
- [x] Windows probe dry-run passes.
- [x] Shared core C++ and C ABI tests pass on Windows.
- [x] Real Mac one-shot listener accepted the Windows pre-TLS control probe.
- [x] Probe reached `stream.open` with server ID
  `01234567-89ab-cdef-0123-456789abcdef`.
- [x] Explicit TLS/exporter Phase 3 fixture runs alongside the retained plaintext probe.
- [x] AES-GCM media key/vector lock completed before UDP media is sent.
- [x] Secure UDP path challenge/response implemented for the Phase 3 fixture.
- [x] Synthetic PCM packets sent and received over protected UDP by the Phase 3 fixture.

## Microphone - Mac to Windows

Goal: let Windows apps record from the paired Mac's microphone, with the owner's
permission. This was started at the owner's request before the Phase 6 exit checks, which
`10-implementation-plan.md` would otherwise put first.

### Exit checks

- [x] Mac refuses the microphone until the owner allows it, and the speakers keep playing.
- [x] Permission is remembered across an app restart.
- [x] Voice recorded in a Windows app. The owner reported that it "seemed perfect". Over
  114 s, 22,744 packets arrived and 6 late ones (30 ms) were concealed. The peak level
  matched on both machines (-5.9 dBFS).
- [x] The microphone closes when the recording stops on Windows.
- [x] Mute and unmute during a recording, three times over two recordings. The PC received
  no microphone packets while muted, and the same stream carried on afterwards.
- [x] Permission withdrawn during a recording. The Mac closed the microphone within about
  10 ms, and the PC received `event.stream.stopped` and no more audio.
- [x] Permission restored during a recording brings the microphone back. The PC received
  one `event.microphone.permitted`, sent one `stream.start`, and had audio 0.82 s later.
- [x] Speakers stay free of static when a recording starts or stops. The owner heard some
  twice, short and "glitchy". macOS restarts the speaker hardware, often several times,
  whenever the microphone opens or closes. The output now fades around each change. After
  that the owner heard none in 18 starts and stops with music, 14 of them with repeated
  restarts, all inside the fade.
- [x] Echo removal with music playing, at speaker volume 54 on the Mac's built-in speakers.
  The owner heard no music in a 14 s recording. The PC-side peak was about -54 dBFS for 3 s
  with music and apparently no speech, against -13 to -5 dBFS with speech.
- [ ] Echo removal at high volume, over a longer run, and with other speakers.
- [ ] Input-device change, sleep, and Wi-Fi loss during a recording.

Known limits:

- Opening the microphone takes 0.8 to 0.9 s, nearly all of it in macOS voice processing,
  so speech in that time is lost.
- macOS turns other audio down by 4 dB while the microphone is open, the least that Apple's
  setting allows. The owner noticed no change in the music.
- Music dips for about 0.6 s when a recording starts and 0.35 s when it stops, which is the
  fade that hides the restarts.

## Camera - Mac to Windows

Specified in `02-discovery-and-security.md` section 4, `03-control-protocol.md` section 4.7
and `04-media-protocol.md` section 6.

- [x] Second TLS connection during a session, without disturbing it (loopback).
- [x] H.264 encoder at 720p and 1080p; its output decodes from the bytes alone.
- [x] Single-use attach token, permission, withdrawal, camera failure, keyframe requests and a
  slow network, over real TLS on loopback with a fake camera.
- [x] Camera permission separate from the microphone's, off by default and remembered.
- [x] A real camera, live in the Windows Camera app and in Discord (2026-12-22). The PC had its
  first frame, which is black, 92-233 ms after a start; the first picture followed about
  0.6 s later in the one start measured.
- [x] Audio compared with the camera on and off (Wi-Fi, 720p). Off: 5 minutes, none late or
  concealed. On, with the microphone: 4 minutes, none late or concealed. An earlier
  10.5 minutes with the camera alone concealed 1 packet of about 127,000.
- [x] Audio lost at a microphone start is the Mac's own doing: reopening the speakers takes
  about 0.65 s, and 89 packets arrived too early to buffer. None were missing. The user
  accepts this dip for now.
- [x] Sound against picture, as one program on the PC receives them. 14 claps put the voice
  111 ms after the picture (standard deviation 13 ms). With Windows delaying the picture by
  110 ms, 8 claps averaged 5 ms, within the method's error. No drift within a minute. A
  change to the microphone's delay changes this too.
- [ ] Sound against picture as the other side of a call receives them.
- [ ] Two slow microphone starts, both seen once: 4.4 s, mostly macOS restarting its audio
  component service, and 3.4 s on the PC before it asked the Mac, unexplained.
- [ ] The camera's total delay, and switching between two cameras.
- [ ] Unplugging, sleep and Wi-Fi loss while the camera is live.
