#include "fx.h"
#include "fx_scenes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace kc {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline float db_to_lin(float db) { return std::pow(10.0f, db * 0.05f); }

inline std::uint32_t xorshift(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}
inline float rand_bi(std::uint32_t& s) { return (float)(xorshift(s) >> 8) * (2.0f / 16777216.0f) - 1.0f; }

// Parameter tables. Plain units; see fx.h for the scales.
const FxParamInfo kResponseP[] = {
    {"Gain", -24.0f, 24.0f, 0.0f, 0, "dB", nullptr},
};
const FxParamInfo kShaperP[] = {
    {"Drive", -24.0f, 36.0f, 0.0f, 0, "dB", nullptr},
    {"Bias", -1.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Output", -36.0f, 12.0f, 0.0f, 0, "dB", nullptr},
};
const FxParamInfo kMotionP[] = {
    {"Rate", 0.01f, 12.0f, 0.5f, 1, "Hz", nullptr},
    {"Depth", 0.0f, 20.0f, 2.0f, 0, "ms", nullptr},
    {"Delay", 0.1f, 60.0f, 7.0f, 1, "ms", nullptr},
    {"Voices", 1.0f, 4.0f, 2.0f, 2, "", nullptr},
    {"Feedback", -0.95f, 0.95f, 0.0f, 0, "", nullptr},
    {"Spread", 0.0f, 1.0f, 0.5f, 0, "", nullptr},
};
const FxParamInfo kFilterP[] = {
    {"Type", 0.0f, 4.0f, 0.0f, 4, "", "Low-pass|Band-pass|High-pass|Notch|Peak"},
    {"Cutoff", 20.0f, 20000.0f, 1000.0f, 1, "Hz", nullptr},
    {"Resonance", 0.0f, 1.0f, 0.3f, 0, "", nullptr},
    {"Peak gain", -24.0f, 24.0f, 6.0f, 0, "dB", nullptr},
};
const FxParamInfo kSpectralP[] = {
    {"FFT size", 0.0f, 3.0f, 2.0f, 4, "", "256|512|1024|2048"},
    {"Map length", 0.0f, 32.0f, 4.0f, 0, "beats", nullptr},
    {"Map position", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Map depth", 0.0f, 1.0f, 1.0f, 0, "", nullptr},
    {"Freeze", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Smear", 0.0f, 0.99f, 0.0f, 0, "", nullptr},
    {"Scramble", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Shift", -24.0f, 24.0f, 0.0f, 0, "st", nullptr},
    {"Cross", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
};
const FxParamInfo kMorphP[] = {
    {"Position", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Gain", -24.0f, 24.0f, 0.0f, 0, "dB", nullptr},
    {"Glide", 0.0f, 500.0f, 20.0f, 0, "ms", nullptr},
};
const FxParamInfo kHarmonicP[] = {
    {"Drive", -24.0f, 24.0f, 0.0f, 0, "dB", nullptr},
    {"1st", 0.0f, 2.0f, 1.0f, 0, "", nullptr},
    {"2nd", 0.0f, 2.0f, 0.3f, 0, "", nullptr},
    {"3rd", 0.0f, 2.0f, 0.2f, 0, "", nullptr},
    {"4th", 0.0f, 2.0f, 0.1f, 0, "", nullptr},
    {"First frame", 1.0f, 8.0f, 1.0f, 2, "", nullptr},
    {"Output", -24.0f, 12.0f, 0.0f, 0, "dB", nullptr},
};
const FxParamInfo kKernelP[] = {
    {"Drive", -24.0f, 24.0f, 0.0f, 0, "dB", nullptr},
    {"Spacing", 1.0f, 64.0f, 4.0f, 2, "smp", nullptr},
    {"Rank", 1.0f, 16.0f, 6.0f, 2, "", nullptr},
    {"Output", -36.0f, 24.0f, 0.0f, 0, "dB", nullptr},
};
const FxParamInfo kEchoP[] = {
    {"Time", 20.0f, 2000.0f, 375.0f, 1, "ms", nullptr},
    {"Repeats", 0.0f, 0.95f, 0.35f, 0, "", nullptr},
    {"Level", 0.0f, 1.0f, 0.5f, 0, "", nullptr},
    {"Tone", 500.0f, 20000.0f, 6000.0f, 1, "Hz", nullptr},
    {"Low cut", 20.0f, 1000.0f, 120.0f, 1, "Hz", nullptr},
    {"Sync", 0.0f, 1.0f, 0.0f, 3, "", nullptr},
    {"Note", 0.0f, 6.0f, 3.0f, 4, "", "1/16|1/8 triplet|1/8|1/8 dotted|1/4|1/4 dotted|1/2"},
};
// Every knob has the name it has on the other pedals.
const FxParamInfo kTalkboxP[] = {
    {"Drive", 0.0f, 36.0f, 12.0f, 0, "dB", nullptr},
    {"Position", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Resonance", 0.0f, 1.0f, 0.5f, 0, "", nullptr},
    {"Shift", -12.0f, 12.0f, 0.0f, 0, "st", nullptr},
    {"Cross", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Output", -24.0f, 24.0f, 0.0f, 0, "dB", nullptr},
};
const FxParamInfo kFeedbackP[] = {
    {"Amount", 0.0f, 1.1f, 0.5f, 0, "", nullptr},
    {"Delay", 1.0f, 2000.0f, 250.0f, 1, "ms", nullptr},
    {"Damping", 200.0f, 20000.0f, 6000.0f, 1, "Hz", nullptr},
    {"Drive", 0.0f, 1.0f, 0.2f, 0, "", nullptr},
    {"Low cut", 10.0f, 1000.0f, 40.0f, 1, "Hz", nullptr},
};

template <int N>
constexpr int count_of(const FxParamInfo (&)[N]) {
    return N;
}

}  // namespace

const FxParamInfo* fx_params(int type) {
    switch (type) {
        case kFxResponse: return kResponseP;
        case kFxShaper: return kShaperP;
        case kFxMotion: return kMotionP;
        case kFxFilter: return kFilterP;
        case kFxSpectral: return kSpectralP;
        case kFxMorph: return kMorphP;
        case kFxHarmonic: return kHarmonicP;
        case kFxKernel: return kKernelP;
        case kFxEcho: return kEchoP;
        case kFxTalkbox: return kTalkboxP;
        case kFxFeedback: return kFeedbackP;
        default: return nullptr;
    }
}

int fx_param_count(int type) {
    switch (type) {
        case kFxResponse: return count_of(kResponseP);
        case kFxShaper: return count_of(kShaperP);
        case kFxMotion: return count_of(kMotionP);
        case kFxFilter: return count_of(kFilterP);
        case kFxSpectral: return count_of(kSpectralP);
        case kFxMorph: return count_of(kMorphP);
        case kFxHarmonic: return count_of(kHarmonicP);
        case kFxKernel: return count_of(kKernelP);
        case kFxEcho: return count_of(kEchoP);
        case kFxTalkbox: return count_of(kTalkboxP);
        case kFxFeedback: return count_of(kFeedbackP);
        default: return 0;
    }
}

const char* fx_type_name(int type) {
    switch (type) {
        case kFxResponse: return "Reverb";
        case kFxShaper: return "Distortion";
        case kFxMotion: return "Chorus";
        case kFxFilter: return "Filter";
        case kFxSpectral: return "Spectrum";
        case kFxMorph: return "Morph";
        case kFxHarmonic: return "Amp model";
        case kFxKernel: return "Grit";
        case kFxEcho: return "Echo";
        case kFxTalkbox: return "Talkbox";
        case kFxFeedback: return "Feedback";
        default: return "None";
    }
}

float fx_to_plain(const FxParamInfo& p, float n) {
    n = std::clamp(n, 0.0f, 1.0f);
    switch (p.scale) {
        case 1: return p.lo * std::pow(p.hi / p.lo, n);
        case 2:
        case 4: return std::round(p.lo + n * (p.hi - p.lo));
        case 3: return n >= 0.5f ? p.hi : p.lo;
        default: return p.lo + n * (p.hi - p.lo);
    }
}

float fx_to_norm(const FxParamInfo& p, float v) {
    if (p.hi == p.lo) return 0.0f;
    if (p.scale == 1) return std::clamp(std::log(std::max(v, p.lo) / p.lo) / std::log(p.hi / p.lo), 0.0f, 1.0f);
    return std::clamp((v - p.lo) / (p.hi - p.lo), 0.0f, 1.0f);
}

void FxSettings::defaults(FxSlot& s, int type) {
    s = FxSlot();
    s.type = type;
    s.on = true;
    s.mix = 1.0f;
    const FxParamInfo* p = fx_params(type);
    const int n = fx_param_count(type);
    for (int i = 0; i < n; ++i) s.p[i] = fx_to_norm(p[i], p[i].def);
    if (type == kFxMotion) s.mix = 0.5f;
    if (type == kFxFeedback) s.on = false;
}

FxSettings::FxSettings() {
    for (int i = 0; i < kFxSlots; ++i) slot[i] = FxSlot();
    defaults(slot[0], kFxResponse);
    defaults(feedback, kFxFeedback);
    lfo[1].shape = kLfoTriangle;
    lfo[1].sync = true;
    lfo[1].beats = 4.0f;
    env[1].source = kEnvSidechain;
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < kFxCurveN; ++i) curve[k][i] = -1.0f + 2.0f * (float)i / (float)(kFxCurveN - 1);
    for (int k = 0; k < 2; ++k)
        for (int i = 0; i < kFxMapT * kFxMapF; ++i) map[k][i] = 0.0f;
    // The defaults of desktop/shared/shape.cpp, normalized.
    static const float sh[kShapeKnobs] = {0.400219f, 1.0f / 6.0f, 0.0f, 0.0f, 0.05f, 0.0f, 0.0f, 0.0f,
                                          0.64193f, 0.3f, 0.0f, 0.3f, 0.4f, 0.62f, 0.57f, 0.5f, 0.15f, 0.8f};
    for (int k = 0; k < kShapeKnobs; ++k) shape[k] = sh[k];
}

// ------------------------------------------------------------------ automation
float fx_auto_get(const FxSettings& s, int id) {
    if (id < 0 || id >= kAutoCount) return 0.0f;
    if (id < kAutoScene) return s.macro[id - kAutoMacro];
    if (id == kAutoScene) return s.scene_pos;
    if (id == kAutoWidth) return s.width;
    if (id == kAutoFbOn) return s.feedback.on ? 1.0f : 0.0f;
    if (id < kAutoPedal) return s.feedback.p[id - kAutoFb];
    if (id >= kAutoShape) return s.shape[id - kAutoShape];
    const FxSlot& sl = s.slot[(id - kAutoPedal) / kAutoPerPedal];
    const int k = (id - kAutoPedal) % kAutoPerPedal;
    return k == 0 ? (sl.on ? 1.0f : 0.0f) : k == 1 ? sl.mix : sl.p[k - 2];
}

void fx_auto_set(FxSettings& s, int id, float v) {
    if (id < 0 || id >= kAutoCount || !(v >= 0.0f)) return;
    v = std::min(v, 1.0f);
    if (id < kAutoScene) s.macro[id - kAutoMacro] = v;
    else if (id == kAutoScene) {
        if (std::fabs(v - s.scene_pos) < 1e-5f) return;  // not moved: the board may have been changed since
        s.scene_pos = v;
        fx_scene_apply(s.scene, v, s);
    } else if (id == kAutoWidth) s.width = v;
    else if (id == kAutoFbOn) s.feedback.on = v >= 0.5f;
    else if (id < kAutoPedal) s.feedback.p[id - kAutoFb] = v;
    else if (id >= kAutoShape) s.shape[id - kAutoShape] = v;
    else {
        FxSlot& sl = s.slot[(id - kAutoPedal) / kAutoPerPedal];
        const int k = (id - kAutoPedal) % kAutoPerPedal;
        if (k == 0) sl.on = v >= 0.5f;
        else if (k == 1) sl.mix = v;
        else sl.p[k - 2] = v;
    }
}

// ------------------------------------------------------------------ stereo spread
namespace {
constexpr float kWidenMs[4] = {7.1f, 2.3f, 5.9f, 9.7f};
int widen_len(int k, float fs) { return std::max(1, (int)(kWidenMs[k] * 0.001f * fs)); }
}  // namespace

std::size_t FxWiden::bytes_needed(float fs) {
    std::size_t b = 0;
    for (int k = 0; k < kStages; ++k) b += sizeof(float) * (std::size_t)widen_len(k, fs) + 128;
    return b;
}

bool FxWiden::init(Arena& a, float fs) {
    for (int k = 0; k < kStages; ++k) {
        len_[k] = widen_len(k, fs);
        buf_[k] = a.alloc<float>((std::size_t)len_[k]);
        if (!buf_[k]) return false;
    }
    rate_ = 1.0f / (0.02f * fs);
    warm_len_ = (int)(0.06f * fs);
    dirty_ = true;
    reset();
    return true;
}

void FxWiden::reset() {
    if (dirty_)
        for (int k = 0; k < kStages; ++k)
            if (buf_[k]) std::memset(buf_[k], 0, sizeof(float) * (std::size_t)len_[k]);
    dirty_ = false;
    w_ = 0.0f;
}

void FxWiden::process(float w, float* x, int n) {
    if (w == 0.0f && w_ == 0.0f) {
        reset();
        return;
    }
    if (!dirty_) {
        warm_ = warm_len_;
        in_ = 0.0f;
    }
    dirty_ = true;
    if (warm_ > 0) {
        warm_ -= n;
        w = 0.0f;
    }
    w = std::clamp(w, w_ - rate_ * (float)n, w_ + rate_ * (float)n);
    const float w0 = w_, dw = (w - w0) / (float)n;
    const float g0 = 1.0f / std::sqrt(1.0f + w0 * w0), dg = (1.0f / std::sqrt(1.0f + w * w) - g0) / (float)n;
    for (int i = 0; i < n; ++i) {
        float d = buf_[0][at_[0]];
        in_ = std::min(1.0f, in_ + rate_);
        buf_[0][at_[0]] = in_ * x[i];
        if (++at_[0] >= len_[0]) at_[0] = 0;
        for (int k = 1; k < kStages; ++k) {
            float& z = buf_[k][at_[k]];
            const float v = d - 0.6f * z, y = z + 0.6f * v;
            z = v;
            d = y;
            if (++at_[k] >= len_[k]) at_[k] = 0;
        }
        x[i] = (x[i] + (w0 + dw * (float)(i + 1)) * d) * (g0 + dg * (float)(i + 1));
    }
    w_ = w;
}

// ------------------------------------------------------------------ mailbox
std::uint32_t FxMailbox::structure_of(const FxSettings& s) {
    std::uint32_t h = 2166136261u;
    auto add = [&](int v) { h = (h ^ (std::uint32_t)v) * 16777619u; };
    for (int i = 0; i < kFxSlots; ++i) {
        const int t = i < s.n ? s.slot[i].type : kFxNone;
        add(t);
        if (t == kFxSpectral) add((int)fx_to_plain(kSpectralP[0], s.slot[i].p[0]));
    }
    return h;
}

void FxMailbox::publish(const FxSettings& s) {
    buf_[w_] = s;
    structure_.store(structure_of(s), std::memory_order_release);
    w_ = mid_.exchange(w_ | kDirty, std::memory_order_acq_rel) & 3;
}

FxSettings* FxMailbox::fetch() {
    if (!(mid_.load(std::memory_order_acquire) & kDirty)) return nullptr;
    r_ = mid_.exchange(r_, std::memory_order_acq_rel) & 3;
    return &buf_[r_];
}

// ------------------------------------------------------------------ shaper
void FxShaper::reset() {
    prev_u_ = 0.0f;
    dc_x_ = dc_y_ = 0.0f;
}

void FxShaper::process(const float* c, float drive, float bias, float out_gain, float* x, int n, float fs) {
    constexpr int N = kFxCurveN;
    const float h = 2.0f / (float)(N - 1);
    if (!have_ || std::memcmp(c, curve_copy_, sizeof curve_copy_) != 0) {
        std::memcpy(curve_copy_, c, sizeof curve_copy_);
        integ_[0] = 0.0f;
        for (int i = 1; i < N; ++i) integ_[i] = integ_[i - 1] + 0.5f * h * (c[i - 1] + c[i]);
        have_ = true;
    }
    auto C = [&](float u) {
        if (u <= -1.0f) return c[0];
        if (u >= 1.0f) return c[N - 1];
        const float t = (u + 1.0f) / h;
        const int i = std::min((int)t, N - 2);
        const float f = t - (float)i;
        return c[i] + f * (c[i + 1] - c[i]);
    };
    auto F = [&](float u) {
        if (u <= -1.0f) return c[0] * (u + 1.0f);
        if (u >= 1.0f) return integ_[N - 1] + c[N - 1] * (u - 1.0f);
        const float t = (u + 1.0f) / h;
        const int i = std::min((int)t, N - 2);
        const float f = t - (float)i;
        return integ_[i] + h * (c[i] * f + 0.5f * (c[i + 1] - c[i]) * f * f);
    };
    const float R = 1.0f - kTwoPi * 10.0f / fs;
    for (int i = 0; i < n; ++i) {
        float u = drive * x[i] + bias;
        u = u == u ? std::clamp(u, -1e6f, 1e6f) : 0.0f;  // not a number: the table has no place for it
        const float d = u - prev_u_;
        float y;
        if (std::fabs(d) > 1e-4f) y = (F(u) - F(prev_u_)) / d;
        else y = C(0.5f * (u + prev_u_));
        prev_u_ = u;
        // Remove the DC a bias or an asymmetric curve leaves.
        const float o = y - dc_x_ + R * dc_y_;
        dc_x_ = y;
        dc_y_ = o;
        x[i] = o * out_gain;
    }
}

// ------------------------------------------------------------------ motion
bool FxMotion::init(Arena& a, int max_samples) {
    size_ = 1;
    while (size_ < max_samples + 8) size_ <<= 1;
    buf_ = a.alloc<float>((std::size_t)size_);
    reset();
    return buf_ != nullptr;
}

void FxMotion::reset() {
    if (buf_) std::memset(buf_, 0, sizeof(float) * (std::size_t)size_);
    w_ = 0;
    phase_ = 0.0;
    cur_delay_ = -1.0f;
    cur_depth_ = 0.0f;
    fb_state_ = 0.0f;
}

void FxMotion::process(float rate, float depth_ms, float delay_ms, int voices, float fb, float spread, float* x,
                       int n, float fs, float turn) {
    const int mask = size_ - 1;
    const float D = delay_ms * 0.001f * fs, A = depth_ms * 0.001f * fs;
    if (cur_delay_ < 0.0f) {
        cur_delay_ = D;
        cur_depth_ = A;
    }
    const float d0 = cur_delay_, a0 = cur_depth_;
    voices = std::clamp(voices, 1, 4);
    const double inc = (double)rate / (double)fs;
    const float maxd = (float)(size_ - 8);
    for (int i = 0; i < n; ++i) {
        const float t = (float)(i + 1) / (float)n;
        const float d = d0 + (D - d0) * t, a = a0 + (A - a0) * t;
        buf_[w_] = x[i] + fb * fb_state_;
        float y = 0.0f;
        for (int v = 0; v < voices; ++v) {
            const double ph = phase_ + (double)turn + (double)v * spread / (double)voices;
            const float m = std::sin(kTwoPi * (float)(ph - std::floor(ph)));
            const float dl = std::clamp(d + a * (0.5f + 0.5f * m), 2.0f, maxd);
            const float pos = (float)w_ - dl;
            const float fl = std::floor(pos);
            const float f = pos - fl;
            const int i0 = (int)fl;
            const float xm1 = buf_[(i0 - 1) & mask], x0 = buf_[i0 & mask], x1 = buf_[(i0 + 1) & mask],
                        x2 = buf_[(i0 + 2) & mask];
            // 4-point Hermite.
            const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2,
                        c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            y += ((c3 * f + c2) * f + c1) * f + x0;
        }
        y /= (float)voices;
        fb_state_ = y;
        x[i] = y;
        w_ = (w_ + 1) & mask;
        phase_ += inc;
        if (phase_ >= 1.0) phase_ -= 1.0;
    }
    cur_delay_ = D;
    cur_depth_ = A;
}

// ------------------------------------------------------------------ echo
std::size_t FxEcho::bytes_needed(int max_samples) {
    const int m = std::max(1, max_samples);
    int size = 1;
    while (size < m + 8) size <<= 1;
    return sizeof(float) * (std::size_t)size + 64;
}

bool FxEcho::init(Arena& a, int max_samples) {
    max_ = std::max(1, max_samples);
    size_ = 1;
    while (size_ < max_ + 8) size_ <<= 1;
    buf_ = a.alloc<float>((std::size_t)size_);
    reset();
    return buf_ != nullptr;
}

void FxEcho::reset() {
    if (buf_) std::memset(buf_, 0, sizeof(float) * (std::size_t)size_);
    w_ = 0;
    cur_ = -1.0f;
    lp_ = hp_x_ = hp_y_ = 0.0f;
    rep_ = lev_ = 0.0f;
}

void FxEcho::process(float time_s, float repeats, float level, float tone_hz, float low_hz, float* x, int n,
                     float fs) {
    if (!buf_ || n <= 0 || size_ <= 0) return;
    if (!std::isfinite(fs) || fs <= 0.0f) fs = 48000.0f;
    if (!std::isfinite(time_s) || time_s < 0.0f) time_s = 0.0f;
    if (!std::isfinite(repeats)) repeats = 0.0f;
    if (!std::isfinite(level)) level = 0.0f;
    if (!std::isfinite(tone_hz)) tone_hz = 6000.0f;
    if (!std::isfinite(low_hz)) low_hz = 120.0f;

    const float max_d = (float)max_;
    const float max_s = max_d / fs;
    const float target = std::clamp(std::min(time_s, max_s) * fs, 1.0f, max_d);
    repeats = std::clamp(repeats, 0.0f, 0.95f);
    level = std::clamp(level, 0.0f, 1.0f);
    tone_hz = std::clamp(tone_hz, 20.0f, 0.49f * fs);
    low_hz = std::clamp(low_hz, 10.0f, 0.45f * fs);

    // Passive 1-pole LP and HP in the feedback loop: both have magnitude <= 1
    // at all frequencies, so repeats <= 0.95 stays unconditionally bounded.
    const float lp_a = 1.0f - std::exp(-kTwoPi * tone_hz / fs);
    const float hp_r = std::exp(-kTwoPi * low_hz / fs);
    const float hp_g = 0.5f * (1.0f + hp_r);
    const float tau = 0.06f * fs;
    const float glide_a = tau > 0.0f ? (1.0f - std::exp(-1.0f / tau)) : 1.0f;

    if (cur_ < 0.0f) {
        cur_ = target;
        rep_ = repeats;
        lev_ = level;
    }

    const int mask = size_ - 1;
    const float r0 = rep_, l0 = lev_;
    const float inv_n = 1.0f / (float)n;
    auto clean = [](float v) { return (std::isfinite(v) && std::fabs(v) >= 1e-20f) ? v : 0.0f; };

    double cur = cur_;  // double: a float stalls a sample away from long times
    float lp = clean(lp_), hp_x = clean(hp_x_), hp_y = clean(hp_y_);
    int w = w_;

    for (int i = 0; i < n; ++i) {
        if (cur != target) {
            // At most half a sample per sample: the pitch bends by a fifth up or
            // an octave down, like a tape delay, instead of squealing.
            cur += std::clamp(glide_a * (target - cur), -0.5, 0.5);
            if (std::fabs(cur - target) < 1e-3) cur = target;
        }
        const double d = std::clamp(cur, 1.0, (double)max_d);
        const double d_fl = std::floor(d);
        const float frac = (float)(d - d_fl);
        const int id = (int)d_fl;
        const float raw = (frac == 0.0f)
                              ? buf_[(w - id) & mask]
                              : buf_[(w - id) & mask] + frac * (buf_[(w - id - 1) & mask] - buf_[(w - id) & mask]);

        lp += lp_a * (raw - lp);
        const float hp = hp_g * (lp - hp_x) + hp_r * hp_y;
        hp_x = lp;
        hp_y = hp;

        const float t = (float)(i + 1) * inv_n;
        const float rep = r0 + (repeats - r0) * t;
        const float lev = l0 + (level - l0) * t;

        const float in = std::isfinite(x[i]) ? x[i] : 0.0f;
        const float fb = clean(in + rep * hp);
        buf_[w] = fb;
        x[i] = in + lev * hp;
        w = (w + 1) & mask;
    }

    cur_ = cur;
    lp_ = clean(lp);
    hp_x_ = clean(hp_x);
    hp_y_ = clean(hp_y);
    rep_ = repeats;
    lev_ = level;
    w_ = w;
}

// ------------------------------------------------------------------ filter
void FxFilter::process(int mode, float fc, float reso, float gain_db, float* x, int n, float fs) {
    fc = std::clamp(fc, 10.0f, 0.49f * fs);
    const float g1 = std::tan(kPi * fc / fs);
    const float Q = 0.5f * std::pow(40.0f, std::clamp(reso, 0.0f, 1.0f));
    const float A = mode == 4 ? std::pow(10.0f, gain_db / 40.0f) : 1.0f;
    const float k1 = mode == 4 ? 1.0f / (Q * A) : 1.0f / Q;
    if (g_prev_ < 0.0f) {
        g_prev_ = g1;
        k_prev_ = k1;
    }
    for (int i = 0; i < n; ++i) {
        const float t = (float)(i + 1) / (float)n;
        const float g = g_prev_ + (g1 - g_prev_) * t, k = k_prev_ + (k1 - k_prev_) * t;
        const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const float v0 = x[i];
        const float v3 = v0 - ic2_;
        const float v1 = a1 * ic1_ + a2 * v3;
        const float v2 = ic2_ + a2 * ic1_ + a3 * v3;
        ic1_ = 2.0f * v1 - ic1_;
        ic2_ = 2.0f * v2 - ic2_;
        float y;
        switch (mode) {
            case 0: y = v2; break;
            case 1: y = v1; break;
            case 2: y = v0 - k * v1 - v2; break;
            case 3: y = v0 - k * v1; break;
            default: y = v0 + (A * A - 1.0f) * k * v1; break;
        }
        x[i] = y;
    }
    g_prev_ = g1;
    k_prev_ = k1;
}

// ------------------------------------------------------------------ spectral
std::size_t FxSpectral::bytes_needed() {
    std::size_t b = 0;
    for (int n = 256; n <= kMaxN; n *= 2) b += RealFft::bytes(n) + 256;
    b += (std::size_t)(7 * kMaxN + 16 * (kMaxN / 2 + 1)) * sizeof(float) + 24 * 64;
    return b + 4096;
}

bool FxSpectral::init(Arena& a) {
    int k = 0;
    for (int n = 256; n <= kMaxN; n *= 2) fft_[k++].init(a, n);
    const int B = kMaxN / 2 + 1;
    in_ = a.alloc<float>(kMaxN);
    side_in_ = a.alloc<float>(kMaxN);
    out_ = a.alloc<float>(kMaxN);
    acc_ = a.alloc<float>(2 * kMaxN);
    win_ = a.alloc<float>(kMaxN);
    tmp_ = a.alloc<float>(kMaxN);
    float** arr[] = {&re_, &im_, &sre_, &sim_, &mag_, &frq_, &last_ph_, &sum_ph_,
                     &smag_, &frozen_, &ffrq_, &smooth_, &omag_, &ofrq_, &env_a_, &env_b_};
    for (float** p : arr) *p = a.alloc<float>((std::size_t)B);
    if (a.failed()) return false;
    reset(1024);
    return true;
}

void FxSpectral::reset(int n) {
    N_ = std::clamp(n, 256, kMaxN);
    hop_ = N_ / 4;
    int idx = 0;
    for (int m = 256; m < N_; m *= 2) ++idx;
    f_ = &fft_[idx];
    rover_ = N_ - hop_;
    const int B = kMaxN / 2 + 1;
    std::memset(in_, 0, sizeof(float) * kMaxN);
    std::memset(side_in_, 0, sizeof(float) * kMaxN);
    std::memset(out_, 0, sizeof(float) * kMaxN);
    std::memset(acc_, 0, sizeof(float) * 2 * kMaxN);
    float* arr[] = {last_ph_, sum_ph_, smooth_, frozen_, ffrq_};
    for (float* p : arr) std::memset(p, 0, sizeof(float) * B);
    for (int k = 0; k < N_; ++k) win_[k] = 0.5f - 0.5f * std::cos(kTwoPi * (float)k / (float)N_);
    frozen_valid_ = false;
}

void FxSpectral::process(const Ctl& c, float* x, const float* side, int n) {
    const int lat = N_ - hop_;  // input FIFO fill before the first frame
    for (int i = 0; i < n; ++i) {
        in_[rover_] = x[i];
        side_in_[rover_] = side ? side[i] : 0.0f;
        x[i] = out_[rover_ - lat];
        if (++rover_ >= N_) {
            rover_ = lat;
            frame(c, side != nullptr);
        }
    }
}

void FxSpectral::frame(const Ctl& c, bool have_side) {
    const int N = N_, B = N / 2 + 1, hop = hop_;
    const float osamp = (float)(N / hop);
    const float expct = kTwoPi * (float)hop / (float)N;
    for (int k = 0; k < N; ++k) tmp_[k] = in_[k] * win_[k];
    f_->forward(tmp_, re_, im_);
    const bool vocoder = c.freeze > 0.0f || c.shift_semi != 0.0f || c.scramble > 0.0f;
    for (int b = 0; b < B; ++b) {
        const float m = std::sqrt(re_[b] * re_[b] + im_[b] * im_[b]);
        const float ph = std::atan2(im_[b], re_[b]);
        float d = ph - last_ph_[b] - (float)b * expct;
        last_ph_[b] = ph;
        d -= kTwoPi * std::round(d / kTwoPi);
        frq_[b] = (float)b + d * osamp / kTwoPi;  // true frequency, in bins
        mag_[b] = m;
        omag_[b] = m;
    }
    // Gain map: column at the position (wrapping), band by log frequency.
    if (c.map && c.depth > 0.0f) {
        const float tpos = c.position * (float)kFxMapT;
        const int t0 = (int)std::floor(tpos);
        const float tf = tpos - (float)t0;
        const int ta = ((t0 % kFxMapT) + kFxMapT) % kFxMapT, tb = (ta + 1) % kFxMapT;
        const float* ca = c.map + ta * kFxMapF;
        const float* cb = c.map + tb * kFxMapF;
        const float binhz = c.fs / (float)N;
        const float span = std::log2(1000.0f);  // 20 Hz .. 20 kHz
        for (int b = 1; b < B; ++b) {
            const float f = (float)b * binhz;
            float band = std::log2(std::max(f, 20.0f) / 20.0f) / span * (float)kFxMapF - 0.5f;
            band = std::clamp(band, 0.0f, (float)(kFxMapF - 1));
            const int i0 = std::min((int)band, kFxMapF - 2);
            const float bf = band - (float)i0;
            const float ga = ca[i0] + bf * (ca[i0 + 1] - ca[i0]);
            const float gb = cb[i0] + bf * (cb[i0 + 1] - cb[i0]);
            const float g = ga + tf * (gb - ga);
            if (g != 0.0f) omag_[b] *= db_to_lin(g * c.depth);
        }
    }
    // Cross-synthesis: the sidechain's spectral envelope replaces the main
    // sound's (both smoothed over about a third of an octave).
    if (have_side && c.cross > 0.0f) {
        for (int k = 0; k < N; ++k) tmp_[k] = side_in_[k] * win_[k];
        f_->forward(tmp_, sre_, sim_);
        for (int b = 0; b < B; ++b) smag_[b] = std::sqrt(sre_[b] * sre_[b] + sim_[b] * sim_[b]);
        float sa = 0.0f, sb = 0.0f;
        int lo = 0, hi = -1;
        for (int b = 0; b < B; ++b) {
            const int w = 1 + b / 8;
            const int nlo = std::max(0, b - w), nhi = std::min(B - 1, b + w);
            while (hi < nhi) {
                ++hi;
                sa += omag_[hi];
                sb += smag_[hi];
            }
            while (lo < nlo) {
                sa -= omag_[lo];
                sb -= smag_[lo];
                ++lo;
            }
            const float cnt = (float)(hi - lo + 1);
            env_a_[b] = std::max(sa / cnt, 1e-9f);
            env_b_[b] = std::max(sb / cnt, 0.0f);
        }
        for (int b = 0; b < B; ++b) omag_[b] *= std::pow(env_b_[b] / env_a_[b], c.cross);
    }
    // Smear: each bin's magnitude decays slowly instead of following at once.
    if (c.smear > 0.0f) {
        for (int b = 0; b < B; ++b) {
            smooth_[b] = std::max(omag_[b], c.smear * smooth_[b] + (1.0f - c.smear) * omag_[b]);
            omag_[b] = smooth_[b];
        }
    } else {
        for (int b = 0; b < B; ++b) smooth_[b] = omag_[b];
    }
    // Freeze: hold the spectrum taken when freeze rose above zero.
    if (c.freeze > 0.0f) {
        if (!frozen_valid_) {
            for (int b = 0; b < B; ++b) {
                frozen_[b] = omag_[b];
                ffrq_[b] = frq_[b];
            }
            frozen_valid_ = true;
        }
        for (int b = 0; b < B; ++b) {
            omag_[b] += c.freeze * (frozen_[b] - omag_[b]);
            frq_[b] += c.freeze * (ffrq_[b] - frq_[b]);
        }
    } else {
        frozen_valid_ = false;
    }
    if (!vocoder) {
        // Phases untouched: scale each bin (exact when nothing changes).
        for (int b = 0; b < B; ++b) {
            const float g = mag_[b] > 1e-20f ? omag_[b] / mag_[b] : 0.0f;
            re_[b] *= g;
            im_[b] *= g;
            sum_ph_[b] = last_ph_[b];
        }
    } else {
        // Phase vocoder: shift by the pitch ratio, then accumulate phase.
        const float r = std::pow(2.0f, c.shift_semi / 12.0f);
        for (int b = 0; b < B; ++b) {
            mag_[b] = 0.0f;
            env_a_[b] = 0.0f;
        }
        for (int b = 0; b < B; ++b) {
            const int t = (int)std::lround((float)b * r);
            if (t < 0 || t >= B) continue;
            mag_[t] += omag_[b];
            env_a_[t] = frq_[b] * r;
        }
        for (int b = 0; b < B; ++b) {
            sum_ph_[b] += kTwoPi * env_a_[b] / osamp;
            if (c.scramble > 0.0f) sum_ph_[b] += c.scramble * kPi * rand_bi(rng_);
            sum_ph_[b] -= kTwoPi * std::floor(sum_ph_[b] / kTwoPi);
            re_[b] = mag_[b] * std::cos(sum_ph_[b]);
            im_[b] = mag_[b] * std::sin(sum_ph_[b]);
        }
    }
    f_->inverse(re_, im_, tmp_);
    // Hann analysis x synthesis at hop N/4 sums to 1.5.
    const float norm = 1.0f / 1.5f;
    for (int k = 0; k < N; ++k) acc_[k] += tmp_[k] * win_[k] * norm;
    for (int k = 0; k < hop; ++k) out_[k] = acc_[k];
    std::memmove(acc_, acc_ + hop, sizeof(float) * (std::size_t)N);
    std::memset(acc_ + N, 0, sizeof(float) * (std::size_t)hop);
    std::memmove(in_, in_ + hop, sizeof(float) * (std::size_t)(N - hop));
    std::memmove(side_in_, side_in_ + hop, sizeof(float) * (std::size_t)(N - hop));
}

// ------------------------------------------------------------------ kernel
bool FxKernel::init(Arena& a) {
    hist_ = a.alloc<float>(2 * kHist);
    reset();
    return hist_ != nullptr;
}

void FxKernel::reset() {
    if (hist_) std::memset(hist_, 0, sizeof(float) * 2 * kHist);
    w_ = 0;
    dc_x_ = dc_y_ = 0.0f;
}

void FxKernel::process(const FxSettings& s, float drive, int spacing, int rank, float out_gain, float* x, int n,
                       float fs) {
    const int N = std::min(s.kernel_n, kFxKernelN);
    rank = std::min(rank, s.kernel_rank);
    spacing = std::clamp(spacing, 1, kHist / kFxKernelN);
    const float R = 1.0f - kTwoPi * 10.0f / fs;
    // Blocks of samples: each branch's FIR is a sum of shifted, scaled copies
    // of the input (vectorises), four taps per pass, added in tap order.
    constexpr int kMax = 32;
    for (int done = 0; done < n;) {
        const int m = std::min({n - done, kMax, kHist - w_});
        for (int i = 0; i < m; ++i) hist_[w_ + i] = hist_[w_ + kHist + i] = drive * x[done + i];
        const auto tap = [&](int k) { return hist_ + ((w_ - k * spacing) & (kHist - 1)); };
        float y[kMax] = {};
        for (int r = 0; r < rank; ++r) {
            const float* v = s.kernel_v[r];
            float acc[kMax] = {};
            int k = 0;
            for (; k + 4 <= N; k += 4) {
                const float *h0 = tap(k), *h1 = tap(k + 1), *h2 = tap(k + 2), *h3 = tap(k + 3);
                const float v0 = v[k], v1 = v[k + 1], v2 = v[k + 2], v3 = v[k + 3];
                for (int i = 0; i < m; ++i) acc[i] = acc[i] + v0 * h0[i] + v1 * h1[i] + v2 * h2[i] + v3 * h3[i];
            }
            for (; k < N; ++k) {
                const float* h0 = tap(k);
                for (int i = 0; i < m; ++i) acc[i] += v[k] * h0[i];
            }
            const float l = s.kernel_lambda[r];
            for (int i = 0; i < m; ++i) y[i] += l * acc[i] * acc[i];
        }
        for (int i = 0; i < m; ++i) {
            const float o = y[i] - dc_x_ + R * dc_y_;  // squares carry DC
            dc_x_ = y[i];
            dc_y_ = o;
            x[done + i] = o * out_gain;
        }
        w_ = (w_ + m) & (kHist - 1);
        done += m;
    }
}

void fx_kernel_from_matrix(const float* K, int n, int rank, FxSettings& s, float* scratch) {
    n = std::clamp(n, 0, kFxKernelN);
    rank = std::clamp(rank, 0, std::min(n, kFxKernelRank));
    float* A = scratch;
    float* V = scratch + n * n;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            A[i * n + j] = 0.5f * (K[i * n + j] + K[j * n + i]);
            V[i * n + j] = i == j ? 1.0f : 0.0f;
        }
    // Cyclic Jacobi.
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0.0;
        for (int p = 0; p < n; ++p)
            for (int q = p + 1; q < n; ++q) off += (double)A[p * n + q] * A[p * n + q];
        if (off < 1e-18) break;
        for (int p = 0; p < n; ++p)
            for (int q = p + 1; q < n; ++q) {
                const float apq = A[p * n + q];
                if (std::fabs(apq) < 1e-30f) continue;
                const float theta = (A[q * n + q] - A[p * n + p]) / (2.0f * apq);
                const float t = (theta >= 0 ? 1.0f : -1.0f) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0f));
                const float c = 1.0f / std::sqrt(t * t + 1.0f), sn = t * c;
                for (int k = 0; k < n; ++k) {
                    const float akp = A[k * n + p], akq = A[k * n + q];
                    A[k * n + p] = c * akp - sn * akq;
                    A[k * n + q] = sn * akp + c * akq;
                }
                for (int k = 0; k < n; ++k) {
                    const float apk = A[p * n + k], aqk = A[q * n + k];
                    A[p * n + k] = c * apk - sn * aqk;
                    A[q * n + k] = sn * apk + c * aqk;
                }
                for (int k = 0; k < n; ++k) {
                    const float vkp = V[k * n + p], vkq = V[k * n + q];
                    V[k * n + p] = c * vkp - sn * vkq;
                    V[k * n + q] = sn * vkp + c * vkq;
                }
            }
    }
    // The largest |lambda| first.
    int order[kFxKernelN];
    for (int i = 0; i < n; ++i) order[i] = i;
    std::sort(order, order + n, [&](int a, int b) { return std::fabs(A[a * n + a]) > std::fabs(A[b * n + b]); });
    float total = 0.0f;
    for (int r = 0; r < rank; ++r) total += std::fabs(A[order[r] * n + order[r]]);
    s.kernel_n = n;
    s.kernel_rank = rank;
    for (int r = 0; r < kFxKernelRank; ++r) {
        s.kernel_lambda[r] = 0.0f;
        for (int k = 0; k < kFxKernelN; ++k) s.kernel_v[r][k] = 0.0f;
    }
    for (int r = 0; r < rank; ++r) {
        const int e = order[r];
        s.kernel_lambda[r] = total > 0.0f ? A[e * n + e] / total : 0.0f;
        for (int k = 0; k < n; ++k) s.kernel_v[r][k] = V[k * n + e];
    }
}

// ------------------------------------------------------------------ conv bank
// Largest partition of the frame banks (see FxRack::Config::fast_frames).
static int bank_stage(bool fast) { return fast ? 512 : 4096; }

std::size_t FxConvBank::bytes_needed(int count, int block, int max_len, bool same_input, bool fast) {
    const int stage = bank_stage(fast);
    if (count < 1) return 0;
    return ZlConvolver::bytes_needed(block, max_len, stage) + 4096 +
           (std::size_t)(count - 1) * (ZlConvolver::bytes_needed(block, max_len, stage, same_input) + 4096);
}

bool FxConvBank::init(Arena& a, int count, int block, int max_len, int fade_blocks, bool same_input,
                      bool fast) {
    count_ = std::clamp(count, 0, kFxFrames);
    for (int k = 0; k < count_; ++k) {
        if (!cv_[k].init_group(a, block, max_len, fade_blocks, bank_stage(fast), k, count_,
                               same_input && k > 0 ? &cv_[0] : nullptr)) return false;
        len_[k].store(0, std::memory_order_relaxed);
    }
    return true;
}

bool FxConvBank::try_load(int k, const float* h, int n) {
    if (k < 0 || k >= count_) return true;
    if (n <= 0) {
        if (!cv_[k].try_load(zero_, 1)) return false;
        len_[k].store(0, std::memory_order_release);
        return true;
    }
    n = std::min(n, cv_[k].max_length());
    if (!cv_[k].try_load(h, n)) return false;
    len_[k].store(n, std::memory_order_release);
    return true;
}

void FxConvBank::reset_state() {
    for (int k = 0; k < count_; ++k) cv_[k].reset_state();
}

// ------------------------------------------------------------------ rack
namespace {
int pow2_at_least(int n) {
    int s = 1;
    while (s < n) s <<= 1;
    return s;
}
constexpr int kDryMax = FxSpectral::kMaxN + kFxSub;
}  // namespace

std::size_t FxRack::bytes_needed(const Config& c) {
    std::size_t b = 0;
    b += 2 * (sizeof(float) * (std::size_t)pow2_at_least((int)(c.max_motion_s * c.fs) + 16) + 128);
    b += 2 * (FxEcho::bytes_needed(std::max(1, (int)std::lround(c.max_echo_s * c.fs))) + 128);
    b += 2 * FxSpectral::bytes_needed();
    b += sizeof(float) * 2 * 8192 + 128;
    b += FxConvBank::bytes_needed(kFxFrames, c.block, c.max_frame, true, c.fast_frames);
    b += FxConvBank::bytes_needed(kFxHarmonics, c.block, c.max_frame, false, c.fast_frames);
    b += kFxSlots * (sizeof(float) * (std::size_t)pow2_at_least(kDryMax) + 128);
    b += sizeof(float) * (std::size_t)pow2_at_least((int)(c.max_feedback_s * c.fs) + 2 * kFxSub) + 128;
    b += 8 * (kFxSub * sizeof(float) + 128);
    b += FxWiden::bytes_needed(c.fs);
    return b + (64 << 10);
}

bool FxRack::init(Arena& a, const Config& c, MainFn main, void* ctx) {
    if (c.block < kFxSub) return false;  // the Morph bank shares its input (init_group)
    cfg_ = c;
    main_ = main;
    ctx_ = ctx;
    for (auto& m : motion_)
        if (!m.init(a, (int)(c.max_motion_s * c.fs))) return false;
    const int echo_max = std::max(1, (int)std::lround(c.max_echo_s * c.fs));
    for (auto& e : echo_)
        if (!e.init(a, echo_max)) return false;
    for (auto& s : spectral_)
        if (!s.init(a)) return false;
    if (!kernel_.init(a) || !widen_.init(a, c.fs)) return false;
    const int fade = std::max(1, (int)std::lround(0.015f * c.fs / (float)c.block));
    if (!morph_.init(a, kFxFrames, c.block, c.max_frame, fade, true, c.fast_frames)) return false;
    if (!harm_.init(a, kFxHarmonics, c.block, c.max_frame, fade, false, c.fast_frames)) return false;
    dry_size_ = pow2_at_least(kDryMax);
    for (auto& d : dry_) d = a.alloc<float>((std::size_t)dry_size_);
    fb_size_ = pow2_at_least((int)(c.max_feedback_s * c.fs) + 2 * kFxSub);
    fb_ = a.alloc<float>((std::size_t)fb_size_);
    a_ = a.alloc<float>(kFxSub);
    b_ = a.alloc<float>(kFxSub);
    xin_ = a.alloc<float>(kFxSub);
    mtmp_ = a.alloc<float>(kFxSub);
    macc_ = a.alloc<float>(kFxSub);
    hbuf_ = a.alloc<float>(kFxSub);
    for (auto& m : modv_) m.store(0.0f, std::memory_order_relaxed);
    if (a.failed()) return false;
    s_ = nullptr;
    trivial_ = true;
    for (auto& p : pend_) p.on = false;
    any_pend_ = false;
    auto_last_ = 0;
    wide_ = 0.0f;
    reset_state();
    return true;
}

void FxRack::reset_state() {
    for (auto& s : shaper_) s.reset();
    for (auto& m : motion_) m.reset();
    for (auto& e : echo_) e.reset();
    for (auto& f : filter_) f.reset();
    for (auto& s : spectral_) s.reset(s.size());
    kernel_.reset();
    for (auto& t : talk_) t.reset();
    widen_.reset();
    morph_.reset_state();
    harm_.reset_state();
    for (auto& d : dry_)
        if (d) std::memset(d, 0, sizeof(float) * (std::size_t)dry_size_);
    for (int& w : dry_w_) w = 0;
    if (fb_) std::memset(fb_, 0, sizeof(float) * (std::size_t)fb_size_);
    fb_w_ = 0;
    fb_lp_ = fb_dc_x_ = fb_dc_y_ = 0.0f;
    for (int k = 0; k < kFxLfos; ++k) {
        lfo_ph_[k] = 0.0;
        lfo_hold_[k] = lfo_prev_[k] = lfo_next_[k] = 0.0f;
    }
    for (float& e : env_) e = 0.0f;
    steps_at_ = 0.0;
    step_v_ = hit_fast_ = hit_slow_ = 0.0f;
    hit_wait_ = 0;
    striker_.reset();
    notes_seen_ = notes_.load(std::memory_order_relaxed);
    for (int k = 0; k < kFxModSlots; ++k) cable_on_[k] = false;
    for (float& m : mods_) m = 0.0f;
    std::memset(last_out_, 0, sizeof last_out_);
    std::memset(off_, 0, sizeof off_);
    morph_pos_ = -1.0f;
    for (float& w : morph_w_) w = 0.0f;
    harm_dc_x_ = harm_dc_y_ = 0.0f;
    spec_clock_[0] = spec_clock_[1] = 0.0;
}

void FxRack::automate(int id, float v, std::uint32_t seq) {
    if (id < 0 || id >= kAutoCount || !(v >= 0.0f && v <= 1.0f)) return;
    pend_[id] = {true, v, seq};
    auto_last_ = seq;
    any_pend_ = true;
    if (!s_) return;
    if (id == kAutoFbOn && v >= 0.5f && !s_->feedback.on && fb_amt_ == 0.0f && fb_)
        std::memset(fb_, 0, sizeof(float) * (std::size_t)fb_size_);
    fx_auto_set(*s_, id, v);
    settled_ = false;
    find_trivial();
}

int FxRack::pending_in_order(int* ids) const {
    int n = 0;
    if (!any_pend_) return 0;
    for (int id = 0; id < kAutoCount; ++id)
        if (pend_[id].on) ids[n++] = id;
    std::sort(ids, ids + n, [this](int a, int b) { return (std::int32_t)(pend_[a].seq - pend_[b].seq) < 0; });
    return n;
}

void FxRack::follow(const FxRack& o) {
    if (o.auto_last_ != auto_last_) {
        int ids[kAutoCount];
        const int n = o.pending_in_order(ids);
        for (int k = 0; k < n; ++k) {
            const Pending& p = o.pend_[ids[k]];
            if ((std::int32_t)(p.seq - auto_last_) > 0 && !(s_ && (std::int32_t)(p.seq - s_->auto_seq) <= 0))
                automate(ids[k], p.v, p.seq);
        }
        auto_last_ = o.auto_last_;
    }
    for (int k = 0; k < kFxLfos; ++k) {
        lfo_ph_[k] = o.lfo_ph_[k];
        lfo_hold_[k] = o.lfo_hold_[k];
        lfo_prev_[k] = o.lfo_prev_[k];
        lfo_next_[k] = o.lfo_next_[k];
    }
    for (int k = 0; k < kFxEnvs; ++k) env_[k] = o.env_[k];
    rng_ = o.rng_;
    steps_at_ = o.steps_at_;
    step_v_ = o.step_v_;
    hit_fast_ = o.hit_fast_;
    hit_slow_ = o.hit_slow_;
    hit_wait_ = o.hit_wait_;
    // Notes the other side has not reacted to yet must reach this one too.
    notes_.store(o.notes_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    notes_seen_ = o.notes_seen_;
    song_ = o.song_;
    song_bpm_ = o.song_bpm_;
    song_on_ = o.song_on_;
    for (int k = 0; k < kFxModSlots; ++k) {
        cable_[k] = o.cable_[k];
        cable_on_[k] = o.cable_on_[k];
    }
}

void FxRack::find_trivial() {
    const FxSettings& s = *s_;
    bool has_mod = s.watched;
    for (const FxMod& m : s.mod)
        if (m.active()) has_mod = true;
    const FxSlot& s0 = s.slot[0];
    trivial_ = s.n == 1 && s0.type == kFxResponse && s0.on && s0.mix >= 1.0f &&
               std::fabs(fx_to_plain(kResponseP[0], s0.p[0])) < 1e-3f && !s.feedback.on && !has_mod;
}

void FxRack::apply(FxSettings& s) {
    // Automated values that these settings are too old to hold stay in force, in
    // the order they came (the scene knob moves the others).
    if (any_pend_) {
        int ids[kAutoCount];
        const int n = pending_in_order(ids);
        any_pend_ = false;
        for (int k = 0; k < n; ++k) {
            Pending& p = pend_[ids[k]];
            p.on = (std::int32_t)(p.seq - s.auto_seq) > 0;
            if (!p.on) continue;
            fx_auto_set(s, ids[k], p.v);
            any_pend_ = true;
        }
    }
    const bool first = !s_;
    if (first) {
        sm_[kFxSlots][0] = s.feedback.on ? 1.0f : 0.0f;
        for (int k = 0; k < kFxParams; ++k) sm_[kFxSlots][k + 1] = s.feedback.p[k];
        fb_in_ = sm_[kFxSlots][0];
    }
    if (s.feedback.on && fb_amt_ == 0.0f && fb_) std::memset(fb_, 0, sizeof(float) * (std::size_t)fb_size_);
    s_ = &s;
    structure_ = FxMailbox::structure_of(s);
    settled_ = false;
    int count[kFxTypes] = {};
    int lat = 0;
    for (int i = 0; i < kFxSlots; ++i) {
        const int t = i < s.n ? s.slot[i].type : kFxNone;
        int inst = -1;
        if (t > kFxNone && t < kFxTypes && count[t] < kFxMaxOfType[t]) inst = count[t]++;
        if (t != types_[i] || inst != inst_[i]) {
            // A new stage here: start it from silence.
            switch (t) {
                case kFxShaper: if (inst >= 0) shaper_[inst].reset(); break;
                case kFxMotion: if (inst >= 0) motion_[inst].reset(); break;
                case kFxEcho: if (inst >= 0) echo_[inst].reset(); break;
                case kFxFilter: if (inst >= 0) filter_[inst].reset(); break;
                case kFxKernel: kernel_.reset(); break;
                case kFxTalkbox: if (inst >= 0) talk_[inst].reset(); break;
                case kFxResponse: widen_.reset(); break;
                default: break;
            }
            if (dry_[i]) std::memset(dry_[i], 0, sizeof(float) * (std::size_t)dry_size_);
            if (i < s.n) {  // starts at its knobs' values
                sm_[i][0] = mixed_[i] = s.slot[i].on ? s.slot[i].mix : 0.0f;
                for (int k = 0; k < kFxParams; ++k) sm_[i][k + 1] = s.slot[i].p[k];
                gain_[i] = -1.0f;
                in_[i] = first ? 1.0f : 0.0f;
            }
        }
        types_[i] = t;
        inst_[i] = inst;
        lat_[i] = 0;
        if (t == kFxSpectral && inst >= 0) {
            const int N = 256 << (int)fx_to_plain(kSpectralP[0], s.slot[i].p[0]);
            if (spectral_[inst].size() != N) spectral_[inst].reset(N);
            lat_[i] = spectral_[inst].latency();
        }
        lat += lat_[i];
    }
    latency_.store(lat, std::memory_order_relaxed);
    find_trivial();
}

void FxRack::glide() {
    const FxSettings& s = *s_;
    const float a = 1.0f - std::exp(-(float)kFxSub / (0.01f * cfg_.fs));
    settled_ = true;
    for (int i = 0; i < s.n && i < kFxSlots; ++i)
        if (in_[i] != (s.slot[i].on ? 1.0f : 0.0f)) settled_ = false;
    auto go = [&](float& v, float to) {
        v += a * (to - v);
        if (std::fabs(to - v) < 1e-5f) v = to;
        else settled_ = false;
    };
    for (int i = 0; i <= kFxSlots; ++i) {
        const FxSlot& sl = i < kFxSlots ? s.slot[i] : s.feedback;
        if (i < kFxSlots && i >= s.n) continue;
        const int type = i < kFxSlots ? types_[i] : (int)kFxFeedback;
        go(sm_[i][0], sl.on ? sl.mix : 0.0f);
        const FxParamInfo* info = fx_params(type);
        for (int k = 0; k < fx_param_count(type); ++k) {
            if (info[k].scale <= 1) go(sm_[i][k + 1], sl.p[k]);
            else sm_[i][k + 1] = sl.p[k];
        }
    }
}

void FxRack::update_mods(const float* x, const float* side, int n) {
    const FxSettings& s = *s_;
    const float fs = cfg_.fs;
    // A played note: from the host, or a clear attack in the input (the quick
    // level well above the slow one, at most every 60 ms).
    bool hit = notes_.load(std::memory_order_relaxed) != notes_seen_;
    notes_seen_ = notes_.load(std::memory_order_relaxed);
    if (s.lfo[0].retrig || s.lfo[1].retrig) {
        float pk = 0.0f;
        for (int i = 0; i < n; ++i) pk = std::max(pk, std::fabs(x[i]));
        const float dt = (float)n / fs;
        hit_fast_ = std::max(pk, hit_fast_ * std::exp(-dt / 0.03f));
        if (hit_wait_ > 0) hit_wait_ -= n;
        else if (hit_fast_ > 0.01f && hit_fast_ > 2.0f * hit_slow_) {
            hit = true;
            hit_slow_ = hit_fast_;
            hit_wait_ = (int)(0.06f * fs);
        }
        hit_slow_ += (1.0f - std::exp(-dt / 0.08f)) * (hit_fast_ - hit_slow_);
    }
    for (int k = 0; k < kFxLfos; ++k) {
        const FxLfo& l = s.lfo[k];
        if (hit && l.retrig) {
            lfo_ph_[k] = 0.0;
            lfo_hold_[k] = rand_bi(rng_);
        }
        const float rate = l.sync ? std::max(s.bpm, 1.0f) / 60.0f / std::max(l.beats, 1.0f / 16.0f) : l.rate_hz;
        const float ph = (float)lfo_ph_[k];
        float v = 0.0f;
        switch (l.shape) {
            case kLfoSine: v = std::sin(kTwoPi * ph); break;
            case kLfoTriangle: v = ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph; break;
            case kLfoSawUp: v = 2.0f * ph - 1.0f; break;
            case kLfoSawDown: v = 1.0f - 2.0f * ph; break;
            case kLfoSquare: v = ph < 0.5f ? 1.0f : -1.0f; break;
            case kLfoHold: v = lfo_hold_[k]; break;
            default: {
                const float t = 0.5f - 0.5f * std::cos(kPi * ph);
                v = lfo_prev_[k] + t * (lfo_next_[k] - lfo_prev_[k]);
                break;
            }
        }
        mods_[kModLfo1 + k] = v + l.offset;
        lfo_ph_[k] += (double)rate * n / fs;
        if (lfo_ph_[k] >= 1.0) {
            lfo_ph_[k] -= std::floor(lfo_ph_[k]);
            lfo_hold_[k] = rand_bi(rng_);
            lfo_prev_[k] = lfo_next_[k];
            lfo_next_[k] = rand_bi(rng_);
        }
    }
    for (int k = 0; k < kFxEnvs; ++k) {
        const FxEnv& e = s.env[k];
        const float* src = e.source == kEnvInput ? x : e.source == kEnvSidechain ? side : last_out_;
        const float g = db_to_lin(e.gain_db);
        const float att = 1.0f - std::exp(-1.0f / std::max(1e-4f, e.attack_ms * 0.001f * fs));
        const float rel = 1.0f - std::exp(-1.0f / std::max(1e-4f, e.release_ms * 0.001f * fs));
        float v = env_[k];
        for (int i = 0; i < n; ++i) {
            const float a = src ? std::fabs(src[i]) * g : 0.0f;
            v += (a > v ? att : rel) * (a - v);
        }
        env_[k] = v;
        mods_[kModEnv1 + k] = std::min(v, 1.0f);
    }
    for (int k = 0; k < kFxMacros; ++k) mods_[kModMacro1 + k] = s.macro[k];
    {
        // Steps: in time with the song while it plays, on their own otherwise.
        const FxSteps& q = s.steps;
        const int ns = std::clamp(q.n, 1, kFxSteps);
        const double len = std::max(q.beats, 1.0f / 64.0f);
        const float bpm = song_on_ ? song_bpm_ : std::max(s.bpm, 1.0f);
        if (song_on_) {
            steps_at_ = song_ / len;
            song_ += (double)n / fs * bpm / 60.0;
        }
        double at = std::fmod(steps_at_, (double)ns);
        if (!(at >= 0.0)) at = at < 0.0 ? at + ns : 0.0;
        const int i0 = std::min((int)at, ns - 1);
        const float fr = (float)(at - (double)i0), g = std::clamp(q.glide, 0.0f, 1.0f);
        float v = q.v[i0];
        if (g > 0.0f && fr > 1.0f - g) v += (fr - 1.0f + g) / g * (q.v[(i0 + 1) % ns] - v);
        step_v_ += (1.0f - std::exp(-(float)n / (0.002f * fs))) * (v - step_v_);  // no click at a jump
        mods_[kModSteps] = step_v_;
        if (!song_on_) steps_at_ = at + (double)n / fs * bpm / 60.0 / len;
    }
    for (int k = 0; k < kModSources; ++k) modv_[k].store(mods_[k], std::memory_order_relaxed);
    std::memset(off_, 0, sizeof off_);
    for (int k = 0; k < kFxModSlots; ++k) {
        const FxMod& m = s.mod[k];
        if (!m.active()) {
            cable_on_[k] = false;
            continue;
        }
        float v = mods_[m.src];
        if (m.smooth_ms > 0.0f && cable_on_[k])
            v = cable_[k] + (1.0f - std::exp(-(float)n / (0.001f * m.smooth_ms * fs))) * (v - cable_[k]);
        cable_[k] = v;
        cable_on_[k] = true;
        if (m.slot < 0 || m.slot > kFxSlots || m.param < -1 || m.param >= kFxParams) continue;
        off_[m.slot][m.param + 1] += m.amount * v + m.offset;
    }
}

float FxRack::eff(int slot, int param, float norm) const {
    return std::clamp(norm + off_[slot][param + 1], 0.0f, 1.0f);
}

void FxRack::run_stage(int i, float* buf, const float* side, int n, int offset) {
    const FxSettings& s = *s_;
    const FxSlot& sl = s.slot[i];
    const int t = types_[i], inst = inst_[i];
    float* dry = b_;
    // Dry copy, delayed by this stage's latency.
    {
        const int mask = dry_size_ - 1;
        float* d = dry_[i];
        int w = dry_w_[i];
        for (int k = 0; k < n; ++k) {
            d[w] = buf[k];
            dry[k] = d[(w - lat_[i]) & mask];
            w = (w + 1) & mask;
        }
        dry_w_[i] = w;
    }
    if ((!sl.on && sm_[i][0] == 0.0f && mixed_[i] == 0.0f && in_[i] == 0.0f) || inst < 0 || t <= kFxNone) {
        std::memcpy(buf, dry, sizeof(float) * (std::size_t)n);
        return;
    }
    const float fs = cfg_.fs;
    // The stage's own input fades in and out too: a delay line or a reverb
    // would otherwise repeat the cut as a click.
    {
        const float g0 = in_[i] * duck0_;
        const float st = (float)n / (0.01f * fs);
        in_[i] = sl.on ? std::min(1.0f, in_[i] + st) : std::max(0.0f, in_[i] - st);
        const float g1 = in_[i] * duck_, dg = (g1 - g0) / (float)n;
        if (g0 != 1.0f || g1 != 1.0f)
            for (int k = 0; k < n; ++k) buf[k] *= g0 + dg * (float)(k + 1);
    }
    const FxParamInfo* info = fx_params(t);
    auto P = [&](int k) { return fx_to_plain(info[k], eff(i, k, sm_[i][k + 1])); };
    switch (t) {
        case kFxResponse: {
            main_response(buf, mtmp_, n, offset);
            widen_.process(-0.8f * wide_, mtmp_, n);
            const float g = db_to_lin(P(0));
            if (gain_[i] < 0.0f) gain_[i] = g;
            const float g0 = gain_[i], dg = (g - g0) / (float)n;
            for (int k = 0; k < n; ++k) buf[k] = (g0 + dg * (float)(k + 1)) * mtmp_[k];
            gain_[i] = g;
            break;
        }
        case kFxShaper:
            shaper_[inst].process(s.curve[inst], db_to_lin(P(0)), P(1), db_to_lin(P(2)), buf, n, fs);
            break;
        case kFxMotion:
            motion_[inst].process(P(0), P(1), P(2), (int)P(3), P(4), P(5), buf, n, fs, std::max(0.0f, 0.25f * wide_));
            break;
        case kFxFilter: filter_[inst].process((int)P(0), P(1), P(2), P(3), buf, n, fs); break;
        case kFxSpectral: {
            FxSpectral::Ctl c;
            c.map = s.map[inst];
            const float beats = P(1);
            float pos = P(2);
            if (beats > 0.0f) {
                // Loop through the map once every `beats` at the tempo.
                const double len = (double)beats * 60.0 / std::max(s.bpm, 1.0f) * fs;
                spec_clock_[inst] += n;
                if (spec_clock_[inst] >= len) spec_clock_[inst] -= len * std::floor(spec_clock_[inst] / len);
                pos += (float)(spec_clock_[inst] / len);
            }
            c.position = pos - std::floor(pos);
            c.depth = P(3);
            c.freeze = P(4);
            c.smear = P(5);
            c.scramble = P(6);
            c.shift_semi = P(7);
            c.cross = P(8);
            c.fs = fs;
            spectral_[inst].process(c, buf, side, n);
            break;
        }
        case kFxMorph: {
            int loaded[kFxFrames], nl = 0;
            for (int k = 0; k < kFxFrames; ++k)
                if (morph_.length(k) > 0) loaded[nl++] = k;
            if (nl == 0) break;  // no frames: passes the input
            const float target = P(0) * (float)(nl - 1);
            const float glide = P(2) * 0.001f * fs;
            const bool first = morph_pos_ < 0.0f;
            if (first) morph_pos_ = target;
            else morph_pos_ += (glide > 1.0f ? 1.0f - std::exp(-(float)n / glide) : 1.0f) * (target - morph_pos_);
            // Responses unloaded meanwhile: the position must stay in the bank.
            morph_pos_ = std::clamp(morph_pos_, 0.0f, (float)(nl - 1));
            float w1[kFxFrames] = {};
            const int f0 = std::min((int)morph_pos_, nl - 1);
            const float fr = morph_pos_ - (float)f0;
            w1[loaded[f0]] = 1.0f - fr;
            if (f0 + 1 < nl) w1[loaded[f0 + 1]] = fr;
            if (first)
                for (int k = 0; k < kFxFrames; ++k) morph_w_[k] = w1[k];
            std::memset(macc_, 0, sizeof(float) * (std::size_t)n);
            for (int k = 0; k < kFxFrames; ++k) {  // all: they share the input's transform
                morph_.conv(k).process(buf, mtmp_, n);
                const float wa = morph_w_[k], wb = w1[k];
                if (wa == 0.0f && wb == 0.0f) continue;
                for (int q = 0; q < n; ++q) macc_[q] += (wa + (wb - wa) * (float)(q + 1) / (float)n) * mtmp_[q];
            }
            for (int k = 0; k < kFxFrames; ++k) morph_w_[k] = w1[k];
            const float g = db_to_lin(P(1));
            for (int q = 0; q < n; ++q) buf[q] = g * macc_[q];
            break;
        }
        case kFxHarmonic: {
            const float d = db_to_lin(P(0));
            const float og = db_to_lin(P(6));
            float* lin = xin_;
            for (int q = 0; q < n; ++q) lin[q] = std::clamp(d * buf[q], -1.0f, 1.0f);
            float hsum[kFxSub] = {};
            std::memset(macc_, 0, sizeof(float) * (std::size_t)n);
            for (int o = 0; o < kFxHarmonics; ++o) {
                // T_n(x) - T_n(0): Chebyshev polynomials send a full-scale
                // sine to its n-th harmonic alone.
                for (int q = 0; q < n; ++q) {
                    const float u = lin[q], u2 = u * u;
                    float v;
                    switch (o) {
                        case 0: v = u; break;
                        case 1: v = 2.0f * u2; break;
                        case 2: v = (4.0f * u2 - 3.0f) * u; break;
                        default: v = 8.0f * u2 * u2 - 8.0f * u2; break;
                    }
                    mtmp_[q] = v;
                }
                // Each order through its own response (none loaded: as is).
                const float* r = mtmp_;
                if (harm_.length(o) > 0) {
                    harm_.conv(o).process(mtmp_, hbuf_, n);
                    r = hbuf_;
                }
                const float g = P(1 + o);
                if (o == 0)
                    for (int q = 0; q < n; ++q) macc_[q] += g * r[q];
                else
                    for (int q = 0; q < n; ++q) hsum[q] += g * r[q];
            }
            const float R = 1.0f - kTwoPi * 10.0f / fs;
            for (int q = 0; q < n; ++q) {
                const float h = hsum[q] - harm_dc_x_ + R * harm_dc_y_;  // even orders carry DC
                harm_dc_x_ = hsum[q];
                harm_dc_y_ = h;
                buf[q] = og * (macc_[q] + h);
            }
            break;
        }
        case kFxKernel:
            kernel_.process(s, db_to_lin(P(0)), (int)P(1), (int)P(2), db_to_lin(P(3)), buf, n, fs);
            break;
        case kFxEcho: {
            float time_s = P(0) * 0.001f;
            if (P(5) >= 0.5f) {
                static constexpr double kNoteBeats[7] = {0.25, 1.0 / 3.0, 0.5, 0.75, 1.0, 1.5, 2.0};
                const int note = std::clamp((int)P(6), 0, 6);
                const double bpm = std::isfinite(s.bpm) ? std::max((double)s.bpm, 1.0) : 120.0;
                double t = kNoteBeats[note] * 60.0 / bpm;
                const double max_s = std::max((double)cfg_.max_echo_s, 1.0 / std::max((double)fs, 1.0));
                while (t > max_s) t *= 0.5;
                time_s = (float)t;
            }
            echo_[inst].process(time_s, P(1), P(2), P(3), P(4), buf, n, fs);
            break;
        }
        case kFxTalkbox: {
            FxTalkbox::Ctl c;
            c.drive_db = P(0);
            c.position = P(1);
            c.reso = P(2);
            c.shift_semi = P(3);
            c.cross = P(4);
            talk_[inst].process(c, buf, side, n, fs);
            const float g = db_to_lin(P(5));
            if (gain_[i] < 0.0f) gain_[i] = g;
            const float g0 = gain_[i], dg = (g - g0) / (float)n;
            for (int k = 0; k < n; ++k) buf[k] *= g0 + dg * (float)(k + 1);
            gain_[i] = g;
            break;
        }
        default: break;
    }
    const float mix = sl.on ? eff(i, -1, sm_[i][0]) : sm_[i][0];
    const float m0 = mixed_[i], dm = (mix - m0) / (float)n;
    if (mix < 1.0f || m0 < 1.0f)
        for (int k = 0; k < n; ++k) buf[k] = dry[k] + (m0 + dm * (float)(k + 1)) * (buf[k] - dry[k]);
    mixed_[i] = mix;
}

void FxRack::process(const float* x, const float* side, float* y, int n, const float* env_in) {
    run(x, side, y, n, env_in);
    // Something broke (not a number, infinite or absurdly loud, +120 dB): silence
    // and a fresh start instead of a rack that stays broken.
    bool ok = true;
    for (int i = 0; i < n; ++i) ok &= std::fabs(y[i]) <= 1e6f;
    if (!ok) {
        for (int i = 0; i < n; ++i) y[i] = 0.0f;
        reset_state();
    }
}

void FxStriker::process(const float* x, float* y, int n, float amount, float fs) {
    const float k = 1.0f - std::exp(-kTwoPi * 1500.0f / fs), fall = std::exp(-1.0f / (0.02f * fs)), st = 1.0f / (0.02f * fs);
    for (int i = 0; i < n; ++i) {
        const float v = x[i];
        amt_ = amount > amt_ ? std::min(amount, amt_ + st) : std::max(amount, amt_ - st);
        // An attack: what lies above 1.5 kHz (the pick, the stick) rises well above its recent level.
        lp_ += k * (v - lp_);
        const float h = v - lp_;
        in_sq_ += v * v;
        sum_ += h * h;
        peak_ = std::max(std::fabs(v), peak_ * fall);
        if (++at_ == kGrid) {
            at_ = 0;
            // The loudness of the playing: quick to rise, and slow to forget, so that a tail may end.
            in_ = std::max(std::sqrt(in_sq_ / kGrid), in_ * std::exp(-kGrid / (0.8f * fs)));
            in_sq_ = 0.0f;
            fast_ += 0.35f * (sum_ / kGrid - fast_);
            sum_ = 0.0f;
            loud_ = std::max(peak_, loud_ * std::exp(-kGrid / (2.0f * fs)));
            if (wait_ > 0) --wait_;
            else if (peak_ > 0.003f && fast_ > 2.2f * slow_ + 1e-9f) {
                const float hard = std::clamp(peak_ / std::max(loud_, 1e-6f), 0.0f, 1.0f);
                wait_ = (int)(0.075f * fs / kGrid);
                width_ = (0.0006f - 0.0004f * hard * hard) * fs;
                amp_ = peak_ * std::sqrt(0.7f * fs / width_);
                tail_ = 0.10f * amp_;  // a little of the noise a stick makes
                tail_k_ = std::exp(-1.0f / (0.003f * fs));
                pos_ = 0;
                ++hits_;
            }
            slow_ += (1.0f - std::exp(-kGrid / (0.045f * fs))) * (fast_ - slow_);
        }
        float hit = 0.0f;
        if (pos_ >= 0) {
            if ((float)pos_ < width_) hit = amp_ * std::sin(0.5f * kTwoPi * (float)pos_ / width_);
            rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
            hit += tail_ * (float)(std::int32_t)rng_ * 4.6566e-10f;
            tail_ *= tail_k_;
            if (++pos_ > (int)(0.03f * fs)) pos_ = -1;
        }
        y[i] = (1.0f - 0.85f * amt_) * v + amt_ * hit;
    }
}

void FxStriker::sustain(float* y, int n, float fs) {
    double e = 0.0;
    for (int i = 0; i < n; ++i) e += (double)y[i] * y[i];
    const float now = (float)(e / std::max(1, n)), dt = (float)n / fs;
    out_ += (1.0f - std::exp(-dt / (now > out_ ? 0.001f : 0.025f))) * (now - out_);
    // Seven tenths of the way (in dB) to the loudness of the playing, at most 24 dB up.
    const float want = in_ > 1e-5f ? std::clamp(std::pow(1.9f * in_ / std::sqrt(out_ + 1e-12f), 0.7f), 0.1f, 16.0f) : 1.0f;
    const float to = gain_ + (1.0f - std::exp(-dt / (want < gain_ ? 0.0007f : 0.03f))) * (want - gain_), dg = (to - gain_) / (float)n;
    const float top = 4.0f * in_ + 1e-4f;  // the first click of a hit is rounded off
    for (int i = 0; i < n; ++i) y[i] += amt_ * (top * std::tanh((gain_ + dg * (float)(i + 1)) * y[i] / top) - y[i]);
    gain_ = to;
}

void FxRack::main_response(const float* x, float* y, int n, int offset) {
    const float amount = s_ ? std::clamp(s_->strike, 0.0f, 1.0f) : 0.0f;
    if (!striker_.active(amount)) {
        main_(ctx_, x, y, n, offset);
        return;
    }
    float hit[kFxSub];
    for (int o = 0; o < n; o += kFxSub) {
        const int m = std::min(kFxSub, n - o);
        striker_.process(x + o, hit, m, amount, cfg_.fs);
        main_(ctx_, hit, y + o, m, offset + o);
        striker_.sustain(y + o, m, cfg_.fs);
    }
}

void FxRack::run(const float* x, const float* side, float* y, int n, const float* env_in) {
    // Other stages, or another order: fade out, change, fade in (5 ms each).
    const bool restructure = s_ && mail_.structure() != structure_;
    if (!restructure || duck_ <= 0.0f)
        if (FxSettings* ns = mail_.fetch()) apply(*ns);
    if (s_ && s_->listen && side_ <= 0.0f) tap.push(x, n);
    const float to = s_ && mail_.structure() != structure_ ? 0.0f : 1.0f;
    if (!s_ || (trivial_ && settled_ && wide_ == 0.0f && side_ * s_->width == 0.0f && to == 1.0f && duck_ == 1.0f)) {
        main_response(x, y, n, 0);
        if (song_on_) song_ += (double)n / cfg_.fs * song_bpm_ / 60.0;
        return;
    }
    const FxSettings& s = *s_;
    const float fs = cfg_.fs;
    const FxSlot& fbs = s.feedback;
    for (int o = 0; o < n; o += kFxSub) {
        const int m = std::min(kFxSub, n - o);
        const float st = (float)m / (0.005f * fs);
        duck0_ = duck_;
        duck_ = to > duck_ ? std::min(to, duck_ + st) : std::max(to, duck_ - st);
        glide();
        {
            const float w = side_ * s.width;
            wide_ += (1.0f - std::exp(-(float)m / (0.01f * fs))) * (w - wide_);
            if (std::fabs(wide_ - w) < 1e-4f) wide_ = w;
        }
        update_mods((env_in ? env_in : x) + o, side ? side + o : nullptr, m);
        // Chain input: the input plus the loop's return.
        const bool loop = fbs.on || fb_amt_ != 0.0f;
        if (loop) {
            auto FP = [&](int k) { return fx_to_plain(kFeedbackP[k], eff(kFxSlots, k, sm_[kFxSlots][k + 1])); };
            const float amt = FP(0) * sm_[kFxSlots][0], amt0 = fb_amt_, da = (amt - amt0) / (float)m;
            fb_amt_ = amt;
            const int D = std::clamp((int)std::lround(FP(1) * 0.001f * fs), kFxSub, fb_size_ - kFxSub);
            const float lpc = 1.0f - std::exp(-kTwoPi * FP(2) / fs);
            const float drive = 1.0f + 9.0f * FP(3);
            const float R = 1.0f - kTwoPi * FP(4) / fs;
            const int mask = fb_size_ - 1;
            for (int i = 0; i < m; ++i) {
                const float v = fb_[(fb_w_ + i - D) & mask];
                fb_lp_ += lpc * (v - fb_lp_);
                const float h = fb_lp_ - fb_dc_x_ + R * fb_dc_y_;
                fb_dc_x_ = fb_lp_;
                fb_dc_y_ = h;
                a_[i] = x[o + i] + (amt0 + da * (float)(i + 1)) * std::tanh(drive * h) / drive;
            }
        } else {
            std::memcpy(a_, x + o, sizeof(float) * (std::size_t)m);
        }
        for (int i = 0; i < s.n && i < kFxSlots; ++i) run_stage(i, a_, side ? side + o : nullptr, m, o);
        if (loop) {
            const int mask = fb_size_ - 1;
            const float g0 = fb_in_, dg = (sm_[kFxSlots][0] - g0) / (float)m;
            for (int i = 0; i < m; ++i) fb_[(fb_w_ + i) & mask] = (g0 + dg * (float)(i + 1)) * a_[i];
            fb_in_ = sm_[kFxSlots][0];
            fb_w_ = (fb_w_ + m) & mask;
        }
        std::memcpy(last_out_, a_, sizeof(float) * (std::size_t)m);
        for (int i = 0; i < m; ++i) y[o + i] = a_[i] * (duck0_ + (duck_ - duck0_) * (float)(i + 1) / (float)m);
    }
}

}  // namespace kc
