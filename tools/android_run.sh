#!/bin/bash
# Install local/apk/wa_port.apk on the device adb sees (or start our emulator,
# local/android-user/avd/wa_a14), copy the game folder there once, start it
# and follow its log.
#   tools/android_run.sh [seconds of log, default 60]
# Env: WA_APK (default local/apk/wa_port.apk; a *_full.apk carries the game), WA_FRESH=1
#      (uninstall first), WA_GAME_DIR (the PC's WA folder, default the Steam install),
#      WA_ENV (lines for <files>/env.txt, e.g. "WA_MUTE=1"; ';' separates lines).
# On the device: /sdcard/Android/data/org.waport.android/files/{game,data,env.txt}.
set -e
cd "$(dirname "$0")/.."
. tools/android_env.sh
PKG=org.waport.android
# Git Bash would rewrite device paths (/sdcard/...) as Windows ones: off, and the PC-side
# paths given to adb.exe are converted by hand.
export MSYS_NO_PATHCONV=1
FILES=/sdcard/Android/data/$PKG/files
GAME=${WA_GAME_DIR:-"/c/Program Files (x86)/Steam/steamapps/common/Worms Armageddon"}
SECS=${1:-60}

if ! adb get-state >/dev/null 2>&1; then
    echo "no device: starting the emulator (wa_a14)"
    # Headless with a software GPU unless WA_EMU_WINDOW=1 (tests run beside the user's own use
    # of the PC); screenshots: adb exec-out screencap -p > shot.png
    if [ -n "$WA_EMU_WINDOW" ]; then EMU_OPT="-gpu host"; else EMU_OPT="-no-window -gpu swiftshader_indirect"; fi
    "$ANDROID_HOME/emulator/emulator.exe" -avd wa_a14 -no-snapshot-save -no-boot-anim -no-audio $EMU_OPT \
        > local/emulator_log.txt 2>&1 &
    # Bounded: an emulator that fails to start (see local/emulator_log.txt) must not hang this.
    EMU_PID=$!
    deadline=$((SECONDS + 300))
    until [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; do
        if ! kill -0 "$EMU_PID" 2>/dev/null || [ $SECONDS -ge $deadline ]; then
            echo "the emulator did not boot:"; tail -5 local/emulator_log.txt; exit 1
        fi
        sleep 3
    done
fi

APK=${WA_APK:-local/apk/wa_port.apk}
# WA_FRESH=1: uninstall first (drops the app's files: a clean first start).
[ -z "$WA_FRESH" ] || adb uninstall $PKG >/dev/null 2>&1 || true
adb install --no-incremental -r "$(cygpath -w "$APK")"
# A full APK (WA_BUNDLE_GAME) unpacks the game itself on its first start.
case "$APK" in *_full.apk) BUNDLED=1 ;; esac
if [ -z "$BUNDLED" ] && ! adb shell "run-as $PKG ls files/game/WA.exe" >/dev/null 2>&1; then
    # Into the app's internal storage (files/game), past the shared-storage layer: pushing the
    # folder into Android/data rebooted the emulator twice. A tar goes to /data/local/tmp and
    # the app's own uid (run-as, debuggable APK) unpacks it from a pipe.
    echo "copying the game folder (once)..."
    [ -f local/apk/game.tar ] || tar -cf local/apk/game.tar -C "$GAME" .
    adb push "$(cygpath -w local/apk/game.tar)" /data/local/tmp/wa_game.tar | tail -1
    adb shell "run-as $PKG mkdir -p files/game && run-as $PKG tar -xf - -C files/game < /data/local/tmp/wa_game.tar"
    adb shell rm -f /data/local/tmp/wa_game.tar
    adb shell "run-as $PKG ls files/game" | head -5
fi
# The app makes its external files folder (data/, logs) on first start.
adb shell mkdir -p $FILES 2>/dev/null || true
if [ -n "$WA_ENV" ]; then
    printf '%s\n' "$WA_ENV" | tr ';' '\n' > local/apk/env.txt
    adb push "$(cygpath -w local/apk/env.txt)" $FILES/env.txt >/dev/null
else
    adb shell rm -f $FILES/env.txt
fi

adb logcat -c
adb shell am start -n $PKG/org.libsdl.app.SDLActivity >/dev/null
timeout "$SECS" adb logcat -s WA:V SDL:V SDL/APP:V DEBUG:V AndroidRuntime:E libc:F > local/apk/logcat.txt || true
tail -n "${TAIL:-20}" local/apk/logcat.txt
