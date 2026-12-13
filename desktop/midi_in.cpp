#include "midi_in.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

static void CALLBACK midi_cb(HMIDIIN, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR) {
    if (msg == MIM_DATA) reinterpret_cast<MidiIn*>(inst)->deliver((unsigned long)p1);
}

bool MidiIn::supported() { return true; }

std::vector<std::string> MidiIn::devices() {
    std::vector<std::string> v;
    const UINT n = midiInGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        MIDIINCAPSA caps;
        if (midiInGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR) v.push_back(caps.szPname);
        else v.push_back("MIDI input " + std::to_string(i + 1));
    }
    return v;
}

bool MidiIn::open(int index, Handler h) {
    close();
    error_.clear();
    handler_ = std::move(h);
    HMIDIIN hin = nullptr;
    if (midiInOpen(&hin, (UINT)index, (DWORD_PTR)&midi_cb, (DWORD_PTR)this, CALLBACK_FUNCTION) !=
        MMSYSERR_NOERROR) {
        error_ = "could not open the MIDI input (is another program using it?)";
        return false;
    }
    midiInStart(hin);
    handle_ = hin;
    index_ = index;
    return true;
}

void MidiIn::close() {
    if (handle_) {
        HMIDIIN hin = (HMIDIIN)handle_;
        midiInStop(hin);
        midiInReset(hin);
        midiInClose(hin);
        handle_ = nullptr;
    }
    index_ = -1;
}
#else
bool MidiIn::supported() { return false; }
std::vector<std::string> MidiIn::devices() { return {}; }
bool MidiIn::open(int, Handler) {
    error_ = "MIDI input is only implemented for Windows in this build";
    return false;
}
void MidiIn::close() { index_ = -1; }
#endif

void MidiIn::deliver(unsigned long packed) {
    kcui::MidiMsg m;
    m.status = (std::uint8_t)(packed & 0xFF);
    m.d1 = (std::uint8_t)((packed >> 8) & 0x7F);
    m.d2 = (std::uint8_t)((packed >> 16) & 0x7F);
    if (m.status < 0x80) return;  // running status is resolved by the driver
    if (handler_) handler_(m);
}
