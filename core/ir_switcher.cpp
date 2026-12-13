#include "ir_switcher.h"

#include <cmath>

namespace kc {

bool IrSwitcher::init(Arena& a, int block_size, int max_partitions, int fade_blocks) {
    if (!conv_.init(a, block_size, max_partitions)) return false;
    acc_a_ = conv_.make_acc(a);
    acc_b_ = conv_.make_acc(a);
    out_b_ = a.alloc<float>(block_size);
    sine_ = a.alloc<float>(kSineN + 1);
    if (sine_)
        for (int i = 0; i <= kSineN; ++i) sine_[i] = (float)std::sin(1.5707963267948966 * i / kSineN);
    fade_blocks_ = next_fade_blocks_ = fade_blocks < 1 ? 1 : fade_blocks;
    shape_ = next_shape_ = FadeShape::Linear;
    fade_pos_ = 0;
    state_.store(kIdle);
    active_.store(0);
    return !a.failed();
}

void IrSwitcher::set_fade(int fade_blocks, FadeShape shape) {
    next_fade_blocks_ = fade_blocks < 1 ? 1 : fade_blocks;
    next_shape_ = shape;
}

bool IrSwitcher::try_load(const float* h, int length) {
    int expected = kIdle;
    if (!state_.compare_exchange_strong(expected, kLoading, std::memory_order_acq_rel))
        return false;
    const int target = 1 - active_.load(std::memory_order_acquire);
    conv_.load_ir(target, h, length);
    fade_pos_ = 0;
    // Published to the audio path by the release store below.
    fade_blocks_ = next_fade_blocks_;
    shape_ = next_shape_;
    state_.store(kFading, std::memory_order_release);
    return true;
}

void IrSwitcher::process(const float* in, float* out) {
    const int a = active_.load(std::memory_order_relaxed);
    const int B = conv_.block_size();
    conv_.push_input(in);

    conv_.clear_acc(acc_a_);
    conv_.accumulate(a, 0, conv_.partitions(a), acc_a_);

    if (state_.load(std::memory_order_acquire) != kFading) {
        conv_.finish(acc_a_, out);
        return;
    }

    const int b = 1 - a;
    conv_.clear_acc(acc_b_);
    conv_.accumulate(b, 0, conv_.partitions(b), acc_b_);
    conv_.finish(acc_a_, out);
    conv_.finish(acc_b_, out_b_);

    // Linear crossfade, continuous across blocks:
    // g(n) = (fade_pos * B + n) / (fade_blocks * B)
    const float total = (float)(fade_blocks_ * B);
    if (shape_ == FadeShape::Linear) {
        for (int n = 0; n < B; ++n) {
            const float g = (float)(fade_pos_ * B + n + 1) / total;
            out[n] = (1.0f - g) * out[n] + g * out_b_[n];
        }
    } else {
        // Equal power: old * cos(pi/2 g) + new * sin(pi/2 g), from a table.
        for (int n = 0; n < B; ++n) {
            const float g = (float)(fade_pos_ * B + n + 1) / total;
            const float u = g * kSineN;
            int i = (int)u;
            if (i >= kSineN) i = kSineN - 1;
            const float f = u - (float)i;
            const float sn = sine_[i] + f * (sine_[i + 1] - sine_[i]);
            const float cs = sine_[kSineN - i] + f * (sine_[kSineN - i - 1] - sine_[kSineN - i]);
            out[n] = cs * out[n] + sn * out_b_[n];
        }
    }
    if (++fade_pos_ >= fade_blocks_) {
        active_.store(b, std::memory_order_release);
        state_.store(kIdle, std::memory_order_release);
    }
}

}  // namespace kc
