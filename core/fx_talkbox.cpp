// fx_talkbox.cpp - real-time talkbox effect with parallel TPT SVF formants and 16-band vocoder.
#include "fx_talkbox.h"

#include <algorithm>
#include <cmath>

namespace kc {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kMinFs = 8000.0f;
constexpr float kMaxFs = 192000.0f;
constexpr float kDefaultFs = 48000.0f;
constexpr float kMaxNyqFrac = 0.45f;
constexpr float kDenormFloor = 1e-20f;

// Drive make-up reference keeps loudness steady around typical input levels and equals 1 at 0 dB.
constexpr float kDriveRef = 0.2f;

// Mouth resonator shapes A, E, I, O, U at position 0, 0.25, 0.5, 0.75, 1.0.
constexpr float kFormantFreq[5][4] = {
    { 730.0f, 1090.0f, 2440.0f, 3400.0f },  // A
    { 530.0f, 1840.0f, 2480.0f, 3500.0f },  // E
    { 270.0f, 2290.0f, 3010.0f, 3600.0f },  // I
    { 570.0f,  840.0f, 2410.0f, 3300.0f },  // O
    { 300.0f,  870.0f, 2240.0f, 3200.0f },  // U
};
constexpr float kFormantDb[5][4] = {
    { 0.0f, -3.0f, -16.0f, -24.0f },  // A
    { 0.0f, -6.0f, -12.0f, -22.0f },  // E
    { 0.0f, -8.0f, -12.0f, -20.0f },  // I
    { 0.0f, -4.0f, -24.0f, -30.0f },  // O
    { 0.0f, -8.0f, -28.0f, -34.0f },  // U
};
constexpr float kMinBwHz = 35.0f;
constexpr float kMaxBwHz = 250.0f;
constexpr float kMinFormantHz = 20.0f;

// Vocoder filter-bank settings (4-pole band-pass per band, two cascaded 2-pole SVFs).
constexpr float kVocMinHz = 120.0f;
constexpr float kVocMaxHz = 7000.0f;
constexpr float kVocK = 0.27f;  // Q ~= 3.7 per stage for smooth overlap across 16 log-spaced bands
constexpr float kAttackSec = 0.003f;
constexpr float kReleaseSec = 0.025f;
constexpr float kSideRefRms = 0.25118864f;  // -12 dBFS RMS
constexpr float kEnvNoiseFactor = 1.25f;

inline float clamp_param(float v, float lo, float hi, float def) {
    if (!std::isfinite(v)) return def;
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float db_to_lin(float db) {
    return std::pow(10.0f, db * 0.05f);
}

inline float flush_denorm(float v) {
    return (std::fabs(v) < kDenormFloor) ? 0.0f : v;
}

// One step of a unit-peak-gain TPT state-variable band-pass filter.
inline float svf_bp(float x, float a1, float a2, float a3, float k, float& ic1, float& ic2) {
    const float v3 = x - ic2;
    const float v1 = a1 * ic1 + a2 * v3;
    const float v2 = ic2 + a2 * ic1 + a3 * v3;
    ic1 = flush_denorm(2.0f * v1 - ic1);
    ic2 = flush_denorm(2.0f * v2 - ic2);
    return k * v1;
}

}  // namespace

void FxTalkbox::reset_vocoder() {
    for (int b = 0; b < kVocBands; ++b) {
        v_ana_[b][0].ic1 = 0.0f;
        v_ana_[b][0].ic2 = 0.0f;
        v_ana_[b][1].ic1 = 0.0f;
        v_ana_[b][1].ic2 = 0.0f;
        v_car_[b][0].ic1 = 0.0f;
        v_car_[b][0].ic2 = 0.0f;
        v_car_[b][1].ic1 = 0.0f;
        v_car_[b][1].ic2 = 0.0f;
        v_env_[b] = 0.0f;
    }
}

void FxTalkbox::reset() {
    initialized_ = false;
    voc_active_ = false;
    last_fs_ = 0.0f;
    drive_gain_ = 1.0f;
    drive_makeup_ = 1.0f;
    cross_ = 0.0f;

    for (int j = 0; j < kFormants; ++j) {
        m_g_[j] = 0.0f;
        m_k_[j] = 0.0f;
        m_lvl_[j] = 0.0f;
        mouth_[j].ic1 = 0.0f;
        mouth_[j].ic2 = 0.0f;
    }
    reset_vocoder();
}

void FxTalkbox::update_vocoder_coeffs(float fs) {
    const float f_max_nyq = kMaxNyqFrac * fs;
    const float f_hi = std::min(kVocMaxHz, f_max_nyq);
    const float ratio = std::pow(f_hi / kVocMinHz, 1.0f / static_cast<float>(kVocBands - 1));

    float norm2 = 0.0f;
    float fc = kVocMinHz;
    for (int b = 0; b < kVocBands; ++b) {
        const float f = std::min(fc, f_max_nyq);
        const float g = std::tan(kPi * f / fs);
        const float a1 = 1.0f / (1.0f + g * (g + kVocK));
        const float a2 = g * a1;
        v_a1_[b] = a1;
        v_a2_[b] = a2;
        v_a3_[b] = g * a2;
        v_k_[b] = kVocK;

        const float band_enbw = 0.5f * kPi * kVocK * f / fs;
        norm2 += band_enbw * band_enbw;
        fc *= ratio;
    }

    v_att_ = 1.0f - std::exp(-1.0f / (kAttackSec * fs));
    v_rel_ = 1.0f - std::exp(-1.0f / (kReleaseSec * fs));

    // Scale output so -12 dBFS broadband noise sidechain stays near unity gain.
    const float est = kEnvNoiseFactor * kSideRefRms * std::sqrt(norm2);
    v_makeup_ = (est > 1e-6f) ? (1.0f / est) : 1.0f;
    last_fs_ = fs;
}

void FxTalkbox::process(const Ctl& c, float* x, const float* side, int n, float fs) {
    if (!x || n <= 0) return;

    fs = clamp_param(fs, kMinFs, kMaxFs, kDefaultFs);
    if (fs != last_fs_) {
        update_vocoder_coeffs(fs);
    }

    const Ctl def;
    const float drive_db = clamp_param(c.drive_db, 0.0f, 36.0f, def.drive_db);
    const float position = clamp_param(c.position, 0.0f, 1.0f, def.position);
    const float shift_semi = clamp_param(c.shift_semi, -12.0f, 12.0f, def.shift_semi);
    const float reso = clamp_param(c.reso, 0.0f, 1.0f, def.reso);
    const float t_cross = (side != nullptr) ? clamp_param(c.cross, 0.0f, 1.0f, def.cross) : 0.0f;

    // Drive targets: exact unity at 0 dB, steady loudness across drive range.
    const float t_drive_gain = db_to_lin(drive_db);
    const float t_drive_makeup = std::tanh(kDriveRef) / std::tanh(t_drive_gain * kDriveRef);

    // Mouth resonator targets: log-frequency and dB interpolation across A-E-I-O-U.
    const float pos_scaled = position * 4.0f;
    int i0 = static_cast<int>(pos_scaled);
    if (i0 >= 4) i0 = 3;
    const int i1 = i0 + 1;
    const float frac = pos_scaled - static_cast<float>(i0);

    const float shift_ratio = std::pow(2.0f, shift_semi / 12.0f);
    const float bw = kMaxBwHz * std::pow(kMinBwHz / kMaxBwHz, reso);
    const float f_max_nyq = kMaxNyqFrac * fs;

    float t_g[kFormants];
    float t_k[kFormants];
    float t_lvl[kFormants];
    for (int j = 0; j < kFormants; ++j) {
        const float f0 = kFormantFreq[i0][j];
        const float f1 = kFormantFreq[i1][j];
        float fc = f0 * std::pow(f1 / f0, frac) * shift_ratio;
        fc = std::min(std::max(fc, kMinFormantHz), f_max_nyq);

        const float db = kFormantDb[i0][j] + frac * (kFormantDb[i1][j] - kFormantDb[i0][j]);
        // Alternating signs keep adjacent resonators in phase between their peaks.
        const float sign = (j & 1) ? -1.0f : 1.0f;

        t_g[j] = std::tan(kPi * fc / fs);
        t_k[j] = bw / fc;
        t_lvl[j] = sign * db_to_lin(db);
    }

    // First block after reset starts directly at target values.
    if (!initialized_) {
        drive_gain_ = t_drive_gain;
        drive_makeup_ = t_drive_makeup;
        cross_ = t_cross;
        for (int j = 0; j < kFormants; ++j) {
            m_g_[j] = t_g[j];
            m_k_[j] = t_k[j];
            m_lvl_[j] = t_lvl[j];
        }
        initialized_ = true;
    }

    const float inv_n = 1.0f / static_cast<float>(n);
    const float d_dg = (t_drive_gain - drive_gain_) * inv_n;
    const float d_dm = (t_drive_makeup - drive_makeup_) * inv_n;
    const float d_cr = (t_cross - cross_) * inv_n;

    float d_g[kFormants];
    float d_k[kFormants];
    float d_lvl[kFormants];
    for (int j = 0; j < kFormants; ++j) {
        d_g[j] = (t_g[j] - m_g_[j]) * inv_n;
        d_k[j] = (t_k[j] - m_k_[j]) * inv_n;
        d_lvl[j] = (t_lvl[j] - m_lvl_[j]) * inv_n;
    }

    float dg = drive_gain_;
    float dm = drive_makeup_;
    float cr = cross_;

    float g[kFormants];
    float k[kFormants];
    float lvl[kFormants];
    for (int j = 0; j < kFormants; ++j) {
        g[j] = m_g_[j];
        k[j] = m_k_[j];
        lvl[j] = m_lvl_[j];
    }

    const bool run_voc = (cross_ > 0.0f) || (t_cross > 0.0f);
    if (!run_voc && voc_active_) {
        // Clear stale vocoder state once after ramping down to zero so re-entry does not click.
        reset_vocoder();
        voc_active_ = false;
    }

    if (!run_voc) {
        for (int i = 0; i < n; ++i) {
            const float driven = std::tanh(x[i] * dg) * dm;
            float mouth = 0.0f;
            for (int j = 0; j < kFormants; ++j) {
                const float gj = g[j];
                const float kj = k[j];
                const float a1 = 1.0f / (1.0f + gj * (gj + kj));
                const float a2 = gj * a1;
                const float a3 = gj * a2;
                mouth += lvl[j] * svf_bp(driven, a1, a2, a3, kj, mouth_[j].ic1, mouth_[j].ic2);
                g[j] += d_g[j];
                k[j] += d_k[j];
                lvl[j] += d_lvl[j];
            }
            x[i] = mouth;
            dg += d_dg;
            dm += d_dm;
        }
    } else {
        voc_active_ = true;
        const float att = v_att_;
        const float rel = v_rel_;
        const float vmk = v_makeup_;
        for (int i = 0; i < n; ++i) {
            const float driven = std::tanh(x[i] * dg) * dm;
            const float sc = (side != nullptr) ? side[i] : 0.0f;

            float mouth = 0.0f;
            for (int j = 0; j < kFormants; ++j) {
                const float gj = g[j];
                const float kj = k[j];
                const float a1 = 1.0f / (1.0f + gj * (gj + kj));
                const float a2 = gj * a1;
                const float a3 = gj * a2;
                mouth += lvl[j] * svf_bp(driven, a1, a2, a3, kj, mouth_[j].ic1, mouth_[j].ic2);
                g[j] += d_g[j];
                k[j] += d_k[j];
                lvl[j] += d_lvl[j];
            }

            float voc = 0.0f;
            for (int b = 0; b < kVocBands; ++b) {
                const float a1 = v_a1_[b];
                const float a2 = v_a2_[b];
                const float a3 = v_a3_[b];
                const float bk = v_k_[b];
                const float s_bp1 = svf_bp(sc, a1, a2, a3, bk, v_ana_[b][0].ic1, v_ana_[b][0].ic2);
                const float s_bp = svf_bp(s_bp1, a1, a2, a3, bk, v_ana_[b][1].ic1, v_ana_[b][1].ic2);
                const float c_bp1 = svf_bp(driven, a1, a2, a3, bk, v_car_[b][0].ic1, v_car_[b][0].ic2);
                const float c_bp = svf_bp(c_bp1, a1, a2, a3, bk, v_car_[b][1].ic1, v_car_[b][1].ic2);

                const float rect = std::fabs(s_bp);
                const float coef = (rect > v_env_[b]) ? att : rel;
                float env = v_env_[b] + coef * (rect - v_env_[b]);
                if (env < kDenormFloor) env = 0.0f;
                v_env_[b] = env;

                // Alternating signs keep adjacent 4-pole bands in phase between centres.
                voc += ((b & 1) ? -env : env) * c_bp;
            }
            voc *= vmk;

            x[i] = (1.0f - cr) * mouth + cr * voc;
            dg += d_dg;
            dm += d_dm;
            cr += d_cr;
        }
    }

    // Snap state to exact targets to avoid drift across blocks.
    drive_gain_ = t_drive_gain;
    drive_makeup_ = t_drive_makeup;
    cross_ = t_cross;
    for (int j = 0; j < kFormants; ++j) {
        m_g_[j] = t_g[j];
        m_k_[j] = t_k[j];
        m_lvl_[j] = t_lvl[j];
    }
}

}  // namespace kc
