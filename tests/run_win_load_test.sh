#!/bin/sh
# Cross-compiles tests/win_load_test.cpp with zig (pip install ziglang).
# Then, if Wine is installed, runs it against the built bundle (default
# build-win/). On Windows, copy build-win/wintest/win_load_test.exe next to
# nothing in particular and run:
#   win_load_test.exe "path\to\K-space Convolver.vst3\Contents\x86_64-win\K-space Convolver.vst3"
set -e
cd "$(dirname "$0")/.."
B=${1:-build-win}
S=third_party/vst3sdk
mkdir -p "$B/wintest"
cmake/zig-c++ -std=c++17 -O1 -DRELEASE=1 -I$S tests/win_load_test.cpp \
  $S/public.sdk/source/common/memorystream.cpp $S/pluginterfaces/base/funknown.cpp \
  $S/pluginterfaces/base/coreiids.cpp $S/public.sdk/source/vst/vstinitiids.cpp -lole32 -municode \
  -o "$B/wintest/win_load_test.exe" 2>/dev/null
echo "built $B/wintest/win_load_test.exe"
WINE=$(command -v wine64 || command -v wine || true)
if [ -z "$WINE" ]; then
  echo "no Wine here: run the .exe on Windows with the bundle path as its argument"
  exit 0
fi
WINEDEBUG=-all "$WINE" "$B/wintest/win_load_test.exe" \
  "$B/bundle/K-space Convolver.vst3/Contents/x86_64-win/K-space Convolver.vst3"
