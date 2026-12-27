# 13. Groups, devices and routes

Status: **proposal for 0.3**, 2026-12-23. Nothing here is built. The messages are not
specified yet; that follows once this model is agreed. Until then documents 01 to 12
describe what GhostMedia does.

## 1. Goal

Computers pair with a group and form a mesh. Each one says which devices it offers, and
routes, which the user draws on a screen, connect them. No computer is "the server".

The example to design for: the owner works at a desktop PC. A headless Raspberry Pi makes a
sound, which comes out of the Mac. The owner pushes the mouse off the left edge of the
PC's monitor. The monitor shows the Pi's screen, and the mouse and keyboard work there.
Pushing back returns to the PC.

The Pi stands for any headless computer. The owner's own is a Pi 3, which is not expected to
send its screen at a useful speed, so it sets no targets for section 6.

That takes three computers with three operating systems, and three routes:

| Route | From | To |
| --- | --- | --- |
| Sound | the Pi's virtual speakers | the Mac's real speakers |
| Mouse and keyboard | the PC | the Pi |
| Screen | the Pi's virtual display | the PC's monitor |

## 2. What stands in the way today

- The PC always connects and the Mac always listens. Discovery, the session, the names in
  the messages and the text in the apps are built on that.
- A PC stores exactly one server.
- Sound goes only from Windows to macOS, and the microphone and camera only the other way.

- The Mac app holds one client, one session and one playout, and has no mixer. It never
  browses for other computers.
- The arrangement is for two computers: the shared geometry takes one's own monitors, the
  other's, and one place.

The input and clipboard connections already work in both directions, so their messages carry
over. The shared runtime can already open connections as well as accept them. What tells the
two ends apart, such as odd control numbers for the client, needs another rule: the member
that opened the session takes the client's part (document 14).

## 3. The group

**Pairing once.** One computer is the hub. A new computer pairs with the hub, as computers
pair today: both people compare the full IDs. The hub then adds it to the member list, and
no other computer has to be visited. Pairing with the hub is the approval; the others
do not ask again.

**The group configuration.** It is one document with the member list, the routes (section 5)
and the arrangement of the monitors. The member list holds each member's identity (the
pinned public key), its label and which members are hubs. The hub signs the whole document,
with a context of its own so that the signature can't be mistaken for any other use of the
key. Every member keeps a copy.

- A member accepts a configuration only if it is signed by a hub in the one it already has, and only
  if it is newer. A replayed old list must never bring back a removed computer.
- Members pass the newest one to each other whenever they connect, so it spreads while the
  hub is off.
- Names and addresses are only labels and hints, as now. Changing them breaks nothing.

**Direct connections.** Members connect straight to each other. The hub is needed only to
change the configuration, never to carry sound or to keep existing routes working.

**Who connects.** Every member listens, and either one may connect. If both do at once, the
connection opened by the member with the lower identity is kept. That choice
means nothing for who provides what.

**Removing a computer.** The hub signs a configuration without it, and without its routes.
Members end its sessions at once when they get the new one. A member that is switched off,
or that only the removed computer can reach, does not know until it meets a member with the
newer one. The app must say which members have not confirmed the removal yet.

**A backup hub.** Without one, losing the hub means pairing every computer again. The owner
can name a second hub. It signs changes only after the owner tells it to take over, so that
two hubs do not issue different ones. A configuration therefore has a term as well as a revision,
and a takeover raises the term. The higher term wins, then the higher revision.

**What this trusts.** A hub can add any computer to the group. Someone who controls a hub
controls who is a member and what goes where, and a stolen hub could also start a new term.
The remedy is to reset the group and pair again. The hub should be a computer that the owner
trusts most.

**Size.** There is no small fixed number of computers. Sessions, lists and drawings must not
assume two, or one of anything. A bound on its size, against memory exhaustion, is set with
the messages. The number actually tested is stated in each release.

## 4. Devices

Each member tells the others what it offers and what it can use:

| Device | Provides | Uses |
| --- | --- | --- |
| Sound | what apps play to the virtual speakers | real speakers |
| Microphone | a real microphone | a virtual microphone that apps can open |
| Camera | a real camera | a virtual camera that apps can open |
| Mouse and keyboard | the real ones | injection, or a virtual device |
| Clipboard | what was copied | what is pasted |
| Screen | a real or virtual display | a window or a whole monitor |

A device has a stable random ID, a kind, a label and its formats. A member may have several
of one kind, or none. A headless computer has no real speakers, and that is normal.

Being in the group does not share anything by itself. **The routes are the permission**, by
the owner's decision: a device is used only where a route in the signed configuration
says so, and there is no second list of what is allowed.

- The member that provides a device checks this itself. It refuses a request that no route
  covers, whoever sends it. So a member that someone has broken into gets only what the
  owner has routed to it, and cannot give itself more.
- A computer that has just joined has no routes.
- Each computer keeps what only its own user can decide: a mute for its microphone, a way
  to stop its camera, its screen and being controlled at once, and the indicators that show
  when they are in use. These can only take away, and they need no visit to the hub.
- **The lock screen is a second barrier.** A route never gets anyone past it, and GhostMedia
  never locks a computer or holds its lock off. A routed keyboard may type the password on the
  lock screen where the system lets it (see 12, section 7). If the
  group ever gets a rule about locking, it belongs to the hub.
- The operating system's own permissions, such as Accessibility on macOS, are still given on
  that computer. The routing screen shows which ones are missing.

Members see each other's labels and kinds of device, but not hardware serial numbers or what
apps are running.

## 5. Routes

A route joins one device that provides to one that uses. It names both members' identities
and both device IDs, so it survives restarts and changes of name or address, and waits when
a computer is away.

All routes are in the group configuration. The hub is where they are changed, also those of a
headless computer. Every member shows them. When the hub is off, everything keeps
working as it was last set, but nothing can be rerouted except by a backup hub that takes
over. Letting chosen members send changes to the hub could come later.

- A clipboard route covers a set of members, not a pair.
- A mouse and keyboard route says which computer may control which. Where the pointer
  crosses follows from the arrangement.

Rules for sharing one thing:

- **Speakers** mix every route that arrives. Each has its own jitter buffer, clock
  correction and volume.
- **A microphone or camera** can feed several computers at once. It is opened once, and
  encoded once where the formats match.
- **A virtual microphone or camera** gets one route at a time.
- **Being controlled:** by one computer at a time. A second one is refused, as now.
- **The clipboard** holds the latest copy in the group. The rule for two copies made at the
  same time now depends on client and server, and needs one that works for several members.

**Sound never loops.** Received sound plays on a real device, never on a GhostMedia
virtual one, even when that is the system's default. Otherwise a PC whose default output is
GhostMedia would send the Mac's sound back to the Mac. If there is no real device, the
route says so and stays silent. Sound is never passed on to a third computer. On macOS an
aggregate device can contain a virtual one, so its parts have to be checked too.

**Echo.** A computer that provides its microphone removes the sound that it is playing
itself, as the Mac does today. The Mac leaves that to Apple's voice processing, which follows
the system's default devices. If the default output becomes our virtual speakers, or a route
plays elsewhere, it may remove the wrong sound. This needs a test.

### The routing screen

Both apps show the group as a picture. It is the main window, not a settings page.

- Each computer is a box with its devices: what it provides on one side, what it uses on the
  other. The user drags from one to the other to make a route, and deletes the line to end it.
- While dragging, only the devices that fit light up. The rest say why not when pointed at:
  wrong kind, stopped by the user of that computer, or already in use.
- A line shows its state: running, waiting because a computer is away, or failed, with the
  reason in words. Sound lines show a level, so it is clear which one is making the noise.
- Both apps have the whole screen, since either computer can be the hub. On the hub it changes
  the routes. The others show the same picture, and say on which computer to change it.
- A computer that is away stays in the picture, greyed out, with its routes.
- The mouse, keyboard and screen follow the monitor arrangement (document 12 section 5),
  which stays a view of its own: it shows where things stand, and this one what is connected.
  This view shows those connections too, but they are changed by moving monitors.
- The arrangement is one map for the whole group, in the same configuration. The hub
  changes it, so the messages of document 12 for settling two drags are no longer needed.
- Everything can also be done with the keyboard and a screen reader, from a plain list of
  the same routes.
- With many computers a picture of every line becomes a tangle. Choosing a computer or a kind
  of device fades the rest. Try the drawing with ten computers before it is built.

## 6. The screen

This is the least certain part, and nothing about it is promised for 0.3.

The arrangement already knows where each computer's monitors stand. A virtual display is
placed like any other. When the pointer crosses into it, the monitor that it left shows that
display, and shows its own desktop again when the pointer comes back. Whether other monitors
change too is a setting. The default is only that one, and the owner has a single monitor.

What it needs:

- **Delay.** 60 pictures a second is not enough by itself; the picture has to follow the
  hand. That means encoding and decoding in hardware where possible, UDP instead of the
  camera's TCP connection, no queue of old pictures, and a pointer drawn by the computer
  that shows the picture.
- **Getting home.** If pictures stop, the monitor must return to its own desktop by itself,
  together with the mouse (document 12 section 7). A frozen picture must never cover a
  working computer.
- **A computer where nobody has signed in.** Today both apps run only after sign-in. After
  a restart a headless computer shows a sign-in screen, which an app like that cannot
  show or control. It needs a system service, with its own security review.

**The test that comes first** is a small throwaway program between the PC and the Mac. It
measures the time from a movement to the changed picture, the pictures shown per second, and
the bit rate, at 1080p and 4K, over the owner's Wi-Fi and over a cable. The numbers decide
whether and how to go on.

## 7. Platforms

| | Windows | macOS | Linux (Raspberry Pi) |
| --- | --- | --- | --- |
| Virtual speakers | have it | to build: process tap, or a plug-in | to build: PipeWire |
| Virtual microphone | have it | to build: audio server plug-in | to build: PipeWire |
| Virtual camera | have it | to build: camera extension | later |
| Being controlled | have it | have it | to build: `uinput` |
| Virtual display | needs a display driver | no public way known | depends on the desktop |

- **Windows drivers** are only test-signed. A display driver adds to that, and the release
  stays a developer preview until Microsoft signs them. The owner plans to have that done
  later, and to get the paid Apple membership; neither has a date, so nothing in 0.3 may
  depend on them.
- **Sound from macOS** may need no plug-in. A Core Audio process tap (macOS 14.2 or later)
  captures what apps play, can leave out GhostMedia itself and can mute the local sound. It
  needs the user's permission to record system audio. Try it first.
- **The virtual microphone on macOS** needs an audio server plug-in in
  `/Library/Audio/Plug-Ins/HAL`. That takes an administrator password and an installer, not
  only a DMG. It runs in a sandbox of its own. Whether one signed with the owner's present
  key loads is not known; reports differ, so it needs a test.
- **The virtual camera on macOS** is a camera extension. Apple's table of capabilities gives
  System Extension only to paid accounts, and the owner's is a free one (checked by the Mac
  session on 2026-12-23). The same membership would allow notarising the app.
- **A virtual display on macOS** has no supported way. A private class exists, which Apple can
  change at any time. Showing a real screen of a Mac is supported, with permission.
- **Linux** is a new platform for the shared code, the runtime and an app without
  windows. Where it stores its private key has to be decided, because a headless computer
  often has no unlocked keyring.
- **Raspberry Pi video:** the Pi 5 has no hardware H.264 encoder. The Pi 4 is reported to
  have one that reaches 1080p at 30 pictures a second, which is to be checked. So 60 is in
  doubt on either, and may need a smaller picture or sending only what changed.

## 8. From 0.2 to 0.3

- The owner makes one computer the hub. Every computer that it is already paired with
  is asked once to join, because joining also means trusting computers added later. No IDs
  are typed again. What was switched on in 0.2 becomes the first routes.
- 0.2 checks the roles `win-client` and `apple-output-server`, so a session without roles
  needs a new protocol version. 0.3 does not talk to 0.2, by the owner's decision. An app
  that meets the older version says which computer needs the update.

## 9. Order of work

1. This model is agreed, then the messages and their tests are written in shared code:
   the signed configuration, devices, and sessions without roles.
2. Both apps move to it, with exactly today's features and two computers.
3. A third computer. A second PC or Mac is enough, before Linux adds its own problems.
4. Sound to Windows and the virtual speakers on macOS, then the microphone the same way.
5. Linux without windows: its sound, and being controlled.
6. The macOS virtual camera, and the screen if the test in section 6 went well.

The screen test can run at any time, since it shares no code with the rest. 0.3 is steps 1
to 4. Later steps can move, but step 2 comes before any new device: each one built on the
old roles would have to be built twice.

## 10. Open questions

The owner's Windows PC is the hub. Open are:

1. Is there a backup hub from the start?
2. How is a headless computer unlocked from another one, where an app cannot reach its lock screen?
   The user still has to give its password. This needs the service in section 6.

## 11. The configuration's bytes

The hub signs these bytes, and every member stores and passes them on unchanged. Numbers are
in network byte order. Anything not described here, any unused byte that is not 0, and any
list out of order makes the whole configuration invalid, so each has exactly one encoding.

**Header, 40 bytes**

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | `GMG1` |
| 4 | 16 | group ID, random, not all 0 |
| 20 | 4 | term, from 1 |
| 24 | 4 | revision, from 1 |
| 28 | 2 | number of members, 1 to 256 |
| 30 | 2 | number of routes, up to 1024 |
| 32 | 2 | number of places, up to 255 |
| 34 | 6 | 0 |

**Member, 100 bytes**, in ascending order of the key, each key once

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 32 | raw Ed25519 public key |
| 32 | 1 | 0 member, 1 hub (exactly one), 2 backup (at most one) |
| 33 | 1 | length of the label, 1 to 64 bytes |
| 34 | 2 | 0 |
| 36 | 64 | label in UTF-8, then 0. No control characters or marks that turn the text direction |

A member's TLS pin is the SHA-256 of `302a300506032b6570032100` followed by its key.

**Route, 24 bytes**, in ascending order of kind, to, to device, from, from device

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | 1 sound, 2 microphone, 3 camera, 4 input, 5 clipboard, 6 screen |
| 1 | 1 | 0 |
| 2 | 2 | from: position in the member list, from 0 |
| 4 | 2 | to: the same |
| 6 | 2 | 0 |
| 8 | 8 | from device |
| 16 | 8 | to device |

- Sound, microphone and camera name both devices. A virtual microphone or camera appears in
  one route only.
- Input has no devices. A clipboard route means that `from` takes part in the shared
  clipboard; `to` is 65535.
- Screen names the display it comes from. A `to` device of 0 leaves the choice of monitor to
  the settings there.

**Place, 20 bytes**, in ascending order of other, each other once

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | member: position in the member list |
| 2 | 2 | other: the computer that is placed beside it |
| 4 | 1 | edge of the member's monitor: 1 left, 2 right, 3 top, 4 bottom |
| 5 | 3 | 0 |
| 8 | 4 | the member's monitor ID |
| 12 | 4 | the other's monitor ID |
| 16 | 4 | signed offset, as in document 12 |

Places never form a circle.

**Signature, 64 bytes**, kept beside the configuration: Ed25519 by the hub that it names, over
the text `ghostmedia group configuration 1`, one 0 byte, and the configuration.

**Accepting one.** A member first checks the signature by the hub named in the new
configuration, then that hub's right to change the group it knows:

- the group ID is the same, and the term, or in the same term the revision, is higher;
- the new hub is the hub of the configuration it has, or its backup if the term is higher.

A computer that joins has nothing to compare with. It accepts the first one only from the hub
that its user has just approved by its full ID, and only if it is itself a member.

A member that was away during more than one takeover may not know the new hub. So each member
keeps the last configuration that it had of every earlier term, and passes them on in order.
If that is not enough, the computer has to pair with the hub again.

**Never two with the same number.** The hub stores a configuration durably before it sends it.
Two different ones with the same term and revision can still appear, if a hub loses its
storage or if the hub and the backup both start the same term. Members therefore compare the
SHA-256 of the configuration too. If only that differs, neither replaces the other, and both
computers show an error until the hub signs a higher one.

**Moving the hub.** The user starts it on the present hub, and only towards a computer that is
connected.

1. The hub signs a revision that names the other computer as backup. From then on it refuses
   every other change.
2. A member that reads a configuration naming itself as backup signs the next term, revision 1,
   at once: itself as the hub, the old hub as a member, and no backup. It also looks for this
   when it starts, in case it was closed in between.
3. A member that was away reads the last revision of the old term first, and then the new term.

So for now a backup always means a move that is not finished. A standing backup hub would need
a way to tell the two apart.

If the connection drops, the move waits until the two meet again. The hub can take it back only
by a separate step for a computer that is gone for good, with a warning. If the other one has
signed the next term already, a higher revision in the old term would split the group: whoever
has read it no longer accepts the new hub, and has to pair again.

**A member that is no longer listed** ends all its sessions when it accepts that
configuration, uses no routes any more, and says that it was removed. If it was away, no
member accepts its connection, and it can say only that.
