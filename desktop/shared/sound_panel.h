// sound_panel.h - the first section beside the canvas: what the sound is
// called, its four main knobs (Mix, Length, Pre-delay, Tone), a test sound,
// A / B and the effects path. Draws with Dear ImGui only.
#pragma once
#include <functional>
#include <string>

#include "canvas_model.h"
#include "front_model.h"
#include "imgui.h"

namespace kcui {

class SoundPanel {
public:
    // What the host gives and does. An empty function leaves its control out.
    struct Host {
        float fs = 48000.0f;
        float host_bpm = 0.0f;
        std::function<void(float& dry, float& wet)> get_levels;
        std::function<void(float dry, float wet)> set_levels;
        std::function<int()> get_test;  // kc::TestSound kind: 0 off, 1 guitar, 2 drums
        std::function<void(int)> set_test;
        std::function<void(int stage)> open_rack;  // -1: just the window
        std::string audio_problem;                 // e.g. "Audio is off."
        std::function<void()> fix_audio;
    };
    // Fills the width left in the current window, as high as it needs.
    void draw(CanvasModel& m, const Host& h, std::string& message);
    AbCompare& ab() { return ab_; }

private:
    AbCompare ab_;
    bool gesture_ = false;  // an undo step was made for the knob being turned
};

}  // namespace kcui
