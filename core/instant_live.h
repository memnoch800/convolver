// instant_live.h - live mode run entirely in the audio thread: a new
// snapshot of the second sound every few blocks, fully heard one block
// after it is taken.
//
// LiveIr + ZlConvolver as in live mode, but:
//   - the convolver has no async stages (max_stage_block < B * G), so a
//     loaded response is heard in full at the next block;
//   - poll() runs in the audio path at every block boundary, after that
//     block's sidechain samples are pushed: no thread hop, no waiting for
//     a writer thread to wake up;
//   - snapshots come every `every` blocks (>= 2) with a linear crossfade of
//     every - 1 blocks (consecutive snapshots overlap almost entirely, so a
//     linear fade keeps the level).
// A sidechain sample is part of the response used for the output within
// every + 1 blocks of arriving (every = 2, B = 32: 3 blocks = 2 ms at
// 48 kHz). CPU is high: about window / B complex multiply-adds per sample,
// twice during a fade, plus one FFT per B taps of the window per snapshot.
//
// Rules as in the rest of core/: memory only in init(), no locks or threads.
#pragma once
#include <cstddef>

#include "live_ir.h"
#include "zl_convolver.h"

namespace kc {

class InstantLive {
public:
    static std::size_t bytes_needed(int block, int max_window);
    bool init(Arena& a, int block, int max_window);

    // Audio side. lp: snapshot settings (lp.update is replaced: one
    // snapshot every `every` blocks, every >= 2).
    void configure(const LiveIrParams& lp, int every);
    // Performance controls (audio side): grab = take a snapshot at the next
    // boundary even while frozen; grab_at ends it at ring position pos.
    void grab() { grab_ = true; has_pos_ = false; }
    void grab_at(unsigned pos) { grab_ = true; has_pos_ = true; pos_at_ = pos; }
    void set_freeze(bool on) { freeze_ = on; }

    // Audio side: x main input, side the second sound (pushed into live
    // here, block by block; nullptr: the caller pushes it), y output; any
    // n. may_poll false: no snapshots (someone else owns the LiveIr now).
    void process(LiveIr& live, const float* x, const float* side, float* y, int n, bool may_poll = true);
    // Forget the input history (e.g. when the mode is turned on).
    void reset_state();

    int last_result() const { return result_; }   // last LiveIr result, -1 before any
    long loads() const { return loads_; }
    int block_size() const { return conv_.block_size(); }
    const ZlConvolver& convolver() const { return conv_; }
    ZlConvolver& convolver() { return conv_; }

private:
    void boundary(LiveIr& live);
    ZlConvolver conv_;
    LiveIrParams lp_;
    int every_ = 2, B_ = 32, pos_ = 0;
    bool grab_ = false, has_pos_ = false, freeze_ = false, pending_ = false;
    unsigned pos_at_ = 0;
    int result_ = -1;
    long loads_ = 0;
};

}  // namespace kc
