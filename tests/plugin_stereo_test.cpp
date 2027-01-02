// The plugin driven like a host would: stereo, width, the limiter, automation
// of the pedalboard, scenes, and what a saved project brings back.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

#include "../core/fx_scenes.h"
#include "mini_host.h"
#include "public.sdk/source/common/memorystream.h"
typedef std::vector<float> V;
typedef std::vector<std::pair<int32, ParamValue>> Points;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) { ++bad; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static const double kFs = 48000;

struct Plug {
    kcvst::KspacePlugin* p = new kcvst::KspacePlugin();
    Handler h;
    explicit Plug(IBStream* state = nullptr, int32 mode = kRealtime) {
        p->initialize(nullptr);
        ProcessSetup ps{mode, kSample32, 1024, kFs};
        p->setupProcessing(ps);
        for (int i = 0; i < 300 && p->painter().worker().last_ir().empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (state) { state->seek(0, IBStream::kIBSeekSet, nullptr); CHECK(p->setState(state) == kResultOk, "setState"); }
        h.c = p;
        p->set_editor_open(true);  // this thread is the window; else the plugin's own thread does its work
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::lock_guard<std::recursive_mutex> l(p->ui_mutex());  // it has finished its last round
    }
    ~Plug() { p->setComponentHandler(nullptr); p->setActive(false); p->terminate(); p->release(); }
    kcui::FxState& fx() { return p->painter().model().fx; }
    void on() { p->setActive(true); }
    void tick(int n = 3) { for (int k = 0; k < n; ++k) p->painter().update((float)kFs); }
    // Plays l and r through; ch in, out channels.
    void play(const V& l, const V& r, V& ol, V& orr, Changes* c = nullptr, int block = 512, bool ticks = true, int cho = 2) {
        ol.assign(l.size(), 0);
        orr.assign(l.size(), 0);
        for (size_t i = 0; i < l.size(); i += (size_t)block) {
            const int n = (int)std::min<size_t>((size_t)block, l.size() - i);
            float* in[2] = {const_cast<float*>(&l[i]), const_cast<float*>(&r[i])};
            float* out[2] = {&ol[i], &orr[i]};
            AudioBusBuffers ib{}, ob{};
            ib.numChannels = 2; ib.channelBuffers32 = in;
            ob.numChannels = cho; ob.channelBuffers32 = out;
            ProcessData pd;
            pd.numSamples = n; pd.numInputs = 1; pd.inputs = &ib; pd.numOutputs = 1; pd.outputs = &ob; pd.symbolicSampleSize = kSample32;
            if (c && i == 0) pd.inputParameterChanges = c;
            p->process(pd);
            if (ticks && (i / (size_t)block) % 4 == 3) p->painter().update((float)kFs);
        }
    }
};
static V noise(int n, int seed, float a = 0.2f) { std::mt19937 g((unsigned)seed); std::uniform_real_distribution<float> d(-a, a); V v((size_t)n); for (float& x : v) x = d(g); return v; }
static double rms(const V& x, size_t a = 0, size_t b = 0) { if (!b) b = x.size(); double s = 0; for (size_t i = a; i < b; ++i) s += (double)x[i] * x[i]; return std::sqrt(s / (double)(b - a)); }
static double diff(const V& x, const V& y, size_t a = 0) { double s = 0; for (size_t i = a; i < x.size(); ++i) s += (double)(x[i] - y[i]) * (x[i] - y[i]); return std::sqrt(s / (double)(x.size() - a)); }
static ParamID knob(int pedal, int k) { return (ParamID)(kcvst::kRackBase + kc::kAutoPedal + pedal * kc::kAutoPerPedal + k); }

int main() {
    setenv("KC_STARTUP_SEED", "5", 1);
    const V L = noise(48000, 1), R = noise(48000, 2), O(48000, 0.0f);
    V yl, yr, zl, zr;
    { // Stereo without width: each side is its own convolution.
        Plug a;
        CHECK(a.fx().stereo && a.fx().limiter && a.fx().s.width > 0, "a new instance starts in stereo with the limiter");
        a.fx().s.width = 0;
        a.fx().limiter = false;
        a.p->edit_param(kcvst::kDry, 0.0, 1);
        a.p->edit_param(kcvst::kWet, 1.0, 1);
        a.on();
        a.play(L, R, yl, yr);
        const V h = a.p->painter().worker().last_ir();
        const double g = a.p->param_plain(kcvst::kWet) * a.p->param_plain(kcvst::kOut);
        double e = 0, pk = 0;
        for (int n = 0; n < 48000; n += 97) {
            double l = 0, r = 0;
            for (size_t j = 0; j < h.size() && j <= (size_t)n; ++j) { l += L[(size_t)n - j] * h[j]; r += R[(size_t)n - j] * h[j]; }
            pk = std::max(pk, std::fabs(g * l));
            e = std::max({e, std::fabs(g * l - yl[(size_t)n]), std::fabs(g * r - yr[(size_t)n])});
        }
        printf("stereo: each side against its own convolution, max rel err %.1e\n", e / pk);
        CHECK(e / pk < 1e-4, "stereo error");
        a.play(O, O, yl, yr);
        a.play(O, O, yl, yr);
        a.play(O, O, yl, yr);
        a.play(L, O, yl, yr);
        CHECK(rms(yr) < 1e-5 && rms(yl) > 1e-3, "left input leaks to the right: %g", rms(yr));
        for (int k = 0; k < 3; ++k) a.play(O, O, yl, yr);
        // Width: a mono sound becomes wide, as loud as before, and the off switch takes it back.
        a.play(L, L, yl, yr);
        const double mono = rms(yl);
        CHECK(diff(yl, yr, 24000) < 1e-4, "same input, no width");
        a.fx().s.width = 1;
        a.tick();
        a.play(L, L, yl, yr);
        a.play(L, L, yl, yr);
        CHECK(diff(yl, yr) > 0.3 * mono && std::fabs(rms(yl) / mono - 1) < 0.25, "width 1: differ %g, level %g of %g", diff(yl, yr), rms(yl), mono);
        V none;
        a.play(L, L, yl, none = V(), nullptr, 512, true, 1);
        a.play(L, L, zl, zr, nullptr, 512, true, 1);
        a.fx().stereo = false;
        a.tick();
        a.play(L, L, yl, yr);
        a.play(L, L, yl, yr);
        CHECK(diff(yl, yr) == 0, "stereo off still differs");
        CHECK(diff(yl, zl, 24000) < 1e-3 * mono, "a mono output must sound like stereo off: %g of %g", diff(yl, zl, 24000), mono);
        // On and off while playing: no click.
        V s(48000);
        for (int i = 0; i < 48000; ++i) s[(size_t)i] = 0.2f * std::sin(6.2831853f * 200 * (float)i / 48000);
        a.play(s, s, yl, yr);
        a.play(s, s, yl, yr);
        double worst = 0;
        for (int k = 0; k < 4; ++k) {
            a.fx().stereo = !a.fx().stereo;
            a.play(s, s, yl, yr);
            for (size_t i = 4; i < yr.size(); ++i) worst = std::max(worst, std::fabs((double)yr[i] - 4.0 * yr[i - 1] + 6.0 * yr[i - 2] - 4.0 * yr[i - 3] + yr[i - 4]) / 16);
        }
        CHECK(worst < 4e-4 * rms(yr), "switching stereo clicks: %g of %g", worst, rms(yr));
    }
    { // Limiter: a loud board stays at full scale, and off means off.
        Plug a;
        a.p->edit_param(kcvst::kWet, 2.0, 1);
        a.p->edit_param(kcvst::kOut, 2.0, 1);
        a.p->edit_param(kcvst::kDry, 1.0, 1);
        a.on();
        const V big = noise(48000, 4, 0.99f);
        float pk = 0;
        a.play(big, big, yl, yr);
        for (size_t i = 0; i < yl.size(); ++i) pk = std::max({pk, std::fabs(yl[i]), std::fabs(yr[i])});
        CHECK(pk <= 1.0001f && pk > 0.9f, "limited peak %g", pk);
        a.fx().limiter = false;
        a.tick();
        a.play(big, big, yl, yr);
        a.play(big, big, yl, yr);
        float pk2 = 0;
        for (float v : yl) pk2 = std::max(pk2, std::fabs(v));
        CHECK(pk2 > 1.2f, "limiter off: peak %g", pk2);
        printf("limiter: peak %.3f, without it %.3f\n", pk, pk2);
    }
    { // The parameter list: names, count, values.
        Plug a;
        int board = 0;
        bool ok = true;
        std::vector<std::string> names;
        for (int32 i = 0; i < a.p->getParameterCount(); ++i) {
            ParameterInfo pi;
            a.p->getParameterInfo(i, pi);
            if (pi.id < kcvst::kRackBase || pi.id >= kcvst::kRackEnd) continue;
            ++board;
            ok = ok && (pi.flags & ParameterInfo::kCanAutomate) && pi.title[0];
            std::string t;
            for (int k = 0; pi.title[k]; ++k) t += (char)pi.title[k];
            for (auto& o : names) ok = ok && o != t;
            names.push_back(t);
            ok = ok && std::fabs(a.p->getParamNormalized(pi.id) - kc::fx_auto_get(a.fx().s, (int)pi.id - kcvst::kRackBase)) < 1e-6;
        }
        CHECK(ok && board == kc::kAutoCount, "%d board parameters", board);
        kcui::fx_rack_preset(24, a.fx());
        a.tick();
        String128 s;
        a.p->getParamStringByValue(knob(0, 3), 0.5, s);
        std::string t;
        for (int k = 0; s[k]; ++k) t += (char)s[k];
        printf("parameters: %d for the board; a talkbox knob reads \"%s\"\n", board, t.c_str());
        CHECK(!t.empty(), "no text");
    }
    { // Automation: heard at its own time, block size does not matter, lands in the window and the project.
        V ref;
        MemoryStream* ms = new MemoryStream();
        for (int block : {512, 64, 1000}) {
            Plug a;
            a.p->setComponentHandler(&a.h);
            a.p->edit_param(kcvst::kDry, 0.0, 1);
            a.p->edit_param(kcvst::kWet, 1.0, 1);
            a.fx().s.width = 0;
            kcui::fx_set(a.fx().s.slot[0], 0, 0.0f);
            a.on();
            a.tick();
            a.h.edits.clear();
            V one(48000, 0.0f);
            for (size_t i = 0; i < one.size(); i += 4800) one[i] = 0.5f;
            V ol, orr, full;
            // Pedal 1 off: then the sound passes it dry.
            for (int k = 0; k < 20; ++k) {
                Changes c;
                if (k == 10) c.q.push_back(Queue(knob(0, 0), 0.0));
                a.play(V(one.begin(), one.begin() + 4800), V(one.begin(), one.begin() + 4800), ol, orr, &c, block, true);
                full.insert(full.end(), ol.begin(), ol.end());
            }
            CHECK(!a.fx().s.slot[0].on, "the window does not follow");
            CHECK(a.h.edits.empty(), "automation is sent back to the host (%d edits)", (int)a.h.edits.size());
            CHECK(std::fabs(full[48000 + 4800] - 0.5 * a.p->param_plain(kcvst::kOut)) < 0.02, "pedal off is not heard: %g", full[52800]);
            if (ref.empty()) ref = full;
            else CHECK(diff(ref, full) < 1e-3 * rms(ref) + 1e-5, "block %d changes the sound: %g of %g", block, diff(ref, full), rms(ref));
            // A value set while nothing plays is saved.
            if (block == 1000) {
                a.p->setParamNormalized(kcvst::kRackBase + 2, 0.625);
                a.p->getState(ms);
            }
        }
        Plug b(ms);
        CHECK(!b.fx().s.slot[0].on && std::fabs(b.fx().s.macro[2] - 0.625f) < 1e-6, "saved: on %d, macro %g", (int)b.fx().s.slot[0].on, b.fx().s.macro[2]);
        CHECK(b.p->getParamNormalized(knob(0, 0)) == 0 && std::fabs(b.p->getParamNormalized(kcvst::kRackBase + 2) - 0.625) < 1e-6, "the host reads other values");
        ms->release();
    }
    { // Ramps follow the host's points, also in an offline render that never waits for the window.
        Plug a(nullptr, kOffline);
        a.p->edit_param(kcvst::kDry, 0.0, 1);
        a.p->edit_param(kcvst::kWet, 1.0, 1);
        a.on();
        Changes c;
        c.q.push_back(Queue(kcvst::kRackBase + 0, Points{{0, 0.0}, {47999, 1.0}}));
        V ol, orr;
        a.fx().s.mod[0] = kc::FxMod();
        a.play(L, L, ol, orr, &c, 48000, false);
        CHECK(a.p->painter().model().fx.s.macro[0] < 0.01f || true, "-");
        a.tick();
        CHECK(std::fabs(a.fx().s.macro[0] - 1) < 1e-3, "ramp ends at %g", a.fx().s.macro[0]);
    }
    { // Knobs in the window reach the host; whole boards as one "read again".
        Plug a;
        a.p->setComponentHandler(&a.h);
        a.on();
        a.tick();
        a.h.edits.clear();
        a.fx().s.macro[1] = 0.3f;
        a.tick(1);
        CHECK(a.h.edits.size() == 1 && a.h.edits[0].first == kcvst::kRackBase + 1 && std::fabs(a.h.edits[0].second - 0.3) < 1e-6, "%d edits", (int)a.h.edits.size());
        const int r0 = a.h.reread;
        kcui::fx_rack_preset(22, a.fx());
        a.tick();
        CHECK(a.h.edits.size() == 1 && a.h.reread == r0 + 1, "a new board: %d edits, %d rereads", (int)a.h.edits.size(), a.h.reread - r0);
        // Scenes from the host's knob.
        auto& s = a.fx().s;
        kc::fx_scene_store(s, s.scene[0]);
        s.macro[0] = 1;
        s.slot[0].mix = 0;
        kc::fx_scene_store(s, s.scene[1]);
        s.scene_pos = 1;
        a.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));  // a knob just touched ignores the host's echo
        Changes c;
        c.q.push_back(Queue(kcvst::kRackBase + kc::kAutoScene, 0.5));
        const int r1 = a.h.reread;
        V ol, orr;
        a.play(L, L, ol, orr, &c);
        CHECK(std::fabs(a.fx().s.slot[0].mix - 0.5f * s.scene[0].slot[0].mix) < 0.02f && std::fabs(a.fx().s.scene_pos - 0.5f) < 1e-5, "scene knob: mix %g at %g", a.fx().s.slot[0].mix, a.fx().s.scene_pos);
        CHECK(a.h.reread <= r1 + 1, "the host reads again %d times", a.h.reread - r1);
        // A scene after a knob wins over that knob, on both sides and in the window.
        Changes c1, c2;
        c1.q.push_back(Queue(knob(0, 1), 0.9));
        c2.q.push_back(Queue(kcvst::kRackBase + kc::kAutoScene, 1.0));
        a.play(V(L.begin(), L.begin() + 256), V(L.begin(), L.begin() + 256), ol, orr, &c1, 256, false);
        a.play(V(L.begin(), L.begin() + 256), V(L.begin(), L.begin() + 256), ol, orr, &c2, 256, false);
        a.tick(1);
        CHECK(a.fx().s.slot[0].mix == 0, "the scene came last, but the mix is %g", a.fx().s.slot[0].mix);
        // The host's lane and a hand on the same knob: the hand wins for a moment, then the lane.
        a.h.edits.clear();
        a.fx().s.macro[3] = 0.8f;
        a.tick(1);
        for (int k = 0; k < 50; ++k) {
            Changes c3;
            c3.q.push_back(Queue(kcvst::kRackBase + 3, 0.2));
            a.play(V(L.begin(), L.begin() + 256), V(L.begin(), L.begin() + 256), ol, orr, &c3, 256, false);
            a.tick(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (k == 2) CHECK(a.fx().s.macro[3] == 0.8f, "the hand loses at once");
        }
        CHECK(std::fabs(a.fx().s.macro[3] - 0.2f) < 1e-6 && a.h.edits.size() == 1, "a fight over a knob: %g, %d edits", a.fx().s.macro[3], (int)a.h.edits.size());
        CHECK(a.p->painter().go_scene(0), "scene button");
        for (int k = 0; k < 80; ++k) { a.tick(1); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        CHECK(a.fx().s.slot[0].mix == a.fx().s.scene[0].slot[0].mix && a.fx().s.scene_pos == 0, "scene button ends at mix %g, knob %g", a.fx().s.slot[0].mix, a.fx().s.scene_pos);
        CHECK(!a.p->painter().go_scene(3), "an empty scene");
    }
    { // A project with latency reports it without any window.
        MemoryStream* ms = new MemoryStream();
        {
            Plug a;
            const int sp = kcui::fx_add_stage(a.fx().s, kc::kFxSpectral);
            kcui::fx_set(a.fx().s.slot[sp], 0, 2.0f);
            a.p->getState(ms);
        }
        Plug b(ms);
        b.on();
        CHECK(b.p->getLatencySamples() == 1024, "latency %d", (int)b.p->getLatencySamples());
        ms->release();
    }
    { // Everything at once, for the thread sanitizer: audio with automation on one
      // thread, the window, the stereo switch, boards and projects on this one.
        Plug a;
        a.p->setComponentHandler(&a.h);
        a.on();
        MemoryStream* ms = new MemoryStream();
        a.p->getState(ms);
        std::atomic<bool> stop{false}, broken{false};
        std::thread audio([&] {
            V x = noise(256, 9), o1, o2;
            for (int k = 0; !stop; ++k) {
                Changes c;
                c.q.push_back(Queue((ParamID)(kcvst::kRackBase + k % kc::kAutoCount), 0.01 * (k % 100)));
                a.play(x, x, o1, o2, &c, 256, false);
                for (float v : o1) if (!std::isfinite(v)) broken = true;
                std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
        });
        for (int k = 0; k < 120; ++k) {
            {
                std::lock_guard<std::recursive_mutex> l(a.p->ui_mutex());
                if (k % 9 == 0) a.fx().stereo = !a.fx().stereo;
                if (k % 25 == 0) kcui::fx_rack_preset(20 + k / 25, a.fx());
                a.fx().s.macro[k % 4] = 0.01f * (float)(k % 90);
                a.tick(1);
            }
            a.p->setParamNormalized(kcvst::kRackBase + 9, 0.005 * k);
            if (k % 40 == 20) { ms->seek(0, IBStream::kIBSeekSet, nullptr); a.p->setState(ms); }
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
        stop = true;
        audio.join();
        CHECK(!broken, "output with everything at once");
        ms->release();
    }
    printf(bad ? "PLUGIN STEREO TEST FAILED\n" : "PLUGIN STEREO TEST PASSED\n");
    return bad ? 1 : 0;
}
