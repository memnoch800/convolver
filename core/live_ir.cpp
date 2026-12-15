#include "live_ir.h"

#include <cmath>

namespace kc {

bool LiveIr::init(Arena& a, int max_window) {
    if (max_window < 1) max_window = 1;
    unsigned cap = 1;
    while (cap < 2u * (unsigned)max_window) cap <<= 1;
    ring_ = a.alloc<float>(cap);
    buf_ = a.alloc<float>((std::size_t)max_window);
    mask_ = cap - 1;
    max_window_ = max_window;
    reset();
    return !a.failed();
}

void LiveIr::reset() {
    if (ring_)
        for (unsigned i = 0; i <= mask_; ++i) ring_[i] = 0.0f;
    write_.store(0, std::memory_order_release);
    last_update_ = 0;
    have_update_ = false;
    have_at_ = false;
    muted_ = false;
    last_len_ = 0;
    last_rms_ = 0.0f;
}

void LiveIr::push(const float* x, int n) {
    unsigned w = write_.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i) ring_[(w + (unsigned)i) & mask_] = x[i];
    write_.store(w + (unsigned)n, std::memory_order_release);
}

int LiveIr::poll(IrTarget& sw, const LiveIrParams& p) {
    const unsigned now = write_.load(std::memory_order_acquire);
    const unsigned upd = p.update < 1 ? 1u : (unsigned)p.update;
    if (have_update_ && now - last_update_ < upd) return kWaiting;
    // The snapshot ends at w: now, or the position asked for by force_at().
    unsigned w = now;
    if (have_at_) {
        const int ahead = (int)(at_ - now);
        if (ahead > 0 && ahead <= max_window_) return kWaiting;  // not pushed yet
        // Keep at least (ring - max_window) / 2 samples of slack for the copy.
        if (ahead <= 0 && now - at_ <= (mask_ + 1u - (unsigned)max_window_) / 2u) w = at_;
    }
    if (sw.busy()) return kBusy;
    float rate = p.rate;
    if (!(rate >= 0.25f)) rate = 0.25f;  // also catches NaN
    if (rate > 4.0f) rate = 4.0f;
    int len = p.window;
    if (len > max_window_) len = max_window_;
    if ((double)len * rate > (double)max_window_) len = (int)((double)max_window_ / rate);
    if (len < 1) len = 1;
    // The last len * rate samples, oldest first: the response starts with
    // what was heard that long ago and ends with the newest sample.
    double e = 0.0;
    if (rate == 1.0f) {
        const unsigned start = w - (unsigned)len;
        for (int i = 0; i < len; ++i) {
            const float v = ring_[(start + (unsigned)i) & mask_];
            buf_[i] = v;
            e += (double)v * v;
        }
    } else {
        // Output i reads input position (i - (len - 1)) * rate before the
        // newest sample, so the last output is the newest input.
        const unsigned newest = w - 1u;
        for (int i = 0; i < len; ++i) {
            const double back = (double)(len - 1 - i) * rate;
            const unsigned k = (unsigned)back;
            const float f = (float)(back - k);
            const float a = ring_[(newest - k) & mask_];
            const float b = ring_[(newest - k - 1u) & mask_];
            const float v = a + f * (b - a);
            buf_[i] = v;
            e += (double)v * v;
        }
    }
    const bool was_at = have_at_ && w == at_;
    last_update_ = now;
    have_update_ = true;
    have_at_ = false;
    last_rms_ = (float)std::sqrt(e / len);
    if (last_rms_ < p.gate_rms) {
        if (!p.mute_on_silence) return kSilentHold;
        if (muted_) return kSilentMuted;
        const float zero = 0.0f;
        if (!sw.try_load(&zero, 1)) return kBusy;
        muted_ = true;
        last_len_ = 1;
        buf_[0] = 0.0f;
        return kSilentMuted;
    }
    // Raised-cosine edges so the window does not start or end with a step.
    int edge = p.edge;
    if (edge > len / 2) edge = len / 2;
    for (int i = 0; i < edge; ++i) {
        const float g = 0.5f - 0.5f * (float)std::cos(3.14159265358979 * (i + 0.5) / edge);
        buf_[i] *= g;
        buf_[len - 1 - i] *= g;
    }
    if (p.normalize) {
        double ee = 0.0;
        for (int i = 0; i < len; ++i) ee += (double)buf_[i] * buf_[i];
        if (ee > 0.0) {
            const float k = (float)(1.0 / std::sqrt(ee));
            for (int i = 0; i < len; ++i) buf_[i] *= k;
        }
    }
    if (!sw.try_load(buf_, len)) {
        have_update_ = false;  // try again at the next poll
        have_at_ = was_at;
        return kBusy;
    }
    muted_ = false;
    last_len_ = len;
    return kLoaded;
}

}  // namespace kc
