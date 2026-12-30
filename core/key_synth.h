// key_synth.h - plucked strings played from MIDI keys, added to the input, so
// a keyboard alone is enough to hear the effect. Up to 8 notes at once.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "arena.h"

namespace kc {

class KeySynth {
public:
    static constexpr int kVoices = 12;
    static std::size_t bytes_needed(float fs);
    bool init(Arena& a, float fs);
    // velocity 0..1, 0 = key up. Lost if 64 events are waiting. from: 0 or 1,
    // one thread each (the MIDI driver's and the window's).
    void key(int note, float velocity, int from = 0) { q_[from & 1].push(note & 127, velocity); }
    void sustain(bool down, int from = 0) { q_[from & 1].push(128, down ? 1.0f : 0.0f); }
    void all_off(int from = 0) { q_[from & 1].push(129, 0.0f); }
    // Audio thread: adds the notes to x. Costs nothing while no string sounds.
    void add(float* x, int n);

private:
    struct Voice {
        float* line = nullptr;
        int note = -1, pos = 0, len = 0, age = 0, least = 0;  // least: samples it sounds however short the tap
        bool down = false, held = false;
        float frac = 0.0f, loss = 0.0f, lp = 0.0f, ap_x = 0.0f, ap_y = 0.0f, level = 0.0f, fade = 1.0f, last = 0.0f;
    };
    struct Event {
        int what;
        float v;
    };
    struct Queue {
        Event e[64] = {};
        std::atomic<unsigned> w{0}, r{0};
        void push(int what, float v) {
            const unsigned k = w.load(std::memory_order_relaxed);
            if (k - r.load(std::memory_order_acquire) >= 64) return;
            e[k & 63] = {what, v};
            w.store(k + 1, std::memory_order_release);
        }
    };
    void event(const Event& e);
    void start(int note, float velocity);

    Voice v_[kVoices];
    Queue q_[2];
    float fs_ = 48000.0f, rest_ = 0.0f;
    int size_ = 0, clock_ = 0;
    bool pedal_ = false;
    std::uint32_t rng_ = 0x1234567u;
};

}  // namespace kc
