// front_model.h - the few controls of the front page, as views of the
// detailed settings: Mix, Length, Pre-delay, Tone, the signal path in words,
// and the A / B comparison.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "canvas_model.h"

namespace kcui {

// Mix 0..1 <-> the host's dry (0..1) and wet (0..2) levels: up to the middle
// dry stays at 1 and wet rises to 1, then dry falls to 0.
//   dry = min(1, 2 - 2 mix), wet = min(1, 2 mix)
void mix_to_levels(float mix, float& dry, float& wet);
float levels_to_mix(float dry, float wet);  // nearest mix for any levels

// Length: the time after which the tail has fallen by 60 dB through the decay
// setting (Params::decay_s is the 1/e time, so length = ln(1000) decay_s).
// 0 = full: no added decay, the response as made.
float front_length_s(const Params& p);
void set_front_length(Params& p, float seconds);  // <= 0: full; else at least 0.05 s
// Length of the response without any decay, in seconds (the largest useful Length).
float full_length_s(const Canvas& c, const Params& p, float fs, float host_bpm);

// Name of what the Reverb stage plays: "Concert hall", "Random sound", "MRI phantom",
// "Own sound", the audio file's name, or "Live sidechain".
std::string sound_name(const CanvasModel& m);
// The chain as words, stages that are off left out:
//   {"Input", "Distortion", "Concert hall", "Echo", "Output"}
// The Reverb stage shows sound_name(). stage[i] is the slot behind each word, -1 for input and output.
struct PathWord { std::string text; int stage; };
std::vector<PathWord> signal_path(const CanvasModel& m);

// A / B: two versions of the whole sound (canvas, settings, rack, mapping).
class AbCompare {
public:
    int active() const { return active_; }  // 0 = A, 1 = B
    // Stores the present sound under the active letter and brings back the
    // other one. The first switch to B starts from a copy of A. Not an undo step.
    void switch_to(int which, CanvasModel& m);
    // Makes the inactive version equal to the present sound.
    void copy_to_other(const CanvasModel& m);
    bool has_other() const { return other_ != nullptr; }

private:
    struct State { Canvas cv; Params prm; MidiMap midi; FxState fx; };
    std::unique_ptr<State> other_;
    int active_ = 0;
};

// Stage types for the short "add" list; the rest are advanced.
bool stage_is_basic(int fx_type);  // Reverb, Distortion, Chorus, Filter, Echo

}  // namespace kcui
