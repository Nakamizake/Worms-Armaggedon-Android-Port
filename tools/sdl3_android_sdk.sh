#!/bin/bash
# Lay out the SDL3 Android .aar (from SDL3-devel-<ver>-android.zip, unpacked under
# local/sdl3-android/x/aar) as the "SDK" its SDL3Config.cmake expects, by copying
# files only (same result as the aar's own __main__.py, without running it):
#   local/sdl3-android/sdk/{include, lib/<abi>/libSDL3.so, lib/cmake/SDL3, share/java/SDL3}
set -e
cd "$(dirname "$0")/.."
A=local/sdl3-android/x/aar
S=local/sdl3-android/sdk
VER=$(sed -n 's/.*"version": *"\([0-9.]*\)".*/\1/p' "$A/prefab/modules/SDL3-shared/module.json" | head -1)
[ -n "$VER" ] || VER=$(sed -n 's/^set(PACKAGE_VERSION "\([0-9.]*\)").*/\1/p' "$A/cmake/SDL3ConfigVersion.cmake")
rm -rf "$S"
mkdir -p "$S/include" "$S/lib/cmake/SDL3" "$S/share/java/SDL3"
cp -r "$A/prefab/modules/SDL3-Headers/include/SDL3" "$S/include/"
for d in "$A"/prefab/modules/SDL3-shared/libs/android.*; do
    abi=${d##*/android.}
    mkdir -p "$S/lib/$abi"
    cp "$d/libSDL3.so" "$S/lib/$abi/"
    t="$A/prefab/modules/SDL3_test/libs/android.$abi/libSDL3_test.a"
    [ -f "$t" ] && cp "$t" "$S/lib/$abi/"
done
cp "$A"/cmake/*.cmake "$S/lib/cmake/SDL3/"
cp "$A/classes.jar" "$S/share/java/SDL3/SDL3-$VER.jar"
echo "SDL3 $VER Android SDK in $S"
