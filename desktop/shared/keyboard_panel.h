// keyboard_panel.h - the MIDI keyboard in plain words: is one connected, are
// its keys arriving, what do they do. With keys on the screen to try it.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "canvas_model.h"
#include "midi_map.h"

namespace kcui {

// What the keys do, as offered in the panel.
struct KeyMode {
    int preset;  // midi_preset()
    const char* name;
    const char* help;
};
const std::vector<KeyMode>& key_modes();
// The mode whose mapping is loaded, -1 = the player's own mapping.
int key_mode(const MidiMap& m);

class KeyboardPanel {
public:
    struct Host {
        bool plugin = false;
        // The app's MIDI inputs (empty functions: the host program chooses).
        std::function<std::vector<std::string>()> devices;
        std::function<int()> device;  // -1 = none
        std::function<void(int)> set_device;
        std::string problem;  // why the input did not open
        std::function<void(int note, float velocity)> key;  // a key on the screen, 0 = up
        std::function<void()> open_mapping;
    };
    void draw(CanvasModel& m, MidiMapper& k, const Host& h, std::string& message);

private:
    void keys(CanvasModel& m, const MidiMapper& k, const Host& h);
    int pressed_ = -1;  // the key held with the mouse
};

}  // namespace kcui
