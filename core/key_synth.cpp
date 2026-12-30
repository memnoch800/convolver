#include "key_synth.h"

#include <algorithm>
#include <cmath>

namespace kc {

namespace {
constexpr double kPi = 3.14159265358979323846;
int line_size(float fs) { return (int)std::ceil(fs / 8.0f) + 4; }  // the lowest MIDI note is 8.2 Hz
}  // namespace

std::size_t KeySynth::bytes_needed(float fs) {
    return kVoices * (sizeof(float) * (std::size_t)line_size(fs) + 64);
}

bool KeySynth::init(Arena& a, float fs) {
    fs_ = fs;
    size_ = line_size(fs);
    for (Queue& q : q_) q.r.store(q.w.load());
    pedal_ = false;
    rest_ = 0.0f;
    for (Voice& v : v_) {
        v = Voice();
        v.line = a.alloc<float>((std::size_t)size_);
        if (!v.line) return false;
    }
    return true;
}

// Karplus-Strong: a period of shaped noise in a loop with a gentle low-pass and
// an all-pass that tunes the fraction of a sample.
void KeySynth::start(int note, float velocity) {
    // A free string, else a released one, else the oldest. The same key again
    // damps its old string.
    Voice* v = &v_[0];
    auto rank = [](const Voice& c) { return c.note < 0 ? 0 : c.down || c.held ? 2 : 1; };
    for (Voice& c : v_) {
        if (c.note == note) {
            c.down = c.held = false;
            c.least = 0;
        }
        if (rank(c) < rank(*v) || (rank(c) == rank(*v) && c.age < v->age)) v = &c;
    }
    if (v->note >= 0) rest_ += v->last;  // a string taken away fades out instead of stopping dead
    const double f = 440.0 * std::pow(2.0, (note - 69) / 12.0);
    const double period = fs_ / f - 0.5;  // the two-point low-pass delays by half a sample
    int len = std::clamp((int)std::floor(period - 0.3), 2, size_ - 2);
    const double d = std::clamp(period - len, 0.3, 1.3);
    float* line = v->line;
    // Softer keys are duller: smooth the noise more.
    const float a = 0.25f + 0.7f * velocity;
    float s = 0.0f, mean = 0.0f, peak = 1e-6f;
    for (int i = 0; i < len; ++i) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        s += a * ((float)(rng_ >> 8) / 8388608.0f - 1.0f - s);
        line[i] = s;
        mean += s;
    }
    mean /= (float)len;
    for (int i = 0; i < len; ++i) peak = std::max(peak, std::fabs(line[i] - mean));
    // Noise for the pluck, a sine for a firm root.
    for (int i = 0; i < len; ++i)
        line[i] = 0.55f * (line[i] - mean) / peak + 0.45f * (float)std::sin(2.0 * kPi * i / len);
    v->note = note;
    v->pos = 0;
    v->len = len;
    v->age = ++clock_;
    v->down = true;
    v->held = false;
    v->frac = (float)((1.0 - d) / (1.0 + d));
    const double t60 = std::clamp(5.0 * std::pow(220.0 / f, 0.35), 0.6, 9.0);
    v->loss = (float)std::pow(10.0, -3.0 / (f * t60));
    v->lp = v->ap_x = v->ap_y = 0.0f;
    v->level = 0.32f * (0.25f + 0.75f * velocity);
    v->fade = 0.0f;  // 1 ms in
    v->least = (int)(0.03f * fs_);
}

void KeySynth::event(const Event& e) {
    if (e.what < 128) {
        if (e.v > 0.0f) {
            start(e.what, std::min(e.v, 1.0f));
            return;
        }
        for (Voice& v : v_)
            if (v.note == e.what && v.down) {
                v.down = false;
                v.held = pedal_;
            }
    } else if (e.what == 128) {
        pedal_ = e.v > 0.0f;
        if (!pedal_)
            for (Voice& v : v_) v.held = false;
    } else {
        pedal_ = false;
        for (Voice& v : v_) v.down = v.held = false;
    }
}

void KeySynth::add(float* x, int n) {
    if (!v_[0].line) return;
    for (Queue& q : q_) {
        unsigned r = q.r.load(std::memory_order_relaxed);
        const unsigned w = q.w.load(std::memory_order_acquire);
        for (; r != w; ++r) event(q.e[r & 63]);
        q.r.store(r, std::memory_order_release);
    }
    if (rest_ != 0.0f) {
        const float k = std::exp(-1.0f / (0.004f * fs_));
        for (int i = 0; i < n; ++i) {
            x[i] += rest_;
            rest_ *= k;
        }
        if (std::fabs(rest_) < 1e-6f) rest_ = 0.0f;
    }
    const float in = 1.0f / (0.001f * fs_), out = std::exp(-1.0f / (0.06f * fs_));
    for (Voice& v : v_) {
        if (v.note < 0) continue;
        const bool on = v.down || v.held || v.least > 0;
        v.least = std::max(0, v.least - n);
        float top = 0.0f;
        for (int i = 0; i < n; ++i) {
            const float s = v.line[v.pos];
            const float lp = 0.5f * (s + v.lp) * v.loss;
            v.lp = s;
            const float y = v.frac * (lp - v.ap_y) + v.ap_x;
            v.ap_x = lp;
            v.ap_y = y;
            v.line[v.pos] = std::fabs(y) > 1e-15f ? y : 0.0f;
            if (++v.pos >= v.len) v.pos = 0;
            v.fade = on ? std::min(1.0f, v.fade + in) : v.fade * out;  // key up: damped like a palm on the string
            v.last = v.level * v.fade * s;
            x[i] += v.last;
            top = std::max(top, std::fabs(v.fade * s));
        }
        if ((!on && v.fade < 1e-4f) || (n >= 16 && on && v.fade >= 1.0f && top < 1e-5f)) v.note = -1;
    }
}

}  // namespace kc
