#include "ui_rig.h"
#include "../desktop/shared/rack_board.h"
using namespace kcui;
using namespace kc;
int main() {
    Rig::setup(); Rig r; CanvasModel m; std::string msg; RackBoard b; bool overlap_check = true; (void)overlap_check;
    b.stage_help = [](int) { return "help"; }; b.param_help = [](int, int) { return "help"; }; b.reverb_name = [] { return std::string("Concert hall"); }; b.meter = [](int s) { return s == 1 ? 0.5f : 0.0f; };
    r.draw = [&] { ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(display); ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoMove); b.draw(m.fx, msg); ImGui::End(); };
    FxSettings& s = m.fx.s; CHECK(b.advanced, "everything is shown at first"); b.advanced = false; r.frame(3);
    CHECK(s.n == 1 && r.find("##title0") && !r.find("##title1") && r.find("##loopout"), "starts with the reverb");
    CHECK(has(r.words(), "Input") && has(r.words(), "Concert hall") && has(r.words(), "Output"), "path in words: %s", r.words().c_str());
    // Add.
    CLICK("##add"); CHECK(r.find("Echo") && r.find("Distortion") && r.find("Filter") && r.find("Chorus") && r.find("More...") && !r.find("Grit"), "short menu"); CHECK(!r.enabled("Reverb"), "only one reverb");
    CLICK("Distortion"); CLICK("##add"); CLICK("Filter"); CHECK(s.n == 3 && s.slot[1].type == kFxShaper && s.slot[2].type == kFxFilter && b.selected() == 2, "added at the end and selected");
    CLICK("##add"); CLICK("More..."); CHECK(r.find("Grit") && r.find("Morph") && r.find("Spectrum") && r.find("Amp model"), "all types"); CLICK("Morph"); CHECK(s.n == 4 && s.slot[3].type == kFxMorph, "from More...");
    // Select, lamp, order.
    CLICK("##title1"); CHECK(b.selected() == 1, "select"); CLICK("##lamp1"); CHECK(!s.slot[1].on && !has(r.words(), "Distortion \xe2\x86\x92") && !has(r.words(), "Distortion ->"), "off: not in the path"); CLICK("##lamp1"); CHECK(s.slot[1].on, "on again");
    DRAG("##title1", "##title0", -30, 0); CHECK(s.slot[0].type == kFxShaper && s.slot[1].type == kFxResponse && s.slot[2].type == kFxFilter && b.selected() == 0, "moved to the front, still selected (%d)", b.selected());
    DRAG("##title0", "##title3", 60, 0); CHECK(s.slot[3].type == kFxShaper && s.slot[0].type == kFxResponse && s.slot[2].type == kFxMorph, "moved to the end"); DRAG("##title1", "", 3, 2); CHECK(s.slot[1].type == kFxFilter, "a small move changes nothing");
    // Knobs: filter = stage 1: Cutoff is parameter 1.
    const float c0 = s.slot[1].p[1]; DRAG("##knob1_1", "", 0, -40); const float c1 = s.slot[1].p[1]; CHECK(c1 > c0 + 0.05f && c1 <= 1, "knob up %g %g", c0, c1); DRAG("##knob1_1", "", 0, 20); CHECK(s.slot[1].p[1] < c1, "knob down"); r.click("##knob1_1", 2, __LINE__); CHECK(std::fabs(s.slot[1].p[1] - c0) < 1e-4f, "double click: default");
    DRAG("##knob0_-1", "", 0, 30); CHECK(s.slot[0].mix < 0.95f, "mix knob of the reverb"); r.click("##knob0_-1", 2, __LINE__); CHECK(s.slot[0].mix == 1, "mix default");
    // Feedback.
    CHECK(!s.feedback.on && !r.find("##title8") && !r.find("##fbx"), "no loop"); DRAG("##loopout", "##loopin"); CHECK(s.feedback.on && r.find("##fbx") && r.find("##knob8_0") && r.find("##knob8_1"), "loop plugged in");
    fx_set(s.feedback, 0, 1.05f); CHECK(has(r.words(), "will howl"), "warning"); fx_set(s.feedback, 0, 0.5f); CHECK(!has(r.words(), "will howl"), "no warning"); CLICK("##fbx"); CHECK(!s.feedback.on, "unplugged"); DRAG("##loopin", "##loopout"); CHECK(s.feedback.on, "the other way round");
    DRAG("##loopin", "", 0, 160); CHECK(!s.feedback.on, "plug pulled off"); r.click("##loopout", 2, __LINE__); CHECK(s.feedback.on, "double click"); DRAG("##loopout", "", 0, 5);
    // Modulation.
    DRAG("##src1", "##knob1_1"); CHECK(s.mod[0].src == kModLfo1 && s.mod[0].slot == 1 && s.mod[0].param == 1 && std::fabs(s.mod[0].amount - 0.3f) < 1e-5f, "LFO 1 to the cutoff"); CHECK(r.find("##plug1_1") && !r.find("##plug1_2"), "a plug at the driven knob");
    DRAG("##src1", "##knob1_1"); CHECK(s.mod[1].src == kModNone, "not twice"); DRAG("##src5", "##knob0_-1"); CHECK(s.mod[1].src == kModMacro1 && s.mod[1].slot == 0 && s.mod[1].param == -1, "macro to a mix knob"); DRAG("##src3", "##knob8_0"); CHECK(s.mod[2].src == kModEnv1 && s.mod[2].slot == kFxSlots && s.mod[2].param == 0, "envelope to the feedback");
    DRAG("##srcoff1", "", 0, -40); CHECK(s.lfo[0].offset > 0.1f && s.lfo[0].offset <= 1, "LFO offset knob %g", s.lfo[0].offset); r.click("##srcoff1", 2, __LINE__); CHECK(s.lfo[0].offset == 0, "double click: no offset");
    { CLICK("##plug1_1"); float f0, t0, f1, t1; fx_mod_range(s, s.mod[0], f0, t0); DRAG("From", "", 30, 0); fx_mod_range(s, s.mod[0], f1, t1); CHECK(f1 > f0 + 0.02f && f1 < f0 + 0.1f && std::fabs(t1 - t0) < 1e-4f, "From moves alone: %g..%g to %g..%g", f0, t0, f1, t1);
      DRAG("To", "", -30, 0); fx_mod_range(s, s.mod[0], f0, t0); CHECK(t0 < t1 - 0.02f && std::fabs(f1 - f0) < 1e-4f, "To moves alone"); CHECK(r.find("Offset"), "cable offset"); r.escape(); }
    DRAG("##src2", "", 40, -30); CHECK(s.mod[3].src == kModNone, "dropped nowhere: nothing"); r.escape(); CLICK("##plug1_1"); CHECK(r.find("Amount") && r.find("Unplug"), "link popup"); CLICK("Unplug"); CHECK(s.mod[0].src == kModNone && !r.find("##plug1_1"), "unplugged");
    DRAG("##src1", "##knob1_1"); CHECK(s.mod[0].src == kModLfo1, "the free entry again"); DRAG("##title1", "##title0", -30, 0); CHECK(s.slot[0].type == kFxFilter && s.mod[0].slot == 0 && s.mod[1].slot == 1, "links follow a moved block"); DRAG("##title0", "##title1", 40, 0);
    for (auto& l : s.mod) if (l.src == kModNone) { l.src = kModMacro2; l.slot = 1; l.param = 2; l.amount = 0.1f; } msg.clear(); DRAG("##src2", "##knob1_1"); CHECK(!msg.empty(), "all eight in use: says so"); for (auto& l : s.mod) l = FxMod();
    CHECK(s.macro[2] == 0, "macro at 0"); DRAG("##srcknob7", "", 0, -40); CHECK(s.macro[2] > 0.1f && s.macro[2] <= 1, "macro knob %g", s.macro[2]); const float rate = s.lfo[0].rate_hz; DRAG("##srcknob1", "", 0, -40); CHECK(s.lfo[0].rate_hz > rate, "LFO rate knob"); CLICK("##mod3"); CHECK(b.selected() == -2 - kModEnv1, "a source can be selected (%d)", b.selected());
    // Remove, full board, narrow windows, bad states.
    CLICK("##x3"); CHECK(s.n == 3, "removed"); while (fx_free_of_type(s, kFxFilter) > 0) fx_add_stage(s, kFxFilter); while (s.n < 8 && fx_add_stage(s, kFxShaper) >= 0) {} fx_add_stage(s, kFxSpectral); fx_add_stage(s, kFxMotion); r.frame(3);
    for (ImVec2 d : {ImVec2(1300, 850), ImVec2(900, 600), ImVec2(580, 420)}) { display = d; r.frame(4); for (int i = 0; i < s.n; ++i) { char t[20]; std::snprintf(t, sizeof t, "##title%d", i); CHECK(r.visible(t), "block %d reachable at %.0f", i, d.x); }
        for (int i = 0; i < s.n; ++i) for (int j = i + 1; j < s.n; ++j) { char t[20], u[20]; std::snprintf(t, sizeof t, "##title%d", i); std::snprintf(u, sizeof u, "##title%d", j); Item *a = r.find(t), *c = r.find(u); if (a && c) { ImRect x = a->bb; x.ClipWith(c->bb); CHECK(x.GetWidth() <= 0 || x.GetHeight() <= 0 || !a->bb.Overlaps(c->bb), "blocks %d and %d overlap", i, j); } }
        for (const char* t : {"##src1", "##src8", "##loopout", "##loopin"}) CHECK(r.visible(t), "%s reachable at %.0f", t, d.x); }
    display = ImVec2(1300, 850); s.mod[0].src = 3; s.mod[0].slot = 7; s.mod[0].param = 9; s.mod[1].src = 2; s.mod[1].slot = 2; s.mod[1].param = 55; s.n = 1; b.select(6); r.frame(3); s.n = 0; r.frame(3); CHECK(has(r.words(), "Add a block"), "empty board"); s.n = 2; s.slot[1].type = 77; r.frame(3); s.slot[1].type = kFxEcho; r.frame(3);
    std::printf(fails ? "%d FAILED\n" : "ALL RACK BOARD TESTS PASSED\n", fails); return fails ? 1 : 0;
}
