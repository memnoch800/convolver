// Effects rack host side (fx_model.h) and the v9 state. Included by test_model.cpp.
#include <complex>

#include "../core/arena.h"
#include "fx_model.h"

static std::complex<double> dft_at(const std::vector<float>& h, double f, double fs) {
    std::complex<double> s = 0.0;
    for (size_t i = 0; i < h.size(); ++i) s += (double)h[i] * std::polar(1.0, -2.0 * M_PI * f * (double)i / fs);
    return s;
}

static void fx_identity_main(void*, const float* in, float* out, int n, int) {
    for (int i = 0; i < n; ++i) out[i] = in[i];
}

static float cheb(int n, float u) {  // T_n(u) - T_n(0), as the rack's harmonic stage
    const float u2 = u * u;
    switch (n) {
        case 1: return u;
        case 2: return 2.0f * u2;
        case 3: return (4.0f * u2 - 3.0f) * u;
        default: return 8.0f * u2 * u2 - 8.0f * u2;
    }
}

static void test_fx_capture() {
    const int fs = 48000;
    kcui::SweepSpec sp;
    sp.seconds = 4.0f;
    sp.amplitude = 0.5f;
    std::vector<float> x;
    const int n = kcui::fx_sweep(sp, fs, x);
    // A Hammerstein device: three branches T_m(x / A) through their own filters.
    std::vector<float> b[3];
    b[0].assign(32, 0.0f);
    b[0][0] = 1.0f;
    b[0][20] = 0.5f;
    b[1].assign(8, 0.0f);
    b[1][5] = 0.3f;
    b[2].assign(400, 0.0f);
    for (int i = 0; i < 400; ++i) b[2][i] = 0.1f * 0.1f * std::pow(0.9f, (float)i);  // one-pole low-pass
    auto device = [&](const std::vector<float>& in) {
        std::vector<float> y(in.size(), 0.0f);
        for (int m = 0; m < 3; ++m) {
            std::vector<float> u(in.size());
            for (size_t i = 0; i < in.size(); ++i) u[i] = cheb(m + 1, in[i] / sp.amplitude);
            for (size_t i = 0; i < in.size(); ++i) {
                double acc = 0.0;
                for (size_t k = 0; k < b[m].size() && k <= i; ++k) acc += (double)b[m][k] * u[i - k];
                y[i] += (float)acc;
            }
        }
        return y;
    };
    // The device's output for the sweep, without aliasing (an analog device
    // behind an anti-aliasing filter): T_m(sin phi) = cos(m phi - m pi / 2)
    // exactly, faded out where m times the sweep's frequency nears fs / 2.
    std::vector<float> rec(x.size(), 0.0f);
    {
        const double f1 = sp.f1, f2 = sp.f2;
        const double L = std::max(1.0, std::round(f1 * sp.seconds / std::log(f2 / f1))) / f1;
        const int lead = (int)std::lround(sp.lead_s * fs), len = (int)std::lround(L * std::log(f2 / f1) * fs);
        for (int m = 0; m < 3; ++m) {
            std::vector<float> u(x.size(), 0.0f);
            for (int i = 0; i < len; ++i) {
                const double t = (double)i / fs, ph = 2.0 * M_PI * f1 * L * (std::exp(t / L) - 1.0);
                const double fi = (m + 1) * f1 * std::exp(t / L);
                const double g = fi < 20000.0 ? 1.0 : fi > 22000.0 ? 0.0 : 0.5 + 0.5 * std::cos(M_PI * (fi - 20000.0) / 2000.0);
                // The sweep file's own fade at its end.
                const int fo = std::min(len / 8, (int)(0.01 * fs));
                const double env = i < len - fo ? 1.0 : 0.5 * (1.0 + std::cos(M_PI * (double)(i - (len - fo)) / fo));
                u[lead + i] = (float)(g * std::pow(env, m + 1) * (m == 0 ? std::sin(ph) : std::cos((m + 1) * ph - (m + 1) * M_PI / 2.0) +
                                                                   (m == 1 ? 1.0 : 0.0)));
            }
            for (size_t i = 0; i < x.size(); ++i) {
                double acc = 0.0;
                for (size_t k = 0; k < b[m].size() && k <= i; ++k) acc += (double)b[m][k] * u[i - k];
                rec[i] += (float)acc;
            }
        }
    }
    kcui::CaptureResult r = kcui::fx_capture_analyze(sp, rec.data(), n, fs, false);
    CHECK(r.ok && r.offset == 0, "capture analysed (%s)", r.message.c_str());
    double worst = 0.0;
    for (int m = 0; m < 3; ++m)
        for (double f : {300.0, 1000.0, 2000.0, 4000.0}) {
            if (f * 1.0 < sp.f1 * (m + 1) * 2) continue;
            const std::complex<double> a = dft_at(r.h[m], f, fs), e = dft_at(b[m], f, fs);
            const double err = std::abs(a - e) / std::max(std::abs(e), 1e-3);
            worst = std::max(worst, err);
            if (err > 0.1) std::printf("    branch %d at %.0f Hz: got %.4f %+.3f rad, want %.4f %+.3f rad\n", m + 1, f, std::abs(a), std::arg(a), std::abs(e), std::arg(e));
        }
    std::printf("  capture: harmonic levels %.1f %.1f %.1f dB, worst branch error %.4f\n", r.level_db[1],
                r.level_db[2], r.level_db[3], worst);
    CHECK(worst < 0.1, "captured branch responses match the device (%.4f)", worst);
    CHECK(r.level_db[3] < -40.0f, "no 4th harmonic found where there is none (%.1f dB)", r.level_db[3]);
    CHECK(std::fabs(r.drive_db - 6.02f) < 0.05f, "drive = 1 / amplitude");

    // End to end: the captured model in the rack against the device, for a
    // 700 Hz tone at the sweep's level.
    kcui::FxState st;
    kcui::fx_capture_apply(r, 1, st, "dev");
    CHECK(st.s.n == 2 && st.s.slot[1].type == kc::kFxHarmonic, "harmonic stage added");
    kc::FxRack::Config cfg;
    cfg.fs = (float)fs;
    std::vector<std::uint8_t> mem(kc::FxRack::bytes_needed(cfg) + 4096);
    kc::Arena ar(mem.data(), mem.size());
    kc::FxRack rack;
    CHECK(rack.init(ar, cfg, fx_identity_main, nullptr), "rack init");
    kcui::FxFeeder feeder;
    const int len = fs;  // one second
    std::vector<float> tone(len), out(len);
    for (int i = 0; i < len; ++i) tone[i] = 0.5f * std::sin(2.0f * (float)M_PI * 700.0f * i / fs);
    bool loaded = false;
    for (int i = 0; i < len; i += 32) {
        if (!loaded) loaded = feeder.feed(st, 120.0f, rack, (float)fs, cfg.max_frame);
        rack.process(tone.data() + i, nullptr, out.data() + i, 32);
    }
    CHECK(loaded, "feeder loaded the frames");
    const std::vector<float> ref = device(tone);
    // Compare the last half (filters and DC blockers settled), DC removed.
    double mo = 0, mr = 0;
    const int a0 = len / 2;
    for (int i = a0; i < len; ++i) { mo += out[i]; mr += ref[i]; }
    mo /= (len - a0);
    mr /= (len - a0);
    double e = 0, p = 0;
    for (int i = a0; i < len; ++i) {
        const double d = (out[i] - mo) - (ref[i] - mr);
        e += d * d;
        p += (ref[i] - mr) * (ref[i] - mr);
    }
    const double rel = std::sqrt(e / p);
    std::printf("  capture: model vs device for a 700 Hz tone, relative error %.4f\n", rel);
    CHECK(rel < 0.03, "captured model reproduces the device (%.4f)", rel);
}

static void test_fx_state() {
    kcui::CanvasModel m;
    m.load_phantom();
    kcui::fx_rack_preset(9, m.fx);  // shimmer loop: spectral + feedback
    m.fx.s.macro[2] = 0.25f;
    std::vector<float> h(1000);
    for (int i = 0; i < 1000; ++i) h[i] = std::sin(0.01f * i) * std::exp(-0.004f * i);
    m.fx.frame[3] = kcui::fx_make_frame(h.data(), 1000, 44100, "test frame");
    m.prm.art_ghost = 0.4f;
    m.prm.art_under = 3;
    m.prm.art_seed = 9;
    std::vector<std::uint8_t> b1, b2;
    m.serialize(b1);
    kcui::CanvasModel c;
    const bool ok = c.deserialize(b1.data(), b1.size());
    c.serialize(b2);
    CHECK(ok && b1 == b2 && c.prm == m.prm, "v9 round trip");
    CHECK(c.fx.frame[3] && c.fx.frame[3]->fs == 44100 && c.fx.frame[3]->name == "test frame" &&
              std::fabs(c.fx.frame[3]->h[100] - h[100]) < 1e-4f,
          "frame kept");
    CHECK(c.fx.s.feedback.on && c.fx.s.n == 2 && c.fx.s.slot[1].type == kc::kFxSpectral, "rack kept");
    // A v8 blob: the same bytes without the v9 tail.
    std::vector<std::uint8_t> fx;
    kcui::serialize_fx(m.fx, fx);
    std::vector<std::uint8_t> v8(b1.begin(), b1.end() - (long)(fx.size() + 4 + 32 + 16));
    v8[4] = 8;
    kcui::CanvasModel d;
    const bool ok8 = d.deserialize(v8.data(), v8.size());
    CHECK(ok8 && d.prm.art_under == 1 && d.fx.s.n == 1 && d.fx.s.slot[0].type == kc::kFxResponse && !d.prm.artefacts_on(),
          "v8 load: default rack, no artefacts");
    // The frame-change setting: kept, and on in states saved without it.
    {
        kcui::FxState f = m.fx, g;
        f.fast_frames = false;
        std::vector<std::uint8_t> fb;
        kcui::serialize_fx(f, fb);
        std::size_t used = 0;
        CHECK(kcui::deserialize_fx(fb.data(), fb.size(), &used, g) && used == fb.size() && !g.fast_frames,
              "fast frame changes kept");
        CHECK(kcui::deserialize_fx(fb.data(), fb.size() - 5, &used, g) && used == fb.size() - 5 &&
                  g.fast_frames && g.frame[3],
              "older state loads, setting on");
    }
    // Damaged rack blob is refused.
    std::vector<std::uint8_t> bad = b1;
    bad[b1.size() - 16 - fx.size() + 1] ^= 0xFF;  // the magic
    kcui::CanvasModel e;
    CHECK(!e.deserialize(bad.data(), bad.size()), "damaged rack refused");
}

static void test_fx_artefacts() {
    kcui::CanvasModel m;
    m.load_phantom();
    std::vector<float> r0, i0, r1, i1;
    kcui::composite(m.cv, m.prm, r0, i0);
    m.prm.art_under = 2;
    kcui::composite(m.cv, m.prm, r1, i1);
    bool odd_zero = true, even_same = true;
    for (int y = 0; y < kcui::NY; ++y)
        for (int x = 0; x < kcui::NX; ++x) {
            const int i = y * kcui::NX + x;
            if (((y - kcui::NY / 2) & 1) && (r1[i] != 0.0f || i1[i] != 0.0f)) odd_zero = false;
            if (!((y - kcui::NY / 2) & 1) && (r1[i] != r0[i] || i1[i] != i0[i])) even_same = false;
        }
    CHECK(odd_zero && even_same, "undersampling keeps every 2nd line");
    // Each artefact changes the canvas; with all of them back to zero it is untouched.
    auto changes = [&](auto set) {
        kcui::Params p;
        set(p);
        std::vector<float> a, b;
        kcui::composite(m.cv, p, a, b);
        return a != r0 || b != i0;
    };
    CHECK(changes([](kcui::Params& p) { p.art_motion = 0.3f; }) && changes([](kcui::Params& p) { p.art_ghost = 0.3f; }) &&
              changes([](kcui::Params& p) { p.art_partial = 0.2f; }) &&
              changes([](kcui::Params& p) { p.art_gibbs = 0.5f; }) &&
              changes([](kcui::Params& p) { p.art_offres = 0.4f; }) &&
              changes([](kcui::Params& p) { p.art_spike = 0.5f; }) && !changes([](kcui::Params&) {}),
          "every artefact acts; none is the identity");
    // Ghost: half the energy of odd lines rotated by pi -> picture ghost; energy kept.
    double e0 = 0, e1 = 0;
    kcui::Params pg;
    pg.art_ghost = 1.0f;
    kcui::composite(m.cv, pg, r1, i1);
    for (size_t i = 0; i < r0.size(); ++i) {
        e0 += (double)r0[i] * r0[i] + (double)i0[i] * i0[i];
        e1 += (double)r1[i] * r1[i] + (double)i1[i] * i1[i];
    }
    CHECK(std::fabs(e1 / e0 - 1.0) < 1e-4, "ghost keeps the energy");
    // The response follows the artefacts.
    std::vector<float> h0, h1;
    kcui::build_ir(m.cv, kcui::Params(), 48000.0f, h0);
    kcui::Params pu;
    pu.art_under = 4;
    kcui::build_ir(m.cv, pu, 48000.0f, h1);
    CHECK(h0 != h1, "artefacts change the response");
}

static void test_fx_editing() {
    kc::FxSettings s;
    const int a = kcui::fx_add_stage(s, kc::kFxShaper), b = kcui::fx_add_stage(s, kc::kFxShaper);
    CHECK(a == 1 && b == 2, "stages added");
    kcui::fx_curve_preset(3, s.curve[0]);  // fold for the first shaper
    kcui::fx_curve_preset(2, s.curve[1]);  // hard for the second
    float fold[kc::kFxCurveN], hard[kc::kFxCurveN];
    kcui::fx_curve_preset(3, fold);
    kcui::fx_curve_preset(2, hard);
    s.mod[0].src = kc::kModLfo1;
    s.mod[0].slot = 1;
    s.mod[0].param = 0;
    s.mod[0].amount = 0.5f;
    kcui::fx_move_stage(s, 1, 2);  // swap the shapers
    CHECK(std::equal(fold, fold + kc::kFxCurveN, s.curve[1]) && std::equal(hard, hard + kc::kFxCurveN, s.curve[0]),
          "curves follow their stages");
    CHECK(s.mod[0].slot == 2, "modulation follows its stage");
    kcui::fx_move_stage(s, 0, 2);  // response to the end
    CHECK(s.slot[2].type == kc::kFxResponse && s.mod[0].slot == 1, "move to the end");
    kcui::fx_remove_stage(s, 1);
    CHECK(s.n == 2 && s.mod[0].src == kc::kModNone && std::equal(hard, hard + kc::kFxCurveN, s.curve[0]),
          "remove drops its modulation, keeps the other curve");
    CHECK(kcui::fx_add_stage(s, kc::kFxResponse) == -1, "only one response stage");
    for (int k = 0; k < kcui::fx_rack_preset_count(); ++k) {
        kcui::FxState f;
        kcui::fx_rack_preset(k, f);
        bool has_resp = false;
        for (int i = 0; i < f.s.n; ++i) has_resp |= f.s.slot[i].type == kc::kFxResponse;
        CHECK(f.s.n >= 1 && has_resp, "rack preset %d has the response", k);
    }
    // A cable's range: any two ends, from any knob position and LFO offset.
    for (int src : {(int)kc::kModLfo1, (int)kc::kModEnv1})
        for (float off : {-1.0f, 0.0f, 0.4f, 1.0f})
            for (float knob : {0.0f, 0.3f, 1.0f})
                for (float from : {0.0f, 0.25f, 1.0f})
                    for (float to : {0.0f, 0.6f, 1.0f}) {
                        kc::FxSettings q;
                        q.lfo[0].offset = off;
                        q.slot[0].p[0] = knob;
                        q.mod[0].src = src;
                        kcui::fx_mod_set_range(q, q.mod[0], from, to);
                        float a1, b1;
                        kcui::fx_mod_range(q, q.mod[0], a1, b1);
                        CHECK(std::fabs(a1 - from) < 1e-5f && std::fabs(b1 - to) < 1e-5f &&
                                  std::fabs(q.mod[0].amount) <= 1.0f,
                              "range %g..%g came back as %g..%g", from, to, a1, b1);
                    }
    {
        kcui::FxState o, back;
        std::vector<std::uint8_t> plain, blob;
        kcui::serialize_fx(o, plain);
        o.s.lfo[1].offset = -0.5f;
        o.s.mod[7].offset = 0.25f;
        kcui::serialize_fx(o, blob);
        std::size_t used = 0;
        CHECK(blob.size() == plain.size() + 44, "offsets are only written when set");
        CHECK(kcui::deserialize_fx(blob.data(), blob.size(), &used, back) && used == blob.size() &&
                  back.s.lfo[1].offset == -0.5f && back.s.mod[7].offset == 0.25f,
              "offsets saved and loaded");
        CHECK(kcui::deserialize_fx(plain.data(), plain.size(), &used, back) && back.s.lfo[1].offset == 0.0f &&
                  back.s.mod[7].offset == 0.0f,
              "older state: no offsets");
    }
    // Kernel from a shape and its matrix.
    kcui::FxState f;
    kcui::fx_kernel_shape(0, 8, 1, f);
    std::vector<float> K;
    kcui::fx_kernel_matrix(f.s, K);
    double err = 0;
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j) err = std::max(err, (double)std::fabs(K[i * 8 + j] - (i == j ? 0.125f : 0.0f)));
    CHECK(f.s.kernel_n == 8 && err < 1e-4, "diagonal kernel (normalized) rebuilt (%.2e)", err);
    kcui::CanvasModel m;
    m.load_phantom();
    kcui::fx_kernel_from_canvas(m.cv, m.prm, 16, true, m.fx);
    CHECK(m.fx.s.kernel_n == 16 && m.fx.s.kernel_rank == 16, "kernel from the canvas picture");
    kcui::fx_frames_from_canvas(m.cv, m.prm, 48000.0f, 0.0f, 0, m.fx);
    bool all = true;
    for (auto& fr : m.fx.frame) all &= fr && fr->h.size() > 1;
    CHECK(all && m.fx.frame[0]->h != m.fx.frame[7]->h, "eight frames from the canvas");
}

static void test_fx_model() {
    std::printf("effects rack (host side)\n");
    test_fx_editing();
    test_fx_artefacts();
    test_fx_state();
    test_fx_capture();
}
