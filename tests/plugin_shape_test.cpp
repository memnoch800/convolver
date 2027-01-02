// The shape source inside the plugin, in real time: still shapes stand still, turning
// ones move without clicks, the host's automation, cables and keys reach them.
// plugin_shape_test clip START SOUND SECONDS FILE.f32 (START a number of shape_starts(),
// -1 the concert hall; SOUND 1 guitar, 2 drums, or a mono .f32 file to loop) writes the effect
// alone, stereo. KC_HARMONY sets that knob.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <random>
#include <string>

#include "../core/test_sound.h"
#include "mini_host.h"
#include "pluginterfaces/base/ustring.h"
typedef std::vector<float> V;
typedef std::chrono::steady_clock Clock;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { ++bad; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static const double kFs = 48000;

struct Plug {
    kcvst::KspacePlugin* p = new kcvst::KspacePlugin();
    Plug() {
        p->initialize(nullptr);
        ProcessSetup ps{kRealtime, kSample32, 1024, kFs};
        p->setupProcessing(ps);
        p->setActive(true);  // the window stays closed: the plugin's own thread does the work
        edit([](kcui::CanvasModel& m) { m.fx.limiter = false; m.fx.s.width = 0; m.prm.predelay_ms = 0; });
        p->edit_param(kcvst::kDry, 0.0, 1);
        p->edit_param(kcvst::kWet, 1.0, 1);
    }
    ~Plug() { p->setActive(false); p->terminate(); p->release(); }
    void edit(const std::function<void(kcui::CanvasModel&)>& f) {
        std::lock_guard<std::recursive_mutex> l(p->ui_mutex());
        f(p->painter().model());
    }
    V ir() { return p->painter().worker().last_ir(); }
    // Plays until a new response has arrived (a sanitizer build is slow).
    void settle(const V& old);
    // In step with the clock on the wall, as in a song.
    void play(const V& x, V& l, V& r, Changes* c = nullptr) {
        l.assign(x.size(), 0);
        r.assign(x.size(), 0);
        const auto t0 = Clock::now();
        for (size_t i = 0; i < x.size(); i += 480) {
            const int n = (int)std::min<size_t>(480, x.size() - i);
            float* in[2] = {const_cast<float*>(&x[i]), const_cast<float*>(&x[i])};
            float* out[2] = {&l[i], &r[i]};
            AudioBusBuffers ib{}, ob{};
            ib.numChannels = ob.numChannels = 2; ib.channelBuffers32 = in; ob.channelBuffers32 = out;
            ProcessData pd;
            pd.numSamples = n; pd.numInputs = 1; pd.inputs = &ib; pd.numOutputs = 1; pd.outputs = &ob; pd.symbolicSampleSize = kSample32;
            if (c && i == 0) pd.inputParameterChanges = c;
            p->process(pd);
            std::this_thread::sleep_until(t0 + std::chrono::duration<double>((double)(i + n) / kFs));
        }
    }
};
static V sine(double f, double secs) { V v((size_t)(secs * kFs)); for (size_t i = 0; i < v.size(); ++i) v[i] = (float)(0.25 * std::sin(6.283185307 * f * (double)i / kFs) * std::min(1.0, i / 4800.0)); return v; }
void Plug::settle(const V& old) { V l, r; for (int k = 0; k < 100 && ir() == old; ++k) play(V(4800, 0.0f), l, r); }
static double rms(const V& x, size_t a, size_t b) { double s = 0; for (size_t i = a; i < b; ++i) s += (double)x[i] * x[i]; return std::sqrt(s / (double)(b - a)); }
// Largest 1 ms of what lies above 6 kHz: a click in a low sine shows here.
static double click(V x, size_t a) {
    for (int pass = 0; pass < 4; ++pass) { float p = x[0], y = 0; const float k = 0.56f; for (float& v : x) { const float u = v; y = k * (y + u - p); p = u; v = y; } }
    double top = 0;
    for (size_t i = a; i + 48 <= x.size(); i += 48) top = std::max(top, rms(x, i, i + 48));
    return top;
}
static double alike(const V& a, const V& b) { double x = 0, y = 0, z = 0; for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) x += a[i] * b[i], y += a[i] * a[i], z += b[i] * b[i]; return x / std::sqrt(y * z + 1e-30); }
static void shape(kcui::CanvasModel& m, int start) {
    m.prm.ir_source = 2;
    kcui::apply_shape_start(kcui::shape_starts()[(size_t)start], m.prm.shape, m.fx.s.shape);
}
static double cpu() { return (double)std::clock() / CLOCKS_PER_SEC; }

int main(int argc, char** argv) {
    setenv("KC_STARTUP_SEED", "5", 1);
    if (argc == 6 && std::string(argv[1]) == "clip") {
        const int start = std::atoi(argv[2]), kind = std::atoi(argv[3]);
        Plug a;
        a.edit([&](kcui::CanvasModel& m) {
            if (start >= 0) shape(m, start);
            else kcui::load_factory_preset(m, 0, 48000);
            m.fx.limiter = true;
            m.fx.s.width = 0.5f;
            if (const char* e = std::getenv("KC_STRIKE")) m.fx.s.shape[kcui::kSkHit] = (float)std::atof(e);
            if (const char* e = std::getenv("KC_TIME")) m.fx.s.shape[kcui::kSkTime] = kc::fx_to_norm(kcui::shape_knob(kcui::kSkTime), (float)std::atof(e));
            if (const char* e = std::getenv("KC_HARMONY")) m.fx.s.shape[kcui::kSkHarmony] = (float)std::atof(e);
        });
        a.p->edit_param(kcvst::kDry, 0.0, 1);
        a.p->edit_param(kcvst::kWet, 1.0, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        V x((size_t)(std::atof(argv[4]) * kFs)), l, r;
        std::vector<unsigned char> mem(kc::TestSound::bytes_needed(48000) + 4096);
        kc::Arena ar(mem.data(), mem.size());
        kc::TestSound t;
        t.init(ar, 48000);
        t.play(kind);
        if (kind > 0) t.add(x.data(), (int)x.size());
        else if (FILE* in = std::fopen(argv[3], "rb")) {
            V y(48000 * 60);
            y.resize(std::fread(y.data(), 4, y.size(), in));
            std::fclose(in);
            for (size_t i = 0; i < x.size() && !y.empty(); ++i) x[i] = y[i % y.size()];
        }
        a.play(x, l, r);
        FILE* f = std::fopen(argv[5], "wb");
        for (size_t i = 0; i < l.size(); ++i) { std::fwrite(&l[i], 4, 1, f); std::fwrite(&r[i], 4, 1, f); }
        std::fclose(f);
        double e = 0, ex = 0, pk = 0;
        for (size_t i = 0; i < l.size(); ++i) e += l[i] * l[i], ex += x[i] * x[i], pk = std::max<double>(pk, std::fabs(l[i]));
        printf("%-26s effect alone %.1f dB of the input, peak %.2f\n", start < 0 ? "Concert hall" : kcui::shape_starts()[(size_t)start].name, 10 * std::log10(e / ex), pk);
        return 0;
    }
    V l, r;
    const V x = sine(220, 2.5);
    Plug a;
    a.edit([](kcui::CanvasModel& m) { shape(m, 0); m.fx.s.shape[kcui::kSkSpeed] = 0; m.fx.s.shape[kcui::kSkHit] = 0; });
    const double c0 = cpu();
    a.play(x, l, r);
    const double still_cpu = cpu() - c0;
    for (V h; h != a.ir();) { h = a.ir(); a.play(sine(220, 1.0), l, r); }  // the last one has arrived
    a.play(x, l, r);
    const V h0 = a.ir();
    const double still = click(l, 30000);
    CHECK(rms(l, 60000, l.size()) > 1e-4, "silent");
    CHECK(rms(l, 72000, 96000) / rms(l, 96000, 120000) > 0.99 && rms(l, 72000, 96000) / rms(l, 96000, 120000) < 1.01, "a still shape changes");
    CHECK(h0 == a.ir(), "a still shape is built again");
    // Turning at half a turn a second.
    a.edit([](kcui::CanvasModel& m) { m.fx.s.shape[kcui::kSkSpeed] = 0.25f; });
    const double c1 = cpu();
    a.play(x, l, r);
    const double turn_cpu = cpu() - c1;
    const V h1 = a.ir();
    CHECK(alike(h0, h1) < 0.98, "turning changes nothing: %.4f", alike(h0, h1));
    double lo = 1e9, hi = 0;
    for (size_t i = 0; i + 4800 <= l.size(); i += 4800) lo = std::min(lo, rms(l, i, i + 4800)), hi = std::max(hi, rms(l, i, i + 4800));
    CHECK(hi > 1.2 * lo, "turning is not heard: %.4f .. %.4f", lo, hi);
    const double moving = click(l, 33600);
    printf("still: above 6 kHz %.1f dB of the tone, %.0f%% of a core; turning: %.1f dB, %.0f%% (%.1f ms per response), level %.3f .. %.3f\n",
           20 * std::log10(still / rms(x, 9600, x.size())), 40 * still_cpu, 20 * std::log10(moving / rms(x, 9600, x.size())), 40 * turn_cpu,
           a.p->painter().worker().build_ms(), lo, hi);
    CHECK(moving < 0.003 * rms(x, 9600, x.size()), "turning clicks: %g", moving);
    // Automation from the host, its names.
    const ParamID size = kcvst::kRackBase + kc::kAutoShape + kcui::kSkSize;
    a.edit([](kcui::CanvasModel& m) { m.fx.s.shape[kcui::kSkSpeed] = 0; });
    Changes c;
    c.q.push_back(Queue(size, 0.8));
    V was = a.ir();
    a.play(sine(220, 0.4), l, r, &c);
    a.settle(was);
    a.edit([](kcui::CanvasModel& m) { CHECK(std::fabs(m.fx.s.shape[kcui::kSkSize] - 0.8f) < 1e-5, "automation: %g", m.fx.s.shape[kcui::kSkSize]); });
    const V h2 = a.ir();
    CHECK(alike(h0, h2) < 0.9, "automation is not heard");
    {
        ParameterInfo pi; char t[128] = ""; String128 s;
        for (int32 i = 0; i < a.p->getParameterCount(); ++i) if (a.p->getParameterInfo(i, pi) == kResultOk && pi.id == size) Steinberg::UString(pi.title, 128).toAscii(t, 128);
        CHECK(std::string(t) == "Shape Size" && pi.stepCount == 0, "title %s", t);
        a.p->getParamStringByValue(size, 0.5, s); Steinberg::UString(s, 128).toAscii(t, 128);
        CHECK(std::string(t) == "200.00 Hz", "value %s", t);
    }
    // Keys.
    a.edit([](kcui::CanvasModel& m) { m.prm.shape.keys = true; });
    kcui::MidiMsg on; on.status = 0x90; on.d1 = 45; on.d2 = 100;
    was = a.ir();
    a.p->painter().midi_queue().push(on);
    a.play(sine(220, 0.3), l, r);
    a.settle(was);
    a.edit([](kcui::CanvasModel& m) { CHECK(std::fabs(m.prm.shape_at.v[kcui::kSkSize] - 110) < 0.01, "key: %g Hz", m.prm.shape_at.v[kcui::kSkSize]); });
    CHECK(alike(h2, a.ir()) < 0.9, "the key is not heard");
    // A cable from an LFO, set in the pedalboard.
    a.edit([](kcui::CanvasModel& m) { m.prm.shape.keys = false; m.prm.shape.src[kcui::kSkMorph] = kc::kModLfo1; m.prm.shape.amt[kcui::kSkMorph] = 0.5f; m.fx.s.shape[kcui::kSkMorph] = 0.5f; m.fx.s.lfo[0].rate_hz = 1; });
    float m0 = 1, m1 = 0;
    for (int k = 0; k < 12; ++k) { a.play(sine(220, 0.1), l, r); a.edit([&](kcui::CanvasModel& m) { const float v = m.prm.shape_at.v[kcui::kSkMorph]; m0 = std::min(m0, v); m1 = std::max(m1, v); }); }
    CHECK(m0 < 0.15f && m1 > 0.85f, "LFO: %.2f .. %.2f", m0, m1);
    // Jumps (after the hit at the start of the tone has rung).
    a.edit([](kcui::CanvasModel& m) { shape(m, 5); });
    a.play(x, l, r);
    printf("jumping: above 6 kHz %.1f dB\n", 20 * std::log10(click(l, 33600) / rms(x, 9600, x.size())));
    CHECK(click(l, 33600) < 0.02 * rms(x, 9600, x.size()), "jumps click: %g", click(l, 33600));
    // Strike: ticks far from every note of the shape make it ring, and as loud as they are.
    {
        V t(48000 * 3, 0.0f), q, w;
        for (size_t k = 0; k < t.size(); k += 24000) for (size_t n = 0; n < 480; ++n) t[k + n] = (float)(0.5 * std::sin(6.283185307 * 7000 * n / kFs) * std::exp(-(double)n / 96));
        double loud[2];
        for (int k = 0; k < 2; ++k) {
            Plug b;
            b.edit([&](kcui::CanvasModel& m) { shape(m, 0); m.fx.s.shape[kcui::kSkSpeed] = 0; m.fx.s.shape[kcui::kSkHit] = (float)k; });
            b.p->edit_param(kcvst::kDry, 0.0, 1);
            b.p->edit_param(kcvst::kWet, 1.0, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
            b.play(t, q, w);
            b.play(t, q, w);
            loud[k] = rms(q, 72000 + 2400, 72000 + 12000);
            double pk = 0; for (float v : q) pk = std::max<double>(pk, std::fabs(v));
            CHECK(pk < 1.5 && std::isfinite(pk), "strike %d peaks at %g", k, pk);
        }
        printf("struck by ticks: %.1f dB, without Strike %.1f dB\n", 20 * std::log10(loud[1]), 20 * std::log10(loud[0]));
        CHECK(loud[1] > 5 * loud[0], "Strike does not make it ring");
    }
    printf(bad ? "%d FAILED\n" : "PLUGIN SHAPES PASSED\n", bad);
    return bad != 0;
}
