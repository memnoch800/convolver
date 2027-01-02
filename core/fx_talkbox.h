// fx_talkbox.h - the Talkbox stage: soft drive into mouth-shaped resonances.
// Zero latency, no memory outside the object, no allocation.
#pragma once

namespace kc {

class FxTalkbox {
public:
    struct Ctl {
        float drive_db = 12.0f;  // 0..36: harmonics for the resonances to shape
        float position = 0.0f;   // 0..1 through the mouth shapes A E I O U (0, .25, .5, .75, 1)
        float shift_semi = 0.0f; // -12..12: moves all resonances (size of the mouth)
        float reso = 0.5f;       // 0..1: broad to sharp
        float cross = 0.0f;      // 0..1: 0 = the mouth shapes, 1 = the sidechain's spectrum shapes the sound
    };
    void reset();
    // In place, any n >= 1 (usually 32). side may be nullptr (then cross acts as 0).
    void process(const Ctl& c, float* x, const float* side, int n, float fs);

private:
    static constexpr int kFormants = 4;
    static constexpr int kVocBands = 16;

    struct SvfState {
        float ic1 = 0.0f;
        float ic2 = 0.0f;
    };

    void reset_vocoder();
    void update_vocoder_coeffs(float fs);

    bool initialized_ = false;
    bool voc_active_ = false;
    float last_fs_ = 0.0f;

    // Smoothed drive and mix state.
    float drive_gain_ = 1.0f;
    float drive_makeup_ = 1.0f;
    float cross_ = 0.0f;

    // Smoothed mouth resonator parameters and states.
    float m_g_[kFormants] = {};
    float m_k_[kFormants] = {};
    float m_lvl_[kFormants] = {};
    SvfState mouth_[kFormants] = {};

    // Vocoder filter coefficients (recomputed when fs changes).
    float v_a1_[kVocBands] = {};
    float v_a2_[kVocBands] = {};
    float v_a3_[kVocBands] = {};
    float v_k_[kVocBands] = {};
    float v_att_ = 0.0f;
    float v_rel_ = 0.0f;
    float v_makeup_ = 1.0f;

    // Vocoder analysis/carrier states (two cascaded 2-pole stages per band) and envelopes.
    SvfState v_ana_[kVocBands][2] = {};
    SvfState v_car_[kVocBands][2] = {};
    float v_env_[kVocBands] = {};
};

}  // namespace kc
