// rack_ui.cpp - the effects rack window: chain, stage editors (curves,
// spectral maps, frames, kernels), modulation, swept-sine capture and the
// MRI artefacts. Painter members; see fx_model.h and docs/EFFECTS.md.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "audio_clip.h"
#include "imgui.h"
#include "painter.h"
#include "style.h"
#include "widgets.h"
#include "../../core/fx_scenes.h"

namespace kcui {
namespace {

// ---------------------------------------------------------------- help texts
const char* type_help(int t) {
    switch (t) {
        case kc::kFxResponse:
            return "The reverb itself: what the Home and Edit sound pages make. Pedals before it change what goes "
                   "into the room, pedals after it change what comes out.";
        case kc::kFxShaper:
            return "Overdrive to fuzz: the harder you play, the more it bites. Draw its curve yourself or pick one. "
                   "Before the reverb it sounds like a pedal into a room; after it, the reverb itself distorts.";
        case kc::kFxMotion:
            return "Chorus, flanger or vibrato: copies of the sound that drift in pitch. A short Delay with Feedback "
                   "gives a flanger, 10-20 ms with several voices a chorus, Mix at 100 % a vibrato.";
        case kc::kFxFilter:
            return "Cuts or boosts part of the sound, from muffled to thin. Plug an envelope into Cutoff for an "
                   "auto-wah, an LFO for a sweep.";
        case kc::kFxEcho:
            return "Repeats what you play, like a delay pedal. Time sets the gap, Repeats how many you hear, Level "
                   "how loud they are. Switch Sync on to follow the song's tempo.";
        case kc::kFxTalkbox:
            return "Makes your guitar speak. Plug an envelope, an LFO or the Steps into Position and it moves from "
                   "ah to oo; turn Cross up and a voice on the sidechain does the talking.";
        case kc::kFxSpectral:
            return "Freezes a moment into an endless pad, blurs it, shifts its pitch, or opens and closes pitch bands "
                   "in a pattern you paint. Adds a short delay to the whole sound, shown at the top of this window.";
        case kc::kFxMorph:
            return "Glides between up to eight reverbs. Fill them on the Morph sounds tab, then turn Position or plug "
                   "an LFO into it: the room changes while you play.";
        case kc::kFxHarmonic:
            return "Plays the tone of a real amp or pedal copied on the Copy a pedal tab. Without a copy it adds "
                   "clean harmonics: an octave, an octave and a fifth, two octaves.";
        case kc::kFxKernel:
            return "Rough, growling overtones that depend on what you just played. Choose its character on the Grit "
                   "shape tab.";
        default: return "";
    }
}

// The engineering name of a pedal, for docs/EFFECTS.md and the curious.
const char* tech_name(int t) {
    switch (t) {
        case kc::kFxResponse: return "zero-latency convolution";
        case kc::kFxShaper: return "waveshaper with anti-aliasing";
        case kc::kFxMotion: return "modulated delay lines";
        case kc::kFxFilter: return "state-variable filter";
        case kc::kFxSpectral: return "short-time Fourier (phase vocoder)";
        case kc::kFxMorph: return "time-varying convolution";
        case kc::kFxHarmonic: return "Chebyshev-Hammerstein model";
        case kc::kFxKernel: return "second-order Volterra kernel";
        case kc::kFxEcho: return "delay line with a filtered feedback path";
        case kc::kFxTalkbox: return "formant resonators and a zero-latency channel vocoder";
        default: return "";
    }
}

const char* param_help(int t, int k) {
    if (k < 0) return "How much of this pedal you hear: 0 % = none of it, 100 % = only it.";
    switch (t) {
        case kc::kFxResponse:
            return "Loudness of the reverb.";
        case kc::kFxShaper:
            switch (k) {
                case 0: return "Gain before the curve: how far into it the signal reaches. More drive, more harmonics.";
                case 1: return "Offset added before the curve. Moves the working point off centre: even "
                               "harmonics (warmer, asymmetric). The DC it creates is removed afterwards.";
                default: return "Gain after the curve (to make up for drive).";
            }
        case kc::kFxMotion:
            switch (k) {
                case 0: return "Speed of the delay sweep.";
                case 1: return "How far the delay moves either side of Delay. Pitch wobble grows with depth x rate.";
                case 2: return "Centre delay. Under ~5 ms: flanger and comb tones; 7-25 ms: chorus; more: doubling.";
                case 3: return "Number of delay voices, spread evenly in LFO phase.";
                case 4: return "Output fed back into the delay. Strong comb resonance (flanger); negative values "
                               "give a hollow, odd-harmonic comb.";
                default: return "How far apart the voices' LFO phases are (0 = all together, 1 = evenly spread).";
            }
        case kc::kFxFilter:
            switch (k) {
                case 0: return "Low-pass, band-pass, high-pass, notch or peak (bell).";
                case 1: return "Corner / centre frequency.";
                case 2: return "Resonance: Q from 0.5 to 20. High values ring at the cutoff.";
                default: return "Boost or cut of the Peak type.";
            }
        case kc::kFxSpectral:
            switch (k) {
                case 0: return "Window length. Longer: finer frequency detail, smoother; shorter: tighter in time. "
                               "Also the latency (256 = 5.3 ms, 2048 = 43 ms at 48 kHz).";
                case 1: return "How many beats the painted map takes to play through (at the host tempo). 0 holds "
                               "the map at Map position (then modulate Map position yourself).";
                case 2: return "Where in the map to start (or, with Map length 0, which column is used).";
                case 3: return "How much of the map's gain is applied (0 = none, 1 = as painted).";
                case 4: return "Freeze: holds the spectrum. At 1 the input is ignored and the frozen spectrum plays "
                               "on with fresh phases (an endless sustain); between 0 and 1, a blend.";
                case 5: return "Each band's level follows its past (a slow average): sounds blur into a wash.";
                case 6: return "Swaps bands with random other bands (changing each window): glassy, broken.";
                case 7: return "Moves every band up or down in pitch (phase-vocoder frequency scaling).";
                default: return "Imprints the sidechain's spectral envelope on the sound (cross synthesis, like a "
                                "vocoder). Needs a sidechain.";
            }
        case kc::kFxMorph:
            switch (k) {
                case 0: return "Which frame (or blend of two neighbours) is heard. Only filled frames count.";
                case 1: return "Level of the morph output.";
                default: return "How quickly Position follows changes (smooths jumps and stepped modulation).";
            }
        case kc::kFxHarmonic:
            switch (k) {
                case 0: return "Gain before the polynomials. At the level a capture was made (set automatically), "
                               "the model matches the device; above it the input is clipped at full scale.";
                case 1: return "Level of the linear part (T1).";
                case 2: return "Level of the 2nd-order part (T2: octave, even harmonic).";
                case 3: return "Level of the 3rd-order part (T3: octave and a fifth).";
                case 4: return "Level of the 4th-order part (T4: two octaves).";
                case 5: return "First frame used: orders 1..4 use frames First..First+3.";
                default: return "Level after the stage.";
            }
        case kc::kFxKernel:
            switch (k) {
                case 0: return "Gain before the kernel. Second order: double the drive, four times the output.";
                case 1: return "Samples between kernel taps: the kernel spans size x spacing samples "
                               "(4 x 16 taps = 1.3 ms at 48 kHz). Larger spacing reaches lower frequencies.";
                case 2: return "How many eigen-terms are used (strongest first). Fewer is cheaper and smoother.";
                default: return "Level after the stage.";
            }
        case kc::kFxTalkbox:
            switch (k) {
                case 0: return "Overdrive before the mouth: a richer sound gives it more to shape.";
                case 1: return "Where between the mouth shapes: ah, eh, ee, oh, oo. Move it with an envelope, LFO or macro.";
                case 2: return "How sharp the resonances are: broad and natural, or narrow and vocal.";
                case 3: return "Moves the whole mouth up (small) or down (large).";
                case 4: return "0: the mouth shapes above. 1: the sidechain (a mic, for example) shapes the sound instead.";
                default: return "Level after the talkbox.";
            }
        case kc::kFxEcho:
            switch (k) {
                case 0: return "Time between the repeats.";
                case 1: return "How much of each repeat comes back again: 0 = one echo, high = a long trail.";
                case 2: return "Loudness of the echoes. Your own sound stays as it is.";
                case 3: return "Darkens the echoes, a little more with every repeat, like an analogue delay.";
                case 4: return "Takes low end out of the echoes so they do not get muddy.";
                case 5: return "On: the time is a note length at the song's tempo. Off: it is set in ms.";
                default: return "Note length of one echo, when Sync is on.";
            }
        case kc::kFxFeedback:
            switch (k) {
                case 0: return "Gain around the loop: the rack's output is fed back into its input. Under 1 the "
                               "repeats die away; above 1 the loop grows until its drive holds it back "
                               "(self-oscillation: loud, keep the output down).";
                case 1: return "Time around the loop.";
                case 2: return "Low-pass in the loop: every pass is darker, like air absorption.";
                case 3: return "Soft saturation in the loop. Keeps a loop above 1 bounded; adds grit to each pass.";
                default: return "High-pass in the loop: keeps rumble from building up.";
            }
        default: return "";
    }
}

const char* lfo_shape_names[] = {"Sine", "Triangle", "Saw up", "Saw down", "Square", "Random steps", "Drift"};
const char* env_source_names[] = {"Input", "Sidechain", "Output"};
const char* mod_source_names[] = {"-", "LFO 1", "LFO 2", "Env 1", "Env 2", "Macro 1", "Macro 2", "Macro 3", "Macro 4", "Steps"};

// Stage k of its type (which curve / map it uses).
int ordinal(const kc::FxSettings& s, int idx) {
    int k = 0;
    for (int i = 0; i < idx; ++i)
        if (s.slot[i].type == s.slot[idx].type) ++k;
    return k;
}

std::string doc_path(const char* name) {
    namespace fs = std::filesystem;
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (!home || !*home) return name;
    std::error_code ec;
    fs::path d = fs::path(home) / "Documents";
    if (!fs::is_directory(d, ec)) d = fs::path(home);
    return (d / name).string();
}

void frame_thumb(const FxFrame* f, ImVec2 size, ImU32 c) {
    if (f && !f->h.empty()) envelope_plot(f->h.data(), (int)f->h.size(), size, c);
    else envelope_plot(nullptr, 0, size, c, "empty");
}

}  // namespace

// ---------------------------------------------------------------- window
void Painter::draw_rack_window() {
    ImGui::SetNextWindowSize(ImVec2(1000.0f, 780.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Effects", &show_rack_window)) {
        ImGui::End();
        return;
    }
    kc::FxSettings& s = m_.fx.s;
    // Header: presets, latency.
    {
        ImGui::SetNextItemWidth(230.0f);
        if (ImGui::BeginCombo("##rackpreset", "Ready-made boards", ImGuiComboFlags_HeightLargest)) {
            for (int k = 0; k < fx_rack_preset_count(); ++k) {
                if (ImGui::Selectable(fx_rack_preset_name(k))) {
                    m_.push_undo_all();
                    fx_rack_preset(k, m_.fx);
                    board_.select(0);
                    message = std::string("Board: ") + fx_rack_preset_name(k) + " (Undo goes back)";
                    m_.touch();
                }
                tip("%s", fx_rack_preset_info(k));
            }
            ImGui::EndCombo();
        }
        tip("Pedalboards to start from. Loading one replaces the pedals and cables; your reverb stays.");
        ImGui::SameLine();
        const int lat = fx_latency(s);
        ImGui::AlignTextToFramePadding();
        if (lat > 0)
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kWarn), "Latency %d samples (%.1f ms)", lat,
                               1000.0f * lat / std::max(1.0f, m_.fs));
        else
            ImGui::TextDisabled("No added latency");
        tip("Spectral stages delay the sound by their FFT size. The plug-in tells the host, which lines "
            "everything up (plug-in delay compensation), but for live playing keep spectral stages small "
            "or out. Every other stage adds none.");
        ImGui::SameLine(0.0f, 24.0f);
        bool basic = !board_.advanced;
        if (ImGui::Checkbox("Basics only", &basic)) board_.advanced = !basic;
        tip("Leaves out the pages and pedals that a simple board does not need. Nothing is switched off.");

    }
    draw_scenes();
    // One undo step per click or drag that changes the board.
    const kc::FxSettings before = s;
    const unsigned undo_rev = m_.revision();
    if (!ImGui::IsMouseDown(0)) rack_gesture_ = false;
    if (ImGui::BeginTabBar("racktabs")) {
        if (ImGui::BeginTabItem("Pedalboard")) {
            draw_rack_chain();
            ImGui::EndTabItem();
        }
        // Tabs of stages that are on the board, or all of them with "All tools".
        auto has = [&](int type) {
            for (int i = 0; i < s.n; ++i)
                if (s.slot[i].type == type) return true;
            return board_.advanced;
        };
        const bool banks = has(kc::kFxMorph) || has(kc::kFxHarmonic);
        if (board_.advanced && ImGui::BeginTabItem("Modulation list")) {
            draw_rack_mod();
            ImGui::EndTabItem();
        }
        if (banks && ImGui::BeginTabItem("Morph sounds")) {
            draw_rack_frames();
            ImGui::EndTabItem();
        }
        if (has(kc::kFxHarmonic) && ImGui::BeginTabItem("Copy a pedal")) {
            draw_rack_capture();
            ImGui::EndTabItem();
        }
        if (has(kc::kFxKernel) && ImGui::BeginTabItem("Grit shape")) {
            draw_rack_kernel();
            ImGui::EndTabItem();
        }
        if ((board_.advanced || m_.prm.artefacts_on()) && ImGui::BeginTabItem("Glitches")) {
            draw_artefacts();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (!rack_gesture_ && m_.revision() == undo_rev && std::memcmp(&before, &s, sizeof s) != 0) {
        const kc::FxSettings now = s;
        s = before;
        m_.push_undo_all();
        s = now;
        rack_gesture_ = true;
    }
    ImGui::End();
}

// ---------------------------------------------------------------- chain
void Painter::draw_rack_chain() {
    kc::FxSettings& s = m_.fx.s;
    if (!board_.stage_help) {
        board_.stage_help = [](int t) { return type_help(t); };
        board_.param_help = [](int t, int k) { return param_help(t, k); };
        board_.meter = [this](int src) { return rack_ && rack_->ready() ? rack_->mod_value(src) : 0.0f; };
        board_.reverb_name = [this] { return sound_name(m_); };
    }
    const float all = ImGui::GetContentRegionAvail().y;
    const float details = std::clamp(all - 430.0f, std::min(0.35f * all, 190.0f), 260.0f);
    ImGui::BeginChild("board", ImVec2(0, all - details - ImGui::GetStyle().ItemSpacing.y), ImGuiChildFlags_None);
    board_.draw(m_.fx, message);
    ImGui::EndChild();
    ImGui::BeginChild("stageedit", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const int sel = board_.selected();
    if (sel == kc::kFxSlots) {
        section("FEEDBACK LOOP");
        hint("Sends the output back to the input: the sound repeats and builds on itself. Above 1 it plays on its own.");
        draw_rack_params(s.feedback, kc::kFxSlots);
    } else if (sel >= 0 && sel < s.n) {
        draw_rack_stage(sel);
    } else if (sel <= -3) {
        draw_mod_source(-2 - sel);
    } else {
        hint("Click a pedal to see all its knobs here.");
    }
    ImGui::EndChild();
}

void Painter::draw_rack_params(kc::FxSlot& sl, int slot_index) {
    const kc::FxParamInfo* P = kc::fx_params(sl.type);
    const int np = kc::fx_param_count(sl.type);
    ImGui::PushID(slot_index);
    if (slot_index < kc::kFxSlots) {
        float mix = sl.mix * 100.0f;
        KnobOpt o;
        o.def = 100.0f;
        if (knob("Mix", &mix, 0.0f, 100.0f, "%.0f %%", o)) sl.mix = mix / 100.0f;
        tip("How much of this stage you hear: 0 %% = the stage's input passes unchanged, 100 %% = only the "
            "stage's output. In between, a parallel blend (latency-matched for spectral stages).");
        ImGui::SameLine();
    }
    int col = slot_index < kc::kFxSlots ? 1 : 0;
    for (int k = 0; k < np; ++k) {
        const kc::FxParamInfo& pi = P[k];
        ImGui::PushID(k);
        if (pi.scale == 4) {
            // A choice: a combo in its own cell.
            ImGui::BeginGroup();
            ImGui::TextUnformatted(pi.name);
            int v = (int)fx_get(sl, k);
            char items[256];
            std::snprintf(items, sizeof items, "%s", pi.choices);
            std::vector<const char*> names;
            for (char* t = std::strtok(items, "|"); t; t = std::strtok(nullptr, "|")) names.push_back(t);
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::Combo("##c", &v, names.data(), (int)names.size())) fx_set(sl, k, (float)v);
            ImGui::EndGroup();
        } else if (pi.scale == 3) {
            bool on = fx_get(sl, k) >= 0.5f;
            ImGui::BeginGroup();
            ImGui::TextUnformatted(pi.name);
            if (toggle_button(on ? "On" : "Off", &on)) fx_set(sl, k, on ? pi.hi : pi.lo);
            ImGui::EndGroup();
        } else {
            float v = fx_get(sl, k);
            KnobOpt o;
            o.log = pi.scale == 1;
            o.integer = pi.scale == 2;
            o.def = pi.def;
            o.bipolar = pi.lo < 0.0f && pi.hi > 0.0f;
            char fmt[32];
            if (pi.scale == 2) std::snprintf(fmt, sizeof fmt, "%%d %s", pi.unit);
            else if (std::fabs(pi.hi) >= 100.0f) std::snprintf(fmt, sizeof fmt, "%%.0f %s", pi.unit);
            else std::snprintf(fmt, sizeof fmt, "%%.2f %s", pi.unit);
            if (knob(pi.name, &v, pi.lo, pi.hi, fmt, o)) fx_set(sl, k, v);
        }
        tip("%s", param_help(sl.type, k));
        ImGui::PopID();
        if (++col % 6 != 0 && k + 1 < np) ImGui::SameLine();
    }
    ImGui::PopID();
}

void Painter::draw_rack_stage(int i) {
    kc::FxSettings& s = m_.fx.s;
    kc::FxSlot& sl = s.slot[i];
    char title[64];
    std::snprintf(title, sizeof title, "%s", kc::fx_type_name(sl.type));
    section(title);
    hint(type_help(sl.type));
    ImGui::TextDisabled("Under the hood: %s", tech_name(sl.type));
    draw_rack_params(sl, i);
    const int k = ordinal(s, i);
    switch (sl.type) {
        case kc::kFxResponse:
            hint("Its sound is set on the Home and Edit sound pages.");
            break;
        case kc::kFxShaper:
            if (k < 3) {
                section("CURVE");
                draw_curve_editor(s.curve[k]);
            }
            break;
        case kc::kFxSpectral:
            if (k < 2) {
                section("GAIN MAP  (time across, pitch up)");
                draw_map_editor(s.map[k]);
            }
            break;
        case kc::kFxMorph:
        case kc::kFxHarmonic: {
            section("SOUNDS IN USE");
            const int first = sl.type == kc::kFxHarmonic ? (int)fx_get(sl, 5) - 1 : 0;
            const int count = sl.type == kc::kFxHarmonic ? kc::kFxHarmonics : kc::kFxFrames;
            for (int f = first; f < first + count && f < kc::kFxFrames; ++f) {
                ImGui::BeginGroup();
                const FxFrame* fr = m_.fx.frame[f].get();
                if (sl.type == kc::kFxHarmonic) ImGui::Text("Harmonic %d: sound %d", f - first + 1, f + 1);
                else ImGui::Text("Sound %d", f + 1);
                frame_thumb(fr, ImVec2(120.0f, 36.0f), col::kAccent);
                ImGui::EndGroup();
                tip("%s", fr ? fr->name.c_str() : "Empty. Fill it on the Morph sounds or Copy a pedal tab.");
                if ((f - first + 1) % 4 != 0) ImGui::SameLine();
            }
            ImGui::NewLine();
            hint(sl.type == kc::kFxMorph ? "Empty places are skipped. Fill them on the Morph sounds tab."
                                         : "Empty places add plain harmonics. "
                                           "The Copy a pedal tab fills them from a real device.");
            break;
        }
        case kc::kFxKernel: {
            if (s.kernel_n == 0) hint("No shape yet: make one on the Grit shape tab.");
            else ImGui::TextDisabled("Shape %d x %d, %d terms. Edit it on the Grit shape tab.", s.kernel_n, s.kernel_n,
                                     s.kernel_rank);
            break;
        }
        default: break;
    }
}

// ---------------------------------------------------------------- curve editor
bool Painter::draw_curve_editor(float* c) {
    const int N = kc::kFxCurveN;
    bool changed = false;
    ImGui::SetNextItemWidth(170.0f);
    if (ImGui::BeginCombo("##curvepreset", fx_curve_preset_name(curve_preset_))) {
        for (int k = 0; k < fx_curve_preset_count(); ++k) {
            if (ImGui::Selectable(fx_curve_preset_name(k), curve_preset_ == k)) {
                curve_preset_ = k;
                fx_curve_preset(k, c);
                changed = true;
            }
            tip("%s", fx_curve_preset_info(k));
        }
        ImGui::EndCombo();
    }
    tip("Start from a shape, then draw on it.");
    ImGui::SameLine();
    if (ImGui::Button("Smooth")) {
        float t[kc::kFxCurveN];
        for (int i = 0; i < N; ++i) t[i] = 0.25f * c[std::max(0, i - 1)] + 0.5f * c[i] + 0.25f * c[std::min(N - 1, i + 1)];
        std::copy(t, t + N, c);
        changed = true;
    }
    tip("Rounds the curve's corners (fewer high harmonics).");
    ImGui::SameLine();
    if (ImGui::Button("Make odd")) {
        for (int i = 0; i < N / 2; ++i) {
            const float v = 0.5f * (c[N - 1 - i] - c[i]);
            c[N - 1 - i] = v;
            c[i] = -v;
        }
        c[N / 2] = 0.0f;
        changed = true;
    }
    tip("Mirror the curve through the centre (y(-x) = -y(x)): only odd harmonics, no DC.");
    ImGui::SameLine();
    hint("Drag to draw. x: input, y: output.");
    const float side = std::min(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##curve", ImVec2(side, side));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + side, p0.y + side);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 20, 24, 255), 4.0f);
    dl->AddLine(ImVec2(p0.x, p0.y + side / 2), ImVec2(p1.x, p0.y + side / 2), IM_COL32(255, 255, 255, 30));
    dl->AddLine(ImVec2(p0.x + side / 2, p0.y), ImVec2(p0.x + side / 2, p1.y), IM_COL32(255, 255, 255, 30));
    dl->AddLine(ImVec2(p0.x, p0.y + side), ImVec2(p0.x + side, p0.y), IM_COL32(255, 255, 255, 22));
    auto to_scr = [&](float x, float y) {
        return ImVec2(p0.x + (x + 1.0f) * 0.5f * side, p0.y + (1.0f - (std::clamp(y, -1.5f, 1.5f) + 1.0f) * 0.5f) * side);
    };
    for (int i = 1; i < N; ++i) {
        const float x0 = -1.0f + 2.0f * (i - 1) / (N - 1), x1 = -1.0f + 2.0f * i / (N - 1);
        dl->AddLine(to_scr(x0, c[i - 1]), to_scr(x1, c[i]), col::kAccent, 2.0f);
    }
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const float x = std::clamp((m.x - p0.x) / side * 2.0f - 1.0f, -1.0f, 1.0f);
        const float y = std::clamp(1.0f - (m.y - p0.y) / side * 2.0f, -1.0f, 1.0f);
        if (curve_last_x_ < -1.5f) curve_last_x_ = x, curve_last_y_ = y;
        const int i0 = (int)std::lround((std::min(x, curve_last_x_) + 1.0f) * 0.5f * (N - 1));
        const int i1 = (int)std::lround((std::max(x, curve_last_x_) + 1.0f) * 0.5f * (N - 1));
        for (int i = i0; i <= i1; ++i) {
            const float xi = -1.0f + 2.0f * i / (N - 1);
            const float t = std::fabs(x - curve_last_x_) < 1e-6f ? 1.0f : (xi - curve_last_x_) / (x - curve_last_x_);
            c[i] = curve_last_y_ + std::clamp(t, 0.0f, 1.0f) * (y - curve_last_y_);
        }
        curve_last_x_ = x;
        curve_last_y_ = y;
        changed = true;
    } else {
        curve_last_x_ = -2.0f;
    }
    return changed;
}

// ---------------------------------------------------------------- spectral map
bool Painter::draw_map_editor(float* map) {
    const int T = kc::kFxMapT, F = kc::kFxMapF;
    bool changed = false;
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Brush", &map_brush_db_, -60.0f, 12.0f, "%.0f dB");
    tip("Gain the left mouse button paints (right button paints 0 dB, i.e. unchanged).");
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        std::fill(map, map + T * F, 0.0f);
        changed = true;
    }
    tip("Every cell back to 0 dB (the map does nothing).");
    ImGui::SameLine();
    if (ImGui::Button("Random")) {
        unsigned r = 0x1234567u ^ (unsigned)ImGui::GetFrameCount();
        for (int i = 0; i < T * F; ++i) {
            r = r * 1664525u + 1013904223u;
            map[i] = (r >> 28) < 6 ? 0.0f : -60.0f;
        }
        changed = true;
    }
    tip("A random pattern of open (0 dB) and closed (-60 dB) cells: a spectral sequencer.");
    ImGui::SameLine();
    if (ImGui::Button("From canvas")) {
        // The canvas picture: brightness becomes gain, the canvas's x is time.
        std::vector<float> re, im;
        composite(m_.cv, m_.prm, re, im);
        std::vector<float> mag((size_t)NX * NY);
        recon_.reconstruct(kc::KGrid{NX, NY, re.data(), im.data()}, mag.data());
        float pk = 1e-20f;
        for (float v : mag) pk = std::max(pk, v);
        for (int t = 0; t < T; ++t)
            for (int b = 0; b < F; ++b) {
                double sum = 0.0;
                const int x0 = t * NX / T, x1 = (t + 1) * NX / T, y0 = (F - 1 - b) * NY / F, y1 = (F - b) * NY / F;
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x) sum += mag[(size_t)y * NX + x];
                const float v = (float)(sum / ((x1 - x0) * (y1 - y0))) / pk;
                map[t * F + b] = std::clamp(20.0f * std::log10(std::max(v, 1e-3f)), -60.0f, 0.0f);
            }
        changed = true;
    }
    tip("Uses the canvas picture (the decoded image) as the map: bright parts pass, dark parts are cut. "
        "Paint a picture, hear it as a moving filter.");
    ImGui::SameLine();
    if (ImGui::Button("Invert")) {
        for (int i = 0; i < T * F; ++i) map[i] = std::clamp(-60.0f - map[i], -60.0f, 0.0f);
        changed = true;
    }
    tip("Open cells close and closed cells open.");
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = std::max(200.0f, avail.x), h = std::max(120.0f, std::min(avail.y - 4.0f, 260.0f));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##map", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cw = w / T, ch = h / F;
    for (int t = 0; t < T; ++t)
        for (int b = 0; b < F; ++b) {
            const float v = map[t * F + b];
            const float a = std::clamp((v + 60.0f) / 72.0f, 0.0f, 1.0f);
            const ImU32 c = v > 0.0f ? IM_COL32(255, (int)(160 + 60 * a), 64, 255)
                                     : IM_COL32((int)(20 + 36 * a), (int)(22 + 187 * a), (int)(26 + 198 * a), 255);
            const ImVec2 a0(p0.x + t * cw, p0.y + (F - 1 - b) * ch);
            dl->AddRectFilled(a0, ImVec2(a0.x + cw - 1.0f, a0.y + ch - 1.0f), c);
        }
    for (int t = 0; t <= T; t += 8) dl->AddLine(ImVec2(p0.x + t * cw, p0.y), ImVec2(p0.x + t * cw, p0.y + h), IM_COL32(255, 255, 255, 50));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const int t = std::clamp((int)((m.x - p0.x) / cw), 0, T - 1);
        const int b = std::clamp(F - 1 - (int)((m.y - p0.y) / ch), 0, F - 1);
        const float f = 40.0f * std::pow(2.0f, 9.0f * (b + 0.5f) / F);
        ImGui::SetTooltip("step %d of %d, ~%.0f Hz: %.0f dB", t + 1, T, f, map[t * F + b]);
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsItemActive()) {
            map[t * F + b] = map_brush_db_;
            changed = true;
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Right) && ImGui::IsItemHovered()) {
            map[t * F + b] = 0.0f;
            changed = true;
        }
    }
    return changed;
}

// ---------------------------------------------------------------- modulation
void Painter::draw_mod_source(int src) {
    kc::FxSettings& s = m_.fx.s;
    if (src == kc::kModSteps) {
        draw_steps();
        return;
    }
    if (src >= kc::kModMacro1) {
        section("MACRO");
        KnobOpt o;
        o.def = 0.0f;
        knob("Value", &s.macro[std::min(src - kc::kModMacro1, kc::kFxMacros - 1)], 0.0f, 1.0f, "%.2f", o);
        tip("A knob of your own. Plug its cable into any knobs, and map it to a MIDI controller.");
        return;
    }
    if (src >= kc::kModEnv1) {
        section("ENVELOPE");
        hint("Follows how loud you play and moves the knobs it is plugged into.");
        kc::FxEnv& e = s.env[std::min(src - kc::kModEnv1, kc::kFxEnvs - 1)];
        ImGui::SetNextItemWidth(140.0f);
        ImGui::Combo("Listens to", &e.source, env_source_names, 3);
        tip("Your input, the sidechain, or the output of the pedalboard.");
        KnobOpt o;
        o.log = true;
        o.def = 5.0f;
        knob("Attack", &e.attack_ms, 0.1f, 500.0f, "%.1f ms", o);
        tip("How fast it rises when you play.");
        ImGui::SameLine();
        o.def = 150.0f;
        knob("Release", &e.release_ms, 1.0f, 5000.0f, "%.0f ms", o);
        tip("How fast it falls back.");
        ImGui::SameLine();
        KnobOpt g;
        g.def = 0.0f;
        knob("Sense", &e.gain_db, -12.0f, 48.0f, "%.0f dB", g);
        tip("Sensitivity. Quiet instruments need more.");
        return;
    }
    section("LFO");
    hint("Moves the knobs it is plugged into, over and over.");
    kc::FxLfo& l = s.lfo[std::clamp(src - (int)kc::kModLfo1, 0, kc::kFxLfos - 1)];
    ImGui::SetNextItemWidth(140.0f);
    ImGui::Combo("Shape", &l.shape, lfo_shape_names, kc::kLfoShapes);
    tip("Smooth waves, steps, or random movement.");
    ImGui::SameLine();
    ImGui::Checkbox("Sync", &l.sync);
    tip("Follow the song's tempo.");
    ImGui::SameLine();
    ImGui::Checkbox("Restart on notes", &l.retrig);
    tip("Every note you play starts the wave again: a clear pick attack, or a MIDI note.");
    KnobOpt o;
    o.log = true;
    o.def = l.sync ? 4.0f : 0.5f;
    if (l.sync) knob("Beats", &l.beats, 0.25f, 64.0f, "%.2f", o);
    else knob("Rate", &l.rate_hz, 0.01f, 20.0f, "%.2f Hz", o);
    tip("%s", l.sync ? "Beats for one round." : "Rounds per second.");
    ImGui::SameLine();
    KnobOpt off;
    off.def = 0.0f;
    knob("Offset", &l.offset, -1.0f, 1.0f, "%+.2f", off);
    tip("Shifts the whole wave. 0: it swings both ways around the knob. +1: only upwards. -1: only downwards.");
}

void Painter::draw_steps() {
    kc::FxSteps& q = m_.fx.s.steps;
    section("STEPS");
    hint("A pattern that moves the knobs it is plugged into, in time with the song. Drag across the bars to draw it.");
    const float now = rack_ && rack_->ready() ? rack_->mod_value(kc::kModSteps) : 0.0f;
    const float h = 84.0f, w = std::min(ImGui::GetContentRegionAvail().x - 250.0f, 480.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##steps", ImVec2(std::max(160.0f, w), h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const float cw = std::max(160.0f, w) / (float)q.n;
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const int i = std::clamp((int)((m.x - p0.x) / cw), 0, q.n - 1);
        q.v[i] = ImGui::IsMouseDown(ImGuiMouseButton_Right) ? 0.0f : std::clamp(1.0f - 2.0f * (m.y - p0.y) / h, -1.0f, 1.0f);
        ImGui::SetTooltip("step %d: %+.2f", i + 1, q.v[i]);
    } else {
        tip("Drag: set a step. Right-click: back to the middle.");
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + cw * (float)q.n, p0.y + h);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 20, 24, 255), 4.0f);
    const float mid = p0.y + 0.5f * h;
    for (int i = 0; i < q.n; ++i) {
        const float x = p0.x + cw * (float)i, y = mid - 0.5f * h * q.v[i];
        dl->AddRectFilled(ImVec2(x + 2.0f, std::min(y, mid) - 1.0f), ImVec2(x + cw - 2.0f, std::max(y, mid) + 1.0f), col::kAccent, 2.0f);
    }
    dl->AddLine(ImVec2(p0.x, mid), ImVec2(p1.x, mid), IM_COL32(255, 255, 255, 40));
    dl->AddLine(ImVec2(p0.x, mid - 0.5f * h * now), ImVec2(p1.x, mid - 0.5f * h * now), IM_COL32(255, 255, 255, 110));
    ImGui::SameLine();
    KnobOpt o;
    o.integer = true;
    o.def = 8.0f;
    float n = (float)q.n;
    if (knob("Steps", &n, 1.0f, (float)kc::kFxSteps, "%d", o)) q.n = std::clamp((int)std::lround(n), 1, kc::kFxSteps);
    tip("How many steps before it starts over.");
    ImGui::SameLine();
    KnobOpt b;
    b.log = true;
    b.def = 0.25f;
    knob("Beats", &q.beats, 1.0f / 16.0f, 8.0f, "%.3g", b);
    tip("Length of one step in beats: 0.25 is a sixteenth note.");
    ImGui::SameLine();
    KnobOpt g;
    g.def = 0.0f;
    knob("Glide", &q.glide, 0.0f, 1.0f, "%.2f", g);
    tip("0: jumps from step to step. 1: slides all the way.");
}

// Scenes, stereo and the limiter, above the board.
void Painter::draw_scenes() {
    kc::FxSettings& s = m_.fx.s;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Scenes");
    tip("Four snapshots of all knobs, lamps and cables. Store one, change the board, store another, then glide between them.");
    int used = 0;
    for (int k = 0; k < kc::kFxScenes; ++k) {
        ImGui::SameLine();
        ImGui::PushID(k);
        kc::FxScene& c = s.scene[k];
        used += c.used;
        char t[16];
        std::snprintf(t, sizeof t, "%d##scene", k + 1);
        if (!c.used) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.55f * ImGui::GetStyle().Alpha);
        if (ImGui::Button(t, ImVec2(30.0f, 0.0f))) {
            if (c.used) {
                m_.push_undo_all();
                go_scene(k);
            } else {
                m_.push_undo_all();
                kc::fx_scene_store(s, c);
                s.scene_pos = kc::fx_scene_position(s.scene, k);
                message = "Stored scene " + std::to_string(k + 1);
            }
        }
        if (!c.used) ImGui::PopStyleVar();
        tip("%s", c.used ? "Go to this scene. Right-click: store the board here, or clear it." : "Empty. Click to store the board as it is now.");
        if (ImGui::BeginPopupContextItem("##scenemenu")) {
            if (ImGui::MenuItem("Store the board here")) {
                m_.push_undo_all();
                kc::fx_scene_store(s, c);
                s.scene_pos = kc::fx_scene_position(s.scene, k);
            }
            if (ImGui::MenuItem("Clear", nullptr, false, c.used)) {
                m_.push_undo_all();
                c = kc::FxScene();
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(used < 2);
    ImGui::SetNextItemWidth(130.0f);
    float pos = s.scene_pos;
    if (ImGui::SliderFloat("##scenepos", &pos, 0.0f, 1.0f, "blend %.2f")) {
        scene_glide_.stop();
        kc::fx_auto_set(s, kc::kAutoScene, pos);
    }
    ImGui::EndDisabled();
    tip("Blends through the stored scenes in order. Your DAW can automate it (Scene), and a pedal can move it (MIDI: Rack > Scene knob).");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::DragFloat("##sceneglide", &m_.fx.scene_glide_s, 0.01f, 0.0f, 10.0f, "%.1f s", ImGuiSliderFlags_AlwaysClamp);
    tip("How long the scene buttons take to get there.");
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::Checkbox("Stereo", &m_.fx.stereo);
    tip("Left and right each get their own reverb and pedals. Costs about twice the CPU. Instant live mode and mono "
        "outputs always play in mono.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_.fx.stereo);
    ImGui::SetNextItemWidth(110.0f);
    float wd = 100.0f * s.width;
    if (ImGui::SliderFloat("##width", &wd, 0.0f, 100.0f, "width %.0f%%")) s.width = std::clamp(wd / 100.0f, 0.0f, 1.0f);
    ImGui::EndDisabled();
    tip("Spreads the reverb and chorus to the sides, also for a mono guitar. 0: the sides differ only as your input does.");
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::Checkbox("Limiter", &m_.fx.limiter);
    tip("Holds the output at 0 dB, so runaway feedback cannot get dangerously loud. Below that it changes nothing.");
}

void Painter::draw_rack_mod() {
    kc::FxSettings& s = m_.fx.s;
    auto meter_of = [&](int src) { return rack_ && rack_->ready() ? rack_->mod_value(src) : 0.0f; };
    ImGui::BeginChild("modsrc", ImVec2(0, knob_cell_height() * 2.0f + 90.0f), ImGuiChildFlags_None);
    for (int k = 0; k < kc::kFxLfos; ++k) {
        ImGui::PushID(k);
        ImGui::BeginGroup();
        char t[16];
        std::snprintf(t, sizeof t, "LFO %d", k + 1);
        section(t);
        kc::FxLfo& l = s.lfo[k];
        ImGui::SetNextItemWidth(110.0f);
        ImGui::Combo("##shape", &l.shape, lfo_shape_names, kc::kLfoShapes);
        tip("Wave shape. Random steps: a new random value each cycle (sample and hold). Drift: a smooth "
            "random wander.");
        ImGui::SameLine();
        ImGui::Checkbox("Sync", &l.sync);
        tip("Follow the tempo (the host's, or the canvas tempo): one cycle every Beats.");
        ImGui::SameLine();
        ImGui::Checkbox("Restart", &l.retrig);
        tip("Every note (a clear attack, or a MIDI note) starts the wave again.");
        KnobOpt o;
        o.log = true;
        if (l.sync) {
            o.def = 4.0f;
            knob("Beats", &l.beats, 0.25f, 64.0f, "%.2f", o);
            tip("Beats per cycle.");
        } else {
            o.def = 0.5f;
            knob("Rate", &l.rate_hz, 0.01f, 20.0f, "%.2f Hz", o);
            tip("Cycles per second.");
        }
        ImGui::SameLine();
        KnobOpt off;
        off.def = 0.0f;
        knob("Offset", &l.offset, -1.0f, 1.0f, "%+.2f", off);
        tip("Added to the wave: 0 swings -1..1, +1 swings 0..2 (only upwards), -1 swings -2..0.");
        ImGui::SameLine();
        meter("##m", 0.5f + 0.5f * meter_of(kc::kModLfo1 + k), ImVec2(8.0f, knob_cell_height() - 8.0f));
        tip("The LFO's value now.");
        ImGui::EndGroup();
        ImGui::PopID();
        ImGui::SameLine(0.0f, 18.0f);
    }
    for (int k = 0; k < kc::kFxEnvs; ++k) {
        ImGui::PushID(10 + k);
        ImGui::BeginGroup();
        char t[16];
        std::snprintf(t, sizeof t, "ENVELOPE %d", k + 1);
        section(t);
        kc::FxEnv& e = s.env[k];
        ImGui::SetNextItemWidth(110.0f);
        ImGui::Combo("##src", &e.source, env_source_names, 3);
        tip("What the envelope follows: your input, the sidechain, or the rack's own output (a "
            "self-regulating loop: e.g. louder output closes a filter).");
        KnobOpt o;
        o.log = true;
        o.def = 5.0f;
        knob("Attack", &e.attack_ms, 0.1f, 500.0f, "%.1f ms", o);
        tip("How fast the envelope rises.");
        ImGui::SameLine();
        o.def = 150.0f;
        knob("Release", &e.release_ms, 1.0f, 5000.0f, "%.0f ms", o);
        tip("How fast it falls back.");
        ImGui::SameLine();
        KnobOpt g;
        g.def = 0.0f;
        knob("Sense", &e.gain_db, -12.0f, 48.0f, "%.0f dB", g);
        tip("Sensitivity: the envelope reaches 1 at -Sense dBFS. Quiet sources need more.");
        ImGui::SameLine();
        meter("##m", meter_of(kc::kModEnv1 + k), ImVec2(8.0f, knob_cell_height() - 8.0f));
        tip("The envelope's value now.");
        ImGui::EndGroup();
        ImGui::PopID();
        ImGui::SameLine(0.0f, 18.0f);
    }
    ImGui::NewLine();
    section("MACROS");
    for (int k = 0; k < kc::kFxMacros; ++k) {
        ImGui::PushID(20 + k);
        char t[16];
        std::snprintf(t, sizeof t, "Macro %d", k + 1);
        KnobOpt o;
        o.def = 0.0f;
        knob(t, &s.macro[k], 0.0f, 1.0f, "%.2f", o);
        tip("A knob of your own: route it below to any number of parameters, and map it to a MIDI "
            "controller (MIDI window: Rack > Macro).");
        ImGui::PopID();
        ImGui::SameLine();
    }
    ImGui::NewLine();
    ImGui::EndChild();
    section("ROUTING  (source -> stage parameter)");
    hint("Each row adds source x Amount + Offset to a parameter, as a share of the knob's travel. From and To are "
         "the same thing in the knob's own units: where it goes at the source's lowest and highest. Rows add up.");
    if (ImGui::BeginTable("mods", 9, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Source", 0, 100.0f);
        ImGui::TableSetupColumn("Stage", 0, 130.0f);
        ImGui::TableSetupColumn("Parameter", 0, 130.0f);
        ImGui::TableSetupColumn("Amount", 0, 80.0f);
        ImGui::TableSetupColumn("Offset", 0, 80.0f);
        ImGui::TableSetupColumn("From", 0, 105.0f);
        ImGui::TableSetupColumn("To", 0, 105.0f);
        ImGui::TableSetupColumn("Smooth", 0, 70.0f);
        ImGui::TableSetupColumn("Now", 0, 50.0f);
        ImGui::TableHeadersRow();
        for (int r = 0; r < kc::kFxModSlots; ++r) {
            kc::FxMod& m = s.mod[r];
            ImGui::PushID(100 + r);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo("##src", &m.src, mod_source_names, kc::kModSources);
            ImGui::TableNextColumn();
            char cur[48];
            if (m.slot == kc::kFxSlots) std::snprintf(cur, sizeof cur, "Feedback loop");
            else if (m.slot < s.n) std::snprintf(cur, sizeof cur, "%d %s", m.slot + 1, kc::fx_type_name(s.slot[m.slot].type));
            else std::snprintf(cur, sizeof cur, "(empty slot %d)", m.slot + 1);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##slot", cur)) {
                for (int i = 0; i < s.n; ++i) {
                    char t[48];
                    std::snprintf(t, sizeof t, "%d %s", i + 1, kc::fx_type_name(s.slot[i].type));
                    if (ImGui::Selectable(t, m.slot == i)) m.slot = i;
                }
                if (ImGui::Selectable("Feedback loop", m.slot == kc::kFxSlots)) m.slot = kc::kFxSlots;
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            const int type = m.slot == kc::kFxSlots ? (int)kc::kFxFeedback : (m.slot < s.n ? s.slot[m.slot].type : 0);
            const kc::FxParamInfo* P = kc::fx_params(type);
            const int np = kc::fx_param_count(type);
            const char* pn = m.param < 0 ? "Mix" : (P && m.param < np ? P[m.param].name : "-");
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##par", pn)) {
                if (m.slot < kc::kFxSlots && ImGui::Selectable("Mix", m.param == -1)) m.param = -1;
                for (int k = 0; k < np; ++k)
                    if (ImGui::Selectable(P[k].name, m.param == k)) m.param = k;
                ImGui::EndCombo();
            }
            if (P && m.param >= 0 && m.param < np) tip("%s", param_help(type, m.param));
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##amt", &m.amount, 0.002f, -1.0f, 1.0f, "%+.3f", ImGuiSliderFlags_AlwaysClamp);
            tip("How far the source moves the parameter, as a share of its whole range. Negative: the other way. "
                "Ctrl+click to type a value.");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##off", &m.offset, 0.002f, -1.0f, 1.0f, "%+.3f", ImGuiSliderFlags_AlwaysClamp);
            tip("Shifts this row's range by a fixed share of the knob's travel.");
            for (int end = 0; end < 2; ++end) {
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                if (m.src != kc::kModNone && (m.slot < s.n || m.slot == kc::kFxSlots))
                    mod_range_field(end ? "##to" : "##from", s, m, end);
                else ImGui::TextDisabled("-");
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##smooth", &m.smooth_ms, 1.0f, 0.0f, 2000.0f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
            tip("Slows this cable's movement down: steps become slides, a nervous envelope calms down.");
            ImGui::TableNextColumn();
            if (m.src != kc::kModNone) ImGui::Text("%+.2f", meter_of(m.src) * m.amount + m.offset);
            else ImGui::TextDisabled("off");
            tip("What this row adds now (source x amount + offset).");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ---------------------------------------------------------------- frames
bool Painter::rack_drop(const std::string& path) {
    const int target = pending_drop_;
    pending_drop_ = 0;
    if (target == 0 || !is_audio_file(path)) return false;
    AudioClip a;
    bool truncated = false;
    std::string err;
    if (!load_audio_clip(path, a, &truncated, err)) {
        message = err;
        return true;
    }
    if (target == 100) {
        const CaptureResult r = fx_capture_analyze(sweep_, a.s.data(), (int)a.s.size(), a.fs, cap_align_);
        cap_msg_ = r.message;
        if (r.ok) {
            fx_capture_apply(r, cap_first_, m_.fx, a.name);
            board_.select(0);
            for (int i = 0; i < m_.fx.s.n; ++i)
                if (m_.fx.s.slot[i].type == kc::kFxHarmonic) board_.select(i);
        }
        message = cap_msg_;
        return true;
    }
    if (target >= 1 && target <= kc::kFxFrames) {
        m_.fx.frame[target - 1] = fx_make_frame(a.s.data(), (int)a.s.size(), a.fs, a.name);
        message = "Frame " + std::to_string(target) + ": " + a.name;
    }
    return true;
}

void Painter::draw_rack_frames() {
    FxState& f = m_.fx;
    hint("Eight responses for the Morph stage (all eight) and the Harmonic stage (four of them, from its "
         "First frame). Fill them from the canvas, from the response playing now, or from audio files.");
    ImGui::Checkbox("Fast frame changes", &f.fast_frames);
    tip("How quickly a new or changed frame is fully heard while playing (its start is heard at once "
        "either way).\n\nOff: efficient. Morph and Harmonic use about a third of the CPU; the end of a "
        "changed frame follows within 0.1 to 0.2 s.\nOn: within about 0.03 s, at more CPU.\n\nMoving the "
        "Morph position is immediate in both. Switching restarts the audio briefly. Saved with the project.");
    if (rack_ && rack_->ready() && rack_->fast_frames() != f.fast_frames) {
        ImGui::SameLine();
        ImGui::TextDisabled("applies when the audio restarts");
    }
    section("FILL FROM THE CANVAS");
    ImGui::SetNextItemWidth(180.0f);
    static const char* modes[kFxStripModes];
    for (int k = 0; k < kFxStripModes; ++k) modes[k] = fx_strip_mode_name(k);
    ImGui::Combo("##strip", &strip_mode_, modes, kFxStripModes);
    tip("How eight frames are cut from one canvas:\n\nGrowing circle: frame 1 keeps only the centre of "
        "k-space (blurred, dark), frame 8 all of it: a morph from smooth to detailed.\nRow bands / Column "
        "bands: eight slices of the canvas (in the raster mappings, row bands are eight parts of the "
        "response in time; in the spectrogram, eight pitch ranges).\nBackground level: from the painted "
        "layer alone to the full background.\nPhase rotation: the same canvas with its phase turned "
        "0..315 degrees (the same spectrum, different waveforms: a shimmering morph).");
    ImGui::SameLine();
    if (ImGui::Button("Fill all 8 sounds")) {
        fx_frames_from_canvas(m_.cv, m_.prm, m_.fs, m_.host_bpm, strip_mode_, f);
        message = "Frames filled from the canvas";
    }
    tip("Builds eight responses from the canvas now (they do not follow later edits; fill again to update).");
    section("FRAMES");
    for (int k = 0; k < kc::kFxFrames; ++k) {
        ImGui::PushID(k);
        ImGui::BeginGroup();
        const FxFrame* fr = f.frame[k].get();
        ImGui::Text("%d", k + 1);
        ImGui::SameLine();
        if (fr) ImGui::TextDisabled("%.2f s  %s", (float)fr->h.size() / fr->fs, fr->name.substr(0, 22).c_str());
        else ImGui::TextDisabled("empty");
        frame_thumb(fr, ImVec2(200.0f, 34.0f), col::kAccent);
        if (ImGui::SmallButton("Now")) f.frame[k] = fx_frame_from_response(m_.cv, m_.prm, m_.fs, m_.host_bpm);
        tip("Put the response the main window makes now (canvas or audio file) into this frame.");
        ImGui::SameLine();
        if (ImGui::SmallButton("File")) {
            pending_drop_ = k + 1;
            want_open_ = true;
        }
        tip("Choose an audio file for this frame (its first 2 s).");
        ImGui::SameLine();
        if (ImGui::SmallButton("Path")) {
            pending_drop_ = k + 1;
            rack_drop(drop_path_);
        }
        tip("Load the audio file named in the path field below into this frame (for hosts where the file "
            "dialog is not available).");
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) f.frame[k].reset();
        tip("Empty this frame (Morph skips it; Harmonic passes its order unchanged).");
        ImGui::EndGroup();
        ImGui::PopID();
        if (k % 4 != 3) ImGui::SameLine(0.0f, 14.0f);
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##framepath", "path of an audio file (wav, mp3, flac) for 'Load path'", drop_path_,
                             sizeof drop_path_);
}

// ---------------------------------------------------------------- capture
void Painter::draw_rack_capture() {
    if (!sweep_path_[0]) std::snprintf(sweep_path_, sizeof sweep_path_, "%s", doc_path("kc_sweep.wav").c_str());
    hint("Capture any outside effect (a pedal, an amp, another plug-in, a speaker in a room) as an "
         "editable model: its linear response and how it distorts (harmonics 2-4, each with its own "
         "response). 1) Save the sweep. 2) Play it through the effect and record the result from its very "
         "first sample (in a DAW: put the sweep on a track with the effect and bounce / render it). "
         "3) Load the recording here. The model lands in four frames and a Harmonic stage.");
    section("1  THE SWEEP");
    KnobOpt o;
    o.log = true;
    o.def = 20.0f;
    knob("Start", &sweep_.f1, 10.0f, 200.0f, "%.0f Hz", o);
    tip("Lowest frequency of the sweep. The model is only valid above it (and its harmonics above n x Start).");
    ImGui::SameLine();
    o.def = 20000.0f;
    knob("End", &sweep_.f2, 2000.0f, 24000.0f, "%.0f Hz", o);
    tip("Highest frequency (kept under half the sample rate). Keep it near 20 kHz: lower ends add a little "
        "phase error near the top of the band.");
    ImGui::SameLine();
    o.def = 8.0f;
    knob("Length", &sweep_.seconds, 2.0f, 30.0f, "%.1f s", o);
    tip("Longer sweeps: less noise in the result, and longer room for each harmonic's response "
        "(harmonic 2 gets L ln 2, where L = length / ln(End / Start)).");
    ImGui::SameLine();
    float lvl = 20.0f * std::log10(std::max(1e-4f, sweep_.amplitude));
    KnobOpt ol;
    ol.def = -6.0f;
    if (knob("Level", &lvl, -40.0f, 0.0f, "%.0f dBFS", ol)) sweep_.amplitude = std::pow(10.0f, lvl / 20.0f);
    tip("Peak level of the sweep. A distortion's character depends on level: capture at the level you "
        "will play at. The Harmonic stage's Drive is set so this level is full scale for the model.");
    ImGui::SameLine();
    o.log = false;
    o.def = 2.5f;
    knob("Tail", &sweep_.tail_s, 0.5f, 10.0f, "%.1f s", o);
    tip("Silence after the sweep, so the effect's own decay (a reverb tail) is recorded too.");
    ImGui::SetNextItemWidth(-130.0f);
    ImGui::InputText("##sweeppath", sweep_path_, sizeof sweep_path_);
    tip("Where the sweep is saved (32-bit float WAV at the current sample rate).");
    ImGui::SameLine();
    if (ImGui::Button("Save sweep")) {
        std::vector<float> x;
        const int fs = (int)std::lround(m_.fs);
        const int n = fx_sweep(sweep_, fs, x);
        std::string err;
        if (fx_save_wav(sweep_path_, x.data(), n, fs, err)) {
            char b[700];
            std::snprintf(b, sizeof b, "Saved %s (%.1f s at %d Hz)", sweep_path_, (float)n / fs, fs);
            message = b;
        } else {
            message = err;
        }
    }
    tip("Writes the sweep file. Keep these settings until you load the recording.");
    section("2  LOAD THE RECORDING");
    ImGui::Checkbox("Find the start", &cap_align_);
    tip("Off: the recording starts exactly where the sweep file starts (an offline bounce does), and the "
        "effect's own delay is kept. On: start at the strongest peak (for recordings that were not lined up, "
        "e.g. a sweep played out and recorded back through an interface); any pre-delay is lost.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::SliderInt("Into frames", &cap_first_, 1, kc::kFxFrames - kc::kFxHarmonics + 1);
    tip("The four responses go into frames From..From+3 (orders 1-4).");
    ImGui::SameLine();
    if (ImGui::Button("Choose recording...")) {
        pending_drop_ = 100;
        want_open_ = true;
    }
    tip("Pick the recorded file (wav, mp3, flac).");
    ImGui::SameLine();
    if (ImGui::Button("Load path")) {
        pending_drop_ = 100;
        rack_drop(drop_path_);
    }
    tip("Analyse the file named in the path field.");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##recpath", "path of the recording, for 'Load path'", drop_path_, sizeof drop_path_);
    if (!cap_msg_.empty()) {
        section("RESULT");
        ImGui::TextWrapped("%s", cap_msg_.c_str());
        for (int k = 0; k < kc::kFxHarmonics; ++k) {
            const FxFrame* fr = m_.fx.frame[cap_first_ - 1 + k].get();
            ImGui::BeginGroup();
            ImGui::Text("Order %d", k + 1);
            frame_thumb(fr, ImVec2(150.0f, 40.0f), col::kLive);
            ImGui::EndGroup();
            if (k < kc::kFxHarmonics - 1) ImGui::SameLine();
        }
        hint("Now: edit the frames (any of them can be replaced), change the orders' levels and Drive in "
             "the Harmonic stage, or move the stage in the chain.");
    }
}

// ---------------------------------------------------------------- kernel
void Painter::draw_rack_kernel() {
    FxState& f = m_.fx;
    hint("A Volterra kernel: K[i][j] says how strongly the input i taps ago times the input j taps ago adds "
         "to the output. Diagonal entries are squares (rectifier-like, octave-up), off-diagonal entries are "
         "products of different moments (intermodulation with memory). The rack runs it as a sum of "
         "squared filters, so any picture works.");
    section("FROM THE CANVAS PICTURE");
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderInt("Size", &f.kernel_size, 4, kc::kFxKernelN);
    tip("n x n: the picture is shrunk to this many taps each way (more = longer memory, more CPU).");
    ImGui::SameLine();
    ImGui::Checkbox("Zero mean", &f.kernel_zero_mean);
    tip("Subtract the average: a bright picture then is not just 'square the signal' (a big DC and "
        "octave-up), but its structure alone.");
    ImGui::SameLine();
    if (ImGui::Button("Use the canvas picture")) {
        fx_kernel_from_canvas(m_.cv, m_.prm, f.kernel_size, f.kernel_zero_mean, f);
        message = "Kernel from the canvas picture";
    }
    tip("Takes the decoded picture now (the kernel does not follow later edits).");
    section("OR A SHAPE");
    ImGui::SetNextItemWidth(140.0f);
    static const char* shapes[kFxKernelShapes];
    for (int k = 0; k < kFxKernelShapes; ++k) shapes[k] = fx_kernel_shape_name(k);
    ImGui::Combo("##kshape", &kernel_shape_, shapes, kFxKernelShapes);
    tip("Diagonal: a sum of delayed squares (a smooth rectifier: octave up and DC).\nSmooth bump: a "
        "low-passed square (slow, warm distortion).\nChecker: alternating signs (squares of a high-pass: "
        "harsh, fizzy).\nRandom: a new symmetric noise kernel each seed.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputInt("Seed", &kernel_seed_);
    ImGui::SameLine();
    if (ImGui::Button("Make")) fx_kernel_shape(kernel_shape_, f.kernel_size, (unsigned)kernel_seed_, f);
    if (f.s.kernel_n > 0) {
        section("THE KERNEL NOW");
        std::vector<float> K;
        fx_kernel_matrix(f.s, K);
        const int n = f.s.kernel_n;
        float pk = 1e-20f;
        for (float v : K) pk = std::max(pk, std::fabs(v));
        const float side = std::min(240.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(side, side));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float c = side / n;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const float v = K[(size_t)i * n + j] / pk;
                const int a = (int)(255 * std::min(1.0f, std::fabs(v)));
                const ImU32 col = v >= 0 ? IM_COL32(a / 4, (a * 209) / 255, (a * 224) / 255, 255) : IM_COL32(a, (a * 120) / 255, a / 5, 255);
                dl->AddRectFilled(ImVec2(p0.x + j * c, p0.y + i * c), ImVec2(p0.x + (j + 1) * c, p0.y + (i + 1) * c), col);
            }
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Text("%d x %d taps", n, n);
        ImGui::TextDisabled("teal: positive, orange: negative");
        ImGui::Text("Eigen-terms (strongest first):");
        for (int r = 0; r < f.s.kernel_rank && r < 8; ++r) ImGui::TextDisabled("  %d: %+.3f", r + 1, f.s.kernel_lambda[r]);
        ImGui::EndGroup();
        hint("Add a Kernel stage on the Chain tab to hear it; its Rank keeps the strongest terms.");
    }
}

// ---------------------------------------------------------------- artefacts
void Painter::draw_artefacts() {
    Params& p = m_.prm;
    hint("Real MRI scanners get k-space wrong in characteristic ways; here you can do it on purpose. Each "
         "artefact changes the whole canvas (picture and sound alike): in the image you see the classic "
         "artefact, in the response you hear echoes, gaps, ringing or smear. All at zero: the canvas as "
         "painted.");
    bool ch = false;
    KnobOpt o;
    o.def = 0.0f;
    ch |= knob("Motion", &p.art_motion, 0.0f, 1.0f, "%.2f", o);
    tip("The patient moved between lines: every phase-encode row gets a random phase and a small random "
        "shift. Image: smeared copies along one axis (motion ghosts). Sound: the rows are scrambled in "
        "phase: diffuse, unstable echoes.");
    ImGui::SameLine();
    o.bipolar = true;
    ch |= knob("Ghost", &p.art_ghost, -1.0f, 1.0f, "%.2f", o);
    tip("Nyquist (N/2) ghost, as in echo-planar imaging when odd and even lines are acquired in opposite "
        "directions and do not quite agree: every other row gets a fixed phase offset. Image: a copy shifted "
        "by half the field of view. Sound: alternate rows flip, a buzzy comb at half the row rate.");
    ImGui::SameLine();
    o.bipolar = false;
    float under = (float)p.art_under;
    KnobOpt oi;
    oi.def = 1.0f;
    oi.integer = true;
    if (knob("Undersample", &under, 1.0f, 8.0f, "x%d", oi)) {
        p.art_under = (int)std::lround(under);
        ch = true;
    }
    tip("Only every R-th line measured (R = acceleration, as parallel imaging does before it unfolds the "
        "result). Image: R overlapping copies (aliasing / wrap-around). Sound: gaps between the rows, a "
        "rhythmic, gated response.");
    ImGui::SameLine();
    ch |= knob("Partial", &p.art_partial, 0.0f, 0.5f, "%.2f", o);
    tip("Partial Fourier: lines on one side of k-space skipped (scanners do this to save time and fill them "
        "in from symmetry; here nothing is filled in). Image: blur and phase errors. Sound: the start of "
        "the response (in centric order: the quiet outer lines) goes missing.");
    ImGui::SameLine();
    ch |= knob("Gibbs", &p.art_gibbs, 0.0f, 1.0f, "%.2f", o);
    tip("Truncation: the outer k-space cut away by a circle (a low resolution scan). Image: blur with "
        "ringing at sharp edges (Gibbs ringing). Sound: a darker, shorter response.");
    ImGui::SameLine();
    o.bipolar = true;
    ch |= knob("Off-resonance", &p.art_offres, -1.0f, 1.0f, "%.2f", o);
    tip("A poorly shimmed magnet: a phase that grows with the square of the distance from the centre of "
        "k-space. Image: a blur that grows towards the edges, like a lens out of focus. Sound: dispersion, a "
        "chirp-like smear (each part of the response arrives at its own time).");
    ImGui::SameLine();
    o.bipolar = false;
    ch |= knob("Spike", &p.art_spike, 0.0f, 1.0f, "%.2f", o);
    tip("One corrupt sample (a static discharge in the scanner room). Image: stripes over the whole picture "
        "(herringbone). Sound: a pure tone or click mixed into the response.");
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Seed");
    ImGui::SetNextItemWidth(80.0f);
    if (ImGui::InputInt("##seed", &p.art_seed)) ch = true;
    ImGui::EndGroup();
    tip("The random choices of Motion and Spike. Another seed, another take.");
    if (ImGui::Button("Reset all")) {
        p.art_motion = p.art_ghost = p.art_partial = p.art_gibbs = p.art_offres = p.art_spike = 0.0f;
        p.art_under = 1;
        ch = true;
    }
    tip("Back to the canvas as painted.");
    if (ch) m_.touch();
}

}  // namespace kcui
