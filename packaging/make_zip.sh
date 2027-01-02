#!/bin/sh
# Packages a Windows build as dist/KspaceConvolver-<version>.zip:
#   KspaceConvolver/kspace_convolver.exe
#   KspaceConvolver/K-space Convolver.vst3/Contents/x86_64-win/K-space Convolver.vst3
#   KspaceConvolver/README.txt
#   KspaceConvolver/LICENSES.txt   (third-party notices the binaries need)
# and refreshes release/KspaceConvolver/ (committed) with the same files.
# Usage: sh packaging/make_zip.sh [build-dir]   (default build-win)
set -e
cd "$(dirname "$0")/.."
B=${1:-build-win}
V=$(sed -n 's/^#define KC_VERSION "\(.*\)"/\1/p' resources/version.h)
STAGE=dist/stage/KspaceConvolver
rm -rf dist/stage && mkdir -p "$STAGE"
cp "$B/kspace_convolver.exe" "$STAGE/"
cp -r "$B/bundle/K-space Convolver.vst3" "$STAGE/"
# CRLF line endings for Notepad.
sed 's/$/\r/' packaging/README.txt > "$STAGE/README.txt"
# Third-party licences, built from the vendored files.
{
  echo "K-space Convolver includes the following third-party software."
  for p in "pffft (FFT):third_party/pffft/LICENSE.txt" \
           "Dear ImGui:third_party/imgui/LICENSE.txt" \
           "GLFW:third_party/glfw/LICENSE.md" \
           "miniaudio:third_party/miniaudio/LICENSE" \
           "libwebp (WebP pictures):third_party/libwebp/COPYING" \
           "Barlow (typeface):third_party/barlow/OFL.txt" \
           "VST 3 SDK (Steinberg):third_party/vst3sdk/LICENSE.txt"; do
    echo; echo "=============================================================================="
    echo "${p%%:*}"; echo "=============================================================================="
    cat "${p#*:}"
  done
  echo; echo "=============================================================================="
  echo "stb_image, stb_image_write (Sean Barrett)"; echo "=============================================================================="
  sed -n '/^This software is available under 2 licenses/,$p' third_party/stb/stb_image_write.h | sed '$d'
} | sed 's/$/\r/' > "$STAGE/LICENSES.txt"
# The same files, unpacked, are kept in the repository under release/.
rm -rf release/KspaceConvolver && mkdir -p release && cp -r "$STAGE" release/
rm -f "dist/KspaceConvolver-$V.zip"
(cd dist/stage && python3 -c "
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as z:
    for root, dirs, files in os.walk('KspaceConvolver'):
        dirs.sort()
        for f in sorted(files):
            z.write(os.path.join(root, f))
" "../KspaceConvolver-$V.zip")
rm -rf dist/stage
echo "dist/KspaceConvolver-$V.zip"
