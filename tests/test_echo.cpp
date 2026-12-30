#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "../core/fx.h"
#include "../core/test_sound.h"
using namespace kc;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)
static void thru(void*, const float* in, float* out, int n, int) { std::memcpy(out, in, sizeof(float) * (std::size_t)n); }
static int par(const char* name) { for (int k = 0; k < fx_param_count(kFxEcho); ++k) if (!std::strcmp(fx_params(kFxEcho)[k].name, name)) return k; return -1; }
struct Rig {
    FxRack::Config c; std::vector<char> m; Arena a; FxRack* r; FxSettings s;
    explicit Rig(float fs = 48000) : c(mk(fs)), m(FxRack::bytes_needed(c)), a(m.data(), m.size()), r(new FxRack) {
        CHECK(r->init(a, c, thru, nullptr) && !a.failed(), "init"); s.n = 1; FxSettings::defaults(s.slot[0], kFxEcho); }
    ~Rig() { delete r; }
    static FxRack::Config mk(float fs) { FxRack::Config c; c.fs = fs; c.max_frame = 2000; return c; }
    void set(const char* n, float v) { s.slot[0].p[par(n)] = fx_to_norm(fx_params(kFxEcho)[par(n)], v); }
    std::vector<float> run(const std::vector<float>& x, int chunk = 100) { r->mailbox().publish(s); std::vector<float> y(x.size());
        for (std::size_t i = 0; i < x.size(); i += (std::size_t)chunk) { int n = (int)std::min<std::size_t>((std::size_t)chunk, x.size() - i); r->process(&x[i], nullptr, &y[i], n); } return y; }
};
static float tone_at(const std::vector<float>& y, int a, int n, double f, double fs) { double c = 0, s = 0; for (int i = 0; i < n; ++i) { double w = 0.5 - 0.5 * std::cos(6.283185307179586 * i / n); c += w * y[(std::size_t)(a + i)] * std::cos(6.283185307179586 * f * i / fs); s += w * y[(std::size_t)(a + i)] * std::sin(6.283185307179586 * f * i / fs); } return (float)(4 * std::hypot(c, s) / n); }
int main() {
    CHECK(kFxEcho == 9 && kFxTypes == 10 && std::string(fx_type_name(kFxEcho)) == "Echo" && fx_param_count(kFxEcho) == 7, "type");
    { FxSlot d; FxSettings::defaults(d, kFxEcho); CHECK(d.mix == 1.0f && std::fabs(fx_to_plain(fx_params(kFxEcho)[0], d.p[0]) - 375) < 0.5f, "defaults"); }
    { // Echoes of a tone burst: time, level, repeats.
        Rig r; r.set("Time", 250); r.set("Repeats", 0.5f); r.set("Level", 0.6f); r.set("Tone", 20000); r.set("Low cut", 20);
        std::vector<float> x(60000, 0.0f); for (int i = 0; i < 4800; ++i) x[(std::size_t)i] = (0.5f - 0.5f * std::cos(6.2831853f * i / 4800)) * std::sin(6.2831853f * 1000 * i / 48000);
        auto y = r.run(x); float e0 = 0, e = 0;
        for (int i = 0; i < 4800; ++i) { e0 = std::max(e0, std::fabs(x[(std::size_t)i])); e = std::max(e, std::fabs(y[(std::size_t)i] - x[(std::size_t)i])); }
        CHECK(e < 1e-6f, "dry sound unchanged %g", e);
        const float p0 = tone_at(x, 0, 4800, 1000, 48000);
        for (int k = 1; k <= 3; ++k) { const float g = tone_at(y, 12000 * k, 4800, 1000, 48000) / p0, w = 0.6f * std::pow(0.5f, (float)(k - 1)); CHECK(std::fabs(g / w - 1) < 0.03f, "echo %d gain %g, wanted %g", k, g, w); }
        for (int i = 6000; i < 11900; ++i) if (std::fabs(y[(std::size_t)i]) > 1e-6f) { CHECK(false, "sound before the first echo at %d", i); break; }
        std::vector<float> z(60000, 0.0f); z[0] = 1; Rig q; q.s = r.s; auto h = q.run(z, 7); int at = 1; for (int i = 1; i < 20000; ++i) if (std::fabs(h[(std::size_t)i]) > std::fabs(h[(std::size_t)at])) at = i;
        CHECK(at == 12000, "first echo at sample %d", at);
        Rig q2; q2.s = r.s; auto h2 = q2.run(z, 64); double d = 0; for (std::size_t i = 0; i < z.size(); ++i) d = std::max(d, (double)std::fabs(h[i] - h2[i])); CHECK(d < 1e-5, "block size changes the sound %g", d);
    }
    { // Sync and notes, at several rates.
        const double beats[] = {0.25, 1 / 3.0, 0.5, 0.75, 1, 1.5, 2};
        for (float fs : {44100.0f, 48000.0f, 96000.0f}) for (int k = 0; k < 7; ++k) { Rig r(fs); r.s.bpm = 100; r.set("Sync", 1); r.set("Note", (float)k); r.set("Tone", 20000);
            std::vector<float> z((std::size_t)(fs * 1.5), 0.0f); z[0] = 1; auto h = r.run(z); int at = 1; for (int i = 1; i < (int)z.size(); ++i) if (std::fabs(h[(std::size_t)i]) > std::fabs(h[(std::size_t)at])) at = i;
            CHECK(std::abs(at - (int)std::lround(beats[k] * 0.6 * fs)) <= 1, "note %d at %.0f: %d", k, fs, at); }
        Rig r; r.s.bpm = 30; r.set("Sync", 1); r.set("Note", 6); r.set("Tone", 20000); std::vector<float> z(110000, 0.0f); z[0] = 1; auto h = r.run(z); int at = 1; for (int i = 1; i < (int)z.size(); ++i) if (std::fabs(h[(std::size_t)i]) > std::fabs(h[(std::size_t)at])) at = i;
        CHECK(std::abs(at - 96000) <= 1, "too long a note is halved: %d", at);
    }
    { // Damping: later repeats are darker and thinner.
        Rig r; r.set("Time", 100); r.set("Repeats", 0.9f); r.set("Level", 1); r.set("Tone", 2000); r.set("Low cut", 300); std::vector<float> z(48000, 0.0f); z[0] = 1; auto h = r.run(z);
        auto rel = [&](int k, double f) { return tone_at(h, 4800 * k - 480, 2400, f, 48000) / tone_at(h, 4800 * k - 480, 2400, 800, 48000); };
        CHECK(rel(6, 6000) < 0.3f * rel(1, 6000) && rel(6, 80) < 0.5f * rel(1, 80), "damping %g %g, %g %g", rel(1, 6000), rel(6, 6000), rel(1, 80), rel(6, 80));
    }
    { // Wild changes stay finite, bounded and free of clicks; stage off = through.
        Rig r; srand(1); std::vector<float> x(4800), all; double ph = 0; float worst = 0, last = 0;
        for (int k = 0; k < 120; ++k) { for (auto& v : x) { v = 0.3f * (float)std::sin(ph); ph += 6.283185307179586 * 110 / 48000; }
            if (k % 3 == 0) { r.set("Time", 20 + rand() % 1900); r.set("Repeats", (rand() % 96) / 100.0f); r.set("Level", (rand() % 101) / 100.0f); }
            for (float v : r.run(x, 1 + rand() % 200)) { CHECK(std::isfinite(v) && std::fabs(v) < 12, "bounded %g", v); if (k || last) worst = std::max(worst, std::fabs(v - last)); last = v; if (fails > 5) return 1; } }
        CHECK(worst < 0.35f, "jump between samples %g", worst);
        Rig o; o.s.slot[0].on = false; auto y = o.run(x); double d = 0; for (std::size_t i = 0; i < x.size(); ++i) d = std::max(d, (double)std::fabs(y[i] - x[i])); CHECK(d < 1e-6, "off = through");
        Rig two; two.s.n = 3; for (int i = 0; i < 3; ++i) FxSettings::defaults(two.s.slot[i], kFxEcho); two.run(x); CHECK(!two.a.failed(), "a third echo is ignored");
    }
    for (float fs : {44100.0f, 48000.0f, 96000.0f, 192000.0f}) {
        std::vector<char> m(TestSound::bytes_needed(fs)); Arena a(m.data(), m.size()); TestSound t; CHECK(t.init(a, fs) && !a.failed(), "test sound init");
        std::vector<float> x(1000, 0.25f); t.add(x.data(), 1000); bool same = true; for (float v : x) same &= v == 0.25f; CHECK(same && t.playing() == 0, "off touches nothing");
        for (int kind = 1; kind <= 2; ++kind) { const int P = (int)std::lround(TestSound::period_s(kind) * fs); std::vector<float> y((std::size_t)(2 * P), 0.0f); t.play(kind); for (int i = 0; i < 2 * P; i += 128) t.add(&y[(std::size_t)i], std::min(128, 2 * P - i));
            float pk = 0; double mean = 0, d = 0, e1 = 0, e2 = 0; for (int i = 0; i < P; ++i) { pk = std::max(pk, std::fabs(y[(std::size_t)i])); mean += y[(std::size_t)i] / P; if (i > 0.02 * fs) d = std::max(d, (double)std::fabs(y[(std::size_t)i] - y[(std::size_t)(i + P)])); (i < P / 4 ? e1 : i > 9 * (P / 10) ? e2 : mean) += i < P / 4 || i > 9 * (P / 10) ? (double)y[(std::size_t)i] * y[(std::size_t)i] : 0; }
            CHECK(pk >= 0.35f && pk <= 0.6f && std::fabs(mean) < 0.002 && d < 1e-6, "kind %d at %.0f: peak %g mean %g loop %g", kind, fs, pk, mean, d); CHECK(e2 < 1e-3 * e1, "decays before the period ends");
            CHECK(std::fabs(y[0]) < 1e-3f && std::fabs(y[(std::size_t)P - 1]) < 1e-3f, "starts and ends in silence");
            if (kind == 1) for (double f : {82.41, 123.47, 164.81, 196.0, 246.94, 329.63}) { const int n = (int)fs; const float on = tone_at(y, (int)(0.15 * fs), n, f, fs); CHECK(on > 0.004f, "string %g Hz: %g", f, on); }
            t.play(0); std::vector<float> z((std::size_t)(0.05 * fs), 0.0f); t.add(z.data(), (int)z.size()); float tail = 0; for (std::size_t i = (std::size_t)(0.012 * fs); i < z.size(); ++i) tail = std::max(tail, std::fabs(z[i])); CHECK(tail == 0, "stops within 10 ms"); }
    }
    std::printf(fails ? "%d FAILED\n" : "ALL ENGINE TESTS PASSED\n", fails); return fails ? 1 : 0;
}
