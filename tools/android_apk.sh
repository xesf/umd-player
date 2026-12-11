#!/bin/sh
# Packs the Android libraries built by "make PLATFORM=android" into a signed APK, with the
# SDK's build tools only (no Gradle):
#   sh tools/android_apk.sh <out.apk> <version> <abi>...
# Signs with $ANDROID_KEYSTORE (password $ANDROID_KEYSTORE_PASS, key $ANDROID_KEY_ALIAS) when
# set, else with the debug key in ~/.android/debug.keystore, made if missing.
set -e
APK=$1 VERSION=$2
shift 2
case "$(uname -s)" in
Darwin) ANDROID_HOME=${ANDROID_HOME:-$HOME/Library/Android/sdk} ;;
*) ANDROID_HOME=${ANDROID_HOME:-$HOME/Android/Sdk} ;;
esac
TOOLS=$(ls -d "$ANDROID_HOME"/build-tools/* | sort -V | tail -n 1)
PLATFORM=$(ls -d "$ANDROID_HOME"/platforms/* | sort -V | tail -n 1)
WORK=build/android/apk
rm -rf "$WORK"
mkdir -p "$WORK/res/mipmap-xhdpi" "$WORK/res-flat" "$WORK/assets" "$WORK/pack"

# 1.0.1 -> 10001
CODE=$(echo "$VERSION" | awk -F. '{ printf "%d", $1 * 10000 + $2 * 100 + $3 }')
sed -e "s/@VERSION@/$VERSION/" -e "s/@VERSION_CODE@/$CODE/" src/platform/android/AndroidManifest.xml > "$WORK/AndroidManifest.xml"
cp assets/vita/icon0.png "$WORK/res/mipmap-xhdpi/umdplayer.png"
cp LICENSE NOTICE src/core/atrac3p/COPYING.LGPLv2.1 "$WORK/assets/"

"$TOOLS/aapt2" compile -o "$WORK/res-flat" "$WORK/res/mipmap-xhdpi/umdplayer.png"
"$TOOLS/aapt2" link -o "$WORK/unaligned.apk" -I "$PLATFORM/android.jar" --manifest "$WORK/AndroidManifest.xml" \
    --min-sdk-version 26 --target-sdk-version 35 -A "$WORK/assets" "$WORK"/res-flat/*.flat

# The libraries uncompressed, so Android maps them straight from the APK.
for abi in "$@"; do
    mkdir -p "$WORK/pack/lib/$abi"
    cp "build/android/$abi/libumdplayer.so" "$WORK/pack/lib/$abi/"
done
(cd "$WORK/pack" && zip -q -0 -r ../unaligned.apk lib)
"$TOOLS/zipalign" -f -P 16 4 "$WORK/unaligned.apk" "$WORK/aligned.apk"

if [ -n "$ANDROID_KEYSTORE" ]; then
    "$TOOLS/apksigner" sign --ks "$ANDROID_KEYSTORE" --ks-pass "pass:$ANDROID_KEYSTORE_PASS" \
        ${ANDROID_KEY_ALIAS:+--ks-key-alias "$ANDROID_KEY_ALIAS"} --out "$APK" "$WORK/aligned.apk"
else
    KS=$HOME/.android/debug.keystore
    if [ ! -f "$KS" ]; then
        mkdir -p "$HOME/.android"
        keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias androiddebugkey \
            -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null
    fi
    "$TOOLS/apksigner" sign --ks "$KS" --ks-pass pass:android --ks-key-alias androiddebugkey --out "$APK" "$WORK/aligned.apk"
fi
rm -f "$APK.idsig"
echo "$APK"
