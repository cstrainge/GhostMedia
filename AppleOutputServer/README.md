# GhostMedia Apple output server

This directory is the home for macOS/iOS output-server code. Shared Swift
contracts, protocol bridging, tests, and reusable UI stay here; future platform
hosts supply their own lifecycle, identity, transport, and audio adapters.

The approved macOS application and menu-bar interaction contract is in
[MACOS_UX.md](MACOS_UX.md).

Phase 1 integrates the deterministic shared core through the `GhostMediaCore`
Clang module. `GhostMediaProtocolBridge` converts accepted C ABI results into safe
Swift values, and `GhostMediaAppleHarness` exercises control framing and parsing,
audio profiles, media headers and nonces, and replay bookkeeping without
duplicating protocol schema logic in Swift.

Phase 2 adds `GhostMediaRuntime`, the same OpenSSL 3 userspace runtime consumed by
Windows. It owns Ed25519 identity/certificate operations, pinned mutual TLS 1.3,
TLS exporters, AES-256-GCM, and portable socket I/O. `GhostMediaAppleSecurity`
persists the server ID, PKCS#8 identity material, and trust records in the
device-local Keychain.

Build and test from the repository root:

```sh
xcrun swift build --product GhostMediaAppleHarness
xcrun swift test
xcrun swift run GhostMediaAppleHarness
xcrun swift run GhostMediaAppleHarness --phase2-vectors
xcrun swift run GhostMediaRuntimeTests
xcrun swift build --product GhostMediaMac
```

To run the Swift suite and publish the inspectable macOS executables to the
repository-root `dist/` directory, use:

```sh
tools/build-macos-dist.sh
```

The script also places the required `OpenSSL.framework` beside the executables,
so `dist/GhostMediaAppleHarness-macos-<architecture>` can run directly.

Check local audio output without a network, using a quiet tone or silence:

```sh
xcrun swift run GhostMediaAudioProbe --tone 440 --seconds 5
xcrun swift run GhostMediaAudioProbe --silence --target-ms 15
```

Play one live Windows stream through the default output, using the public test
identities. `--mute` keeps the real output timing but plays silence:

```sh
xcrun swift run GhostMediaReceiverTool --listen 51837 --phase3-test
```

Build the menu bar app, `dist/GhostMedia.app`. Set `GM_SIGN_IDENTITY` to a code-signing
identity so that the Keychain recognizes the app after a rebuild:

```sh
tools/build-macos-app.sh
```

To share it, build `dist/GhostMedia-<version>.dmg` instead. The app in it is signed ad hoc,
so macOS blocks a downloaded copy until its owner allows it under System Settings, Privacy &
Security. Never share a build signed with an Apple Development certificate, which contains
your email address:

```sh
tools/build-macos-dmg.sh
```

The app accepts only the Windows PC paired in its window, and opens no ports until then. To
pair, enter each machine's ID on the other, compare all 52 characters, and approve on both.
`--phase3-test` runs it with the public test identities instead.

Identity and trust are stored in the login keychain. That keeps them encrypted and out of
iCloud, but a backup or Mac migration can copy them. The data-protection keychain that
docs/02 section 4 calls for needs a provisioning profile.

Run the one-shot pre-TLS listener for the Windows control probe:

```sh
xcrun swift run GhostMediaAppleHarness --listen 51837 --allow-plaintext
```

The shared runtime listener binds all IPv4 interfaces, prints the stable test server ID, accepts
one connection, validates and answers `session.hello`, `transport.bind`, and
`stream.open`, then exits. This mode is only for the first interoperability test;
it is not a conformant replacement for the Phase 2 TLS transport.

Run the Phase 3 secure command-line fixture instead when testing synthetic media:

```sh
xcrun swift run GhostMediaAppleHarness --listen 51837 --phase3-test
```

It performs pinned mutual TLS 1.3, exporter-derived AES-256-GCM path validation,
and receives eight synthetic PCM packets into a deterministic discard sink. The
paired Windows command is in [PHASE3_TEST.md](../WinDevice/PHASE3_TEST.md).

The CMake-built shared core, runtime, and C/C++ ABI tests remain available with:

```sh
cmake -S . -B out/build/macos -DGM_BUILD_WINDOWS=OFF -DGM_BUILD_TESTS=ON
cmake --build out/build/macos --target gm_core GhostMediaRuntime
ctest --test-dir out/build/macos --output-on-failure
```

The macOS SwiftUI target is still an application shell. Wiring the proven TLS
engine into the live listener,
DNS-SD, UDP media, and platform audio remain later-phase work. See
[ARCHITECTURE.md](ARCHITECTURE.md) for module ownership and
[INTEGRATION.md](INTEGRATION.md) for the Phase 1 contract.
