// ir_target.h - what a writer (live snapshots, the canvas worker) needs from
// a convolver that swaps impulse responses with a crossfade. Implemented by
// IrSwitcher (uniform partitions, one block of latency) and ZlConvolver
// (zero latency, non-uniform partitions).
#pragma once

namespace kc {

enum class FadeShape { Linear, EqualPower };

class IrTarget {
public:
    // Length and shape of the crossfades started by later try_load() calls.
    // Linear keeps the sum exact for identical or correlated responses;
    // equal-power (cos/sin) keeps the level of unrelated responses.
    virtual void set_fade(int fade_blocks, FadeShape shape) = 0;
    // Returns false (and changes nothing) while a previous change runs.
    virtual bool try_load(const float* h, int length) = 0;
    virtual bool busy() const = 0;

protected:
    ~IrTarget() = default;
};

}  // namespace kc
