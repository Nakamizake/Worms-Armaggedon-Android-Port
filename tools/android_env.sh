#!/bin/sh
# Android toolchain for this shell only (source it: ". tools/android_env.sh").
# Nothing is installed for this project: it uses a toolchain folder already on the
# PC, read only, laid out as android-sdk/ (ndk, platforms, build-tools, cmake,
# platform-tools, emulator, system-images) and jdk/ (JDK 17). The folder comes from
# WA_ANDROID_TOOLS, else from the first line of local/android_tools_path.txt.
# SDL3 for Android: SDL3-devel-<ver>-android.zip unpacked under local/sdl3-android/x,
# then laid out by tools/sdl3_android_sdk.sh (see docs/design.md, phase 6).
WA_ROOT=$(cd "$(dirname "${BASH_SOURCE:-$0}")/.." 2>/dev/null && pwd)
if [ -z "$WA_ANDROID_TOOLS" ] && [ -f "$WA_ROOT/local/android_tools_path.txt" ]; then
    WA_ANDROID_TOOLS=$(head -n 1 "$WA_ROOT/local/android_tools_path.txt" | tr -d '\r')
fi
[ -n "$WA_ANDROID_TOOLS" ] || echo "android_env.sh: set WA_ANDROID_TOOLS (or local/android_tools_path.txt)" >&2
export ANDROID_HOME="$WA_ANDROID_TOOLS/android-sdk"
export ANDROID_SDK_ROOT="$ANDROID_HOME"
export JAVA_HOME="$WA_ANDROID_TOOLS/jdk"
# Our own emulator images, adb keys and caches: never written into the borrowed folder.
# Windows form: the SDK tools are Windows programs, and scripts may turn off MSYS path conversion.
export ANDROID_USER_HOME="$(cygpath -m "$WA_ROOT/local/android-user" 2>/dev/null || echo "$WA_ROOT/local/android-user")"
export ANDROID_AVD_HOME="$ANDROID_USER_HOME/avd"
export WA_NDK=$(ls -d "$ANDROID_HOME"/ndk/* 2>/dev/null | sort | tail -1)
export WA_BUILD_TOOLS=$(ls -d "$ANDROID_HOME"/build-tools/* 2>/dev/null | sort | tail -1)
export WA_ANDROID_JAR="$ANDROID_HOME/platforms/android-34/android.jar"
export WA_SDL3_SDK="$WA_ROOT/local/sdl3-android/sdk"   # tools/sdl3_android_sdk.sh
export WA_CMAKE=$(ls -d "$ANDROID_HOME"/cmake/*/bin 2>/dev/null | sort | tail -1)
export PATH="$WA_CMAKE:$JAVA_HOME/bin:$ANDROID_HOME/platform-tools:$WA_BUILD_TOOLS:$PATH"
