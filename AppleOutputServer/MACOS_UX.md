# macOS user-experience contract

## Application form

GhostMedia ships as a standard signed macOS application. It has a normal app
window for detailed controls and a menu-bar icon for its everyday controls.

The menu-bar icon reflects connection state at a glance. Its dropdown is kept
deliberately small. It has these elements, and the microphone lines only while the owner
allows the paired PC to use it:

```text
GhostMedia
<connection status>

Pause Audio / Start Audio

<microphone status>
Mute Microphone / Unmute Microphone

<camera status>

<control status>

Show Details
Quit
```

Connection status is a concise, human-readable line, such as:

- `Ready to receive`
- `Connected to Windows client`
- `Streaming from Windows client`
- `Audio paused`
- `Connection lost`

`Pause Audio` suppresses audible output while preserving the active
connection/session when the protocol permits it. It changes to `Start Audio`
while audio is paused.

The camera line shows only while the owner allows the camera. The app window has the
permission and, with more than one camera, the choice between them.

The control line shows only while the owner lets the client control this Mac. The switch is in
the app window, off by default, and needs GhostMedia to be allowed under Accessibility. The
window ignores clicks and keys that come from the client, so the client cannot change permissions.

While the microphone is live, macOS shows its own indicator, so the GhostMedia icon does not
change. The menu and window still show the microphone's status. `Mute Microphone`
sends nothing at all, and the PC cannot override it. The app window holds the permission
itself, which is separate from pairing, off by default, and remembered.

`Show Details` opens the app window, or brings it to the front. Closing the window leaves
GhostMedia running.

`Quit` stops output, cleanly closes any active session, withdraws discovery,
and exits the application.

The standard app window remains the place for pairing approvals, trusted-device
management, settings, and diagnostics. The menu-bar interface is not a second
settings surface.

`Start at login` in the app window shows and changes the macOS login item. When macOS opens
GhostMedia at login, it starts listening without showing the window; opening the app again
shows it.

An optional activity-log window may be added later for diagnostics and support.
It is not part of the initial macOS user interface or menu-bar scope.

## Implementation boundary

The macOS host composes a SwiftUI `MenuBarExtra` and normal `WindowGroup` from
the same `OutputServerService` snapshots. The menu sends user intent through
the service boundary; it must not own protocol state, sockets, Keychain records,
or real-time audio resources.
