// zl_dual.h - two zero-latency convolvers with different layouts, so each
// response gets the cheaper one for its length.
//
// ZlConvolver's largest FFT stage sets a trade-off: a small one (512) brings
// a whole new response in within about 40 ms but costs more CPU on long
// responses; a large one (4096) is cheap on long responses but their tail
// takes up to about 250 ms to change. ZlDual holds one of each:
//
//   short_  largest stage 512, responses up to split_len (live snapshots,
//           rooms, short reverbs)
//   long_   largest stage 4096 (8192 cap), responses up to max_len
//
// Both always run on the same input (so either has the full input history
// when it takes over); the one not in use holds an empty response and costs
// only its forward FFTs. A response that changes from one to the other is
// loaded into the new one while the old one loads an empty response: the two
// fades together are a crossfade from the old response to the new one.
//
// Same rules as ZlConvolver: memory only in init(), no locks, no threads.
#pragma once
#include <cstddef>

#include "zl_convolver.h"

namespace kc {

class ZlDual : public IrTarget {
public:
    static constexpr int kShortStage = 512;
    static constexpr int kLongStage = 8192;

    static std::size_t bytes_needed(int block, int max_len, int split_len, int max_chunk);
    // split_len: longest response for the short layout (<= max_len);
    // max_chunk: largest n passed to process().
    bool init(Arena& a, int block, int max_len, int split_len, int fade_blocks, int max_chunk);

    // Writer side (IrTarget).
    void set_fade(int fade_blocks, FadeShape shape) override;
    bool try_load(const float* h, int length) override;
    bool busy() const override { return short_.busy() || long_.busy(); }

    // Audio side: n <= max_chunk; in and out may be the same buffer.
    void process(const float* in, float* out, int n);
    // Audio side, stopped: forget the input history.
    void reset_state();

    // Writer side: whether the last response loaded went to the long layout.
    bool long_active() const { return long_active_; }
    int split_length() const { return split_; }
    int max_length() const { return long_.max_length(); }
    const ZlConvolver& short_conv() const { return short_; }
    const ZlConvolver& long_conv() const { return long_; }

private:
    ZlConvolver short_, long_;
    float* tmp_ = nullptr;
    int max_chunk_ = 0, split_ = 0;
    bool long_active_ = false;  // writer side
};

}  // namespace kc
