// midi_in.h - MIDI input for the standalone app (KeyStep 37 mode).
// Windows: the multimedia API (winmm). Other systems: not implemented in
// this build (devices() is empty).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "shared/keystep.h"

class MidiIn {
public:
    // Called on the driver's thread with each short message.
    using Handler = std::function<void(const kcui::MidiMsg&)>;
    ~MidiIn() { close(); }
    static std::vector<std::string> devices();
    static bool supported();
    bool open(int index, Handler h);
    void close();
    int current() const { return index_; }
    const std::string& error() const { return error_; }

    // Internal (driver callback).
    void deliver(unsigned long packed);

private:
    void* handle_ = nullptr;
    int index_ = -1;
    Handler handler_;
    std::string error_;
};
