#include "ui_rig.h"
#include "../desktop/shared/front_page.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/presets.h"
using namespace kcui;
int main() {
    Rig::setup(); Rig r; CanvasModel m; load_factory_preset(m, 1); std::string msg; FrontPage p; float dry = 1, wet = 0.7f; int sets = 0, test = 0, edits = 0, presets = 0, rack = -9, fixes = 0; std::vector<float> ir(96000);
    for (int i = 0; i < 96000; ++i) ir[(std::size_t)i] = std::exp(-i / 20000.0f) * ((i * 7919) % 200 - 100) / 100.0f;
    FrontPage::Host h; h.response = ir.data(); h.response_n = 96000; h.get_levels = [&](float& d, float& w) { d = dry; w = wet; }; h.set_levels = [&](float d, float w) { dry = d; wet = w; ++sets; }; h.get_test = [&] { return test; }; h.set_test = [&](int k) { test = k; };
    h.edit_sound = [&] { ++edits; }; h.open_presets = [&] { ++presets; }; h.open_rack = [&](int s) { rack = s; };
    display = ImVec2(1100, 700); r.draw = [&] { ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(display); ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoMove); p.draw(m, h, msg); ImGui::End(); };
    r.frame(3); std::string w = r.words(); const auto& lib = factory_presets();
    CHECK(has(w, lib[1].name) && has(w, std::string(lib[1].description).substr(0, 12)), "name and description: %s", w.substr(0, 500).c_str());
    for (const char* j : {"mpulse", "k-space", "onvol"}) CHECK(!has(w, j), "jargon: %s", j);
    CHECK(sets == 0 && !m.can_undo() == false, "drawing changes nothing"); while (m.undo()) {} load_factory_preset(m, 1); while (m.can_undo()) m.undo(); load_factory_preset(m, 1); r.frame(2);
    // Presets.
    CLICK("##next"); CHECK(m.cv.bg_tag == 102 && has(msg, lib[2].name), "next (%d)", m.cv.bg_tag); CLICK("##prev"); CLICK("##prev"); CLICK("##prev"); CHECK(m.cv.bg_tag == 100 + (int)lib.size() - 1, "wraps (%d)", m.cv.bg_tag); m.undo(); CHECK(m.cv.bg_tag == 100, "undo");
    m.load_random_phantom(3); r.frame(2); CHECK(has(r.words(), "Random sound"), "random"); CLICK("##next"); CHECK(m.cv.bg_tag == 100, "from another sound: first");
    int echo = -1; for (int i = (int)lib.size() - 1; i >= 0; --i) if (std::string(lib[(std::size_t)i].category) == "Echo") echo = i; CLICK("Echoes"); CHECK(r.find(lib[(std::size_t)echo].name) && !r.find(lib[1].name), "category popup"); CLICK(lib[(std::size_t)echo].name); CHECK(m.cv.bg_tag == 100 + echo, "loaded from the category");
    CLICK("All presets..."); CHECK(presets == 1, "all presets"); load_factory_preset(m, 1); while (m.can_undo()) m.undo(); load_factory_preset(m, 1); { CanvasModel t; load_factory_preset(t, 1); m = t; } r.frame(2);
    // Knobs.
    DRAG("Mix", "", 0, -40); CHECK(sets > 0 && levels_to_mix(dry, wet) > 0.4f, "mix up %g %g", dry, wet); r.click("Mix", 2, __LINE__); CHECK(std::fabs(levels_to_mix(dry, wet) - 0.35f) < 0.01f, "mix default");
    set_front_length(m.prm, 0); while (m.can_undo()) m.undo(); set_front_length(m.prm, 0); r.frame(2); CHECK(has(r.words(), "full"), "full"); const unsigned rev = m.revision();
    DRAG("Length", "", 0, 50); const float L = front_length_s(m.prm); CHECK(L > 0.04f && L < 0.9f * full_length_s(m.cv, m.prm, 48000, 0) && m.revision() != rev, "shorter %g", L); CHECK(m.undo() && front_length_s(m.prm) == 0 && !m.can_undo(), "one undo step per gesture"); m.redo();
    r.click("Length", 2, __LINE__); CHECK(front_length_s(m.prm) == 0, "double click: full"); set_front_length(m.prm, 1); r.frame(2); DRAG("##lengthhandle", "", -60, 0); CHECK(front_length_s(m.prm) < 0.97f && front_length_s(m.prm) > 0.05f, "handle left %g", front_length_s(m.prm)); const float l2 = front_length_s(m.prm); DRAG("##lengthhandle", "", 90, 0); CHECK(front_length_s(m.prm) > l2, "handle right");
    m.prm.decay_s = 50; r.frame(3); CHECK(m.prm.decay_s == 50 && has(r.words(), "full"), "a long decay is left alone");
    DRAG("Tone", "", 0, -30); CHECK(m.prm.tone > 0.05f && has(r.words(), "bright"), "tone %g", m.prm.tone); r.click("Tone", 2, __LINE__); CHECK(m.prm.tone == 0 && has(r.words(), "neutral"), "neutral"); DRAG("Pre-delay", "", 0, -30); CHECK(m.prm.predelay_ms > 5 && m.prm.predelay_ms <= 200, "pre-delay %g", m.prm.predelay_ms);
    { while (m.can_undo()) m.undo(); r.click("Tone", 1, __LINE__); CHECK(!m.can_undo(), "a click is no undo step"); }
    // Test sound, path, the rest.
    CLICK("Guitar"); CHECK(test == 1, "guitar"); CLICK("Drums"); CHECK(test == 2, "drums"); CLICK("Drums"); CHECK(test == 0, "stop");
    m.fx.s.n = 1; fx_add_stage(m.fx.s, kc::kFxFilter); r.frame(2); w = r.words(); CHECK(has(w, "Input") && has(w, "Filter") && has(w, "Output"), "path"); rack = -9;
    if (rack != 1) { Item* it = nullptr; for (auto& i : last) if (has(i.label, "##path2")) it = &i; CHECK(it, "path button"); if (it) r.click(it->label, 1, __LINE__); } CHECK(rack == 1, "opens the stage (%d)", rack); CLICK("Add an effect"); CHECK(rack == -1, "opens the rack"); CLICK("Edit sound"); CHECK(edits == 1, "edit");
    m.prm.tone = 0.5f; CLICK("B"); m.prm.tone = -0.5f; CLICK("A"); CHECK(m.prm.tone == 0.5f && p.ab().active() == 0, "A"); CLICK("B"); CHECK(m.prm.tone == -0.5f, "B"); CLICK("Copy to other"); CLICK("A"); CHECK(m.prm.tone == -0.5f, "copied");
    CHECK(!r.find("Turn on audio"), "no problem"); h.audio_problem = "Audio is off."; h.fix_audio = [&] { ++fixes; }; r.frame(2); CHECK(has(r.words(), "Audio is off."), "says so"); CLICK("Turn on audio"); CHECK(fixes == 1, "fix");
    m.prm.live_on = true; r.frame(2); CHECK(has(r.words(), "follow the live sound"), "live"); { const float t0 = m.prm.tone; DRAG("Tone", "", 0, -30); CHECK(m.prm.tone == t0, "disabled in live mode"); } m.prm.live_on = false;
    // Sizes.
    for (ImVec2 d : {ImVec2(560, 360), ImVec2(900, 560), ImVec2(1500, 900), ImVec2(700, 1000)}) { display = d; r.frame(5); std::vector<Item> seen;
        for (const char* l : {"##prev", "##next", "Reverbs", "Special", "All presets...", "Mix", "Length", "Pre-delay", "Tone", "Guitar", "Drums", "Turn on audio", "Add an effect", "Edit sound", "A", "B", "Copy to other"}) { Item* i = r.find(l); for (int k = 0; !i && k < 40; ++k) { ImGui::GetIO().AddMousePosEvent(d.x / 2, 60); ImGui::GetIO().AddMouseWheelEvent(0, k < 20 ? 1.0f : -1.0f); r.frame(2); i = r.find(l); } CHECK(i, "%s exists at %.0f x %.0f", l, d.x, d.y); if (i) { CHECK(i->bb.Min.x >= i->win->InnerRect.Min.x - 1 && i->bb.Max.x <= i->win->InnerRect.Max.x + 1, "%s cut off at %.0f x %.0f", l, d.x, d.y); if (d.x >= 900 && d.y >= 560) CHECK(i->clip.Contains(i->bb.GetCenter()), "%s needs scrolling at %.0f x %.0f", l, d.x, d.y); seen.push_back(*i); } }
        for (std::size_t a = 0; a < seen.size(); ++a) for (std::size_t b = a + 1; b < seen.size(); ++b) { ImRect x = seen[a].bb; if (d.x >= 900 && seen[a].win == seen[b].win && x.Overlaps(seen[b].bb)) { x.ClipWith(seen[b].bb); CHECK(x.GetWidth() < 2 || x.GetHeight() < 2, "%s overlaps %s at %.0f x %.0f", seen[a].label.c_str(), seen[b].label.c_str(), d.x, d.y); } } }
    display = ImVec2(1100, 700); FrontPage::Host none; h = none; r.frame(3); CHECK(has(r.words(), "Building the sound") && !r.find("Mix") && !r.find("Guitar") && !r.find("Edit sound"), "an empty host");
    std::printf(fails ? "%d FAILED\n" : "ALL FRONT PAGE TESTS PASSED\n", fails); return fails ? 1 : 0;
}
