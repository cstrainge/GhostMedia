<p align="center"><img src="assets/icon/GhostMedia.iconset/icon_128x128@2x.png" width="128" alt=""></p>

# GhostMedia

GhostMedia plays your Windows PC's sound on your Mac over the local network, and lets the PC
use the Mac's microphone and camera. The two can also share one mouse, keyboard and clipboard.

- **Sound:** choose **Speakers (GhostMedia)** as the output in Windows, and it plays on the Mac.
- **Microphone:** apps on the PC can record from **Microphone (GhostMedia)**.
- **Camera:** apps on the PC see the Mac's camera as **GhostMedia (Windows Virtual Camera)**,
  720p at 30 fps.
- **Mouse and keyboard:** push the pointer through a screen edge to use the other computer, in
  either direction. Both apps have a screen for arranging the monitors.
- **Clipboard:** text and images copied on one computer can be pasted on the other.

The Mac's microphone and camera are on only while an app on the PC uses them, and only if the
Mac's owner has allowed it. Controlling either computer, and sharing its clipboard, are off
until you allow them there.

## Status

[Version 0.2.0](https://github.com/cstrainge/GhostMedia/releases/tag/v0.2.0) is a developer
preview, tested on one PC and one Mac.

- **Windows:** 64-bit Windows 11 that is **already in test mode**. Microsoft has not signed the
  audio driver, so an ordinary PC will not load it. The installer also makes the PC trust the
  GhostMedia test certificate, and anything signed with it.
- **Mac:** Apple silicon. The app is built for macOS 14 or later, but has only been run on one
  newer version. It is not notarised, so macOS blocks it until you allow it.
- One PC pairs with one Mac, on the same local network.

- Update both computers together. Version 0.1.0 cannot share the mouse, keyboard or clipboard.
- The Mac cannot control windows on the PC that run as administrator. Copied files are not
  shared.

There is no iPhone or iPad app.

## Install

Get both installers and the full instructions from the
[release page](https://github.com/cstrainge/GhostMedia/releases/tag/v0.2.0). Read its notes
about test mode, Microsoft Defender and macOS first.

1. On the PC, run the `.msi`.
2. On the Mac, open the `.dmg` and drag GhostMedia onto Applications.
3. On the PC, choose **Pair with a server** in the menu of the GhostMedia icon by the clock.
   Enter each computer's ID on the other, compare every character, and approve on both.
4. To share the mouse, keyboard or clipboard, turn it on in the PC's tray menu and for the PC in
   the Mac's window. All of it starts off. macOS also asks you to allow GhostMedia under
   Accessibility.

## Security

The two computers identify each other by keys that you compare when pairing, not by name or
address. Control messages and video use mutual TLS 1.3, and audio uses AES-256-GCM. Nobody has
reviewed this independently.

## Build

Both sides share the C++ code in `shared/` and `runtime/`. The version is in `vcpkg.json`.

**Windows** needs Visual Studio with the C++ tools, and `VCPKG_ROOT` set to a vcpkg folder.
The one that comes with Visual Studio works:

```powershell
cmake --preset windows-msvc
cmake --build --preset windows-msvc
ctest --preset windows-msvc
```

The [Windows guide](WinDevice/README.md) covers the driver, the camera and the installer.

**macOS** needs Xcode 26 or later:

```sh
xcrun swift test
tools/build-macos-app.sh
```

The [Mac guide](AppleOutputServer/README.md) covers signing and the disk image.

## Where things are

| Folder | Contents |
| --- | --- |
| `WinDevice/` | Windows app, audio driver, camera and installer |
| `AppleOutputServer/` | Mac app |
| `shared/` | Protocol code used by both sides |
| `runtime/` | Encryption, identity and network code used by both sides |
| `docs/` | [Protocol design](docs/README.md) |

## License

GhostMedia is released under the [MIT License](LICENSE). The installers also contain OpenSSL,
which has its own license, the Apache License 2.0.
