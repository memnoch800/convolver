#!/bin/sh
# Drives the VST3 plugin's processor and state like a host would, natively
# (Linux, no GUI): plugin_host_test.cpp (process() against direct convolution,
# state, live mode, MIDI) and plugin_stereo_test.cpp (stereo, limiter,
# automation, scenes). ctest runs them too.
set -e
cd "$(dirname "$0")/.."
B=${1:-build-test}
cmake -S . -B "$B" -DKC_BUILD_APP=OFF -DCMAKE_CXX_FLAGS="-I$PWD/tests/stubs" >/dev/null
cmake --build "$B" -j 4 --target plugin_host_test plugin_stereo_test >/dev/null
"./$B/plugin_host_test"
"./$B/plugin_stereo_test"
