// ir_target.h - what a writer (live snapshots, the canvas worker) needs from
// a convolver that swaps impulse responses with a crossfade. Implemented by
// IrSwitcher (uniform partitions, one block of latency) and ZlConvolver
// (zero latency, non-uniform partitions).
#pragma once

namespace kc {

enum class FadeShape { Linear, EqualPower };

// A response that is a window of a sample stream (live snapshots), passed
// by reference instead of as a shaped copy:
//   h[i] = gain * shaped(i),  shaped(i) = ring[(start + i) & mask] * e(i)
// where e(i) = edge_table[i] over the first `edge` samples, mirrored over
// the last `edge` samples, and 1 in between (edge <= length / 2).
struct WindowRef {
    const float* ring = nullptr;
    unsigned mask = 0;
    unsigned start = 0;  // stream position of h[0]
    int length = 0;
    int edge = 0;
    const float* edge_table = nullptr;
    float gain = 1.0f;
    float shaped(int i) const {
        float v = ring[(start + (unsigned)i) & mask];
        if (i < edge) v *= edge_table[i];
        else if (i >= length - edge) v *= edge_table[length - 1 - i];
        return v;
    }
};

class IrTarget {
public:
    // Length and shape of the crossfades started by later try_load() calls.
    // Linear keeps the sum exact for identical or correlated responses;
    // equal-power (cos/sin) keeps the level of unrelated responses.
    virtual void set_fade(int fade_blocks, FadeShape shape) = 0;
    // Returns false (and changes nothing) while a previous change runs.
    virtual bool try_load(const float* h, int length) = 0;
    virtual bool busy() const = 0;
    // Optional: load a stream window by reference (same result as
    // try_load() of the shaped, scaled copy, to rounding). A target that
    // supports it can reuse work from the previous window when the window
    // has only slid along the stream.
    virtual bool supports_window() const { return false; }
    virtual bool try_load_window(const WindowRef&) { return false; }

protected:
    ~IrTarget() = default;
};

}  // namespace kc
