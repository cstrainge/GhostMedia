# GhostMedia Shared Core

The shared core is a portable C++20 static library with a C ABI. Platform code owns
sockets, TLS, DNS-SD, threads, clocks, device APIs, key stores, and audio codecs;
the shared core owns deterministic wire parsing and byte layout helpers.

## Apple integration surface

Swift imports the public C ABI through the Clang module map at
`shared/include/module.modulemap`:

```swift
import GhostMediaCore
```

`Package.swift` builds the core for the Mac app, and CMake builds it for Windows. Both apps
use its parsing, media headers, nonces and replay checks directly, and do not repeat the
message rules in their own code.

## Phase 2 crypto and identity vectors

The shared C ABI exposes the deterministic parts of the Phase 2 security
contract. Platform TLS and certificate parsing stay outside the core, but adapters
must feed their observed facts and exporter bytes through these functions:

- `gm_identity_encode_peer_id` for lowercase no-padding base32 peer IDs from the
	32-byte SPKI SHA-256 digest.
- `gm_tls_peer_policy_validate` and `gm_trust_record_authorizes` for the v1
	leaf-only mutual TLS policy observation and local trust decision.
- `gm_crypto_build_exporter_context` for the exact 32-byte SHA-256 TLS exporter
	context.
- `gm_crypto_split_exporter_output` for the 64-byte exporter output split into
	media and path keys.
- `gm_media_build_aad`, `gm_media_build_nonce`, `gm_crypto_validate_aead_inputs`,
	`gm_replay_window_accept`, and `gm_epoch_window_accept` for media packet
	admission and rekey overlap.

The machine-readable fixture corpus is in
`protocol/vectors/phase2_crypto_vectors.json`, and the portable lock test is
`gm_phase2_vectors_tests`. Any change to SPKI form, exporter context, AAD, nonce,
replay, or rekey semantics should update the fixture and this test together.
