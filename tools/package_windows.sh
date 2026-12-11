#!/bin/sh
# Builds the Windows release zip from a cross-build (see README.md):
#   cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake
#   cmake --build build-win
#   sh tools/package_windows.sh            -> dist/KspaceConvolver-<version>-win64.zip
# The zip holds KspaceConvolver/ with the .exe, the .vst3 bundle folder and
# README.txt (Windows line endings). Binaries are not committed.
set -e
cd "$(dirname "$0")/.."
B=${1:-build-win}
V=$(sed -n 's/^#define KC_VERSION_STR "\(.*\)"/\1/p' res/version.h)
EXE="$B/kspace_convolver.exe"
VST="$B/bundle/K-space Convolver.vst3"
[ -f "$EXE" ] || { echo "missing $EXE (build first)"; exit 1; }
[ -f "$VST/Contents/x86_64-win/K-space Convolver.vst3" ] || { echo "missing the .vst3 bundle in $B/bundle"; exit 1; }
STAGE=$(mktemp -d)
mkdir -p "$STAGE/KspaceConvolver"
cp "$EXE" "$STAGE/KspaceConvolver/"
cp -r "$VST" "$STAGE/KspaceConvolver/"
sed 's/$/\r/' res/README.txt > "$STAGE/KspaceConvolver/README.txt"
mkdir -p dist
OUT="$PWD/dist/KspaceConvolver-$V-win64.zip"
rm -f "$OUT"
(cd "$STAGE" && zip -qr -X "$OUT" KspaceConvolver)
rm -rf "$STAGE"
echo "$OUT"
unzip -l "$OUT"
