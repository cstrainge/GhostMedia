# 04. UDP media protocol

## 1. GMA/1 datagram and AEAD

GMA/1 is unicast UDP only. It uses the per-stream, directional AES-256-GCM media
and path keys from document 02. A datagram is a 64-byte header, ciphertext, and a
16-byte GCM tag. All integers are unsigned big-endian; reject datagrams under 80
or over 1,500 bytes before decrypting.

```text
offset size field
0      4    magic: ASCII "GMA1"
4      1    version: 1
5      1    kind: 1 AUDIO, 2 PATH_CHALLENGE, 3 PATH_RESPONSE, 4 FEEDBACK
6      2    flags: 0 in v1
8      16   session_id: raw bytes decoded from control hex
24     4    stream_id
28     1    direction: 1 WIN_TO_APPLE, 2 APPLE_TO_WIN
29     3    reserved: 0
32     4    key_epoch: 1..4294967295
36     8    sequence: per-direction, per-epoch u64
44     8    media_timestamp: source frame, or 0 for path/feedback
52     4    payload_length: plaintext bytes excluding tag
56     8    reserved: 0
64     N    ciphertext of exactly payload_length bytes
64+N   16   AES-256-GCM tag
```

Header bytes 0..63, exactly as received, are AEAD AAD. The nonce is
`uint32_be(key_epoch) || uint64_be(sequence)`. AUDIO and FEEDBACK use the
directional `media_key`; path packets use that direction's `path_key`. Direction
must name the sender and match the authenticated peer's socket role. It is AAD, so
neither endpoint may rewrite it.

Each direction chooses a fresh CSPRNG u64 initial sequence after deriving an epoch
and increments it before every encryption attempt, including a failed send. It never
wraps, resets, persists, or reuses a value in that epoch. The Windows media sender
initiates rekey before 2^32 packets, 30 minutes, or sequence exhaustion through
`stream.rekey` in document 03. Keep one
1024-sequence replay window per `(stream_id, direction, key_epoch)` and advance it
only after successful AEAD authentication. Drop duplicates and packets over 1023
behind the highest authenticated sequence.

Before AEAD, validate datagram atomicity (drop API-reported truncation), magic,
version, kind, flags, reserved bytes, authorized IP:port, session/stream/epoch,
direction, declared length, and replay eligibility. A failed tag is a silent drop.
Unknown or mismatched input creates no state, response, worker job, or log entry.

The receive loop first performs only fixed-size header and source-tuple classification.
It reserves at least 75 percent of packet-processing iterations and AEAD budget for
currently path-authorized tuples; unknown or mismatched tuples cannot consume that
reserve. Unknown/mismatched tuples together receive at most 128 datagrams or 128 KiB
per rolling second (burst 256/256 KiB), with 8 datagrams per source per second. An
authorized stream receives at most 500 datagrams per second; all authorized streams
together at most 2,000. A tuple is also capped at 300 datagrams or 360 KiB per
second (burst 600/720 KiB). Apply all limits before AEAD, including invalid-tag and
replayed packets, and schedule authorized streams fairly. Classification uses fixed
storage and never creates a tuple entry for an unknown packet.

## 2. Path validation

`transport.bind` commits the only candidate UDP tuple: TCP peer address plus the
UDP port supplied over authenticated control. After the Apple output server accepts
`stream.open`, Windows media sender enters `probing` and sends a `PATH_CHALLENGE` in
the Windows-to-Apple direction. Its plaintext is exactly one fresh 96-bit CSPRNG
value. The Apple media receiver returns the same 12 bytes in `PATH_RESPONSE` using
its Apple-to-Windows path key and a new sequence. It never echoes ciphertext, header,
or received sequence.

Send at most three challenges, one per second, and at most eight per stream per
minute. Retain at most three outstanding values for the five-second candidate
deadline. A matching authenticated response consumes its value and authorizes that
tuple for the Windows sender, stream, and epoch for 30 seconds. Unknown, expired,
duplicate, or unmatched responses are dropped. Deadline failure leaves the stream
unstarted or stops it. Receiving a challenge never starts audio: the Apple receiver
responds only for its authenticated candidate tuple, and Windows sends `stream.start`
only after it validates the response. While a stream is sending, Windows refreshes
its authorized path no later than 25 seconds after the prior successful response; a
refresh failure stops the stream before its 30-second authorization expires. Rekey requires a new challenge;
at most two paths exist during the five-
second old-epoch grace. Any other address/port change requires a new TCP session.

## 3. Payload rules

This section describes the speaker stream; the microphone's rules follow it. AUDIO has
an active nonzero stream and epoch, Windows-to-Apple direction, and a negotiated profile. Its `media_timestamp` belongs to the Windows media sender and is
the source-frame timeline after conversion to that profile's network sample rate.
PCM is interleaved signed 16-bit little-endian samples, exactly
`frames_per_packet * channels * 2` bytes: 960 bytes for the baseline 48 kHz,
stereo, 240-frame profile. Its timestamps are aligned to its first timestamp by
240 frames. Opus is one complete RFC 6716 packet, 1..1,128 bytes, decodes to 480
frames, and timestamps align by 480. The first timestamp may be any u64 chosen by
Windows; whole-packet gaps are permitted after sender queue drops. Reject nonaligned timestamps,
wrong lengths, codec, layout, stream, epoch, or direction before allocation/decode.

Send one packet per profile interval. On source overrun drop the oldest complete
block and advance timestamp. PCM underrun sends timestamped silence. Opus underrun
sends an encoded silent frame or reports a discontinuity and restarts. Never delay
stale samples to preserve transport sequence.

FEEDBACK has an active stream/epoch, Apple-to-Windows direction, zero timestamp, and
exactly this 32-byte plaintext:

```text
0  4 stream_id (equals header stream_id)
4  4 key_epoch (equals header key_epoch)
8  8 rendered_media_timestamp
16 4 target_buffer_us
20 4 buffered_us
24 2 loss_permille: 0..1000
26 2 late_permille: 0..1000
28 4 flags: bit 0 output_running, bit 1 output_underflow_since_last; others 0
```

The Apple output server sends one feedback every 500 ms while active. Windows accepts one per stream
per 250 ms and ignores malformed, stale, inactive, or wrong-epoch feedback. It is
untrusted telemetry: it cannot allocate memory, change driver or security state,
alter format, or trigger an unsolicited control message. Missing feedback for three
seconds stops that stream with `REMOTE_OUTPUT_LOST` but leaves its session usable.

Microphone AUDIO has the Apple-to-Windows direction and exactly 480 bytes: 240 mono
frames. The Apple sender owns its `media_timestamp`, which advances by 240 per packet.
While muted it sends nothing, but the timeline keeps advancing; Windows plays a gap as
silence and never closes or restarts the stream because of one. The sender transmits
only to the tuple of an authenticated PATH_CHALLENGE received on this stream within the
last 30 seconds. The microphone stream has no FEEDBACK.

Every receiver checks that a packet's direction belongs to its stream: speaker audio on
the microphone stream, and the reverse, are dropped.

## 4. Receiver playout

After authenticated profile validation, the Apple media receiver inserts by Windows
media timestamp. Keep the first authenticated packet for a timestamp; drop packets
over 120 ms late or 250 ms early. It tracks and reports rendered timestamps but never
generates or renumbers the Windows source timeline.
The jitter buffer holds at most 300 ms, `ceil(300 ms / packet_interval)` packets,
or 64 KiB of encoded/PCM packet storage per stream, whichever comes first. This
supports the maximum 120 ms target plus reordering headroom for both v1 profiles.
An overflowing packet is dropped without moving playout. Start, stop, close, format
change, or excessive gap flushes jitter, decoder, and playout. Rekey retains buffered
audio and accepts both old and new epochs during the defined overlap; it does not
flush or reprime a healthy stream.

At each expected timestamp, render if present; otherwise conceal and advance without
waiting or rewind. PCM concealment is a 5 ms decay then silence; Opus uses PLC for
its 10 ms interval. Receive, AEAD, decode, insertion, and statistics run outside
the real-time callback. Its preallocated PCM ring holds at most 100 ms; underflow
emits silence and overflow drops oldest complete frames without blocking callback.

## 5. Mandatory tests

Publish and run byte-exact synthetic vectors for exporter inputs/output, both
directional media/path keys, header, nonce, plaintext, ciphertext, and tag. Test
altered AAD/ciphertext/tag, random initial sequences, failed sends, 1024-window
edges, duplicate/reordered packets, Windows sender epoch transition with Apple
receiver overlap, expired and altered path responses, and every ingress budget.
Fixtures contain no production identity, key,
session, or audio. Prove unauthenticated input cannot advance replay, validate a
path, allocate a stream buffer, refresh liveness, trigger a response, or reach
decode/playout.

## 6. Camera connection

Camera frames do not use GMA/1. They travel on a second TCP connection from Windows to
the server's control port, with the same TLS profile and pinned identities. It MUST NOT
delay the control connection or either audio stream. All integers are big-endian.

Within 2 seconds of TLS completion Windows sends one 56-byte attach message, and then
nothing else:

```text
offset size field
0      4    magic: ASCII "GMV1"
4      16   session_id: raw bytes decoded from control hex
20     4    stream_id: nonzero
24     32   attach token: raw bytes decoded from control hex
```

The server compares the token in constant time and checks that the connection has the
session's peer identity. An unknown, used, expired or mismatched attach closes only that
connection, without a reply. A control frame always starts with a zero byte, so the first
four bytes tell the two kinds of connection apart.

The server then sends frames, each a 24-byte header followed by its payload:

```text
offset size field
0      4    magic: ASCII "GMVF"
4      4    flags: bit 0 keyframe; others 0
8      4    payload_length: 1..1,048,576
12     4    reserved: 0
16     8    capture_time_us: the server's monotonic clock
24     N    one H.264 access unit in Annex B format
```

The video is progressive, BT.709 and video range, without B-frames, in the size that
`stream.open` fixed. The first frame of a connection is a keyframe. Every keyframe is an
IDR picture that carries its SPS and PPS. The server sends a keyframe on request and at
least every 10 seconds. `capture_time_us` increases from frame to frame, only differences
between values have a meaning, and it is unrelated to the microphone's timestamps. While attached,
the server sends at least one frame per second: black before the first picture, or a repeat
of the last one with a new time while the camera pauses.

When the connection falls behind, the server skips frames before encoding them, so that at
most about 100 ms waits to be sent. That needs no keyframe. If a frame is lost after
encoding, the next frame sent is a keyframe.

Windows checks the whole header before it allocates or reads the payload. It closes the
connection on a wrong magic, unknown flag, nonzero reserved field, length outside the
limits, a first frame that is not a keyframe, a time that does not increase, or a decoded
picture of another size. It also closes it when no frame arrives for 3 seconds. After a
decoding error it requests a keyframe and discards frames until one arrives. The payload is
untrusted: it is decoded in the user's own GhostMedia process and never in the driver or in
the Windows camera service, which only receive finished pictures.
