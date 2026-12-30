#!/bin/sh
# Drives the VST3 plugin's processor and state like a host would, natively
# (Linux/macOS, no GUI): checks process() against direct convolution with
# the reported latency, and a getState/setState round trip.
set -e
cd "$(dirname "$0")/.."
S=third_party/vst3sdk
mkdir -p build-test
cc -O2 -c third_party/miniaudio/miniaudio.c -o build-test/miniaudio.o
cc -O2 -DPFFFT_NO_MALLOC -c third_party/pffft/pffft.c -o build-test/pffft.o
c++ -std=c++17 -O2 -DRELEASE=1 -Itests/stubs -I$S -Iplugin -Idesktop -Ithird_party/imgui -Ithird_party/miniaudio -Ithird_party/stb \
  tests/plugin_host_test.cpp plugin/kc_plugin.cpp plugin/kc_editor.cpp desktop/shared/painter.cpp desktop/shared/rack_ui.cpp desktop/shared/preset_browser.cpp desktop/shared/rack_board.cpp desktop/shared/sound_panel.cpp desktop/shared/keyboard_panel.cpp desktop/shared/front_model.cpp desktop/shared/canvas_model.cpp desktop/shared/image_io.cpp desktop/shared/live_runner.cpp desktop/shared/midi_map.cpp desktop/shared/presets.cpp desktop/shared/fx_model.cpp desktop/shared/audio_clip.cpp desktop/cfl_io.cpp \
  core/*.cpp third_party/imgui/imgui*.cpp \
  $S/base/source/baseiids.cpp $S/base/source/fbuffer.cpp $S/base/source/fdebug.cpp $S/base/source/fobject.cpp \
  $S/base/source/fstreamer.cpp $S/base/source/fstring.cpp $S/base/source/updatehandler.cpp $S/base/thread/source/flock.cpp \
  $S/pluginterfaces/base/coreiids.cpp $S/pluginterfaces/base/funknown.cpp $S/pluginterfaces/base/ustring.cpp \
  $S/pluginterfaces/base/conststringtable.cpp \
  $S/public.sdk/source/vst/vstsinglecomponenteffect.cpp $S/public.sdk/source/vst/vstbus.cpp \
  $S/public.sdk/source/vst/vstcomponentbase.cpp $S/public.sdk/source/vst/vstparameters.cpp \
  $S/public.sdk/source/vst/vstinitiids.cpp $S/public.sdk/source/common/pluginview.cpp \
  $S/public.sdk/source/common/commoniids.cpp $S/public.sdk/source/common/memorystream.cpp \
  build-test/miniaudio.o build-test/pffft.o -lpthread -ldl -lm -o build-test/plugin_host_test
./build-test/plugin_host_test
