// test_sound.h - a guitar chord and a drum hit to try a sound without an
// input. Made in init() (plucked strings, a synthesised kick and snare);
// the audio thread only copies samples.
#pragma once
#include <atomic>
#include <cstddef>

#include "arena.h"

namespace kc {

class TestSound {
public:
    enum Kind { kOff = 0, kGuitar = 1, kDrums = 2, kKinds };
    static std::size_t bytes_needed(float fs);
    bool init(Arena& a, float fs);
    // Any thread. The sound repeats every period_s() until kOff; a change
    // starts the new sound from its beginning, the old one fades within 10 ms.
    void play(int kind) { want_.store(kind, std::memory_order_relaxed); }
    int playing() const { return want_.load(std::memory_order_relaxed); }
    static float period_s(int kind);  // guitar 4 s (one strummed chord), drums 2 s (kick, snare)
    // Audio thread: adds the sound to x. Costs nothing when off and faded.
    void add(float* x, int n);

private:
    std::atomic<int> want_{0};
    float* data_[kKinds] = {};
    int len_[kKinds] = {};
    int kind_ = 0, pos_ = 0;         // what sounds now
    int old_kind_ = 0, old_pos_ = 0; // what fades out
    int fade_ = 0, fade_len_ = 1;
};

}  // namespace kc
