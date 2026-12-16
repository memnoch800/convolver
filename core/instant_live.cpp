#include "instant_live.h"

namespace kc {

std::size_t InstantLive::bytes_needed(int block, int max_window) {
    return ZlConvolver::bytes_needed(block, max_window, block);
}

bool InstantLive::init(Arena& a, int block, int max_window) {
    B_ = block;
    pos_ = 0;
    result_ = -1;
    loads_ = 0;
    grab_ = has_pos_ = freeze_ = pending_ = false;
    return conv_.init(a, block, max_window, 1, block);  // sync stage only
}

void InstantLive::configure(const LiveIrParams& lp, int every) {
    if (every < 2) every = 2;
    every_ = every;
    lp_ = lp;
    // Due at the start of every `every`-th block, wherever in its first
    // samples the poll lands.
    lp_.update = (every - 1) * B_ + 1;
    conv_.set_fade(every - 1, FadeShape::Linear);
}

void InstantLive::reset_state() {
    conv_.reset_state();
    pos_ = 0;
}

// At a block boundary, after the block's sidechain is in: maybe a snapshot.
void InstantLive::boundary(LiveIr& live) {
    if (grab_) {
        grab_ = false;
        if (has_pos_) live.force_at(pos_at_);
        else live.force();
        pending_ = true;
    }
    if (freeze_ && !pending_) return;
    const int r = live.poll(conv_, lp_);
    if (r == LiveIr::kWaiting) return;
    if (r != LiveIr::kBusy) pending_ = false;
    result_ = r;
    if (r == LiveIr::kLoaded) ++loads_;
}

void InstantLive::process(LiveIr& live, const float* x, const float* side, float* y, int n, bool may_poll) {
    int i = 0;
    while (i < n) {
        int c = B_ - pos_;
        if (c > n - i) c = n - i;
        if (side) live.push(side + i, c, may_poll);
        // The block's first samples are in: from here on its output can
        // only come from responses loaded before the block ends, so poll
        // once per block as soon as it starts (the snapshot then includes
        // everything up to now).
        if (pos_ == 0 && may_poll) boundary(live);
        conv_.process(x + i, y + i, c);
        pos_ += c;
        if (pos_ == B_) pos_ = 0;
        i += c;
    }
}

}  // namespace kc
