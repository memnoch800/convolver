// levels.h - the host's dry, wet, output and bypass levels, smoothed, and the
// output limiter.
#pragma once
#include <cmath>

namespace kc {

// Levels glide over about 10 ms, so turning a knob never clicks.
struct Levels {
    float dry = -1.0f, wet = 0.0f, out = 0.0f, byp = 0.0f;  // dry < 0: not started
    static float speed(float fs) { return 1.0f - std::exp(-1.0f / (0.01f * fs)); }
    // One sample towards the wanted values; a = speed(fs).
    void step(float d, float w, float o, float b, float a) {
        if (dry < 0.0f) {
            dry = d;
            wet = w;
            out = o;
            byp = b;
            return;
        }
        auto go = [a](float& v, float t) {
            v += a * (t - v);
            if (std::fabs(t - v) < 3e-5f) v = t;  // smaller steps are lost to rounding
        };
        go(dry, d);
        go(wet, w);
        go(out, o);
        go(byp, b);
    }
    // in: the input now; dry_in: the input delayed like the effect; fx: the effect.
    float mix(float in, float dry_in, float fx) const {
        return out * (byp * in + (1.0f - byp) * (wet * fx + dry * dry_in));
    }
};

// Holds the output at or below full scale (0 dBFS) without latency: the gain drops at
// once when a peak comes and returns within about 150 ms. Below full scale it
// changes nothing. Both channels share the gain, so the image stays put.
struct Limiter {
    static constexpr float kCeiling = 1.0f;
    float g = 1.0f;
    static float speed(float fs) { return 1.0f - std::exp(-1.0f / (0.05f * fs)); }
    // keep: 1 = leave the sound alone (bypassed), 0 = limit. a = speed(fs).
    void process(float& l, float& r, float keep, float a) {
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        const float pk = std::fmax(std::fabs(l), std::fabs(r));
        g += a * (1.0f - g);
        if (g > 0.9999f) g = 1.0f;
        if (pk * g > kCeiling) g = kCeiling / pk;
        if (keep >= 1.0f) return;
        const float k = g + keep * (1.0f - g);
        l *= k;
        r *= k;
    }
};

}  // namespace kc
