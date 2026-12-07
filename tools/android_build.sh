#!/bin/bash
# Build libmain.so (the whole port: host + lifted game code) for one Android ABI.
#   tools/android_build.sh [arm64-v8a|x86_64] [Release|RelWithDebInfo]
# Output: build-android-<abi>/libmain.so. Needs tools/android_env.sh (sourced here).
set -e
cd "$(dirname "$0")/.."
. tools/android_env.sh
ABI=${1:-arm64-v8a}
TYPE=${2:-Release}
B=build-android-$ABI
JOBS=${WA_JOBS:-2}
if [ ! -f "$B/build.ninja" ]; then
    cmake -G Ninja -S port -B "$B" \
        -DCMAKE_MAKE_PROGRAM="$(cygpath -m "$WA_CMAKE/ninja.exe")" \
        -DCMAKE_TOOLCHAIN_FILE="$(cygpath -m "$WA_NDK/build/cmake/android.toolchain.cmake")" \
        -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-29 \
        -DCMAKE_BUILD_TYPE="$TYPE" \
        -DSDL3_DIR="$(cygpath -m "$WA_SDL3_SDK/lib/cmake/SDL3")"
fi
nice -n 19 ninja -C "$B" -j"$JOBS"
