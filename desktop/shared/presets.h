// presets.h - user presets (files) and a factory library of k-space
// canvases that behave like familiar effects.
//
// A preset file (.kcpreset) is the plugin state blob: all settings plus
// both canvas layers. It can be loaded whole or as settings only (the
// canvas stays). Factory presets are built in code, so they need no files.
//
// Convolution is linear and time-invariant: it can filter, echo and
// reverberate, but it cannot distort (overdrive) or move (a wah that
// sweeps). The library offers the linear part of those effects: the tone
// of an overdriven amp's speaker cabinet, and the wah pedal at fixed
// positions (sweep it with a MIDI mapping or by loading the next one).
#pragma once
#include <string>
#include <vector>

#include "canvas_model.h"

namespace kcui {

struct FactoryPreset {
    const char* category;
    const char* name;
    const char* description;
};

const std::vector<FactoryPreset>& factory_presets();
// Replace the canvas and the mapping settings with factory preset i (one
// undo step). Live and MIDI settings are kept. fs sets times in samples.
bool load_factory_preset(CanvasModel& m, int i, float fs = 48000.0f);

// User presets.
std::string preset_folder();  // created on first save
std::vector<std::string> list_presets(const std::string& folder);  // names, sorted
bool save_preset(const CanvasModel& m, const std::string& folder, const std::string& name, std::string& err);
// settings_only: keep the canvas, take the settings. One undo step either way.
bool load_preset(CanvasModel& m, const std::string& folder, const std::string& name, bool settings_only,
                 std::string& err);
bool delete_preset(const std::string& folder, const std::string& name, std::string& err);

// Presets as text, to paste into a chat or e-mail: "KSC1:" + base64 of the
// zlib-compressed state. The paint layer always travels. The background
// travels as a reference when it is empty, the phantom or a factory preset;
// an image or .cfl background is included only when include_custom_bg is
// set (the text then grows to several hundred kB). Otherwise the receiver
// keeps their own background. note gets a one-line description.
std::string preset_to_text(const CanvasModel& m, bool include_custom_bg, std::string* note = nullptr);
bool preset_from_text(CanvasModel& m, const std::string& text, bool settings_only, std::string& err,
                      std::string* note = nullptr);

// A MIDI mapping alone as text ("KSM1:" + base64), to share a controller
// setup without touching anyone's sound.
std::string midi_map_to_text(const MidiMap& m);
bool midi_map_from_text(const std::string& text, MidiMap& m, std::string& err);

}  // namespace kcui
