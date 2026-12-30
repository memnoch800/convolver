// The keyboard panel without a screen: device, on / off, modes, keys to click.
#include "keyboard_panel.h"
#include "ui_rig.h"
using namespace kcui;
static bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }
int main() {
    Rig::setup(); Rig r; CanvasModel m; MidiMapper k; std::string msg; KeyboardPanel p; KeyboardPanel::Host h; MidiHost mh;
    std::vector<std::string> dev; int cur = -1, opened = 0; std::vector<std::pair<int, float>> played;
    h.devices = [&] { return dev; }; h.device = [&] { return cur; }; h.set_device = [&](int i) { cur = i; }; h.open_mapping = [&] { ++opened; };
    h.key = [&](int n, float v) { played.push_back({n, v}); };
    r.draw = [&] { ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(ImVec2(420, 700)); ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoMove); p.draw(m, k, h, msg); ImGui::End(); };
    auto send = [&](int st, int a, int b) { MidiMsg e; e.status = (std::uint8_t)st; e.d1 = (std::uint8_t)a; e.d2 = (std::uint8_t)b; k.handle(e, m, mh); };
    r.frame(3);
    CHECK(has(r.words(), "No MIDI keyboard found") && has(r.words(), "Keyboard is off") && has(r.words(), "Play notes through"), "%s", r.words().c_str());
    // The list just before (-1) or after (+1) the on / off button.
    auto list = [&](int d) { r.frame(2); for (int i = 1; i + 1 < (int)last.size(); ++i) if (has(last[i].label, "Keyboard is o")) return last[i + d].label; return std::string("none"); };
    dev = {"Midi Through", "KeyStep 37"};
    r.click(list(-1), 1, __LINE__); CLICK("KeyStep 37");
    CHECK(cur == 1 && m.prm.midi_on && has(r.words(), "Keyboard is on"), "choosing a keyboard switches it on");
    // Keys arrive while it is off: the panel says so and offers the switch.
    CLICK("Keyboard is on"); CHECK(!m.prm.midi_on, "off");
    send(0x90, 60, 100); r.frame(2);
    CHECK(k.down[60] && has(r.words(), "switched off here"), "%s", r.words().c_str());
    CLICK("Turn the keyboard on"); CHECK(m.prm.midi_on && !has(r.words(), "switched off here"), "one click turns it on");
    send(0x90, 60, 0); CHECK(!k.down[60], "note on with velocity 0 is a key up");
    send(0x90, 62, 90); send(0x80, 62, 0); CHECK(!k.down[62], "key up");
    // Modes.
    for (int i = 3; i >= 0; --i) { m.prm.midi_on = false; r.click(list(1), 1, __LINE__); r.click(key_modes()[(size_t)i].name, 1, __LINE__); CHECK(key_mode(m.midi) == i && m.prm.midi_on, "mode %d", i); }
    m.midi.b.pop_back(); m.midi.name = "Mine"; r.frame(2); CHECK(key_mode(m.midi) == -1 && has(r.words(), "Your own mapping"), "own mapping");
    // The keys on the screen: down, slide, up.
    m.prm.midi_on = false;
    CLICK("##keys"); CHECK(played.size() == 2 && played[0].second > 0 && played[1].second == 0 && played[0].first == played[1].first && m.prm.midi_on, "a click plays and releases (%d)", (int)played.size());
    played.clear(); DRAG("##keys", "", 60, 0); int on = 0, off = 0; for (auto& e : played) ++(e.second > 0 ? on : off); CHECK(on > 1 && on == off, "sliding: %d on, %d off", on, off);
    CLICK("Knobs and mapping..."); CHECK(opened == 1, "mapping");
    h.problem = "could not open"; h.plugin = true; h.devices = nullptr; k.received = 0; r.frame(2);
    CHECK(has(r.words(), "could not open") && has(r.words(), "record-arm"), "plug-in words");
    std::printf(fails ? "%d FAILED\n" : "keyboard panel: all passed\n", fails); return fails != 0;
}
