// Clicks and turns everything in the sound panel (no screen: see ui_rig.h).
#include "ui_rig.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/presets.h"
#include "../desktop/shared/sound_panel.h"
using namespace kcui;
int main() {
    Rig::setup();
    Rig r;
    CanvasModel m;
    { CanvasModel t; load_factory_preset(t, 1); m.cv = t.cv; m.prm = t.prm; }
    std::string msg;
    SoundPanel p;
    float dry = 1, wet = 0.7f;
    int sets = 0, test = 0, rack = -9, fixes = 0;
    SoundPanel::Host h;
    h.get_levels = [&](float& d, float& w) { d = dry; w = wet; };
    h.set_levels = [&](float d, float w) { dry = d; wet = w; ++sets; };
    h.get_test = [&] { return test; };
    h.set_test = [&](int k) { test = k; };
    h.open_rack = [&](int s) { rack = s; };
    display = ImVec2(420, 800);
    r.draw = [&] {
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(display);
        ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoMove);
        p.draw(m, h, msg);
        ImGui::End();
    };
    r.frame(3);
    CHECK(has(r.words(), "Concert hall") && has(r.words(), "2.2 s") && sets == 0 && !m.can_undo(), "shows the sound, changes nothing");
    DRAG("Mix", "", 0, -40);
    CHECK(levels_to_mix(dry, wet) > 0.4f, "mix up");
    r.click("Mix", 2, __LINE__);
    CHECK(std::fabs(levels_to_mix(dry, wet) - 0.35f) < 0.01f, "mix default");
    const float L0 = front_length_s(m.prm);
    DRAG("Length", "", 0, 50);
    CHECK(front_length_s(m.prm) < 0.9f * L0, "shorter");
    CHECK(m.undo() && std::fabs(front_length_s(m.prm) - L0) < 1e-4f && !m.can_undo(), "one undo step per turn");
    r.click("Length", 2, __LINE__);
    CHECK(m.prm.decay_s == 0 && has(r.words(), "full"), "double click: full (decay %g)", m.prm.decay_s);
    m.prm.decay_s = 50;
    r.frame(3);
    CHECK(m.prm.decay_s == 50, "a long decay is left alone");
    DRAG("Tone", "", 0, -30);
    CHECK(m.prm.tone > 0.05f && has(r.words(), "bright"), "tone %g", m.prm.tone);
    r.click("Tone", 2, __LINE__);
    CHECK(m.prm.tone == 0 && has(r.words(), "neutral"), "neutral %g", m.prm.tone);
    DRAG("Pre-delay", "", 0, -30);
    CHECK(m.prm.predelay_ms > 25, "pre-delay");
    while (m.can_undo()) m.undo();
    r.click("Tone", 1, __LINE__);
    CHECK(!m.can_undo(), "a click is no undo step");
    CLICK("Guitar"); CHECK(test == 1, "guitar");
    CLICK("Drums"); CHECK(test == 2, "drums");
    CLICK("Drums"); CHECK(test == 0, "stop");
    m.fx.s.n = 1;
    fx_add_stage(m.fx.s, kc::kFxFilter);
    r.frame(2);
    CLICK("Filter##path2"); CHECK(rack == 1, "opens the pedal");
    CLICK("Add an effect"); CHECK(rack == -1, "opens the board");
    m.prm.tone = 0.5f;
    CLICK("B");
    m.prm.tone = -0.5f;
    CLICK("A"); CHECK(m.prm.tone == 0.5f && p.ab().active() == 0, "A");
    CLICK("A"); CHECK(m.prm.tone == 0.5f && p.ab().active() == 0, "A again: nothing");
    CLICK("B"); CLICK("Copy to other"); CLICK("A"); CHECK(m.prm.tone == -0.5f, "copied");
    h.audio_problem = "Audio is off.";
    h.fix_audio = [&] { ++fixes; };
    r.frame(2);
    CLICK("Turn on audio"); CHECK(fixes == 1 && has(r.words(), "Audio is off."), "audio problem");
    m.prm.live_on = true;
    r.frame(2);
    const float t0 = m.prm.tone;
    DRAG("Tone", "", 0, -30);
    CHECK(m.prm.tone == t0, "follows the live sound");
    m.prm.live_on = false;
    for (float w : {290.0f, 330.0f, 440.0f, 900.0f}) {
        display = ImVec2(w, 800);
        r.frame(4);
        for (const char* l : {"Mix", "Length", "Pre-delay", "Tone", "Guitar", "Drums", "A", "B", "Copy to other", "Turn on audio", "Add an effect"}) {
            Item* i = r.find(l);
            CHECK(i && i->bb.Max.x <= i->win->InnerRect.Max.x + 1, "%s fits at %.0f", l, w);
        }
    }
    h = SoundPanel::Host();
    r.frame(3);
    CHECK(!r.find("Mix") && !r.find("Guitar") && r.find("Length"), "an empty host");
    std::printf(fails ? "%d FAILED\n" : "ALL SOUND PANEL TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
