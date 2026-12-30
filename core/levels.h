// levels.h - the host's dry, wet, output and bypass levels, smoothed.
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

}  // namespace kc
