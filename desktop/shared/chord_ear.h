// chord_ear.h - which of the twelve notes are being played: the audio thread drops a
// slowed-down copy of the input into kc::InputTap, and ChordEar (one other thread)
// listens to the last third of a second of it.
#pragma once
#include "../../core/fx.h"

namespace kcui {

class ChordEar {
public:
    // Every tick: listens (at most every 60 ms) and glides. False until something with a
    // clear pitch was heard; then heard() holds 12 weights 0..1, C first. Noise and
    // silence change nothing: the last chord stays.
    bool tick(const kc::InputTap& tap, float fs, float dt);
    const float* heard() const { return w_; }
    void reset() { *this = ChordEar(); }
    // The analysis alone: n samples at rate fs -> 12 weights; false if there is no clear pitch.
    static bool listen(const float* x, int n, float fs, float* pc);

private:
    float w_[12] = {}, to_[12] = {}, was_[12] = {}, wait_ = 0.0f;
    bool any_ = false;
};

}  // namespace kcui
