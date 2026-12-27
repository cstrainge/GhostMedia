# 12. Shared keyboard, mouse and clipboard

Status: implemented in GhostMedia 0.2.0, except the virtual drivers in section 11. Numbers
marked (tune) may still change.

## 1. Goals

- Push the pointer through a screen edge and carry on working on the other computer.
- Either computer can supply the keyboard and mouse. Neither role is tied to being the
  client or the server.
- Text and images copied on one computer can be pasted on the other.
- The setup never depends on a computer's name or address, only on the paired identity.
- The pointer cannot get stuck, and a key cannot stay down, whatever fails.

Terms: the **source** has the keyboard and mouse in use. The **target** is the computer
being controlled.

## 2. Permissions

Two permissions are added, and both default to denied:

- `control_input`: the peer may move the pointer and type on this computer.
- `share_clipboard`: this computer may exchange its clipboard with the peer.

Each owner grants them on their own computer, for that computer only, so **both** sides
store them. One never implies the other, nor any existing permission. The target checks
`control_input` before every injected event. Withdrawing it releases everything held and
ends control at once. The clipboard needs `share_clipboard` on both computers.

GhostMedia's own windows accept the peer's input like any other app. A controlling peer can
therefore change pairing and permissions there. It has close to full access anyway, so
blocking one app would protect little and get in its user's way.

Control of a computer is close to full access to it. The local user can always see that
it is being controlled, and can end it.

## 3. Transport

`input` and `clipboard` are separate capabilities in `session.hello`. Each has its own
TLS connection, opened by the client in the way the video connection is: same port,
pinned identities, and a one-time attach token. Each needs its own magic.

- Input uses TCP because a lost key release is worse than a late one. Set `TCP_NODELAY`.
  Movement waiting to be sent is merged into one event; keys and buttons are never
  merged, dropped or reordered.
- Lost Wi-Fi packets will stall TCP for a moment. Movement is therefore sent as running
  totals (section 4), so it can move to UDP later without changing its meaning.
- The clipboard is separate so that a large image cannot delay input.
- Neither may delay audio. If either ends, the session, audio and camera continue.

## 4. Input messages

Fixed-size binary messages, each with a kind, a control number and a sequence number:

| Kind | Content |
| --- | --- |
| `enter` | New control number, edge crossed, position along that edge from 0 to 65535 |
| `accept`, `refuse` | Answer to `enter`; a refusal has a reason |
| `move` | Total movement in mouse counts since `accept`, never a screen position |
| `button`, `wheel` | Button and state, or high-resolution scrolling on both axes; each also carries the movement totals |
| `key` | USB HID usage and state |
| `leave` | Position along the edge; sent by either side |
| `alive` | Sent by both sides every 250 ms during control, with a timestamp that is echoed |

- The target applies the difference between totals, so a merged or missing `move` loses
  nothing and a click always lands where the source meant it to.
- The echoed timestamp measures the delay without any clock being shared.
- Keys are physical keys, so the target's own keyboard layout decides the character. The
  target creates key repeat itself, with its own user's settings, and counts clicks. It stops
  repeating when it has heard nothing for 0.35 s, so a stalled connection does not type.
- Each side needs its own table between HID usages and the platform's key codes. Left and
  right modifiers stay separate. Media keys are sent; Fn is not. Caps Lock is sent as a
  key press, and its state is not synchronised in version 1.
- The source sends each press and release once, and never a repeat. A key that was already
  down when control began belongs to the source until it is released.
- Keys keep their meaning, by the owner's choice, and there is no setting: Control is Control,
  the Windows key is Command, and Alt is Option. The source's own system must see none of
  them during control, so the Windows key opens no Start menu there.
- The source sends movement without its own acceleration. Section 6 says how the target
  applies it.
- An event with an old control number is discarded.
- If both sides send `enter` at once, the client's wins.

### Bytes

The client's attach message has the layout of document 04 section 6 with the magic `GMI2`.
Then both sides send 32-byte messages. Integers are big-endian, and signed ones are two's
complement. The shared code (`gm_input_*`) encodes and checks them.

```text
offset size field
0      1    kind: 1 enter, 2 accept, 3 refuse, 4 move, 5 button, 6 wheel, 7 key,
            8 leave, 9 alive, 10 alive reply; section 5 has 11 to 13
1      1    state: button or key 1 down, 0 up; the edge for enter (1 left, 2 right,
            3 top, 4 bottom, of the target's monitor); the reason for refuse and leave;
            wheel 0 notches, 1 fine scrolling
2      2    code: position for enter and for leaving by an edge; button 1 left, 2 right,
            3 middle, 4 back, 5 forward; HID usage for a key
4      4    control: nonzero, the period of control
8      4    sequence: rises by 1 with each message in one direction, from 1
12     4    total_x: signed, counts rightward since accept; move, button and wheel
16     4    total_y: signed, counts downward since accept; move, button and wheel
20     4    usage_page: 0x07 keyboard or 0x0C media, for a key; the target's monitor ID
            for enter; 1 byte, the edge of the target's monitor, for leaving by one
24     8    alive and its reply: the sender's time in microseconds, copied by the reply;
            wheel: signed vertical (away from the user) then horizontal (rightward),
            4 bytes each, 120 to a notch, or to 3 lines for fine scrolling; leaving by an edge: 4 bytes, the monitor ID
```

A field that a kind does not use is 0. A receiver closes the connection on an unknown
kind or value, a nonzero unused field, or a sequence that does not follow. Totals wrap, so
take the difference between two of them modulo 2^32. The client's control numbers are odd
and the server's are even, and each side's rise.

Rules for a period of control:

- The totals start at 0 when the source receives `accept`. Until then the source still has
  control, so movement before that is its own and is never sent.
- A message with an old control number is discarded, but its sequence number counts. An
  `enter` whose number does not rise, or has the wrong parity, closes the connection.
- `alive` is sent only between `accept` and the end of control. The target's 1 second
  starts when it sends `accept`, and the source's when it receives it. Running out of time
  ends control but leaves the connection open.

Refusals: 1 no permission, 2 locked, 3 busy, 4 unavailable. Reasons for leaving: 1 edge,
2 shortcut (not used), 3 local input, 4 permission withdrawn, 5 locked, 6 `accept` came too late,
7 the app is ending.

### Scrolling

A wheel sends notches, and the target's own setting decides how far one scrolls. A trackpad
sends fine scrolling: 120 always means 3 lines, or 3 characters sideways, so that the page
follows the fingers whatever the target's setting is.

- The source sends the full amount in small steps, including any momentum, and leaves out the
  smaller direction. Momentum ends with a new touch, a click or the end of control.
- A Windows target scales fine scrolling by 3 / its lines per notch, and by 3 / its characters
  sideways. It injects multiples of 30 and carries the rest. It drops the rest when the
  direction turns or control ends. A setting of 0 or of one page leaves the amount unscaled.
- Receivers from before fine scrolling close the connection on it, so a source may send it
  only once its peer has been updated. No published version is affected.

### Both directions on one connection

- The control number says which computer is the source, for every message including `alive`
  and its answer: odd is the client, even is the server.
- Each side has one sequence count for everything that it sends.
- If both ask at the same time, the client wins. The server drops its own request and
  answers the client's. The client refuses the server's request as busy, and the server
  ignores that late answer.
- While one computer controls the other, a request the other way is refused as busy.
- While a computer is being controlled it sends no input of its own, and injected input never
  counts as its own.
- An open connection does not mean that the peer allows control. If it does not, `enter` is
  refused with no permission.

## 5. Crossing an edge

The arrangement (below) says which edge leads where. The first test build has none yet: the
right edge of the PC leads to the left edge of the Mac.

- The source watches the mouse's own movement, not only the pointer's position. The
  system stops the pointer at the edge, but the mouse still reports movement.
- Crossing needs a push outward of 40 counts within 150 ms (tune), with no button held.
- No part of an edge that leads somewhere is dead, whatever the resolutions. An edge with
  another monitor of the same computer beyond it never crosses there.
- The pointer arrives well inside the target's screen, not on its edge. It can cross
  back once it is clear of the edge or 0.5 s has passed since it arrived (tune), and always
  needs a new push of 40 counts with no button held, as going out does. The time limit is
  for someone who changes their mind at once. The same holds when control comes home.
- Nothing slow happens during a crossing. The clipboard in particular is never read,
  converted or sent on the thread that handles input.

These two rules matter most. In three weeks of logs from another tool on the owner's
computers, 1,215 of 1,749 visits to the second computer ended within half a second, and
1,092 of 1,748 returns bounced out again as fast. It put the pointer on the very edge, and
a crossing with an image on the clipboard kept it busy for 82 ms (median) and up to 428 ms.
The pointer looked stuck because it kept going back and forth. Test for bounces by count.

- The source keeps control locally until `accept` arrives. A refusal, or no answer within
  300 ms, leaves the pointer where it was. It answers a late `accept` with `leave`.
- The target knows where its pointer is, so it detects the way back and sends `leave`.
  The source puts its pointer at the matching place, and needs a new push to cross again.
- Taking control wakes the target's display once. GhostMedia never locks a computer, and
  never holds off its lock screen or sleep: that is up to each computer's own settings.
  Movement and keys that a user makes count as use there, as they would on its own mouse.

### Arranging the monitors

Both apps have an arrangement screen. It shows this computer's monitors and those of every
paired computer that may share a keyboard and mouse, as they stand on the desk.

- **Both computers show the same desk.** Either user can change it, and the other screen
  follows. The computer whose mouse is in use works out where each crossing leads.
- The user drags a computer, and all its monitors move together. How they stand relative to
  each other comes from its system settings, and the screen follows when those change.
- Every monitor of every computer is drawn to one scale by its size in real pixels, and
  labelled with it, such as 3840 x 2160. On a Mac that is not the size in points, which is
  smaller on a Retina display. Where a computer mixes scale factors, its monitors keep their
  order and the sides on which they touch. Only the drawing uses this; crossings work on edges.
- Computers snap together and cannot overlap. If one monitor touches an edge, the whole edge
  leads to its whole edge. If several do, each gets the part beside it, and a gap belongs to
  the nearest one.
- A computer belongs to its paired identity, so a changed name or address changes nothing.
  One that is offline is shown greyed out where it was, and its edge acts as a wall.
- A new pairing is placed at a free edge, but nothing crosses to it until the user has
  switched sharing on.
- The screen says which computer is the source, who has given permission, and why an edge
  does not work, if it does not. A button shows a large number on each monitor.

#### Messages


They go over the input connection, so they need no other permission or connection, and are
the same in both directions. They have the usual 32 bytes, with their own use of some fields.
Unlike the others they do not belong to a period of control, so they may come at any time.

```text
offset size monitor (11)                exit (12)                  place (13)
1      1    1 for the main one, or 0    edge of the target's       edge of the sender's
                                        monitor, 0 if no exits     monitor, 0 if not placed
2      1    number in this list, from 1 the same, 0 if no exits    0
3      1    length of this list         the same, 0 if no exits    0
4      4    monitor ID                  the target's monitor ID    the sender's monitor ID
8      4    sequence                    sequence                   sequence
12     4    signed x                    0                          signed offset along the
                                                                   edge, in real pixels
16     4    signed y                    0                          revision
20     2+2  width, height               first and last position    20, 4 bytes: the
                                        along the edge, 0 to 65535 receiver's monitor ID
24     2+2  width, height in pixels     0                          0
28     4    0                           0                          0
```

- `monitor` describes one of the sender's monitors. Position and size are in the sender's own
  pointer coordinates, and the second size is in real pixels. The whole list, 1 to 16 long, is
  sent in order when the connection starts and whenever it changes. The receiver uses it once
  the last one has arrived. IDs are nonzero, unique in the list, and stay the same after a
  restart where the system allows it. An unknown ID is a new monitor.
- `exit` is sent by the source, about the target's monitors, and before `enter`. The list, up
  to 64 long, replaces the last one when it is complete. The source sends it once it has the
  target's monitors and again when anything changes. An empty list is one message without
  exits. Exits on one edge do not overlap; the first position is not after the last, and both
  belong to the exit. Until a target has exits, control goes home only in the other ways of
  section 7.
- Number 1 always starts a new list. Other kinds may come between the messages of a list.
- `place` says how the two computers stand: the receiver's monitor touches that edge of the
  sender's monitor. The offset is from the top or left end of the sender's edge to the top or
  left end of the receiver's monitor. All other positions follow from it and the two lists.
  - Each drag, on either computer, uses the highest revision seen plus 1. The higher revision
    wins, and the client's wins a tie. A place that was never set has revision 0.
  - Both sides save it with its revision, and send theirs once they have both lists. That also
    settles a drag made while the other computer was off.
  - If a monitor it names is missing, or the two no longer touch, the saved place stays as it
    is. Until that changes, the computer is attached on the same side by its nearest monitor.
- `enter` changes: the edge is the one of the **target's** monitor where the pointer arrives,
  the position is along that edge, and offset 20 holds that monitor's ID.
- `leave` through an edge has the edge of the target's monitor at offset 20, 1 byte, and that
  monitor's ID at offset 24, with the position along the whole edge. The source works out what
  lies beyond, and takes the mouse home if it does not know the monitor.
- An exit or `enter` can name a monitor that was unplugged a moment ago. The target ignores
  such an exit, and arrives on its main monitor instead. An ID of 0, a list out of order or
  one longer than allowed closes the connection.
- The attach magic becomes `GMI2`, so that a build with the older `enter` and `leave` is
  refused at once. Only unreleased builds have them.

The geometry is shared code too: from two monitor lists and a place it makes the rectangles to
draw and the exits. Two versions of it would disagree sooner or later, most likely where a
computer mixes scale factors.

A mouse can go from one target straight to another: the source ends one control and starts the
next, and targets never need to know each other.

Today a PC holds one paired server. The screen is built for several, and works with one.

## 6. Relative movement

Games, 3D views and design tools hide or hold the pointer and read only how far the mouse
moved. This must work in both directions, as if the mouse were attached to the target.

- The target delivers every `move` as real relative movement, even when the pointer is
  hidden, held in place or already against an edge. It never only sets a new position.
- On Windows the target injects relative movement only, never absolute positions. Some
  games use absolute raw input as if it were movement, which throws the view around.
- On macOS the target fills in the event's delta fields on every move. They carry the
  counts unchanged, and the curve is applied only to the position.
- A pointer that an app moves by itself, as games do when they centre it, is not movement
  by the user and never counts as reaching an edge.
- Crossing should not take the keyboard focus from the app in front on either computer,
  because games let go of the pointer and ignore the mouse when they lose it.
- Apps that read the raw mouse get the counts unchanged. The curve affects only the
  visible pointer.
- Telling that an app holds the pointer is automatic. Mouse sharing has no shortcuts, by the
  owner's choice. macOS has no supported way to ask, so the target takes a hidden pointer to
  mean that it is held. That must include a transparent cursor, which is how winit, a common
  window library for games, hides it on macOS.
- While an app on the target holds the pointer, the target does not look for the edge, so
  a fast turn in a game cannot send control home.
- While an app on the source holds or confines the pointer, or fills the screen, the
  source does not cross. The user can change this for full-screen apps.
- Merging queued movement adds the counts together, so none is lost.

If a platform's ordinary injection does not reach apps that read the raw mouse, that is a
reason to use a virtual mouse there; see section 11.

## 7. Always getting home

Control ends, and the target releases every key and button that it was holding, when:

- either side sends `leave`, or the input connection or the session ends;
- nothing arrives for 1 second, which each side times for itself;
- the permission is withdrawn, or either computer sleeps or switches user;
- the source locks, or shows a screen that apps may not watch, such as Ctrl+Alt+Delete or a
  permission prompt;
- the target shows a screen that its app cannot send input to. A locked target that can still
  take input keeps control and accepts it, so that its user can type the password there from
  the source. On Windows a small service, running as the system, passes input to the lock
  screen, and only while the PC is locked. Without that service a locked PC refuses;
- someone presses a key on the target's own keyboard, or moves its mouse further than a
  bumped desk would (tune);
- the source's system starts protecting a password field from being intercepted. The
  source also does not cross while that is on, so a password cannot go to the wrong place;
- either app restarts. Control is never resumed by itself.

If the target's app crashes, a small separate process releases what it was holding. This
section needs a test for each cause, run with a key and a button held.

The source stops intercepting its keyboard and mouse at the same moment. It must do so
even if its network or user-interface thread is blocked.

## 8. Clipboard

Version 1 carries plain text and PNG images. Files and rich text are left for later.

### Behaviour

- A copy is announced with its formats. The other computer asks for text at once, but only
  if it is at most 64 KiB. Anything else is fetched only when it is pasted.
- No clipboard work happens on the thread that handles the mouse and keyboard, and a
  crossing never starts or waits for any.
- Both computers need `share_clipboard`. Without its own, a computer announces nothing,
  ignores `offer` and answers `request` with `refuse`. When it is withdrawn, the computer
  sends an empty `offer`, stops any transfer and removes what it had promised locally.
- Only changes made while the connection is attached are announced, never what was already
  on the clipboard.
- Anything that the copying app marked as concealed, transient or excluded from clipboard
  monitoring, as password managers do, is announced as an empty `offer`. The other computer
  then no longer offers the previous copy, and learns nothing about the new one.
- Copied files are announced as an empty `offer` too, even if the clipboard also has their
  names as text or their icon. On Windows, a copy that has both a file and a picture is
  announced as the picture alone: browsers copy pictures that way, and Explorer adds no icon.
- A computer never announces what it put on its own clipboard for the other one, so copies
  cannot loop.
- Received content is marked as local to the computer where the platform allows it, so that
  it does not travel on to the user's other devices.

### Messages

The clipboard has its own TLS connection (document 03 section 4.9), attached with the magic
`GMC1`. After that each message is a 16-byte header, in network byte order, and a payload.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | type |
| 1 | 1 | format: 0 none, 1 text, 2 PNG |
| 2 | 1 | flags: 1 = last part, only in `data`; 2 = only if small, only in a `request` for text |
| 3 | 1 | reason, only in `refuse` |
| 4 | 4 | change: which copy this is about |
| 8 | 4 | seen, only in `offer` |
| 12 | 4 | payload length |

Fields that a type does not use are 0. Anything else that is not described here closes the
connection.

| Type | Name | Sent by | Payload |
| --- | --- | --- | --- |
| 1 | `offer` | the computer where something was copied | one byte per format, each format once; none if there is nothing to share |
| 2 | `request` | the other one | none |
| 3 | `data` | the computer that offered | 1 to 65,536 bytes; empty only for empty text |
| 4 | `refuse` | the computer that offered | none |
| 5 | `cancel` | the computer that requested | none |

- Each computer numbers its own offers from 1 and adds 1 each time. An offer replaces its
  earlier ones. `seen` is the highest offer received from the other computer, or 0. It counts
  every offer, also one that was ignored.
- If both users copy at almost the same time, the two offers cross. An offer has crossed if
  its `seen` is lower than the receiver's own latest offer. The client then ignores it and
  the server accepts it, so both end up with the client's copy.
- A computer has at most one request open. A `request` for an old change is answered with
  `refuse`. A new offer doesn't stop a transfer that has started.
- `data` parts arrive in order, and the last one has the flag. `refuse` can also end a
  transfer that has started. Its reasons are 1 `changed`, 2 `not_permitted`, 3 `too_big`,
  4 `unavailable` and 5 `not_small`, for text over 64 KiB when only small text was asked for.
- After `cancel`, parts that were already on their way are ignored until the last part or a
  `refuse`. The computer that offered always sends one of the two, with `changed` if it
  stopped early. Only then may another request be sent.

### Contents and limits

- Text is valid UTF-8 of up to 1 MiB, with LF line ends and no NUL or CR. Each computer converts
  line ends to and from its own.
- An image is a PNG of up to 32 MiB, at most 16,384 pixels on a side and 64 million pixels
  in all. The receiver counts the bytes as they arrive, and checks the size in the PNG
  header before it decodes anything.
- Something too big gets `refuse` with `too_big`, and the app that pastes gets nothing. The
  GhostMedia app on the receiving computer says why.
- The app that pastes waits for the data, so a fetch ends with `cancel` if the first part
  takes over 5 seconds, a later one over 2 seconds, or everything over 10 seconds. The first
  has longer because an image may have to be converted to PNG.
- When the connection ends, the receiver removes what it promised but hadn't fetched. Text
  that was already fetched stays.

### To be tested

- macOS may ask before an app reads the clipboard when nobody pasted. The Mac therefore
  announces copies only while it always allows GhostMedia, and otherwise explains how to
  set that. Whether the choice survives an update is to be tested.
- Whether common apps on both computers accept an image that is supplied only when pasted.
- How long a screenshot of a whole 4K screen takes over Wi-Fi.

## 9. Privacy

- Keys, pointer movement and clipboard contents are never logged, stored or counted per
  key, in any build.
- The source intercepts the keyboard only during control. Otherwise it watches only the
  mouse, for the edge.
- The target ignores events that it injected itself when it acts as a source.

## 10. Platform limits to settle by testing

- **Windows source:** tested on 2026-12-22, on one PC with one 3840 x 2160 screen.
  - With ordinary windows in front, raw input kept reporting outward movement on all four
    edges while the pointer was pinned there, in two runs of 60 to 80 seconds.
  - With an administrator's window in front, an ordinary process received almost nothing:
    in 12 seconds the pointer was seen moving 148 times, but raw input and a low-level
    mouse hook each reported 2 events. The pointer did not reach an edge in that sample.
  - The source therefore needs a part that Windows lets see input over such windows. The
    first candidate is a signed helper with `uiAccess`; the other is an elevated helper.
    Neither has been tried. Until then the app must say why the edge is not working.
  - A background process got about a quarter as many raw events as the hook, probably
    because Windows merged them. With injected movement, raw input reported all 1,200 counts
    in every run, also when the hook hid the events from other apps.
  - Hiding them does not hide raw input from other apps that read it in the background.
- **Windows target, games:** on 2026-12-22 an ordinary app sent 1,532 relative movements
  with `SendInput` to a game that locks the pointer and reads raw input. The view turned
  smoothly, by about the expected amount as judged by eye. Whether any movement was lost
  has not been measured; that needs the game to count what it receives.
- **Windows target:** an ordinary app cannot type into administrators' windows, the lock
  screen or permission prompts. The service in `WinDevice/lockscreen` is there for the lock
  screen; it has not been tried on a real one yet. The other two stay a documented limit.
- **macOS target:** tested on 2026-12-22 on macOS 27.0.1 with `GhostMediaPointerProbe`.
  - A window received every count in full, with the pointer free and while it was
    switched off and locked in place: 200 moves at 125 per second, 500 at 1000 per second, and 50 at
    once. macOS merged some moves and added their counts.
  - A position sent while an app holds the pointer still moves it. The pointer could leave
    the game's window, and the next click would land elsewhere. So while the pointer is
    hidden the target sends the place where it already is, and looks for no edge.
  - Another process can see within 20 ms that the pointer is hidden, but only through a call
    that macOS has deprecated (`CGCursorIsVisible`).
  - That call misses winit games, which leave the pointer on and give it an empty picture, and
    the picture is not reliable either: a locked pointer can show an arrow. Ork Empire lost the
    mouse through the edge twice because of this.
  - What tells is whether the pointer can be moved. A small relative movement
    (`IOHIDPostEvent`) moves a free pointer by exactly that much, and a locked one not at all.
    The target nudges the pointer this way on arrival, before control goes home, and up to
    four times a second in between, and then takes back the movement that apps were told.
  - An arriving pointer must not be moved while it is held. That pulled it out of the game's
    window, where nothing showed that it was locked.
  - With `GhostMediaHeldProbe`, 400 moves to the left never left a locked pointer's window,
    nor Ork Empire in first person, and every count arrived. A free pointer still went home.
  - Buttons, double clicks, dragging and scrolling arrived as sent.
- **macOS:** both roles need permission from the user in System Settings. Secure input,
  used for password fields, can hide the Mac's keyboard from the source role.
- **Security software:** intercepting keys resembles a keylogger. Test with Microsoft
  Defender before any release, and never ask users to weaken it.

## 11. Virtual keyboard and mouse drivers

The owner has agreed to drivers where they help. Injection sits behind one interface on
each platform, so a driver can replace the ordinary method without a protocol change.

- **Windows target:** a virtual HID keyboard and mouse should reach administrators' windows
  and permission prompts, which an ordinary app cannot. It is the main candidate, for
  step 5 below. It should also reach the lock screen, which section 7 allows.
- **macOS target:** a virtual HID device needs an entitlement that Apple has to grant, so it
  is not part of version 1. Games that read the mouse as a device are expected to need it;
  those that read ordinary mouse events are not.
- **Sources:** no driver is planned. A filter in the path of the real keyboard and mouse
  could leave the computer without either if it failed.

A driver must accept input only from the GhostMedia app, and release everything when the
app stops. It must never be a way for other programs to type with raised privileges.

## 12. Order of work

0. On macOS, a small test program injects relative movement while a test window holds the
   pointer, and the delay between the computers is measured. This decides whether ordinary
   injection is good enough for games.
1. Pointer, buttons and scrolling from Windows to macOS, with sections 6 and 7 complete.
2. The arrangement screen on both computers, and crossings that follow it. This comes before
   any release, because it changes the messages.
3. Keyboard from Windows to macOS.
4. Clipboard text, then images, in both directions.
5. macOS as the source and Windows as the target.

Each step is used on the real computers before the next one starts.

The real-world test for section 6 is a game that locks the pointer and turns the view by
relative movement. Compare the totals sent with the totals the game received, not the
number of events, because the system may merge them.
