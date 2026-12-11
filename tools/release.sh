#!/bin/sh
# Builds the five release packages on a Mac, as .github/workflows/build.yml does, and with
# --publish puts them on a GitHub release for the tag v<version> (the tag must be on GitHub).
# For when GitHub Actions cannot run.
#
#   sh tools/release.sh             build build/release/umdplayer-v<version>-*.{vpk,zip,tar.gz,apk}
#   sh tools/release.sh --publish   then create the release, or add missing files to it
#
# Needs: Xcode command line tools (the Mac app), mingw-w64 (Windows), Docker running (Linux,
# built in ubuntu:22.04 for x86_64 so it runs on glibc 2.35 and later, SteamOS included),
# the Android SDK and NDK (the APK; signed with $ANDROID_KEYSTORE when set, else the debug key:
# see tools/android_apk.sh), VitaSDK in $VITASDK or ~/vitasdk (the VPK), and gh logged in for
# --publish.
# With VITA_SECRET set, --publish also asks VitaDB to copy the VPK from the release.
set -e
cd "$(dirname "$0")/.."

v=$(sed -n 's/.*UMDPLAYER_VERSION "\(.*\)".*/\1/p' src/app/version.h)
out=build/release
pkg=build/release/pkg
publish=0
[ "$1" = "--publish" ] && publish=1

# The LiveArea background, its content-rev and the manual's cover carry the version.
python3 -I tools/assets_check.py
: "${VITASDK:=$HOME/vitasdk}"
export VITASDK PATH="$VITASDK/bin:$PATH"

if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "release: uncommitted changes; commit them first" >&2
    exit 1
fi
docker info >/dev/null 2>&1 || { echo "release: Docker is not running (needed for Linux)" >&2; exit 1; }
rm -rf "$out"
mkdir -p "$out"

package() {   # package <name> <files...>: a umdplayer folder with the licences and the README
    rm -rf "$pkg"
    mkdir -p "$pkg/umdplayer"
    shift
    cp -R "$@" LICENSE NOTICE src/core/atrac3p/COPYING.LGPLv2.1 "$pkg/umdplayer/"
    cp docs/desktop.md "$pkg/umdplayer/README.md"
}

echo "== macOS"
make app ARCHS="arm64 x86_64"
package macos build/macos-universal/UMDPlayer.app
ditto -c -k --keepParent "$pkg/umdplayer" "$out/umdplayer-v$v-macos.zip"

echo "== Windows"
make PLATFORM=windows
package windows build/windows/umdplayer.exe
(cd "$pkg" && zip -qr "../umdplayer-v$v-windows-x86_64.zip" umdplayer)

echo "== Linux"
docker run --rm --platform linux/amd64 -v "$PWD":/src -w /src ubuntu:22.04 sh -c \
    'apt-get update -qq >/dev/null && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq gcc make libx11-dev libasound2-dev >/dev/null && make PLATFORM=linux BUILD=build/release/linux'
package linux build/release/linux/umdplayer
tar -C "$pkg" -czf "$out/umdplayer-v$v-linux-x86_64.tar.gz" umdplayer

echo "== Android"
make apk
cp "build/android/umdplayer-v$v-android.apk" "$out/"

echo "== Vita"
cmake -S . -B build/vita >/dev/null
cmake --build build/vita
cp "build/vita/umdplayer-v$v.vpk" "$out/"

rm -rf "$pkg" "$out/linux"
ls -l "$out"
[ $publish = 1 ] || exit 0

tag=v$v
files="$out/umdplayer-v$v.vpk $out/umdplayer-v$v-macos.zip $out/umdplayer-v$v-linux-x86_64.tar.gz $out/umdplayer-v$v-windows-x86_64.zip $out/umdplayer-v$v-android.apk"
git ls-remote --exit-code --tags origin "refs/tags/$tag" >/dev/null || { echo "release: push the tag $tag first" >&2; exit 1; }
if gh release view "$tag" >/dev/null 2>&1; then
    gh release upload "$tag" $files --clobber
else
    gh release create "$tag" $files --title "$tag" --generate-notes
fi
if [ -n "$VITA_SECRET" ]; then
    repo=$(gh repo view --json nameWithOwner -q .nameWithOwner)
    curl --fail-with-body --show-error -X POST -F "secret=$VITA_SECRET" \
        -F "vpk_url=https://github.com/$repo/releases/download/$tag/umdplayer-$tag.vpk" \
        https://www.rinnegatamante.eu/vitadb/publish_nightly.php || echo "release: VitaDB did not take the VPK; the GitHub release is published"
fi
