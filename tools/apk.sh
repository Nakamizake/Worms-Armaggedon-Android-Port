#!/bin/bash
# Build the APK without Gradle: libmain.so per ABI (tools/android_build.sh),
# SDL3's libSDL3.so and Java classes from the SDL3 .aar, android/AndroidManifest.xml.
#   tools/apk.sh [abi...]        (default: arm64-v8a; the emulator wants x86_64)
# Output: local/apk/wa_port.apk, debuggable (tools/android_run.sh copies the game with run-as),
# signed with a local debug key (local/apk/debug.keystore).
# The game data is NOT in the APK: it goes to Android/data/<package>/files/game.
set -e
cd "$(dirname "$0")/.."
. tools/android_env.sh
ABIS=${*:-arm64-v8a}
OUT=local/apk
mkdir -p "$OUT"
w() { cygpath -w "$1"; }

for abi in $ABIS; do tools/android_build.sh "$abi"; done

VC=$(date +%y%m%d%H)
"$WA_BUILD_TOOLS/aapt2.exe" link -o "$OUT/base.apk" -I "$(w "$WA_ANDROID_JAR")" \
    --debug-mode --manifest "$(w android/AndroidManifest.xml)" --min-sdk-version 29 --target-sdk-version 34 \
    --version-code "$VC" --version-name "0.1.$VC"

rm -rf "$OUT/dex" && mkdir -p "$OUT/dex"
"$WA_BUILD_TOOLS/d8.bat" --release --min-api 29 --lib "$(w "$WA_ANDROID_JAR")" --output "$(w "$OUT/dex")" \
    "$(w "$WA_SDL3_SDK/share/java/SDL3/"SDL3-*.jar)"

FILES="classes.dex=$OUT/dex/classes.dex"
for abi in $ABIS; do
    FILES="$FILES lib/$abi/libmain.so=build-android-$abi/libmain.so lib/$abi/libSDL3.so=$WA_SDL3_SDK/lib/$abi/libSDL3.so"
done
python tools/apk_zip.py "$OUT/base.apk" "$OUT/unaligned.apk" $FILES
"$WA_BUILD_TOOLS/zipalign.exe" -p -f 4 "$(w "$OUT/unaligned.apk")" "$(w "$OUT/aligned.apk")"

if [ ! -f "$OUT/debug.keystore" ]; then
    keytool -genkeypair -keystore "$(w "$OUT/debug.keystore")" -storepass android -keypass android \
        -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=WA port debug"
fi
"$WA_BUILD_TOOLS/apksigner.bat" sign --ks "$(w "$OUT/debug.keystore")" --ks-pass pass:android \
    --out "$(w "$OUT/wa_port.apk")" "$(w "$OUT/aligned.apk")"
rm -f "$OUT/base.apk" "$OUT/unaligned.apk" "$OUT/aligned.apk"
ls -la "$OUT/wa_port.apk"
