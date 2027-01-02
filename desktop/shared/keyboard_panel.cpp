#include "keyboard_panel.h"

#include <algorithm>
#include <chrono>

#include "style.h"
#include "widgets.h"

namespace kcui {

const std::vector<KeyMode>& key_modes() {
    static const std::vector<KeyMode> v = {
        {8, "Play notes through the effect",
         "Every key plays a plucked string, and the string goes through the whole sound: canvas, pedals and all."},
        {0, "Paint notes on the canvas",
         "Every key paints one mark and moves on. Hardly audible on a full picture: switch "
         "on Paint only (under LAYERS) to hear them."},
        {5, "Tune the canvas to the key",
         "The keys make no sound themselves: they set the pitch at which the canvas rings. Play your guitar or a "
         "test sound at the same time."},
        {1, "Freeze the live sound",
         "For the Live sidechain page: a key grabs the second sound at that moment and holds it at the key's pitch."},
    };
    return v;
}

int key_mode(const MidiMap& m) {
    const auto& v = key_modes();
    for (int i = 0; i < (int)v.size(); ++i)
        if (m == midi_preset(v[(std::size_t)i].preset)) return i;
    return -1;
}

void KeyboardPanel::draw(CanvasModel& m, MidiMapper& k, const Host& h, std::string& message) {
    Params& p = m.prm;
    ImGui::PushID("keyboard");
    section("MIDI keyboard");
    const float full = ImGui::GetContentRegionAvail().x;
    auto warn = [](const char* t) {
        ImGui::PushStyleColor(ImGuiCol_Text, col::kWarn);
        ImGui::TextWrapped("%s", t);
        ImGui::PopStyleColor();
    };

    // ---- which keyboard
    if (h.devices && h.set_device) {
        const std::vector<std::string> dev = h.devices();
        const int now = h.device ? h.device() : -1;
        const bool ok = now >= 0 && now < (int)dev.size();
        ImGui::SetNextItemWidth(full);
        if (ImGui::BeginCombo("##device", ok ? dev[(std::size_t)now].c_str() : "No keyboard chosen")) {
            if (ImGui::Selectable("None", !ok)) h.set_device(-1);
            for (int i = 0; i < (int)dev.size(); ++i) {
                ImGui::PushID(i);
                if (ImGui::Selectable(dev[(std::size_t)i].c_str(), i == now)) {
                    h.set_device(i);
                    p.midi_on = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        tip("The MIDI keyboard or controller that this app listens to.");
        if (dev.empty()) hint("No MIDI keyboard found. Plug one in and it shows up here by itself.");
    }
    if (!h.problem.empty()) warn(h.problem.c_str());

    // ---- what its keys do
    toggle_button(p.midi_on ? "Keyboard is on###on" : "Keyboard is off###on", &p.midi_on);
    tip("On: the keys and knobs of your keyboard act on the sound. Off: they are shown below and do nothing.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    const int mode = key_mode(m.midi);
    const auto& modes = key_modes();
    if (ImGui::BeginCombo("##mode", mode >= 0 ? modes[(std::size_t)mode].name : m.midi.name.c_str())) {
        for (int i = 0; i < (int)modes.size(); ++i) {
            if (ImGui::Selectable(modes[(std::size_t)i].name, i == mode)) {
                m.midi = midi_preset(modes[(std::size_t)i].preset);
                k.learn = -1;
                p.midi_on = true;
                message = std::string("Keys: ") + modes[(std::size_t)i].name;
            }
            tip("%s", modes[(std::size_t)i].help);
        }
        ImGui::EndCombo();
    }
    tip("What the keys do. More layouts, and what each knob does, are under Knobs and mapping.");
    hint(mode >= 0 ? modes[(std::size_t)mode].help : "Your own mapping: see Knobs and mapping.");

    keys(m, k, h);  // above the lines that come and go, so that it stays under the mouse

    // ---- is anything arriving
    if (k.received == 0) {
        hint(h.plugin ? "No key has arrived yet. In your DAW, record-arm the track that holds this plug-in, choose the "
                        "MIDI keyboard as the track's input and switch on input monitoring."
                      : "No key has arrived yet. Press one: it lights up here.");
    } else if (!k.monitor.empty()) {
        const auto& e = k.monitor.front();
        const double age = std::chrono::duration<double>(MidiMapper::Clock::now() - e.t).count();
        const ImVec2 c = ImGui::GetCursorScreenPos();
        const float lh = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(c.x + 0.4f * lh, c.y + 0.5f * lh), 0.3f * lh,
                                                    age < 0.25 ? col::kAccent : col::kTrack, 16);
        ImGui::Dummy(ImVec2(lh, lh));
        ImGui::SameLine();
        ImGui::TextWrapped("%s", e.text.c_str());
        if (!p.midi_on) {
            warn("Your keyboard works, but it is switched off here.");
            if (ImGui::Button("Turn the keyboard on")) p.midi_on = true;
        }
    }
    if (h.open_mapping && ImGui::Button("Knobs and mapping...")) h.open_mapping();
    tip("What every knob, pad and key does, with Learn: move a knob, then choose what it controls.");
    ImGui::PopID();
}

void KeyboardPanel::keys(CanvasModel& m, const MidiMapper& k, const Host& h) {
    if (!h.key) return;
    const float w = ImGui::GetContentRegionAvail().x, ht = 52.0f;
    const int octaves = std::clamp((int)(w / 130.0f), 1, 5), whites = 7 * octaves + 1;
    const int first = octaves >= 4 ? 36 : 48;
    const float ww = w / (float)whites;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##keys", ImVec2(w, ht));
    tip("Click a key to try it. Keys that arrive from your keyboard light up.");
    static const int kWhite[7] = {0, 2, 4, 5, 7, 9, 11};
    static const int kBlack[5] = {0, 1, 3, 4, 5};  // the white key on its left
    const ImVec2 mp = ImGui::GetIO().MousePos;
    int over = -1;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto lit = [&](int n) { return n >= 0 && n < 128 && (k.down[n] || n == pressed_); };
    for (int i = 0; i < whites; ++i) {
        const int n = first + 12 * (i / 7) + kWhite[i % 7];
        const ImVec2 a(o.x + (float)i * ww, o.y), b(a.x + ww - 1.0f, o.y + ht);
        if (mp.x >= a.x && mp.x < a.x + ww) over = n;
        dl->AddRectFilled(a, b, lit(n) ? col::kAccent : IM_COL32(196, 200, 207, 255), 3.0f, ImDrawFlags_RoundCornersBottom);
    }
    for (int oct = 0; oct < octaves; ++oct)
        for (int j : kBlack) {
            const int n = first + 12 * oct + kWhite[j] + 1;
            const float x = o.x + (float)(7 * oct + j + 1) * ww, bw = 0.3f * ww;
            if (mp.x >= x - bw && mp.x < x + bw && mp.y < o.y + 0.6f * ht) over = n;
            dl->AddRectFilled(ImVec2(x - bw, o.y), ImVec2(x + bw, o.y + 0.6f * ht), lit(n) ? col::kAccent : col::kFilm, 3.0f, ImDrawFlags_RoundCornersBottom);
        }
    const int want = ImGui::IsItemActive() ? (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ? over : -1) : -1;
    if (want != pressed_) {
        if (pressed_ >= 0) h.key(pressed_, 0.0f);
        pressed_ = want;
        if (want >= 0) {
            m.prm.midi_on = true;
            h.key(want, 0.8f);
        }
    }
}

}  // namespace kcui
