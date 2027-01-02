#include "chord_ear.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace kcui {

bool ChordEar::listen(const float* x, int n, float fs, float* pc) {
    int N = 4096;
    while (N < n) N *= 2;
    std::vector<std::complex<float>> a((std::size_t)N);
    double e = 0.0;
    for (int i = 0; i < n; ++i) {
        const float w = 0.5f - 0.5f * std::cos(6.2831853f * (float)i / (float)n);
        a[(std::size_t)i] = w * x[i];
        e += (double)x[i] * x[i];
    }
    if (!(e / n > 1e-7)) return false;  // below -70 dB
    // Noise or a cymbal has just come in: mostly above 1.8 kHz, where notes have little.
    double late = 0.0, rough = 0.0;
    for (int i = n - n / 4; i < n; ++i) late += (double)x[i] * x[i], rough += (double)(x[i] - x[i - 1]) * (x[i] - x[i - 1]);
    if (late > 0.01 * e && rough > 0.8 * late) return false;
    for (int i = 1, j = 0; i < N; ++i) {
        int b = N >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) std::swap(a[(std::size_t)i], a[(std::size_t)j]);
    }
    for (int L = 2; L <= N; L *= 2) {
        const std::complex<float> r = std::polar(1.0f, -6.2831853f / (float)L);
        for (int i = 0; i < N; i += L) {
            std::complex<float> w = 1.0f;
            for (int k = 0; k < L / 2; ++k, w *= r) {
                const auto u = a[(std::size_t)(i + k)], v = a[(std::size_t)(i + k + L / 2)] * w;
                a[(std::size_t)(i + k)] = u + v;
                a[(std::size_t)(i + k + L / 2)] = u - v;
            }
        }
    }
    // Peaks between 60 Hz and 1.8 kHz, the low ones first in weight: overtones count less.
    const float df = fs / (float)N;
    const int lo = std::max(3, (int)(60.0f / df)), hi = std::min(N / 2 - 3, (int)(1800.0f / df));
    std::vector<float> m((std::size_t)N / 2);
    double all = 0.0;
    float top = 0.0f;
    for (int k = lo - 2; k <= hi + 2; ++k) {
        m[(std::size_t)k] = std::abs(a[(std::size_t)k]);
        all += (double)m[(std::size_t)k] * m[(std::size_t)k];
        top = std::max(top, m[(std::size_t)k]);
    }
    std::fill(pc, pc + 12, 0.0f);
    struct Peak { float f, m; };
    std::vector<Peak> ps;
    double in_peaks = 0.0;
    for (int k = lo; k <= hi; ++k) {
        const float q = m[(std::size_t)k], l = m[(std::size_t)k - 1], r = m[(std::size_t)k + 1];
        if (!(q > l && q >= r && q > 0.03f * top)) continue;
        const float d = 0.5f * (l - r) / (l - 2.0f * q + r + 1e-20f);
        ps.push_back({((float)k + d) * df, q});
    }
    std::sort(ps.begin(), ps.end(), [](const Peak& p, const Peak& q) { return p.m > q.m; });
    if (ps.size() > 24) ps.resize(24);
    // A tone stands in a few lines of the spectrum, a drum or noise is spread over all.
    const int half = std::max(2, (int)std::lround(2.0f * fs / (float)n / df));
    std::vector<char> seen(m.size(), 0);
    for (std::size_t i = 0; i < ps.size(); ++i)
        for (int k = (int)std::lround(ps[i].f / df) - half, e1 = k + 2 * half; k <= e1; ++k)
            if (k >= lo && k <= hi && !seen[(std::size_t)k]) {
                seen[(std::size_t)k] = 1;
                in_peaks += (double)m[(std::size_t)k] * m[(std::size_t)k];
            }
    if (!(in_peaks > 0.85 * all)) return false;
    for (const Peak& p : ps) {
        // An overtone of a stronger, lower peak says little about the chord.
        float w = std::sqrt(p.m / top);
        for (const Peak& q : ps) {
            const float r = p.f / q.f, h = std::round(r);
            if (h >= 2.0f && h <= 8.0f && std::fabs(r / h - 1.0f) < 0.012f && q.m > 0.5f * p.m) { w *= 0.3f; break; }
        }
        const float note = 69.0f + 12.0f * std::log2(p.f / 440.0f), near = std::round(note);
        w *= std::max(0.0f, 1.0f - 1.6f * std::fabs(note - near));
        pc[(((int)near % 12) + 12) % 12] += w;
    }
    const float best = *std::max_element(pc, pc + 12);
    if (!(best > 0.0f)) return false;
    for (int i = 0; i < 12; ++i) pc[i] = std::clamp((pc[i] / best - 0.22f) / 0.3f, 0.0f, 1.0f);
    return true;
}

bool ChordEar::tick(const kc::InputTap& tap, float fs, float dt) {
    wait_ -= dt;
    if (wait_ <= 0.0f) {
        wait_ = 0.06f;
        const float rate = fs / kc::InputTap::kEvery;
        const int n = std::clamp((int)(0.34f * rate), 256, kc::InputTap::kLen - 256);
        std::vector<float> x((std::size_t)n);
        float pc[12];
        if (tap.last(x.data(), n) && listen(x.data(), n, rate, pc)) {
            // Believed when it holds still: where music turns into noise, or one chord into
            // the next, a single look sees notes that nobody played.
            float d = 0.0f;
            for (int i = 0; i < 12; ++i) d = std::max(d, std::fabs(pc[i] - was_[i]));
            std::copy(pc, pc + 12, was_);
            if (d < 0.6f) {
                // Notes of a broken chord stay for about half a second.
                for (int i = 0; i < 12; ++i) to_[i] = pc[i] > 0.86f * to_[i] ? pc[i] : to_[i] > 0.1f ? 0.86f * to_[i] : 0.0f;
                if (!any_) std::copy(pc, pc + 12, w_);
                any_ = true;
            }
        } else {
            std::fill(was_, was_ + 12, -1.0f);
        }
    }
    const float k = 1.0f - std::exp(-std::max(0.0f, dt) / 0.12f);
    for (int i = 0; i < 12; ++i) {
        w_[i] += k * (to_[i] - w_[i]);
        if (std::fabs(w_[i] - to_[i]) < 0.02f) w_[i] = to_[i];
    }
    return any_;
}

}  // namespace kcui
