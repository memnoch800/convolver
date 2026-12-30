// presets.h - user presets (files) and a factory library of k-space
// canvases that behave like familiar effects.
//
// A preset file (.kcpreset) is the plugin state blob (all settings, both
// canvas layers, the rack and its frames) followed by its name, category
// and notes. Factory presets are built in code, so they need no files.
//
// Convolution is linear and time-invariant: it can filter, echo and
// reverberate, but it cannot distort (overdrive) or move (a wah that
// sweeps). The library offers the linear part of those effects: the tone
// of an overdriven amp's speaker cabinet, and the wah pedal at fixed
// positions (sweep it with a MIDI mapping or by loading the next one).
#pragma once
#include <cstdint>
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

// ---------------------------------------------------------------- user library
// Every string is UTF-8. Preset names are file names: letters, digits, spaces
// and any other character that is legal in a Windows file name.

struct PresetMeta {
    std::string name;      // at most 80 bytes
    std::string category;  // free text, at most 40 bytes; may be empty
    std::string notes;     // free text, at most 500 bytes; may be empty
};

struct PresetEntry {
    PresetMeta meta;            // meta.name is always the file name without extension
    bool ok = false;            // false: the file cannot be loaded; error says why
    std::string error;
    std::int64_t modified = 0;  // seconds, any fixed origin; larger = newer
};

// What a load takes from the preset. Everything not taken stays as it is.
struct PresetParts {
    bool canvas = true;    // both layers, the audio clip
    bool settings = true;  // Params
    bool rack = true;      // effects rack (never FxState::fast_frames, a setting of this machine)
    bool midi = true;      // MIDI mapping
};

// A preset read from a file or a text, not applied yet.
struct ParsedPreset {
    PresetMeta meta;
    CanvasModel model;
    // Things the source could not carry, one plain sentence each, for the user.
    std::vector<std::string> warnings;
    bool background_missing = false;  // apply keeps the receiver's background
    bool clip_missing = false;        // apply keeps the receiver's audio clip
    bool frames_missing = false;      // apply keeps the receiver's rack frames
};

enum class SaveResult { Saved, Exists, Failed };

std::string preset_folder();  // created on first save
std::string clean_preset_name(const std::string& name);  // "" if nothing usable is left
std::vector<PresetEntry> scan_presets(const std::string& folder);  // by name, ignoring ASCII case
// Case-insensitive (ASCII) search: every word of query occurs in name, category or notes.
bool preset_matches(const PresetMeta& m, const std::string& query);
// Exists (nothing written) if a preset of that name is there and overwrite is false.
SaveResult save_preset(const CanvasModel& m, const std::string& folder, const PresetMeta& meta, bool overwrite,
                       std::string& err);
bool read_preset(const std::string& folder, const std::string& name, ParsedPreset& out, std::string& err);
// Any .kcpreset, or a text file holding a preset text, from anywhere on disk.
bool read_preset_file(const std::string& path, ParsedPreset& out, std::string& err);
// One undo step that brings back canvas, settings, rack and mapping.
void apply_preset(CanvasModel& m, const ParsedPreset& p, const PresetParts& parts);
bool rename_preset(const std::string& folder, const std::string& from, const std::string& to, std::string& err);
bool set_preset_meta(const std::string& folder, const std::string& name, const std::string& category,
                     const std::string& notes, std::string& err);
// Moves the file to the subfolder "Deleted"; restore_preset brings the latest
// deleted preset of that name back.
bool delete_preset(const std::string& folder, const std::string& name, std::string& err);
bool restore_preset(const std::string& folder, const std::string& name, std::string& err);

// ---------------------------------------------------------------- presets as text
// One line, "KSC2:" + base64, to paste into a chat or e-mail. See TASK.md.
struct PresetTextInfo {
    std::size_t chars = 0;
    std::vector<std::string> warnings;  // what the text does not carry
};
std::string preset_to_text(const CanvasModel& m, const PresetMeta& meta, bool include_custom_bg,
                           PresetTextInfo* info = nullptr);
// Finds a preset text anywhere in text (KSC2 or the older KSC1). On failure
// out is unchanged and err is a sentence for the user.
bool parse_preset_text(const std::string& text, ParsedPreset& out, std::string& err);

// A MIDI mapping alone as text ("KSM1:" + base64), to share a controller
// setup without touching anyone's sound.
std::string midi_map_to_text(const MidiMap& m);
bool midi_map_from_text(const std::string& text, MidiMap& m, std::string& err);

}  // namespace kcui
