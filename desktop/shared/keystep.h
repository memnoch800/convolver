// keystep.h - "KeyStep 37 mode": every MIDI-sending control of an Arturia
// KeyStep 37 drives a setting, with one mapping for convolving with another
// instrument (live sidechain) and one for the canvas / image.
//
// GUI-free. Hosts turn their MIDI input into MidiMsg values (raw MIDI; the
// plugin rebuilds them from VST3 events and mapped parameters) and push
// them into a MidiQueue from their audio or MIDI thread; the thread that
// owns the CanvasModel pops them and calls Keystep::handle().
//
// Controls that send MIDI on the KeyStep 37: the 37 keys (note, velocity),
// aftertouch, the pitch and mod touch strips (pitch bend, CC 1), four
// knobs (CCs, 74/71/76/77 assumed by default; learnable), the sustain pedal
// jack (CC 64) and the transport buttons (MIDI Start/Stop; Record via the
// host's transport in the plugin). Shift, Hold, Chord, Tap, Octave, Rate
// and the arpeggiator/sequencer work inside the KeyStep and reach us as
// the notes they produce.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "canvas_model.h"
#include "live_runner.h"

namespace kcui {

struct MidiMsg {
    std::uint8_t status = 0, d1 = 0, d2 = 0;
};

// Transport as status bytes: MIDI real-time Start / Continue / Stop, and an
// otherwise unused real-time byte for Record (from MMC or the host).
constexpr std::uint8_t kMidiStart = 0xFA, kMidiContinue = 0xFB, kMidiStop = 0xFC,
                       kMidiRecord = 0xF9;

// Single producer, single consumer, fixed size, lock-free.
class MidiQueue {
public:
    static constexpr unsigned kSize = 1024;
    bool push(const MidiMsg& m) {
        const unsigned w = w_.load(std::memory_order_relaxed);
        if (w - r_.load(std::memory_order_acquire) >= kSize) return false;
        buf_[w % kSize] = m;
        w_.store(w + 1, std::memory_order_release);
        return true;
    }
    bool pop(MidiMsg& m) {
        const unsigned r = r_.load(std::memory_order_relaxed);
        if (r == w_.load(std::memory_order_acquire)) return false;
        m = buf_[r % kSize];
        r_.store(r + 1, std::memory_order_release);
        return true;
    }
    // Consumer side: drop everything queued.
    void clear() { r_.store(w_.load(std::memory_order_acquire), std::memory_order_release); }

private:
    MidiMsg buf_[kSize];
    std::atomic<unsigned> w_{0}, r_{0};
};

enum KsControl {
    kKsKeys = 0,
    kKsVelocity,
    kKsAftertouch,
    kKsPitch,
    kKsMod,
    kKsKnob1,
    kKsKnob2,
    kKsKnob3,
    kKsKnob4,
    kKsSustain,
    kKsPlay,
    kKsStop,
    kKsRec,
    kKsCount
};

enum KsMode { kKsLive = 0, kKsImage = 1 };

// What the host provides: wet / dry (0..2, 0..1) and the live runner.
struct KsHost {
    std::function<void(int which, float value)> set_mix;  // 0 wet, 1 dry
    LiveRunner* live = nullptr;
};

class Keystep {
public:
    // Apply one message to the model (owner thread).
    void handle(const MidiMsg& m, CanvasModel& model, const KsHost& host);
    // Mode change or mode off: release freezes and held notes.
    void reset(const KsHost& host);

    static const char* control_name(int c);
    // What a control does in a mode, for the panel and the README.
    static const char* control_action(int mode, int c);
    // Image mode: a step grid that suits the keys (raster: 16 cells per row
    // at 1/16 notes; spectrogram: semitone snap).
    static void setup_steps(CanvasModel& m);

    // Display state.
    int last_control = -1;
    float value[kKsCount] = {};  // last value of each control, 0..1 (pitch: -1..1)
    unsigned touches[kKsCount] = {};
    std::string last_action;
    int learn = -1;  // knob 0..3 waiting for a CC

    // Image mode.
    int cursor_x = 0;       // spectrogram: a column inside the current step
    int raster_offset = 0;  // raster: step of the key C3 (MIDI 48)
    bool erase_keys = false;

    // Live mode.
    bool rec_latch = false;
    int held() const { return held_; }
    bool sustain() const { return sustain_; }

private:
    void note_on(int note, int vel, CanvasModel& m, const KsHost& h);
    void note_off(CanvasModel& m, const KsHost& h);
    void control(int c, float t, CanvasModel& m, const KsHost& h);
    void update_freeze(const KsHost& h);
    void live_rate(const KsHost& h);
    void step_cursor(int dir, CanvasModel& m);

    int held_ = 0, last_note_ = 60;
    bool sustain_ = false, advance_ = false;
    float bend_ = 0.0f;
    int bend_latch_ = 0;
};

}  // namespace kcui
