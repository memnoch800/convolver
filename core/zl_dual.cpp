#include "zl_dual.h"

namespace kc {

std::size_t ZlDual::bytes_needed(int block, int max_len, int split_len, int max_chunk) {
    if (split_len > max_len) split_len = max_len;
    return ZlConvolver::bytes_needed(block, split_len, kShortStage) +
           ZlConvolver::bytes_needed(block, max_len, kLongStage) + (std::size_t)max_chunk * 4 + 2 * 64;
}

bool ZlDual::init(Arena& a, int block, int max_len, int split_len, int fade_blocks, int max_chunk) {
    if (split_len > max_len) split_len = max_len;
    if (split_len < 1 || max_chunk < 1) return false;
    split_ = split_len;
    max_chunk_ = max_chunk;
    long_active_ = false;
    if (!short_.init(a, block, split_len, fade_blocks, kShortStage)) return false;
    if (!long_.init(a, block, max_len, fade_blocks, kLongStage)) return false;
    tmp_ = a.alloc<float>((std::size_t)max_chunk);
    return !a.failed();
}

void ZlDual::set_fade(int fade_blocks, FadeShape shape) {
    short_.set_fade(fade_blocks, shape);
    long_.set_fade(fade_blocks, shape);
}

bool ZlDual::try_load(const float* h, int length) {
    // Single writer: when neither is busy, both loads below succeed.
    if (short_.busy() || long_.busy()) return false;
    const bool to_long = length > split_;
    ZlConvolver& target = to_long ? long_ : short_;
    if (to_long == long_active_) return target.try_load(h, length);
    ZlConvolver& other = to_long ? short_ : long_;
    if (!target.try_load(h, length)) return false;
    const float zero = 0.0f;
    other.try_load(&zero, 0);  // fades out while target fades in
    long_active_ = to_long;
    return true;
}

void ZlDual::process(const float* in, float* out, int n) {
    int i = 0;
    while (i < n) {
        int c = n - i;
        if (c > max_chunk_) c = max_chunk_;
        // long_ first: short_ may write out over in.
        long_.process(in + i, tmp_, c);
        short_.process(in + i, out + i, c);
        for (int j = 0; j < c; ++j) out[i + j] += tmp_[j];
        i += c;
    }
}

void ZlDual::reset_state() {
    short_.reset_state();
    long_.reset_state();
}

}  // namespace kc
