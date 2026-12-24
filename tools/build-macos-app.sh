#!/usr/bin/env bash
# Builds dist/GhostMedia.app. Set GM_SIGN_IDENTITY to a code-signing identity so that the
# Keychain recognizes the app after a rebuild; the default is ad hoc. Do not share an app
# signed with an Apple Development certificate: it contains your email address. For a public
# build, use build-macos-dmg.sh. GM_TRIAL=1 builds "GhostMedia Trial.app", which runs beside
# an installed version with its own identity, pairing, settings, permissions and ports.
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
scratch_path="${GM_SCRATCH_PATH:-$repo_root/.build}"
dist_path="${GM_DIST_PATH:-$repo_root/dist}"
sign_identity="${GM_SIGN_IDENTITY:--}"
name=GhostMedia
bundle_id=com.ghostmedia.output-server
if [ -n "${GM_TRIAL:-}" ]; then
    name="GhostMedia Trial"
    bundle_id=com.ghostmedia.trial
fi
version="$(plutil -extract version-string raw "$repo_root/vcpkg.json")"

build=(xcrun swift build --package-path "$repo_root" --scratch-path "$scratch_path"
    --configuration release --product)
"${build[@]}" GhostMediaMac
"${build[@]}" GhostMediaInputGuard
bin_path="$("${build[@]}" GhostMediaMac --show-bin-path)"

mkdir -p "$dist_path"
stage="$(mktemp -d "$dist_path/.macos-app.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
app="$stage/$name.app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Frameworks" "$app/Contents/Resources"
cp "$bin_path/GhostMediaMac" "$app/Contents/MacOS/GhostMedia"
cp "$bin_path/GhostMediaInputGuard" "$app/Contents/MacOS/"
strip -S "$app"/Contents/MacOS/*  # Debug symbols name this Mac's folders.
cp -R "$bin_path/OpenSSL.framework" "$app/Contents/Frameworks/"
iconutil -c icns "$repo_root/assets/icon/GhostMedia.iconset" \
    -o "$app/Contents/Resources/GhostMedia.icns"
cp "$repo_root"/assets/icon/MenuBarTemplate*.png "$app/Contents/Resources/"
cat > "$app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key><string>GhostMedia</string>
    <key>CFBundleIconFile</key><string>GhostMedia</string>
    <key>CFBundleIdentifier</key><string>com.ghostmedia.output-server</string>
    <key>CFBundleName</key><string>GhostMedia</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>0.0.0</string>
    <key>CFBundleVersion</key><string>0.0.0</string>
    <key>LSMinimumSystemVersion</key><string>14.0</string>
    <key>LSUIElement</key><true/>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSMicrophoneUsageDescription</key>
    <string>Computers that you pair with GhostMedia can use this Mac's microphone if you connect it to them.</string>
    <key>NSCameraUsageDescription</key>
    <string>Computers that you pair with GhostMedia can use this Mac's camera if you connect it to them.</string>
    <key>NSCameraUseContinuityCameraDeviceType</key><true/>
    <key>NSBonjourServices</key>
    <array>
        <string>_ghostmedia._tcp</string>
    </array>
    <key>NSLocalNetworkUsageDescription</key>
    <string>GhostMedia shares sound and other devices with your paired computers over the local network.</string>
</dict>
</plist>
PLIST
for key in CFBundleShortVersionString CFBundleVersion; do
    plutil -replace "$key" -string "$version" "$app/Contents/Info.plist"
done
plutil -replace CFBundleIdentifier -string "$bundle_id" "$app/Contents/Info.plist"
plutil -replace CFBundleName -string "$name" "$app/Contents/Info.plist"
install_name_tool -add_rpath @executable_path/../Frameworks "$app/Contents/MacOS/GhostMedia"
codesign --force --sign "$sign_identity" "$app/Contents/Frameworks/OpenSSL.framework"
codesign --force --sign "$sign_identity" --identifier "$bundle_id.input-guard" \
    "$app/Contents/MacOS/GhostMediaInputGuard"
codesign --force --sign "$sign_identity" "$app"
codesign --verify --strict --deep "$app"

rm -rf "$dist_path/$name.app"
mv "$app" "$dist_path/$name.app"
echo "built $dist_path/$name.app"
