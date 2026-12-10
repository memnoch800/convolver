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

namespace kc {

class IrSwitcher {
public:
    bool init(Arena& a, int block_size, int max_partitions, int fade_blocks);

    // Writer side. Returns false if a previous change is still fading.
    bool try_load(const float* h, int length);
    bool busy() const { return state_.load(std::memory_order_acquire) != kIdle; }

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
    int fade_blocks_ = 1;
    int fade_pos_ = 0;
    std::atomic<int> state_{kIdle};
    std::atomic<int> active_{0};
};

}  // namespace kc
