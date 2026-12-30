// Windows: lists the MIDI inputs, opens each and prints what arrives.
//   midi_check [seconds]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>
#include "../desktop/midi_in.h"
int main(int argc, char** argv) {
    const int s = argc > 1 ? std::atoi(argv[1]) : 15;
    const auto names = MidiIn::devices();
    std::printf("%d MIDI input(s)\n", (int)names.size());
    std::vector<std::unique_ptr<MidiIn>> in;
    for (int i = 0; i < (int)names.size(); ++i) {
        in.push_back(std::make_unique<MidiIn>());
        const std::string n = names[i];
        const bool ok = in.back()->open(i, [n](const kcui::MidiMsg& m) {
            if (m.status < 0xF8) { std::printf("%s: %02X %d %d\n", n.c_str(), m.status, m.d1, m.d2); std::fflush(stdout); }
        });
        std::printf("  %d: %s: %s\n", i + 1, n.c_str(), ok ? "opened" : in.back()->error().c_str());
    }
    if (names.empty()) return 1;
    std::printf("Play some keys now (%d s)...\n", s);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(s));
    std::puts("done");
}
