// Strings from MIDI keys: in tune, every key sounds, they end, no clicks.
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>
#include "../core/key_synth.h"
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); ++bad; } } while (0)
struct S {
    std::vector<unsigned char> mem; kc::Arena a; kc::KeySynth k; float fs;
    explicit S(float f = 48000) : mem(kc::KeySynth::bytes_needed(f)), fs(f) { a.reset(mem.data(), mem.size()); CHECK(k.init(a, f), "init"); }
    std::vector<float> run(float sec) { std::vector<float> x((size_t)(sec * fs) / 64 * 64, 0.0f); for (size_t i = 0; i < x.size(); i += 64) k.add(&x[i], 64); return x; }
};
static float peak(const std::vector<float>& x) { float p = 0; for (float v : x) p = std::fmax(p, std::fabs(v)); return p; }
// Frequency near f from the phase advance between two windows.
static double pitch(const std::vector<float>& x, double f, double fs) {
    const int n = 8192, hop = (int)std::fmin(1024, 0.3 * fs / (0.03 * f)); std::complex<double> z[2];
    for (int w = 0; w < 2; ++w) for (int i = 0; i < n; ++i) z[w] += (double)x[4096 + w * hop + i] * (0.5 - 0.5 * std::cos(2 * M_PI * i / n)) * std::polar(1.0, -2 * M_PI * f * (i + w * hop) / fs);
    return f + std::arg(z[1] / z[0]) * fs / (2 * M_PI * hop);
}
// Largest jump of the third difference against its neighbourhood: a click stands out.
int main() {
    for (float fs : {44100.0f, 48000.0f, 96000.0f}) for (int n = 28; n <= 100; n += 3) {
        S s(fs); s.k.key(n, 0.8f); auto x = s.run(0.6f); const double f = 440 * std::pow(2.0, (n - 69) / 12.0), c = 1200 * std::log2(pitch(x, f, fs) / f);
        CHECK(std::fabs(c) < 8 && peak(x) > 0.05f && peak(x) < 0.5f, "note %d at %.0f Hz: %.1f cents off, peak %.2f", n, fs, c, peak(x));
    }
    for (int n = 0; n < 128; ++n) { S s; s.k.key(n, 1); auto x = s.run(0.2f); CHECK(std::isfinite(peak(x)) && peak(x) > 0.01f && peak(x) < 0.6f, "note %d: peak %f", n, peak(x)); }
    { S s; CHECK(peak(s.run(0.1f)) == 0, "silent"); s.k.key(60, 1); s.run(0.3f); s.k.key(60, 0); s.run(0.7f); CHECK(peak(s.run(0.1f)) == 0, "key up ends the note"); }
    { S s; s.k.sustain(true); s.k.key(60, 1); s.run(0.1f); s.k.key(60, 0); s.run(0.5f); CHECK(peak(s.run(0.1f)) > 0.01f, "pedal holds"); s.k.sustain(false); s.run(0.8f); CHECK(peak(s.run(0.1f)) == 0, "pedal up"); }
    { S s; s.k.key(60, 1); s.k.key(60, 0); CHECK(peak(s.run(0.05f)) > 0.05f, "a tap within one block sounds"); s.run(0.8f); CHECK(peak(s.run(0.1f)) == 0, "and ends"); }
    { S s; s.k.key(60, 1, 0); s.k.key(64, 1, 1); s.run(0.1f); s.k.all_off(); s.run(0.8f); CHECK(peak(s.run(0.1f)) == 0, "all off"); }
    { S s; float hi, lo; s.k.key(60, 1); hi = peak(s.run(0.1f)); S t; t.k.key(60, 0.1f); lo = peak(t.run(0.1f)); CHECK(lo < 0.6f * hi && lo > 0.05f * hi, "velocity %f %f", lo, hi); }
    { S s; for (int i = 0; i < 400; ++i) { s.k.key(40 + i * 7 % 50, 1); auto x = s.run(0.01f); CHECK(std::isfinite(peak(x)) && peak(x) < 5, "many keys %f", peak(x)); } for (int n = 0; n < 128; ++n) { s.k.key(n, 0); if (n % 40 == 39) s.run(0.01f); } s.run(1); CHECK(peak(s.run(0.1f)) == 0, "all end"); }
    { S s; s.k.key(40, 1); s.run(30); CHECK(peak(s.run(0.1f)) == 0, "a held string dies away"); }
    // Taking a string away or playing a key again: the low, smooth notes stay smooth.
    { S s; for (int i = 0; i < 12; ++i) s.k.key(28 + i, 0.01f); s.run(1.5f); float before = 0, after = 0; auto x = s.run(0.05f); for (size_t i = 1; i < x.size(); ++i) before = std::fmax(before, std::fabs(x[i] - x[i - 1]));
      s.k.key(60, 0.01f); x = s.run(0.0014f); for (size_t i = 1; i < x.size() && i < 8; ++i) after = std::fmax(after, std::fabs(x[i] - x[i - 1])); CHECK(after < 3 * before + 1e-3f, "stolen string jumps %f, before %f", after, before); }
    printf(bad ? "%d FAILED\n" : "key synth: all passed\n", bad); return bad != 0;
}
