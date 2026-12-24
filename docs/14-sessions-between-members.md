# 14. Sessions between members (proposal)

This replaces the fixed roles of documents 02 to 04 for 0.3. What it does not mention stays
as it is: framing, limits, error codes, liveness, media packets and the separate TLS
connections for video, input and clipboard. 0.3 does not talk to 0.2.

## 1. Two words instead of two roles

- The **opener** is the member that opened the TLS connection. The **acceptor** is the other.
  It decides only what has to differ between two ends, and says nothing about who provides
  a device. The opener takes the client's part everywhere: odd control numbers, key direction
  1, even stream IDs, and the pings.
- The **provider** and the **user** of a stream are the `from` and `to` of its route.

Every member listens and may connect. Both ends may send requests. Each end numbers its own,
strictly increasing, and answers the other's in order, so the two series are independent.
The rate limits of document 03 apply to each end separately, with two changes: 16
`stream.open` per 10 seconds, and 10 state-changing requests per second with a burst of 20.
A session starts five kinds of stream at once, and may have several of a kind.

Control connections set `TCP_NODELAY`, so that an answer followed by a request does not wait
for an acknowledgement.

## 2. Finding and connecting

- The TXT record has `v` = `2` and an optional `label`. `caps` is gone. It still holds no
  identity. A record with `v` = `1` means that GhostMedia on that computer needs the update.
- The ALPN is `ghostmedia/2`.
- The opener does not know who is at an address, so both ends allow the keys of all other
  members and read the peer's digest after the handshake. They check it against the
  configuration of that moment. A member may remember which address was whom to avoid
  needless connections, but only as a hint.
- `server_id` is gone. The key is the identity.

**One session for each pair of members.** When a new connection completes its hello and a
session with that member exists:

1. The same end opened both, or the `boot_id` is different: the new one replaces the old.
2. Otherwise the one opened by the member with the lower raw key stays. The other is closed
   with reason `duplicate`. Its opener does not retry while it has the other session itself.
   Without one it tries again after a second: the other end may still hold a session that a
   lost network has ended, until its liveness check notices.

The opener of the session also opens its video, input and clipboard connections.

## 3. Hello

The opener sends `session.hello` within two seconds, and the acceptor answers:

```json
{"v":2,"id":1,"type":"session.hello","versions":[2],"boot_id":"<uuid>","udp_port":49152,
 "group":{"id":"<32 lowercase hex>","term":1,"revision":4,"sha256":"<64 lowercase hex>"}}
{"v":2,"id":1,"type":"result","result":{"version":2,"boot_id":"<uuid>","udp_port":51838,
 "session_id":"<32 lowercase hex>",
 "group":{"id":"<32 lowercase hex>","term":1,"revision":3,"sha256":"<64 lowercase hex>"}}}
```

Labels come from the configuration. A different group ID closes the connection. The same term
and revision with another `sha256` is an error that both computers show (document 13 section
11), and the connection is closed. `transport.bind` follows as now, sent by the opener.

**Joining.** A computer without a group leaves `group` out, and only a hub accepts that, only
from a key that its user has just approved. The hub signs a configuration with the new member
before it answers. The new computer reads it, and then has a group. That uses the approval up,
so a computer that is removed later needs a new one. A member that has lost its files gets the
configuration again from the hub without an approval.

## 4. Passing on the configuration

If the versions differ, the end with the older one fetches the newer. Until it has applied
it, neither end sends `stream.open` or `stream.start`, and an answer to one that crossed is
`STATE_CONFLICT`, retryable. Running streams go on, except those that the newer one no longer
covers. If the older end cannot accept the newer one within 10 seconds, it sends
`session.close` with the reason `group_invalid`, `group_unknown_hub` or `group_not_a_member`,
and both computers show it.

An end whose new configuration no longer has the other end as a member sends `session.close`
with the reason `removed`, and then drops the session.

```json
{"v":2,"id":2,"type":"group.read","term":1,"revision":4,"offset":0}
{"v":2,"id":2,"type":"result","result":{"revision":4,"size":552,"data":"<base64>","signature":"<base64>"}}
```

`data` holds up to 3,072 bytes from `offset`, and `signature` is in every answer. The reader
checks the size against the limits of document 13 before it reserves memory, and checks the
whole as section 11 there says. `NOT_FOUND` means that the other end no longer has that
version. Revision 0 asks for the last one that the other end has of that term, and the result
says which it is. A reader that missed takeovers asks for the earlier terms in order that way.

`event.group.changed`, with `term`, `revision` and `sha256`, tells the other end about a newer one
during a session. When a member applies a configuration, it stops the streams that no route
covers any more and closes the sessions with computers that are no longer members, at once.

It also tells the other end about each stream that it stopped this way: with `stream.close`
if it had opened the stream, and with `event.stream.stopped`, reason `no_route`, if not. The
other end may skip this configuration and go to a later one that has the route again, and
would otherwise keep a stream that nobody else knows. `NOT_FOUND` in answer to a request about
a stream means the same: the asking end drops it and may open a new one.

## 5. Devices

`device.list` returns what the other end has, in ascending order of ID and up to 8 at a time,
which is the parser's limit for a list. `after` is the last ID already read:

```json
{"v":2,"id":3,"type":"device.list","after":"0"}
{"v":2,"id":3,"type":"result","result":{"name":"STUDIO-PC","input":"ready","clipboard":"ready","more":false,"devices":[
  {"id":"8412907731","kind":"sound","part":"provide","label":"GhostMedia Speakers","state":"ready"}]}}
```

`id` is a random nonzero u64 in decimal, stable across restarts. `part` is `provide` or `use`.
`state` is `ready`, `missing`, `not_permitted` for a permission of the operating system, or
`stopped`. `event.device.changed` says that the list should be read again.

`name` is what the computer calls itself, with the rules for labels in document 13. Every result
has it. The hub writes it into the configuration when it differs, so a label given at pairing is
only a placeholder, and a renamed computer sends `event.device.changed`.

`input` and `clipboard` have no devices, so every result gives their states: whether the other
end can be controlled, and whether its clipboard can take part.

**Stopped** means that the user of that computer stopped it there. Only that computer can undo
it, and it remembers it across restarts. The hub shows it on the route, which stays. It is
not a permission that has to be given first: on a computer that has just been paired nothing
is stopped, so a route works as soon as it is drawn. A request for something that is stopped
is answered with `DEVICE_UNAVAILABLE`.

**From 0.2.** The hub draws the routes for what the two computers shared, once. What the other
computer did not allow in 0.2 starts as stopped there, and the saved 0.2 choices are then
deleted. So nothing in use stops working, and nothing that was off turns itself on.

**The rules of the routing screen** are in shared code, so that every app allows the same:
`gm_route_join` tells what joining two ports would do, and `gm_route_state` why a route does
nothing, and on which computer.

## 6. Streams

Every `stream.open` names its route instead of a direction:

```json
{"v":2,"id":4,"type":"stream.open","kind":"sound","from_device":"8412907731",
 "to_device":"5520018846","profile":{"...":"..."}}
```

Who opens follows from who knows that it is needed:

| Kind | Opened and started by |
| --- | --- |
| Sound | the provider, when an app plays |
| Microphone, camera, screen | the user, when an app records or looks |
| Input, clipboard | the opener of the session |

- Whether the sender of the request is the route's `from` or `to` follows from the kind.
  Both ends check the route in their configuration, at every open and every start. The
  answer without one is `FORBIDDEN`.
- Input and clipboard have no devices. Either end may take control only if a route from it
  to the other exists, and either end's clipboard is used only if both take part.
- One input stream serves both directions, since both share the messages about the desk. The
  route is checked again at every `enter`. Being controlled by another computer is refused
  there and not at the start, so that every computer can keep its input stream open.
- The `attach_token` always comes from the acceptor, because it takes the extra connections.
  It is in the result when the opener sends `stream.start`, and in the request when the
  acceptor does.
- A session may have several streams of a kind, one for each pair of devices.
- `stream_id` is chosen by the end that answers the open. The opener of the session hands
  out even numbers and the acceptor odd ones, so they never collide.
- Real speakers play the sounds of all their routes together, so they are never busy.
  The underflow count in FEEDBACK comes from the shared output. A sender must not take it as
  a fault of its own stream.
- A microphone and a camera are opened once and serve all their routes. `RESOURCE_BUSY` is
  left for a camera that cannot give a second user the format it asks for.
- `RESOURCE_BUSY` and `DEVICE_UNAVAILABLE` are retryable. The asking end tries again at most
  every 2 seconds, and only while the stream is still needed.
- The `permitted` events are gone. A new configuration or `event.device.changed` takes their
  place.
- The sender of the media sends `stream.rekey` and the path challenge, whichever end it is.
- The receiver installs the first keys before its result of `stream.open` goes out, and new ones
  before that of `stream.rekey`. The sender may use them as soon as it has the result.
- The sender of a microphone answers the `stream.open`, and a datagram could overtake that
  answer. So its first challenge waits for `stream.start`, and its audio for the proof.
- If the path is lost, the sender stops: with `stream.close` if it had asked for the stream,
  otherwise with `event.stream.stopped`, reason `path_lost`.

**Requests and results about a stream.** `stream.start` may carry `first_media_timestamp` for
sound, or `attach_token`, never both. Its result may carry one of them too: the timestamp for
the microphone, or the token. Every result about a stream is `{"stream_id":2,"state":"..."}`
with `open`, `started`, `stopped`, `closed`, `rekeyed` or, for `camera.keyframe`, `requested`.
The first key epoch is always 1, and an accepted profile is always the one that was asked for,
so neither is repeated.

`gm_member_encode` and `gm_member_decode` in shared code are the exact format of all messages.
`status.get` and the events `stream.started`, `output.state` and `session.expiring` are gone:
`device.list` says what works.

**One request at a time.** Each end waits for an answer before its next request. Only `ping`
and `session.close` may overtake, with at most four requests waiting. Answers keep the order
of the requests, and a ping is answered as soon as it is the oldest. A session has at most 32
streams, and opens that cross each count.

The rules of sections 3, 4 and 6 are `gm_session_*` in shared code. Both ends ask it before
they send and after they receive.

## 7. Media keys

The exporter context begins with `ghostmedia/2`. Direction 1 is from the opener to the
acceptor and 2 is the other way, in the context and in the packet header.
`gm_member_exporter_context` builds the context. Everything else
in document 02 section 7 stays.

## 8. The clipboard of a group

"The client's wins" settles two copies at once only for a pair. For a group:

- A copy has a number, one higher than the highest that its computer knows from anyone, and
  its owner. The higher number is newer, then the lower raw key. The newest copy counts, also
  one without formats.
- `change` is the number of the sender's own latest copy, or 0. `seen` is the highest number
  that the sender knows from anyone. A receiver takes both into account for its next number.
- The first message each way on a connection is an `offer`, so that a computer that restarted
  learns how far the others are. It names formats only if that copy was offered before and is
  still the newest that the sender knows. Otherwise it has none.
- An offer whose `change` is lower than its own `seen` only reports numbers. It replaces nothing,
  and formats in it are ignored. `change` 0 is allowed only in an offer without formats.
- The first offer on a connection does not replace something that was copied here and never
  offered to anyone. Otherwise reconnecting would wipe what the user had just copied. Its
  numbers still count.
- On one connection `change` never falls. It stays the same only in an offer that reports
  numbers, and it may skip some. This replaces the rule that it goes up by 1.
- A copy that can't be shared takes a number too, as an offer without formats, so that it
  replaces the older copy everywhere.
- A computer that stops sharing sends an offer without formats and with a new number, but only
  if its own copy is the newest. Otherwise it would remove somebody else's.
- A computer offers only what was copied on it, never what it received from another, and sends
  the offer to every member that takes part. What was on the clipboard before it shared with
  anyone is never offered.
- `request`, `data`, `refuse` and `cancel` stay as they are, and so does the header.

The numbers have 32 bits. A member that has been broken into could use them up, and the shared
clipboard would then stop until the owner removes that member and the apps restart. It gets no
content that way.

## 9. Placing a computer

An input route does nothing between computers that no place connects. The routing screen
therefore adds a place at a free edge together with such a route, and the owner can move it.

## 10. To decide

**Muting, by the owner.** The proposal: a muted microphone has the device state `muted`, and
its stream goes on with silence, so that apps keep recording and nobody looks for a fault. A
stopped camera really stops, so that its light goes off, and the other end shows a placeholder.
