// front_page.h - the first screen: what the sound is called and looks like,
// four knobs (Mix, Length, Pre-delay, Tone), a test sound, and the way to the
// canvas, the presets and the rack. Draws with Dear ImGui only.
#pragma once
#include <functional>
#include <string>

#include "canvas_model.h"
#include "front_model.h"
#include "imgui.h"

namespace kcui {

class FrontPage {
public:
    // What the host gives and does. Every function may be empty: its control is then left out.
    struct Host {
        const float* response = nullptr;  // the impulse response playing now
        int response_n = 0;
        float fs = 48000.0f;
        float host_bpm = 0.0f;
        std::function<void(float& dry, float& wet)> get_levels;
        std::function<void(float dry, float wet)> set_levels;
        std::function<int()> get_test;       // kc::TestSound kind: 0 off, 1 guitar, 2 drums
        std::function<void(int)> set_test;
        std::function<void()> edit_sound;    // to the canvas / file / live screen
        std::function<void()> open_presets;
        std::function<void(int stage)> open_rack;  // -1: just the window
        std::string audio_problem;           // e.g. "Audio is off." with a button that calls:
        std::function<void()> fix_audio;
    };
    // Fills the space left in the current window.
    void draw(CanvasModel& m, const Host& h, std::string& message);
    AbCompare& ab() { return ab_; }

private:
    AbCompare ab_;
    // Private members and helpers may be added below this line.
};

}  // namespace kcui
