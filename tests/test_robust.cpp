// Things that should not happen, but do: damaged projects and presets, odd
// sample rates and block sizes, broken input, long sessions. Nothing here may
// crash, hang or put out something that is not a number. Plus the rack's
// newer parts at rack level: stereo, automation, steps, note restarts.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../core/denormals.h"
#include "../core/fx_scenes.h"
#include "../core/levels.h"
#include "../core/stereo_rack.h"
#include "../core/zl_dual.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/presets.h"

using namespace kc;
using namespace kcui;
typedef std::vector<float> V;
typedef std::vector<std::uint8_t> Blob;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { ++bad; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// A rack (or a stereo pair of them) with room for everything.
struct Rig {
    FxRack::Config c;
    std::vector<unsigned char> mem;
    Arena a;
    FxRack l;
    StereoRight<ZlDual> r;
    FxFeeder fl, fr;
    explicit Rig(float fs, int max_frame = 4096) {
        c.fs = fs;
        c.block = 32;
        c.max_frame = max_frame;
        c.fast_frames = true;
        mem.assign(2 * FxRack::bytes_needed(c) + ZlDual::bytes_needed(32, 4800, 1024, 256) + 4096, 0);
        a = Arena(mem.data(), mem.size());
        CHECK(l.init(a, c, [](void*, const float* in, float* out, int n, int) { std::copy(in, in + n, out); }, nullptr), "init at %g", fs);
        r.conv.init(a, 32, 4800, 1024, 1, 256);
        CHECK(r.init_rack(a, c), "right init at %g", fs);
    }
    void feed(const FxState& f, float bpm = 120) {
        StereoRight<ZlDual>::fill(l, [&] { return fl.feed(f, bpm, l, c.fs, c.max_frame); });
    }
};
static bool fine(const V& y, float lim = 1e4f) {
    for (float v : y)
        if (!std::isfinite(v) || std::fabs(v) > lim) return false;
    return true;
}
static double rms(const V& x, std::size_t a = 0) { double s = 0; for (std::size_t i = a; i < x.size(); ++i) s += (double)x[i] * x[i]; return std::sqrt(s / (double)(x.size() - a)); }

static void damaged() {
    std::mt19937 g(1);
    int loaded = 0, total = 0;
    for (int preset : {0, 11, 23, 24, 25, 26}) {
        CanvasModel m;
        fx_new_instance(m.fx);
        fx_rack_preset(preset, m.fx);
        fx_scene_store(m.fx.s, m.fx.s.scene[0]);
        m.fx.s.macro[0] = 0.9f;
        fx_scene_store(m.fx.s, m.fx.s.scene[2]);
        Blob b;
        m.serialize(b);
        {
            CanvasModel c;
            Blob b2;
            CHECK(c.deserialize(b.data(), b.size()), "round trip %d", preset);
            c.serialize(b2);
            CHECK(b == b2, "round trip %d differs", preset);
        }
        // The canvas is most of the blob; aim half of the damage at the end, where the rack is.
        Rig rig(48000, 1024);
        for (int t = 0; t < 60; ++t) {
            Blob d = b;
            const int kind = t % 4, n = 1 + (int)(g() % 24);
            for (int k = 0; k < n; ++k) {
                const std::size_t span = t & 1 ? d.size() : std::min<std::size_t>(d.size(), 9000);
                const std::size_t at = d.size() - 1 - g() % span;
                if (kind == 0) d[at] = (std::uint8_t)g();
                else if (kind == 1) d[at] ^= (std::uint8_t)(1u << (g() % 8));
                else if (kind == 2 && at + 4 <= d.size()) {
                    const float odd[] = {NAN, INFINITY, -INFINITY, 1e38f, -1e38f, 1e-42f};
                    const std::int32_t odi[] = {-1, 2147483647, -2147483647 - 1, 255, 65536};
                    if (k & 1) std::memcpy(&d[at & ~(std::size_t)3], &odd[g() % 6], at % 4 ? 4 : 4);
                    else std::memcpy(&d[at & ~(std::size_t)3], &odi[g() % 5], 4);
                } else if (kind == 3) { d.resize(g() % d.size()); if (d.empty()) d.push_back(0); break; }
            }
            ++total;
            CanvasModel c;
            if (!c.deserialize(d.data(), d.size())) continue;
            ++loaded;
            // What was accepted must play, and save again.
            rig.fl.invalidate();
            rig.feed(c.fx, effective_bpm(c.prm, 0));
            V x(4096), y(4096);
            for (float& v : x) v = ((int)(g() % 2001) - 1000) * 5e-4f;
            for (int k = 0; k < kAutoCount; k += 7) fx_auto_set(c.fx.s, k, 0.3f);
            for (std::size_t i = 0; i < x.size(); i += 256) rig.l.process(&x[i], &x[i], &y[i], 256);
            CHECK(fine(y, 1e6f), "preset %d, damage %d: output", preset, t);
            V h;
            if (t % 20 == 1) { build_ir(c.cv, c.prm, 48000, h); CHECK(fine(h, 1e9f), "preset %d, damage %d: response", preset, t); }
            Blob again;
            c.serialize(again);
            CanvasModel e;
            CHECK(e.deserialize(again.data(), again.size()), "preset %d, damage %d: saved again, not readable", preset, t);
        }
        // Preset text with flipped, lost and doubled characters.
        const std::string txt = preset_to_text(m, {}, true);
        for (int t = 0; t < 25; ++t) {
            std::string q = txt;
            for (int k = 0; k < 1 + t % 5; ++k) {
                const std::size_t at = g() % q.size();
                if (t % 3 == 0) q[at] = (char)g();
                else if (t % 3 == 1) q.erase(at, 1 + g() % 40);
                else q.insert(at, q.substr(at, 1 + g() % 40));
                if (q.empty()) q = "x";
            }
            ParsedPreset p;
            std::string err;
            if (parse_preset_text(q, p, err)) { CanvasModel c; apply_preset(c, p, PresetParts()); Blob b3; c.serialize(b3); }
        }
    }
    std::printf("damaged projects: %d of %d still loaded, all of them play and save\n", loaded, total);
}

static void rates_and_blocks() {
    for (float fs : {8000.f, 11025.f, 22050.f, 44100.f, 88200.f, 176400.f, 192000.f, 384000.f})
        for (int preset : {0, 11, 18, 22, 23, 24, 25, 26}) {
            FxState f;
            fx_new_instance(f);
            fx_rack_preset(preset, f);
            f.s.lfo[0].retrig = f.s.lfo[1].retrig = true;
            Rig rig(fs, 1024);
            rig.feed(f);
            std::mt19937 g(4);
            for (int n : {1, 2, 31, 33, 255, 1024, 4096, 7}) {
                V x((std::size_t)n), y((std::size_t)n);
                for (int k = 0; k < 3; ++k) {
                    for (float& v : x) v = ((int)(g() % 2001) - 1000) * 5e-4f;
                    rig.l.process(x.data(), x.data(), y.data(), n);
                    CHECK(fine(y), "preset %d at %g Hz, block %d", preset, fs, n);
                }
            }
        }
}

static void broken_input() {
    for (int preset = 0; preset < fx_rack_preset_count(); ++preset) {
        FxState f;
        fx_rack_preset(preset, f);
        Rig rig(48000, 1024);
        rig.feed(f);
        V x(256, 0.0f), y(256);
        for (float w : {NAN, INFINITY, -INFINITY, 3e38f}) {
            std::fill(x.begin(), x.end(), 0.1f);
            x[17] = w;
            rig.l.process(x.data(), x.data(), y.data(), 256);
        }
        double late = 0;
        for (int k = 0; k < 200; ++k) {
            for (int i = 0; i < 256; ++i) x[(std::size_t)i] = 0.1f * std::sin(0.05f * (float)(k * 256 + i));
            rig.l.process(x.data(), x.data(), y.data(), 256);
            if (k > 20) { if (!fine(y, 100)) { CHECK(false, "preset %d stays broken", preset); break; } late = std::max(late, rms(y)); }
        }
        CHECK(late > 1e-4, "preset %d stays silent after broken input (%g)", preset, late);
    }
}

static void long_session() {
    // Twenty minutes (at 8 kHz, so that the clocks run as long as they would).
    FxState f;
    fx_rack_preset(25, f);
    f.s.lfo[0].rate_hz = 7.3f;
    Rig rig(8000, 1024);
    rig.feed(f);
    V x(256), y(256);
    double first = 0, last = 0;
    const int blocks = 20 * 60 * 8000 / 256;
    for (int k = 0; k < blocks; ++k) {
        for (int i = 0; i < 256; ++i) x[(std::size_t)i] = 0.2f * (float)((k * 256 + i) % 73) / 73 - 0.1f;
        rig.l.process(x.data(), nullptr, y.data(), 256);
        if (!fine(y, 100)) { CHECK(false, "broken after %d blocks", k); break; }
        if (k >= 100 && k < 600) first += rms(y);
        if (k >= blocks - 500) last += rms(y);
    }
    CHECK(std::fabs(last / first - 1) < 0.1, "level drifts: %g to %g", first / 500, last / 500);
}

static void stereo() {
    FxState f;
    fx_rack_preset(1, f);
    fx_new_instance(f);
    Rig rig(48000, 1024);
    rig.feed(f);
    StereoRight<ZlDual>::fill(rig.r.rack, [&] { return rig.fr.feed(f, 120, rig.r.rack, 48000, 1024); });
    // Same sound into both: with width the sides differ.
    V h(1, 1.0f);
    rig.r.conv.try_load(h.data(), 1);
    V z(256, 0.0f), o(256);
    for (int k = 0; k < 400 && rig.r.conv.busy(); ++k) rig.r.conv.process(z.data(), o.data(), 256);
    std::mt19937 g(5);
    auto go = [&](float width, double& diff, double& lev) {
        f.s.width = width;
        diff = lev = 0;
        for (int k = 0; k < 400; ++k) {
            rig.fl.feed(f, 120, rig.l, 48000, 1024);
            rig.fr.feed(f, 120, rig.r.rack, 48000, 1024);
            V x(256), yl(256), yr(256);
            for (float& v : x) v = ((int)(g() % 2001) - 1000) * 2e-4f;
            rig.l.set_side(-1);
            rig.r.rack.set_side(1);
            rig.r.rack.follow(rig.l);
            rig.l.process(x.data(), nullptr, yl.data(), 256, x.data());
            rig.r.rack.process(x.data(), nullptr, yr.data(), 256, x.data());
            if (k < 200) continue;
            V d(256);
            for (int i = 0; i < 256; ++i) d[(std::size_t)i] = yl[(std::size_t)i] - yr[(std::size_t)i];
            diff += rms(d);
            lev += rms(yl);
        }
    };
    double d, l;
    go(0, d, l);
    CHECK(d < 1e-4 * l, "width 0: the sides differ by %g of %g", d, l);
    go(1, d, l);
    CHECK(d > 0.2 * l && d < 2.0 * l, "width 1: the sides differ by %g of %g", d, l);
    // The spread leaves no echo in the mono sum.
    std::vector<unsigned char> m(2 * FxWiden::bytes_needed(48000) + 512);
    Arena a(m.data(), m.size());
    FxWiden p, q;
    p.init(a, 48000);
    q.init(a, 48000);
    V u(9600, 0.0f), v(9600, 0.0f);
    u[6000] = v[6000] = 1;
    for (int i = 0; i < 9600; i += 32) { p.process(0.8f, &u[(std::size_t)i], 32); q.process(-0.8f, &v[(std::size_t)i], 32); }
    double echo = 0;
    for (int i = 6001; i < 9600; ++i) echo = std::max(echo, (double)std::fabs(u[(std::size_t)i] + v[(std::size_t)i]));
    CHECK(echo < 1e-5, "echo in the mono sum %g", echo);
}

static void automation() {
    FxState f;
    f.s = FxSettings();
    f.s.n = 0;
    FxSettings::defaults(f.s.slot[f.s.n++], kFxShaper);
    fx_set(f.s.slot[0], 0, 0);
    Rig rig(48000, 1024);
    rig.feed(f);
    // Every number reads back what was set, and no two are the same knob.
    for (int id = 0; id < kAutoCount; ++id) {
        FxSettings s;
        if (id == kAutoScene) continue;
        for (float w : {0.0f, 1.0f}) { fx_auto_set(s, id, w); CHECK(fx_auto_get(s, id) == w, "knob %d", id); }
        FxSettings t;
        fx_auto_set(t, id, fx_auto_get(t, id) > 0.5f ? 0.0f : 1.0f);
        int changed = 0;
        const FxSettings t0;
        for (int k = 0; k < kAutoCount; ++k) changed += fx_auto_get(t, k) != fx_auto_get(t0, k);
        CHECK(changed == 1, "knob %d moves %d knobs", id, changed);
    }
    // An automated value survives settings that are older, and gives way to newer ones.
    auto level = [&] {
        V x(256), y(256);
        double e = 0;
        for (int k = 0; k < 100; ++k) {
            for (int i = 0; i < 256; ++i) x[(std::size_t)i] = 0.01f * std::sin(0.1f * (float)(k * 256 + i));
            rig.l.process(x.data(), nullptr, y.data(), 256);
            if (k > 80) e = rms(y) / rms(x);
        }
        return e;
    };
    FxState g = f;
    FxSettings::defaults(g.s.slot[0], kFxFilter);
    rig.fl.feed(g, 120, rig.l, 48000, 1024, 0);
    const double l0 = level();
    const int knob = kAutoPedal + 1;  // mix of pedal 1
    rig.l.automate(knob, 0.0f, 5);
    const double l1 = level();
    CHECK(std::fabs(l1 / l0 - 1) > 0.1, "automation is not heard: %g to %g", l0, l1);
    g.s.bpm = 90;
    g.s.macro[3] = 0.77f;
    rig.fl.feed(g, 120, rig.l, 48000, 1024, 4);
    CHECK(std::fabs(level() / l1 - 1) < 0.01, "older settings undo automation");
    g.s.macro[3] = 0.5f;
    rig.fl.feed(g, 120, rig.l, 48000, 1024, 5);
    CHECK(std::fabs(level() / l0 - 1) < 0.01, "newer settings do not replace automation");
}

static void steps_and_notes() {
    FxState f;
    f.s = FxSettings();
    f.s.n = 0;
    FxSettings::defaults(f.s.slot[f.s.n++], kFxFilter);
    f.s.steps.n = 4;
    f.s.steps.beats = 0.5f;
    const float pat[4] = {1, -1, 0.5f, 0};
    std::copy(pat, pat + 4, f.s.steps.v);
    f.s.mod[0].src = kModSteps;
    f.s.mod[0].amount = 0.1f;
    f.s.mod[1].src = kModLfo1;
    f.s.mod[1].param = 1;
    f.s.mod[1].amount = 0.1f;
    f.s.lfo[0].retrig = true;
    f.s.lfo[0].rate_hz = 0.5f;
    f.s.lfo[0].shape = kLfoSine;
    Rig rig(48000, 1024);
    rig.feed(f);
    // In time with the song: 120 BPM, a step is 12000 samples. From beat 13.25 on.
    V x(256, 0.0f), y(256);
    int wrong = 0;
    double beat = 13.25;
    for (int k = 0; k < 800; ++k) {
        rig.l.set_song(beat, 120, true);
        rig.l.process(x.data(), nullptr, y.data(), 256);
        beat += 256.0 / 24000.0;
        const double at = std::fmod((beat - 32.0 / 24000.0) / 0.5, 4.0), in = at - std::floor(at);
        if (k > 3 && in > 0.1 && in < 0.99 && std::fabs(rig.l.mod_value(kModSteps) - pat[(int)at]) > 0.01f) ++wrong;
    }
    CHECK(wrong == 0, "steps out of time in %d of 800 blocks", wrong);
    // A jump back in the song is followed.
    rig.l.set_song(0.25, 120, true);
    for (int k = 0; k < 8; ++k) rig.l.process(x.data(), nullptr, y.data(), 256);
    CHECK(std::fabs(rig.l.mod_value(kModSteps) - 1) < 0.01f, "after a jump %g", rig.l.mod_value(kModSteps));
    rig.l.set_song(0, 120, false);
    // A note restarts the wave: right after it a sine is near 0 and rising.
    for (int way = 0; way < 2; ++way) {
        V q(256, 0.0f);
        for (int k = 0; k < 94; ++k) rig.l.process(x.data(), nullptr, y.data(), 256);  // half a second of silence
        if (way == 0) rig.l.note_on();
        else for (int i = 0; i < 256; ++i) q[(std::size_t)i] = 0.3f * std::sin(0.05f * (float)i);  // a pick attack
        rig.l.process(way ? q.data() : x.data(), nullptr, y.data(), 256);
        const float a = rig.l.mod_value(kModLfo1);
        for (int k = 0; k < 47; ++k) rig.l.process(x.data(), nullptr, y.data(), 256);
        const float b = rig.l.mod_value(kModLfo1);
        CHECK(std::fabs(a) < 0.05f && std::fabs(b - std::sin(3.14159f * 0.25f)) < 0.06f, "way %d: %g then %g", way, a, b);
    }
}

static void limiter() {
    Limiter l;
    const float a = Limiter::speed(48000);
    std::mt19937 g(2);
    float pk = 0;
    for (int i = 0; i < 48000; ++i) {
        float x = 0.9f * std::sin(0.01f * (float)i), y = -x;
        const float x0 = x;
        l.process(x, y, 0, a);
        if (x != x0 || y != -x0) { CHECK(false, "changes a sound below full scale"); break; }
    }
    for (int i = 0; i < 96000; ++i) {
        float x = (float)((int)(g() % 2001) - 1000) * 0.02f, y = 0.5f * x;
        l.process(x, y, 0, a);
        pk = std::max(pk, std::max(std::fabs(x), std::fabs(y)));
        if (std::fabs(y - 0.5f * x) > 1e-6f) { CHECK(false, "moves the image"); break; }
    }
    CHECK(pk <= 1.00001f && pk > 0.5f, "peak %g", pk);
    float x = NAN, y = INFINITY;
    l.process(x, y, 0, a);
    CHECK(x == 0 && y == 0, "not a number");
    for (int i = 0; i < 48000; ++i) { x = 0.5f; y = 0.5f; l.process(x, y, 0, a); }
    CHECK(x == 0.5f, "does not come back: %g", x);
}

static void old_projects() {
    CanvasModel m;
    CHECK(!m.fx.stereo && !m.fx.limiter && m.fx.s.width == 0, "a project without the new settings must sound as before");
    Blob b, c;
    m.serialize(b);
    fx_new_instance(m.fx);
    CHECK(m.fx.stereo && m.fx.limiter && m.fx.s.width > 0, "a new instance");
    m.serialize(c);
    CHECK(c.size() > b.size(), "new settings are saved only where used");
    CanvasModel o;
    CHECK(o.deserialize(b.data(), b.size()) && !o.fx.stereo && !o.fx.limiter, "old project loads as mono");
    CHECK(o.deserialize(c.data(), c.size()) && o.fx.stereo && o.fx.limiter && o.fx.s.width == m.fx.s.width, "new project");
}

int main() {
    const ScopedFlushDenormals off;
    old_projects();
    limiter();
    automation();
    steps_and_notes();
    stereo();
    damaged();
    rates_and_blocks();
    broken_input();
    long_session();
    std::printf(bad ? "%d FAILED\n" : "ALL PASSED\n", bad);
    return bad ? 1 : 0;
}
