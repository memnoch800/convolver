// rack_board.h - the effects rack as a pedalboard: blocks in a row joined by
// audio cables, a feedback cable from the output back to the input, and
// modulation cables from LFOs, envelopes and macros to knobs. Edits an
// FxState; draws with Dear ImGui only.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "canvas_model.h"
#include "fx_model.h"
#include "imgui.h"

namespace kcui {

// A field with one end of a modulation cable's range in the knob's own units
// (end 0: source lowest, 1: source highest). Drag, or Ctrl+click to type.
bool mod_range_field(const char* label, const kc::FxSettings& s, kc::FxMod& m, int end);

// Colour and name of a cable's source (kc::FxModSource).
unsigned int mod_source_color(int src);
const char* mod_source_name(int src);

class RackBoard {
public:
    // Set once by the host.
    std::function<const char*(int type)> stage_help;             // one plain sentence
    std::function<const char*(int type, int param)> param_help;  // param -1: Mix
    std::function<float(int mod_source)> meter;                  // present value of a source, may be empty
    std::function<std::string()> reverb_name;                    // what the Reverb block plays

    bool advanced = true;  // offer every stage type and show the technical names

    // Draws the board into the space left in the current window, at most height high (0 = all).
    void draw(FxState& f, std::string& message, float height = 0.0f);

    // The block whose details the host shows below: 0.. = stage, kc::kFxSlots = the
    // feedback loop, -1 = none, -2 - s = modulation source s (kc::FxModSource).
    int selected() const { return sel_; }
    void select(int what) { sel_ = what; }

private:
    int sel_ = 0;
    std::shared_ptr<void> state_;  // BoardState (rack_board.cpp)
};

}  // namespace kcui
