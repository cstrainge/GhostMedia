#!/usr/bin/env bash
# Builds dist/GhostMedia-<version>.dmg for other people's Macs: the app, a link to
# /Applications to drag it to, and the licences. The app is signed ad hoc, so macOS blocks a
# downloaded copy until its owner allows it. Set GM_RELEASE_IDENTITY to sign with an identity
# instead, so that macOS recognizes the app after an update; this script does not notarize.
# An Apple Development identity publishes your email address, so it also needs
# GM_ALLOW_EMAIL_IN_SIGNATURE=1.
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
export GM_SCRATCH_PATH="${GM_SCRATCH_PATH:-$repo_root/.build}"
dist_path="${GM_DIST_PATH:-$repo_root/dist}"
version="$(plutil -extract version-string raw "$repo_root/vcpkg.json")"
dmg="$dist_path/GhostMedia-$version.dmg"
[ -f "$repo_root/LICENSE" ] || { echo "error: no LICENSE to include" >&2; exit 1; }

mkdir -p "$dist_path"
stage="$(mktemp -d "$dist_path/.macos-dmg.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
GM_DIST_PATH="$stage/app" GM_SIGN_IDENTITY="${GM_RELEASE_IDENTITY:--}" \
    "$repo_root/tools/build-macos-app.sh"
app="$stage/app/GhostMedia.app"

# Nothing public may identify the person who built it, unless they chose that.
signature="$(codesign -dvv "$app" 2>&1)"
if [[ "$signature" == *"Authority=Apple Development"* && -z "${GM_ALLOW_EMAIL_IN_SIGNATURE:-}" ]]; then
    echo "error: this signature contains an email address" >&2
    exit 1
fi
for private_path in "$HOME" "$repo_root" "$GM_SCRATCH_PATH"; do
    if grep -rqF -- "$private_path" "$app"; then
        echo "error: the app contains the path $private_path" >&2
        exit 1
    fi
done

root="$stage/root"
mkdir -p "$root/Licenses"
mv "$app" "$root/"
ln -s /Applications "$root/Applications"
cp "$repo_root/LICENSE" "$root/Licenses/GhostMedia.txt"
cp "$GM_SCRATCH_PATH/checkouts/OpenSSL-Package/LICENSE" "$root/Licenses/OpenSSL.txt"
hdiutil create -quiet -volname GhostMedia -srcfolder "$root" -fs HFS+ -format UDZO \
    -ov "$dmg"
hdiutil verify -quiet "$dmg"
echo "built $dmg"
