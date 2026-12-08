#!/bin/bash
# Build the APK without Gradle: libmain.so per ABI (tools/android_build.sh),
# SDL3's libSDL3.so and Java classes from the SDL3 .aar, our own Java (android/java: the
# first-start setup screen), android/AndroidManifest.xml.
#   tools/apk.sh [abi...]        (default: arm64-v8a; the emulator wants x86_64)
# Output: local/apk/wa_port.apk, debuggable (tools/android_run.sh copies the game with run-as),
# signed with a local debug key (local/apk/debug.keystore).
# The game data is NOT in that APK: tools/android_run.sh copies it to the app's files/game.
#
# WA_BUNDLE_GAME=1: local/apk/wa_port_full.apk instead, carrying the game folder
# (WA_GAME_DIR, default the Steam install) as assets/game.tar (deflated); the app unpacks it into
# its files/game on first start. For the owner's own tests only: it holds the game, so it
# stays in local/ (git-ignored) and is never published or shared.
#
# WA_RELEASE=1: the public APK, local/apk/WA-Port-<version>.apk: not debuggable, our own
# icon (tools/make_icon.py) instead of the game's, never the game. Players give it their own
# game folder on the first start (android/java/.../SetupActivity.java). Signed with the same
# local key as the test builds, so it installs over them (keep local/apk/debug.keystore:
# later releases need it).
VERSION=1.0.0
set -e
if [ -n "$WA_RELEASE" ] && [ -n "$WA_BUNDLE_GAME" ]; then
    echo "apk.sh: WA_RELEASE and WA_BUNDLE_GAME do not go together (a release never holds the game)" >&2
    exit 1
fi
cd "$(dirname "$0")/.."
. tools/android_env.sh
ABIS=${*:-arm64-v8a}
OUT=local/apk
mkdir -p "$OUT"
w() { cygpath -w "$1"; }

for abi in $ABIS; do tools/android_build.sh "$abi"; done

VC=$(date +%y%m%d%H)
# The launcher icon is the game's own (WA.exe's, extracted into local/ by tools/exe_icon.py):
# the repository carries none. Without WA.exe the app keeps Android's default icon.
WA_EXE=${WA_GAME_DIR:-"/c/Program Files (x86)/Steam/steamapps/common/Worms Armageddon"}/WA.exe
MANIFEST=android/AndroidManifest.xml
RES=
rm -rf "$OUT/res" "$OUT/res.zip" && mkdir -p "$OUT/res"
icon_ok=
if [ -n "$WA_RELEASE" ]; then
    icon_ok=1
    for d in mdpi:48 hdpi:72 xhdpi:96 xxhdpi:144 xxxhdpi:192; do
        mkdir -p "$OUT/res/mipmap-${d%%:*}"
        python tools/make_icon.py legacy "${d##*:}" "$OUT/res/mipmap-${d%%:*}/ic_launcher.png" || icon_ok=
    done
    python tools/make_icon.py fg 432 "$OUT/res/mipmap-xxxhdpi/ic_launcher_fg.png" || icon_ok=
    python tools/exe_icon.py --solid 1c1c24 432 "$OUT/res/mipmap-xxxhdpi/ic_launcher_bg.png" || icon_ok=
elif [ -f "$WA_EXE" ]; then
    icon_ok=1
    # Every density (launchers pick their own), and an adaptive icon (Android 8+: what most
    # launchers, HyperOS's too, show): WA's icon on a dark square, inside the safe zone.
    for d in mdpi:48 hdpi:72 xhdpi:96 xxhdpi:144 xxxhdpi:192; do
        mkdir -p "$OUT/res/mipmap-${d%%:*}"
        python tools/exe_icon.py "$WA_EXE" "$OUT/res/mipmap-${d%%:*}/ic_launcher.png" "${d##*:}" || icon_ok=
    done
    python tools/exe_icon.py "$WA_EXE" "$OUT/res/mipmap-xxxhdpi/ic_launcher_fg.png" 240 432 || icon_ok=
    python tools/exe_icon.py --solid 1c1c24 432 "$OUT/res/mipmap-xxxhdpi/ic_launcher_bg.png" || icon_ok=
fi
if [ -n "$icon_ok" ]; then
    mkdir -p "$OUT/res/mipmap-anydpi-v26"
    printf '%s\n' '<?xml version="1.0" encoding="utf-8"?>' \
        '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">' \
        '    <background android:drawable="@mipmap/ic_launcher_bg" />' \
        '    <foreground android:drawable="@mipmap/ic_launcher_fg" />' \
        '</adaptive-icon>' > "$OUT/res/mipmap-anydpi-v26/ic_launcher.xml"
fi
if [ -n "$icon_ok" ]; then
    "$WA_BUILD_TOOLS/aapt2.exe" compile --dir "$(w "$OUT/res")" -o "$(w "$OUT/res.zip")"
    RES="$(w "$OUT/res.zip")"
    MANIFEST=$OUT/AndroidManifest.xml
    sed -e 's|android:label="W:A Port"|android:label="W:A Port"\n        android:icon="@mipmap/ic_launcher"\n        android:roundIcon="@mipmap/ic_launcher"|' \
        -e 's|android:name="org.libsdl.app.SDLActivity"|android:name="org.libsdl.app.SDLActivity"\n            android:icon="@mipmap/ic_launcher"|' \
        android/AndroidManifest.xml > "$MANIFEST"
fi
DEBUG=--debug-mode VNAME=$VERSION-dev.$VC
[ -z "$WA_RELEASE" ] || DEBUG= VNAME=$VERSION
"$WA_BUILD_TOOLS/aapt2.exe" link -o "$OUT/base.apk" -I "$(w "$WA_ANDROID_JAR")" \
    $DEBUG --manifest "$(w "$MANIFEST")" --min-sdk-version 29 --target-sdk-version 34 \
    --version-code "$VC" --version-name "$VNAME" $RES

SDL_JAR=$(w "$(ls "$WA_SDL3_SDK"/share/java/SDL3/SDL3-*.jar)")
rm -rf "$OUT/classes" "$OUT/dex" && mkdir -p "$OUT/classes" "$OUT/dex"
javac -source 8 -target 8 -Xlint:-options -encoding UTF-8 -bootclasspath "$(w "$WA_ANDROID_JAR")" \
    -classpath "$SDL_JAR" -d "$(w "$OUT/classes")" $(find android/java -name '*.java')
"$WA_BUILD_TOOLS/d8.bat" --release --min-api 29 --lib "$(w "$WA_ANDROID_JAR")" --output "$(w "$OUT/dex")" \
    "$SDL_JAR" $(find "$OUT/classes" -name '*.class' | while read -r f; do w "$f"; done)

FILES="classes.dex=$OUT/dex/classes.dex"
for abi in $ABIS; do
    FILES="$FILES lib/$abi/libmain.so=build-android-$abi/libmain.so lib/$abi/libSDL3.so=$WA_SDL3_SDK/lib/$abi/libSDL3.so"
done
NAME=wa_port
[ -z "$WA_RELEASE" ] || NAME=WA-Port-$VERSION
if [ -n "$WA_BUNDLE_GAME" ]; then
    GAME=${WA_GAME_DIR:-"/c/Program Files (x86)/Steam/steamapps/common/Worms Armageddon"}
    echo "bundling the game folder: $GAME"
    # The game as installed, without what its owner made by playing: teams and their
    # stats (the save), replays, chat logs, saved maps, the last maps and their thumbnails,
    # and WormKit modules (Windows DLLs). The folders stay, empty.
    tar -cf "$OUT/game.tar" -C "$GAME" \
        --exclude='./User/Teams/*' --exclude='./User/Games/*' --exclude='./User/Logs/*' \
        --exclude='./User/SavedLevels/*' --exclude='./custom.dat' --exclude='./thumb*.dat' \
        --exclude='./wk*.dll' --exclude='./wk*.ini' --exclude='./steam_appid.txt' .
    # Names this tar: the app unpacks again only when it changes.
    echo "$(date +%Y%m%d%H%M%S)-$(stat -c %s "$OUT/game.tar")" > "$OUT/game.id"
    FILES="$FILES assets/game.id=$OUT/game.id assets/game.tar=$OUT/game.tar"
    NAME=wa_port_full
fi
python tools/apk_zip.py "$OUT/base.apk" "$OUT/unaligned.apk" $FILES
"$WA_BUILD_TOOLS/zipalign.exe" -p -f 4 "$(w "$OUT/unaligned.apk")" "$(w "$OUT/aligned.apk")"

if [ ! -f "$OUT/debug.keystore" ]; then
    keytool -genkeypair -keystore "$(w "$OUT/debug.keystore")" -storepass android -keypass android \
        -alias debug -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=WA port debug"
fi
"$WA_BUILD_TOOLS/apksigner.bat" sign --ks "$(w "$OUT/debug.keystore")" --ks-pass pass:android \
    --out "$(w "$OUT/$NAME.apk")" "$(w "$OUT/aligned.apk")"
rm -f "$OUT/base.apk" "$OUT/unaligned.apk" "$OUT/aligned.apk"
ls -la "$OUT/$NAME.apk"
