#include "test_sound.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace kc {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;

inline std::uint32_t xorshift(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

inline float rand_bi(std::uint32_t& s) {
    return (float)(xorshift(s) >> 8) * (2.0f / 16777216.0f) - 1.0f;
}

// Raised-cosine fade factor in [0, 1].
inline float smoothstep_cos(double t) {
    if (t <= 0.0) return 0.0f;
    if (t >= 1.0) return 1.0f;
    return (float)(0.5 - 0.5 * std::cos(kPi * t));
}

void remove_mean_active(float* buf, int start, int end) {
    if (end <= start) return;
    double sum = 0.0;
    const int count = end - start;
    for (int i = start; i < end; ++i) sum += (double)buf[i];
    const float mean = (float)(sum / (double)count);
    for (int i = start; i < end; ++i) buf[i] -= mean;
}

void normalize_peak(float* buf, int n, float target) {
    float peak = 0.0f;
    for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(buf[i]));
    if (peak > 1e-9f) {
        const float g = target / peak;
        for (int i = 0; i < n; ++i) buf[i] *= g;
    }
}

void synth_guitar(float* out, int n, float fs, float* scratch, int scratch_len) {
    std::memset(out, 0, sizeof(float) * (std::size_t)n);

    // E minor chord: E2, B2, E3, G3, B3, E4, strummed ~15 ms apart.
    static constexpr double kFreqs[6] = {82.40689, 123.47083, 164.81378, 195.99772, 246.94165, 329.62756};
    static constexpr double kT60[6] = {2.7, 2.5, 2.4, 2.3, 2.15, 2.0};
    static constexpr double kGain[6] = {1.0, 0.92, 0.88, 0.88, 0.85, 0.88};
    static constexpr double kCutoffHz[6] = {3200.0, 3800.0, 4400.0, 5000.0, 5600.0, 6400.0};
    static constexpr double kPickPos[6] = {0.17, 0.19, 0.21, 0.23, 0.25, 0.27};
    static constexpr double kStrumStepS = 0.015;
    static constexpr int kTableN = 256;

    const double dfs = (double)fs;
    const int fade_in_len = std::max(1, (int)std::lround(0.002 * dfs));
    const int end_fade_start = std::min(n, (int)std::lround(3.3 * dfs));
    const int end_fade_end = std::min(n - 1, (int)std::lround(3.9 * dfs));

    for (int s = 0; s < 6; ++s) {
        const double f = kFreqs[s];
        const int start = (int)std::lround((double)s * kStrumStepS * dfs);
        if (start >= n - 1) continue;

        // Rate-independent pluck excitation sampled over one string period.
        std::uint32_t rng = 0x51A7BEEFu ^ (std::uint32_t)(s * 2654435761u + 1u);
        float exc[kTableN];
        double emean = 0.0;
        for (int i = 0; i < kTableN; ++i) {
            exc[i] = rand_bi(rng);
            emean += (double)exc[i];
        }
        emean /= (double)kTableN;
        for (int i = 0; i < kTableN; ++i) exc[i] -= (float)emean;

        // Subtle pick-position comb shaping + gentle fundamental body warmth.
        float shaped[kTableN];
        const int pick_off = std::max(1, (int)std::lround(kPickPos[s] * (double)kTableN));
        for (int i = 0; i < kTableN; ++i) {
            const float comb = exc[i] - 0.35f * exc[(i + kTableN - pick_off) % kTableN];
            const float fund = (float)std::sin(kTwoPi * (double)i / (double)kTableN);
            shaped[i] = 0.65f * comb + 0.35f * fund;
        }
        // Slight smoothing of the excitation table for warmth.
        for (int pass = 0; pass < 2; ++pass) {
            float prev = shaped[kTableN - 1];
            for (int i = 0; i < kTableN; ++i) {
                const float cur = shaped[i];
                const float next = shaped[(i + 1) % kTableN];
                shaped[i] = 0.25f * prev + 0.5f * cur + 0.25f * next;
                prev = cur;
            }
        }
        normalize_peak(shaped, kTableN, 1.0f);

        // 1-pole low-pass: H(e^jw) = lp_a / (1 - lp_b * e^-jw)
        const double w = kTwoPi * f / dfs;
        const double lp_a = 1.0 - std::exp(-kTwoPi * kCutoffHz[s] / dfs);
        const double lp_b = 1.0 - lp_a;
        const double re_den = 1.0 - lp_b * std::cos(w);
        const double im_den = lp_b * std::sin(w);
        const double lp_mag = lp_a / std::sqrt(re_den * re_den + im_den * im_den);
        const double lp_delay = std::atan2(im_den, re_den) / w;

        // Exact fractional delay via 1st-order Thiran allpass filter.
        const double period = dfs / f;
        const double rem = period - lp_delay;
        const int delay_int = std::max(2, (int)std::floor(rem - 0.5));
        const double frac_d = rem - (double)delay_int;
        const double ap_a = std::sin(0.5 * (1.0 - frac_d) * w) / std::sin(0.5 * (1.0 + frac_d) * w);

        // Per-period loop gain for a consistent T60 across sample rates.
        const double target_decay = std::pow(10.0, -3.0 / (kT60[s] * f));
        const float loop_g = (float)std::min(0.9998, target_decay / std::max(lp_mag, 1e-6));

        const int buf_len = std::min(scratch_len, delay_int + 16);
        if (buf_len <= delay_int + 2) continue;
        std::memset(scratch, 0, sizeof(float) * (std::size_t)buf_len);

        // Fill the delay line by linearly interpolating the rate-independent table.
        for (int i = 0; i < delay_int; ++i) {
            const double u = (double)i / (double)delay_int * (double)kTableN;
            const int i0 = ((int)u) % kTableN;
            const int i1 = (i0 + 1) % kTableN;
            const float fr = (float)(u - std::floor(u));
            scratch[i] = shaped[i0] + fr * (shaped[i1] - shaped[i0]);
        }

        int wp = delay_int;
        float lp_st = 0.0f;
        float ap_x1 = 0.0f;
        float ap_y1 = 0.0f;
        const float flp_a = (float)lp_a;
        const float fap_a = (float)ap_a;
        const float gain = (float)kGain[s];

        const int len = n - start;
        for (int i = 0; i < len; ++i) {
            int rp = wp - delay_int;
            if (rp < 0) rp += buf_len;
            const float raw = scratch[rp];

            lp_st += flp_a * (raw - lp_st);
            const float ap = fap_a * lp_st + ap_x1 - fap_a * ap_y1;
            ap_x1 = lp_st;
            ap_y1 = ap;

            const float y = loop_g * ap;
            scratch[wp] = (std::fabs(y) < 1e-25f) ? 0.0f : y;
            if (++wp >= buf_len) wp = 0;

            float env = 1.0f;
            if (i < fade_in_len) env = smoothstep_cos((double)i / (double)fade_in_len);
            out[start + i] += gain * env * raw;
        }
    }

    // Fade to exact silence well before period_s.
    for (int i = end_fade_start; i < n; ++i) {
        if (i >= end_fade_end) {
            out[i] = 0.0f;
        } else {
            const double t = (double)(i - end_fade_start) / (double)(end_fade_end - end_fade_start);
            out[i] *= (1.0f - smoothstep_cos(t));
        }
    }

    remove_mean_active(out, 1, std::max(1, end_fade_end));
    out[0] = 0.0f;
    out[n - 1] = 0.0f;
    normalize_peak(out, n, 0.5f);
}

void synth_drums(float* out, int n, float fs) {
    std::memset(out, 0, sizeof(float) * (std::size_t)n);
    const double dfs = (double)fs;

    // Kick at t = 0.0 s (ends silently by 0.7 s).
    const int kick_end = std::min(n - 1, (int)std::lround(0.70 * dfs));
    const int kick_fade_start = std::min(kick_end, (int)std::lround(0.55 * dfs));
    {
        const double f0 = 165.0;
        const double f1 = 50.0;
        const double tau_f = 0.032;
        const double tau_a = 0.175;
        const double att_s = 0.0015;
        for (int i = 0; i < kick_end; ++i) {
            const double t = (double)i / dfs;
            const double ph = kTwoPi * (f1 * t + (f0 - f1) * tau_f * (1.0 - std::exp(-t / tau_f)));
            const double click_ph = kTwoPi * 1200.0 * t;
            const double env = std::exp(-t / tau_a);
            const double att = (t < att_s) ? (double)smoothstep_cos(t / att_s) : 1.0;
            const double body = std::sin(ph);
            const double click = 0.18 * std::exp(-t / 0.004) * std::sin(click_ph);
            double v = std::tanh(1.5 * (body + click)) * env * att;
            if (i >= kick_fade_start && kick_end > kick_fade_start) {
                const double u = (double)(i - kick_fade_start) / (double)(kick_end - kick_fade_start);
                v *= (double)(1.0f - smoothstep_cos(u));
            }
            out[i] = (float)v;
        }
        remove_mean_active(out, 1, kick_end);
        out[0] = 0.0f;
        if (kick_end < n) out[kick_end] = 0.0f;
    }

    // Snare at t = 1.0 s (ends silently by 1.75 s).
    const int snare_start = (int)std::lround(1.0 * dfs);
    const int snare_end = std::min(n - 1, (int)std::lround(1.75 * dfs));
    const int snare_fade_start = std::min(snare_end, (int)std::lround(1.58 * dfs));
    if (snare_start < snare_end) {
        // Rate-independent snare wire noise generated at a fixed virtual rate (32 kHz).
        static constexpr double kNoiseRate = 32000.0;
        const int noise_len = (int)std::ceil(0.8 * kNoiseRate) + 4;
        std::uint32_t rng = 0x12345678u;
        float prev_n = rand_bi(rng);
        float cur_n = rand_bi(rng);
        int cur_idx = 0;

        // 1-pole HP (~1200 Hz) and LP (~9000 Hz) for crisp snare wires.
        const double hp_r = std::exp(-kTwoPi * 1200.0 / dfs);
        const double hp_g = 0.5 * (1.0 + hp_r);
        const double lp_a = 1.0 - std::exp(-kTwoPi * 9000.0 / dfs);
        double hp_x = 0.0, hp_y = 0.0, lp_y = 0.0;

        const double f0 = 230.0;
        const double f1 = 165.0;
        const double tau_f = 0.022;
        const double tau_tone = 0.065;
        const double tau_noise = 0.11;
        const double att_s = 0.001;

        for (int i = snare_start; i < snare_end; ++i) {
            const double u = (double)(i - snare_start) / dfs;
            const double pos = std::min(u * kNoiseRate, (double)(noise_len - 2));
            const int idx = (int)pos;
            while (cur_idx < idx) {
                prev_n = cur_n;
                cur_n = rand_bi(rng);
                ++cur_idx;
            }
            const float fr = (float)(pos - (double)idx);
            const double raw_noise = (double)(prev_n + fr * (cur_n - prev_n));

            const double hp = hp_g * (raw_noise - hp_x) + hp_r * hp_y;
            hp_x = raw_noise;
            hp_y = hp;
            lp_y += lp_a * (hp - lp_y);

            const double ph = kTwoPi * (f1 * u + (f0 - f1) * tau_f * (1.0 - std::exp(-u / tau_f)));
            const double tone = 0.55 * std::sin(ph) * std::exp(-u / tau_tone);
            const double wire = 0.75 * lp_y * std::exp(-u / tau_noise);
            const double att = (u < att_s) ? (double)smoothstep_cos(u / att_s) : 1.0;
            double v = (tone + wire) * att;
            if (i >= snare_fade_start && snare_end > snare_fade_start) {
                const double f = (double)(i - snare_fade_start) / (double)(snare_end - snare_fade_start);
                v *= (double)(1.0f - smoothstep_cos(f));
            }
            out[i] = (float)v;
        }
        remove_mean_active(out, snare_start + 1, snare_end);
        out[snare_start] = 0.0f;
        if (snare_end < n) out[snare_end] = 0.0f;
    }

    out[0] = 0.0f;
    out[n - 1] = 0.0f;
    normalize_peak(out, n, 0.5f);
}

}  // namespace

float TestSound::period_s(int kind) {
    switch (kind) {
        case kGuitar: return 4.0f;
        case kDrums: return 2.0f;
        default: return 0.0f;
    }
}

std::size_t TestSound::bytes_needed(float fs) {
    if (!std::isfinite(fs) || fs <= 0.0f) return 0;
    const std::size_t ng = (std::size_t)std::lround((double)period_s(kGuitar) * (double)fs);
    const std::size_t nd = (std::size_t)std::lround((double)period_s(kDrums) * (double)fs);
    return (ng + nd) * sizeof(float) + 256;
}

bool TestSound::init(Arena& a, float fs) {
    if (!std::isfinite(fs) || fs <= 0.0f) return false;
    const int ng = (int)std::lround((double)period_s(kGuitar) * (double)fs);
    const int nd = (int)std::lround((double)period_s(kDrums) * (double)fs);
    if (ng < 4 || nd < 4) return false;

    data_[kOff] = nullptr;
    len_[kOff] = 0;
    data_[kGuitar] = a.alloc<float>((std::size_t)ng);
    data_[kDrums] = a.alloc<float>((std::size_t)nd);
    if (a.failed() || !data_[kGuitar] || !data_[kDrums]) return false;
    len_[kGuitar] = ng;
    len_[kDrums] = nd;

    // Reuse drums buffer as scratch for the Karplus-Strong delay line.
    synth_guitar(data_[kGuitar], ng, fs, data_[kDrums], nd);
    synth_drums(data_[kDrums], nd, fs);

    want_.store(kOff, std::memory_order_relaxed);
    kind_ = kOff;
    pos_ = 0;
    old_kind_ = kOff;
    old_pos_ = 0;
    fade_ = 0;
    fade_len_ = std::max(1, (int)std::lround(0.010f * fs));
    return true;
}

void TestSound::add(float* x, int n) {
    if (!x || n <= 0) return;
    int w = want_.load(std::memory_order_relaxed);
    if (w < 0 || w >= kKinds) w = kOff;
    if (w != kind_) {
        if (kind_ != kOff && data_[kind_] && len_[kind_] > 0) {
            old_kind_ = kind_;
            old_pos_ = pos_;
            fade_ = fade_len_;
        }
        kind_ = w;
        pos_ = 0;
    }
    if (kind_ == kOff && fade_ <= 0) return;
    for (int i = 0; i < n; ++i) {
        float s = 0.0f;
        if (kind_ != kOff && data_[kind_] && len_[kind_] > 0) {
            s += data_[kind_][pos_];
            if (++pos_ >= len_[kind_]) pos_ = 0;
        }
        if (fade_ > 0) {
            if (old_kind_ != kOff && data_[old_kind_] && len_[old_kind_] > 0) {
                const float g = (float)fade_ / (float)fade_len_;
                s += g * data_[old_kind_][old_pos_];
                if (++old_pos_ >= len_[old_kind_]) old_pos_ = 0;
            }
            if (--fade_ <= 0) old_kind_ = kOff;
        }
        x[i] += s;
    }
}

}  // namespace kc
