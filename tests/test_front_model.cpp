#include <cmath>
#include <cstdio>
#include <cstring>
#include "../desktop/shared/front_model.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/presets.h"
using namespace kcui;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)
static double mag(const std::vector<float>& h, double f, double fs) { double c = 0, s = 0; for (std::size_t i = 0; i < h.size(); ++i) { c += h[i] * std::cos(6.283185307179586 * f * i / fs); s += h[i] * std::sin(6.283185307179586 * f * i / fs); } return std::hypot(c, s); }
static double energy(const std::vector<float>& h) { double e = 0; for (float v : h) e += (double)v * v; return e; }
int main() {
    for (int k = 0; k <= 100; ++k) { float d, w; mix_to_levels(k / 100.0f, d, w); CHECK(std::fabs(levels_to_mix(d, w) - k / 100.0f) < 1e-5f && std::max(d, w) >= 1 - 1e-6f, "mix %d", k); }
    { float d, w; mix_to_levels(0.35f, d, w); CHECK(d == 1 && std::fabs(w - 0.7f) < 1e-6f, "mix 35 %%"); CHECK(std::fabs(levels_to_mix(1, 2) - 0.5f) < 1e-6f && std::fabs(levels_to_mix(0.4f, 0.1f) - 0.8f) < 1e-6f, "levels off the curve"); }
    Params p; CHECK(front_length_s(p) == 0, "full"); set_front_length(p, 2); CHECK(std::fabs(front_length_s(p) - 2) < 1e-4f && std::fabs(p.decay_s - 2 / 6.907755f) < 1e-4f, "length"); set_front_length(p, 0.001f); CHECK(std::fabs(front_length_s(p) - 0.05f) < 1e-4f, "shortest"); set_front_length(p, 0); CHECK(p.decay_s == 0, "back to full");
    CanvasModel m; load_factory_preset(m, 1); CHECK(sound_name(m) == factory_presets()[1].name, "name %s", sound_name(m).c_str());
    { Params q = m.prm; q.decay_s = 0; std::vector<float> h; build_ir(m.cv, q, 48000, h); const float L = full_length_s(m.cv, m.prm, 48000, 0); CHECK(std::fabs(L - h.size() / 48000.0f) < 0.05f * L + 0.02f, "full length %g, built %g", L, h.size() / 48000.0f); }
    { CanvasModel r; r.load_random_phantom(4); CHECK(sound_name(r) == "Random sound", "random"); r.load_phantom(); CHECK(sound_name(r) == "MRI phantom", "phantom"); r.cv.bg_tag = -1; CHECK(sound_name(r) == "Own sound", "own");
      r.prm.ir_source = 1; CHECK(sound_name(r) == "Audio file", "no clip"); auto c = std::make_shared<AudioClip>(); c->name = "C:\\x\\my.plate.wav"; c->s.assign(48000 * 5, 0.1f); r.cv.clip = c; CHECK(sound_name(r) == "my.plate", "clip %s", sound_name(r).c_str());
      r.prm.file_start_s = 1; r.prm.file_len_s = 2; r.prm.predelay_ms = 100; CHECK(std::fabs(full_length_s(r.cv, r.prm, 48000, 0) - 2.1f) < 0.01f, "file length"); r.prm.live_on = true; CHECK(sound_name(r) == "Live sidechain", "live"); }
    { CanvasModel r; load_factory_preset(r, 1); r.fx.s.n = 0; fx_add_stage(r.fx.s, kc::kFxShaper); fx_add_stage(r.fx.s, kc::kFxResponse); fx_add_stage(r.fx.s, kc::kFxFilter); fx_add_stage(r.fx.s, kc::kFxEcho); r.fx.s.slot[2].on = false;
      auto w = signal_path(r); CHECK(w.size() == 5 && w[0].text == "Input" && w[0].stage == -1 && w[1].text == "Distortion" && w[2].text == factory_presets()[1].name && w[2].stage == 1 && w[3].text == "Echo" && w[3].stage == 3 && w[4].text == "Output" && w[4].stage == -1, "path"); }
    { AbCompare ab; CanvasModel a; a.prm.decay_s = 1; ab.switch_to(1, a); CHECK(ab.active() == 1 && a.prm.decay_s == 1, "B starts as a copy"); a.prm.decay_s = 2; a.cv.paint.re[3] = 1; a.fx.s.macro[0] = 0.5f; const unsigned rev = a.revision(); ab.switch_to(0, a);
      CHECK(a.prm.decay_s == 1 && a.cv.paint.re[3] == 0 && a.fx.s.macro[0] == 0 && a.revision() != rev && !a.can_undo(), "A again"); ab.switch_to(0, a); CHECK(a.prm.decay_s == 1, "same letter: nothing"); ab.switch_to(1, a); CHECK(a.prm.decay_s == 2 && a.cv.paint.re[3] == 1, "B again"); ab.copy_to_other(a); ab.switch_to(0, a); CHECK(a.prm.decay_s == 2, "copied"); }
    CHECK(stage_is_basic(kc::kFxEcho) && stage_is_basic(kc::kFxResponse) && !stage_is_basic(kc::kFxKernel) && !stage_is_basic(kc::kFxSpectral), "basic stages");
    // Tone.
    for (float fs : {44100.0f, 96000.0f}) for (int src = 0; src < 2; ++src) {
        CanvasModel r; load_factory_preset(r, 4, fs); if (src) { auto c = std::make_shared<AudioClip>(); c->fs = (int)fs; c->s.assign(4000, 0.0f); c->s[500] = 1; r.cv.clip = c; r.prm.ir_source = 1; } r.prm.predelay_ms = 20;
        std::vector<float> h0, h1, hz; r.prm.tone = 0; build_ir(r.cv, r.prm, fs, h0);
        for (float t : {-1.0f, -0.5f, 0.5f, 1.0f}) { r.prm.tone = t; build_ir(r.cv, r.prm, fs, h1); const double lo = 20 * std::log10(mag(h1, 40, fs) / mag(h0, 40, fs)), hi = 20 * std::log10(mag(h1, 15000, fs) / mag(h0, 15000, fs)), mid = 20 * std::log10(mag(h1, 900, fs) / mag(h0, 900, fs));
            CHECK(std::fabs((hi - lo) - 18 * t) < 1.8, "tone %g at %.0f src %d: %.1f dB", t, fs, src, hi - lo); CHECK(std::fabs(mid - (hi + lo) / 2) < 1.5, "centre %.2f of %.2f %.2f", mid, lo, hi); CHECK(std::fabs(energy(h1) / energy(h0) - 1) < 1e-3, "energy"); for (int i = 0; i < (int)(0.019f * fs); ++i) if (h1[(std::size_t)i] != 0) { CHECK(false, "pre-delay silent"); break; } } }
    // Saving.
    { CanvasModel a; a.prm.tone = -0.4f; std::vector<std::uint8_t> b; a.serialize(b); CanvasModel c; CHECK(c.deserialize(b.data(), b.size()) && c.prm.tone == -0.4f && c.cv.bg_tag == a.cv.bg_tag && c.prm == a.prm, "round trip"); CHECK(c.deserialize(b.data(), b.size() - 8) && c.prm.tone == 0 && c.cv.bg_tag == a.cv.bg_tag, "without tone"); CHECK(c.deserialize(b.data(), b.size() - 16) && c.prm.tone == 0 && c.cv.bg_tag == -1, "older"); for (int k : {1, 7, 9, 15}) CHECK(!c.deserialize(b.data(), b.size() - (std::size_t)k), "cut by %d", k);
      float nan = NAN; std::memcpy(&b[b.size() - 4], &nan, 4); CHECK(c.deserialize(b.data(), b.size()) && c.prm.tone == 0, "NaN"); load_factory_preset(a, 2); CHECK(a.prm.tone == 0, "library: tone 0");
      a.prm.tone = 0.7f; ParsedPreset q; std::string e; CHECK(parse_preset_text(preset_to_text(a, {}, false), q, e) && std::fabs(q.model.prm.tone - 0.7f) < 1e-6f, "tone in a shared text"); }
    // Rack presets.
    const int n = fx_rack_preset_count(); CHECK(n == 27 && std::string(fx_rack_preset_name(23)) == "Ducking reverb" && std::string(fx_rack_preset_name(0)) == "Reverb only" && std::string(fx_rack_preset_name(18)) == "Reverb + slapback" && std::string(fx_rack_preset_name(22)) == "Chorus reverb", "list %d", n);
    for (int k = 0; k < n; ++k) { std::string t = std::string(fx_rack_preset_name(k)) + " " + fx_rack_preset_info(k); for (auto& c : t) c = (char)std::tolower((unsigned char)c); for (const char* w : {"convol", "response", "spectr", "chebyshev", "volterra", "kernel"}) CHECK(t.find(w) == std::string::npos, "preset %d says %s", k, w); }
    auto types = [](int k) { FxState f; fx_rack_preset(k, f); std::string s; for (int i = 0; i < f.s.n; ++i) s += (char)('0' + f.s.slot[i].type); return s; };
    CHECK(types(18) == "19" && types(19) == "19" && types(20) == "91" && types(21) == "21" && types(22) == "31" && types(1) == "13", "chains %s %s %s %s %s", types(18).c_str(), types(19).c_str(), types(20).c_str(), types(21).c_str(), types(22).c_str());
    std::printf(fails ? "%d FAILED\n" : "ALL FRONT MODEL TESTS PASSED\n", fails); return fails ? 1 : 0;
}
