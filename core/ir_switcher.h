// ir_switcher.h - click-free impulse-response changes.
//
// One writer (GUI thread, or a spare core on bare metal) and one audio
// path. The writer loads the new response into the bank the audio path is
// not reading, then signals; the audio path crossfades from the old bank to
// the new one over fade_blocks blocks, computing both convolutions only
// while the fade runs.
//
//   state Idle    -> writer may call try_load()
//   state Loading -> writer is filling the inactive bank
//   state Fading  -> audio path is crossfading; writer must wait
//
// Only std::atomic<int> is used for synchronisation; it is lock-free on
// x86-64 and AArch64, so the same code runs across cores on bare metal.
#pragma once
#include <atomic>

#include "convolver.h"
#include "ir_target.h"

namespace kc {

class IrSwitcher : public IrTarget {
public:
    bool init(Arena& a, int block_size, int max_partitions, int fade_blocks);

    // Writer side: length and shape of the crossfades started by later
    // try_load() calls. Linear (default) keeps the sum exact for identical
    // or correlated responses; equal-power (cos/sin) keeps the level of
    // unrelated responses (a linear fade dips 3 dB half-way).
    void set_fade(int fade_blocks, FadeShape shape) override;

    // Writer side. Returns false if a previous change is still fading.
    bool try_load(const float* h, int length) override;
    bool busy() const override { return state_.load(std::memory_order_acquire) != kIdle; }

    // Audio side: one block in, one block out.
    void process(const float* in, float* out);
    void reset_state() { conv_.reset_state(); }

    PartitionedConvolver& convolver() { return conv_; }
    int active_bank() const { return active_.load(std::memory_order_acquire); }

private:
    enum { kIdle = 0, kLoading = 1, kFading = 2 };
    PartitionedConvolver conv_;
    Spectrum acc_a_, acc_b_;
    float* out_b_ = nullptr;
    float* sine_ = nullptr;       // quarter sine, kSineN + 1 points
    int fade_blocks_ = 1;         // the running fade (latched by try_load)
    FadeShape shape_ = FadeShape::Linear;
    int next_fade_blocks_ = 1;    // what the next try_load uses
    FadeShape next_shape_ = FadeShape::Linear;
    int fade_pos_ = 0;
    static constexpr int kSineN = 1024;
    std::atomic<int> state_{kIdle};
    std::atomic<int> active_{0};
};

}  // namespace kc
