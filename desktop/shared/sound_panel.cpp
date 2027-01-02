#include "sound_panel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "presets.h"
#include "style.h"
#include "widgets.h"

namespace kcui {

void SoundPanel::draw(CanvasModel& m, const Host& h, std::string& message) {
    (void)message;
    Params& p = m.prm;
    ImGui::PushID("sound");
    section("The sound");
    {
        FontScope f(true, 1.25f);
        ImGui::TextWrapped("%s", sound_name(m).c_str());
    }
    const auto& lib = factory_presets();
    const int k = m.cv.bg_tag - 100;
    if (!p.live_on && p.ir_source == 0 && k >= 0 && k < (int)lib.size()) hint(lib[(std::size_t)k].description);

    // ---- main knobs, in rows that wrap
    const float sp = ImGui::GetStyle().ItemSpacing.x, cell = 80.0f;
    const int per = std::max(1, (int)((ImGui::GetContentRegionAvail().x + sp) / (cell + sp)));
    int col = 0;
    auto next = [&] {
        if (col++ % per) ImGui::SameLine();
    };
    auto opt = [&](float def, bool lg = false) {
        KnobOpt o;
        o.def = def;
        o.log = lg;
        o.width = cell;
        o.radius = 25.0f;
        if (p.live_on) o.accent = col::kLive;
        return o;
    };
    // One undo step per turn, made before the first change.
    bool turning = false;
    auto apply = [&](bool changed, float& target, float v) {
        const bool active = ImGui::IsItemActive();
        if (changed && v != target) {
            if (!gesture_) m.push_undo_all();
            gesture_ = active;
            target = v;
            m.touch();
        }
        turning = turning || active;
    };
    if (h.get_levels && h.set_levels) {
        float dry = 1.0f, wet = 0.0f;
        h.get_levels(dry, wet);
        float mix = 100.0f * levels_to_mix(dry, wet);
        KnobOpt o = opt(35.0f);
        o.accent = col::kAccent;
        next();
        if (knob("Mix", &mix, 0.0f, 100.0f, "%.0f %%", o)) {
            mix_to_levels(mix / 100.0f, dry, wet);
            h.set_levels(dry, wet);
        }
        tip("Your own sound against the effect: 0 %% = only you, 100 %% = only the effect. Dry and Effect at the "
            "bottom set the two apart.");
    }
    ImGui::BeginDisabled(p.live_on);
    {
        const float full = std::max(0.051f, full_length_s(m.cv, p, h.fs, h.host_bpm));
        const float now = front_length_s(p);
        const bool is_full = now <= 0.0f || now >= full;
        float v = is_full ? full : std::max(0.05f, now);
        char t[24];
        if (is_full) std::snprintf(t, sizeof t, "full");
        else std::snprintf(t, sizeof t, v < 1.0f ? "%.0f ms" : "%.1f s", v < 1.0f ? 1000.0f * v : v);
        next();
        const bool ch = knob("Length", &v, 0.05f, full, t, opt(full, true));
        Params q = p;
        set_front_length(q, v >= 0.995f * full ? 0.0f : v);
        apply(ch, p.decay_s, q.decay_s);
        tip("How long the tail takes to fade away. All the way up: as long as the canvas or file lasts (%.2f s). "
            "Technically the decay constant %.2f s (60 dB = 6.9 of them).", full, p.decay_s);
    }
    {
        float v = p.predelay_ms;
        next();
        const bool ch = knob("Pre-delay", &v, 0.0f, 250.0f, "%.0f ms", opt(0.0f));
        apply(ch, p.predelay_ms, v);
        tip("A gap before the effect starts, so your note stays clear of it.");
    }
    {
        float v = 100.0f * p.tone;
        next();
        const char* f = std::fabs(v) < 0.5f ? "neutral" : v < 0.0f ? "%.0f dark" : "%.0f bright";
        const bool ch = knob("Tone", &v, -100.0f, 100.0f, f, opt(0.0f));
        apply(ch, p.tone, std::fabs(v) < 0.5f ? 0.0f : v / 100.0f);
        tip("Darker or brighter: tilts the response by up to 9 dB either way around 900 Hz.");
    }
    ImGui::EndDisabled();
    if (!turning) gesture_ = false;
    if (p.live_on) hint("Length, Pre-delay and Tone follow the live sound.");

    // ---- hear it, compare
    auto flow = [&](const char* label, float extra = 0.0f) {  // SameLine if it still fits
        const float w = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * ImGui::GetStyle().FramePadding.x + extra;
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        if (ImGui::GetItemRectMax().x + sp + w <= right) ImGui::SameLine();
    };
    if (h.get_test && h.set_test) {
        const int now = h.get_test();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Try it with");
        const char* names[2] = {"Guitar", "Drums"};
        for (int i = 0; i < 2; ++i) {
            bool on = now == i + 1;
            flow(names[i]);
            if (toggle_button(names[i], &on)) h.set_test(on ? i + 1 : 0);
            tip("Plays a built-in %s through everything, over and over. Press again to stop.", i ? "drum hit" : "guitar chord");
        }
        ImGui::SameLine(0.0f, 18.0f);
    }
    for (int i = 0; i < 2; ++i) {
        bool on = ab_.active() == i;
        if (toggle_button(i ? "B" : "A", &on)) ab_.switch_to(i, m);
        tip("Two versions of the whole sound to compare. B starts as a copy of A; change it, then switch back and forth.");
        flow(i ? "Copy to other" : "B");
    }
    if (ImGui::Button("Copy to other")) ab_.copy_to_other(m);
    tip("Makes the other version equal to this one.");
    if (!h.audio_problem.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, col::kWarn);
        ImGui::TextWrapped("%s", h.audio_problem.c_str());
        ImGui::PopStyleColor();
        if (h.fix_audio) {
            flow("Turn on audio");
            if (ImGui::Button("Turn on audio")) h.fix_audio();
            tip("Starts the audio with the present settings.");
        }
    }

    // ---- the path
    if (h.open_rack) {
        const auto path = signal_path(m);
        const bool arrow = ImGui::GetFontBaked()->FindGlyphNoFallback((ImWchar)0x2192) != nullptr;
        for (std::size_t i = 0; i < path.size(); ++i) {
            char label[128];
            std::snprintf(label, sizeof label, "%.90s##path%d", path[i].text.c_str(), (int)i);
            if (i) {
                flow(path[i].text.c_str(), 22.0f);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", arrow ? "\xe2\x86\x92" : ">");
                ImGui::SameLine();
            }
            if (path[i].stage < 0) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(path[i].text.c_str());
            } else {
                if (ImGui::Button(label)) h.open_rack(path[i].stage);
                tip("Opens this pedal on the pedalboard.");
            }
        }
        flow("Add an effect");
        if (ImGui::Button("Add an effect")) h.open_rack(-1);
        tip("Opens the pedalboard: echo, distortion, chorus, filters, spectral tools, and cables that move the knobs.");
    }
    ImGui::PopID();
}

}  // namespace kcui
