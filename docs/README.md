# GhostMedia protocol design

Status: **proposed specification, version 1.0-draft.1**. Date: 2026-09-08.
GhostMedia 0.2.0 implements sound, microphone, camera, and a shared mouse, keyboard and
clipboard, between one Windows PC and one Mac. Parts of the design are not built, such as the Opus format, the private link between
driver and service, and an iOS app. The [main README](../README.md) says what works today.

GhostMedia presents a persistent Windows playback device and delivers its audio
to a configured Apple output server over the network. Windows development belongs in
`WinDevice/`. The macOS application belongs in `AppleOutputServer/`; an iOS application
uses the same output-server role.
Version 1 also carries the Apple microphone and camera to Windows when both sides
support them and the owner of the Apple device permits each one.

## Read in this order

1. [Architecture and requirements](01-architecture.md): ownership, guarantees,
   scope, identifiers, and the normative baseline.
2. [Discovery and trust](02-discovery-and-security.md): mDNS/DNS-SD, addressing,
   identity provisioning, TLS, authorization, and UDP keys.
3. [TCP control protocol](03-control-protocol.md): framing, types, every v1
   operation, capability negotiation, errors, and transaction semantics.
4. [UDP media protocol](04-media-protocol.md): byte layout, authenticated
   encryption, path validation, replay protection, packetization, and MTU.
5. [Audio and timing](05-audio-and-timing.md): formats, clock mapping, jitter,
   loss, drift, pacing, and latency accounting.
6. [Windows driver/service contract](06-windows-driver-boundary.md): local
   interface design, buffer ownership, timekeeping, and failure containment.
7. [Lifecycle and recovery](07-lifecycle-and-recovery.md): state machines,
   reconnect rules, limits, observability, and failure handling.
8. [Microphone and camera constraints](08-future-media.md): the original
   requirements, where each is now specified, and the rules for further extensions.
9. [Conformance and examples](09-conformance.md): end-to-end trace, acceptance
   tests, byte examples, and cross-platform verification requirements.
10. [Cross-platform implementation plan](10-implementation-plan.md): phased
    Windows/macOS delivery plan, shared C ABI core, synchronization gates, and CI.
11. [Phase checklist](11-phase-checklist.md): trackable phase-by-phase component
   checklist and current integration checkpoint.
12. [Shared keyboard, mouse and clipboard](12-input-and-clipboard.md): crossings,
    arrangement, relative movement and the clipboard.
13. [Groups, devices and routes](13-groups-devices-and-routes.md): proposal for 0.3, not
    built. Several computers, with either end providing any device.
14. [Sessions between members](14-sessions-between-members.md): a proposal for 0.3, sessions,
  devices and streams without fixed roles.

The repository-wide convention for inspectable final build artifacts is defined
in the [repository and build strategy](10-implementation-plan.md#repository-and-build-strategy).

## Normative language and precedence

MUST/MUST NOT identify interoperability or safety requirements. SHOULD identifies
a default that may be changed with a documented implementation reason. MAY is
optional. A proposed requirement is still normative *within this draft*; this
does not imply production readiness or a published Internet standard.

The wire definitions in documents 02-04 take precedence over narrative examples.
Document 05 defines media semantics; document 06 defines the local Windows ABI.
The numeric limits table in document 07 is the central limits reference. A
contradiction is a specification defect to fix before implementing that behavior,
not permission for each platform to select its own interpretation.

## Fixed v1 decisions

| Area | Decision |
| --- | --- |
| Discovery | mDNS with DNS-SD service `_ghostmedia._tcp.local.` |
| Apple output server / media receiver | macOS/iOS output app advertises and accepts TCP |
| Windows control client / media sender | Windows service browses configured servers, connects, and coordinates stream lifecycle |
| Control | Length-prefixed UTF-8 JSON over mutually pinned TLS 1.3 over TCP |
| Media | Custom GMA/1 datagrams over unicast UDP, directional AES-256-GCM protected |
| Required audio | 48 kHz, stereo, signed 16-bit little-endian PCM, 5 ms packets |
| Optional audio | Explicitly advertised Opus stereo, 48 kHz clock, 10 ms packets |
| Network scope | One directly reachable peer; LAN first; no relay or NAT traversal |
| Routing | Windows selects one configured Apple output server; the Apple app follows its local system-default output route |
| Driver behavior | Device remains present and advances independently of consumers |
| Recovery | Fresh session, keys, stream IDs, and playout buffer after reconnect |
| Trust bootstrap | Bilateral local approval of full SPKI fingerprints via an independent channel; no TOFU |

A compressed profile is optional. An uncompressed implementation can conform to
v1. No implementation may silently substitute plaintext TCP, unauthenticated UDP,
audio over TCP, a different format, or an unadvertised capability.

## Standards used

The following primary references were checked while drafting. Their established
mechanisms are used where specified; GhostMedia's messages, policies, constants,
and state machines are project design choices.

- [RFC 6762: Multicast DNS](https://www.rfc-editor.org/rfc/rfc6762)
- [RFC 6763: DNS-Based Service Discovery](https://www.rfc-editor.org/rfc/rfc6763)
- [RFC 8446: TLS 1.3](https://www.rfc-editor.org/rfc/rfc8446), especially section 7.5
- [RFC 8259: JSON](https://www.rfc-editor.org/rfc/rfc8259)
- [RFC 5116: Authenticated encryption interface](https://www.rfc-editor.org/rfc/rfc5116)
- [RFC 8085: UDP usage guidelines](https://www.rfc-editor.org/rfc/rfc8085)
- [RFC 6716: Opus](https://www.rfc-editor.org/rfc/rfc6716)
- [Microsoft: developing a WaveRT miniport](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/developing-a-wavert-miniport-driver)
- [Microsoft: SYSVAD sample](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/sample-audio-drivers)

Before release: validate the chosen TLS library's exporter and certificate-pin
support on both platforms, review the custom media protection composition,
complete the tests in document 09, and arrange service-name registration as
appropriate. The service name and ALPN token in this draft are project identifiers,
not assertions of an existing IANA registration.
