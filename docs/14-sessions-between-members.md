# 14. Sessions between members (proposal)

This replaces the fixed roles of documents 02 to 04 for 0.3. What it does not mention stays
as it is: framing, limits, error codes, liveness, media packets and the separate TLS
connections for video, input and clipboard. 0.3 does not talk to 0.2.

## 1. Two words instead of two roles

- The **opener** is the member that opened the TLS connection. The **acceptor** is the other.
  It decides only what has to differ between two ends, and says nothing about who provides
  a device.
- The **provider** and the **user** of a stream are the `from` and `to` of its route.

Every member listens and may connect. Both ends may send requests. Each end numbers its own,
strictly increasing, and answers the other's in order, so the two series are independent.
The rate limits of document 03 apply to each end separately.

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
   with reason `duplicate`, and its opener does not retry while the session lasts.

The opener of the session also opens its video, input and clipboard connections.

## 3. Hello

The opener sends `session.hello` within two seconds, and the acceptor answers:

```json
{"v":2,"id":1,"type":"session.hello","versions":[2],"boot_id":"<uuid>","udp_port":49152,
 "group":{"id":"<32 lowercase hex>","term":1,"revision":4}}
{"v":2,"id":1,"type":"result","result":{"version":2,"boot_id":"<uuid>","udp_port":51838,
 "session_id":"<32 lowercase hex>","group":{"id":"<32 lowercase hex>","term":1,"revision":3}}}
```

Labels come from the configuration. A different group ID closes the connection.
`transport.bind` follows as now, sent by the opener.

## 4. Passing on the configuration

If the versions differ, the end with the older one fetches the newer. Until both have the
same one, only `group.read`, `ping` and `session.close` are allowed.

```json
{"v":2,"id":2,"type":"group.read","term":1,"revision":4,"offset":0}
{"v":2,"id":2,"type":"result","result":{"size":552,"data":"<base64>","signature":"<base64>"}}
```

`data` holds up to 3,072 bytes from `offset`, and `signature` is in every answer. The reader
checks the size against the limits of document 13 before it reserves memory, and checks the
whole as section 11 there says. `NOT_FOUND` means that the other end no longer has that
version. A reader that misses takeovers asks for the earlier terms' versions in order.

`event.group.changed`, with `term` and `revision`, tells the other end about a newer one
during a session. When a member applies a configuration, it stops the streams that no route
covers any more and closes the sessions with computers that are no longer members, at once.

## 5. Devices

`device.list` returns what the other end has, up to 32 entries at a time:

```json
{"v":2,"id":3,"type":"device.list","after":"0"}
{"v":2,"id":3,"type":"result","result":{"more":false,"devices":[
  {"id":"8412907731","kind":"sound","part":"provide","label":"GhostMedia Speakers","state":"ready"}]}}
```

`id` is a random nonzero u64 in decimal, stable across restarts. `part` is `provide` or `use`.
`state` is `ready`, `missing` or `not_permitted`, the last for a permission of the operating
system. `event.device.changed` says that the list should be read again.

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
- A session may have several streams of a kind, one for each pair of devices.
- `stream_id` is chosen by the end that answers the open. The opener of the session hands
  out even numbers and the acceptor odd ones, so they never collide.
- Real speakers play the sounds of all their routes together, so they are never busy.
  The underflow count in FEEDBACK comes from the shared output. A sender must not take it as
  a fault of its own stream.
- `RESOURCE_BUSY` and `DEVICE_UNAVAILABLE` are retryable. The asking end tries again at most
  every 2 seconds, and only while the stream is still needed.
- The `permitted` events are gone. A new configuration or `event.device.changed` takes their
  place.
- The sender of the media sends `stream.rekey` and the path challenge, whichever end it is.

## 7. Media keys

The exporter context begins with `ghostmedia/2`. Direction 1 is from the opener to the
acceptor and 2 is the other way, in the context and in the packet header. Everything else
in document 02 section 7 stays.

## 8. To decide in review

1. Should a user's local mute be visible to the other end, or look like silence?
2. Input is the only kind where today one stream serves both ways. Is one stream with two
   routes right, or one stream for each way?
3. Which kinds may still answer `RESOURCE_BUSY` in 0.3? A microphone or camera with routes to
   two computers should serve both.
