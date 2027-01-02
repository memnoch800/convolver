// fx_tests.inc - tests of the effects rack (core/fx.h), included by
// test_core.cpp (uses its CHECK, Mem, noise and direct_conv).

static void fx_main_copy(void* ctx, const float* in, float* out, int n, int) {
    const float g = ctx ? *(const float*)ctx : 1.0f;
    for (int i = 0; i < n; ++i) out[i] = g * in[i];
}

struct FxRig {
    FxRack::Config cfg;
    Mem mem;
    FxRack rack;
    float main_gain = 1.0f;
    explicit FxRig(int max_frame = 4096, bool fast = false) : cfg(make(max_frame, fast)), mem(FxRack::bytes_needed(cfg)) {
        CHECK(rack.init(mem.arena, cfg, fx_main_copy, &main_gain), "rack init");
    }
    static FxRack::Config make(int max_frame, bool fast) {
        FxRack::Config c;
        c.fs = 48000.0f;
        c.block = 32;
        c.max_frame = max_frame;
        c.fast_frames = fast;
        return c;
    }
    std::vector<float> run(const std::vector<float>& x, const float* side = nullptr, int chunk = 100) {
        std::vector<float> y(x.size());
        for (size_t i = 0; i < x.size(); i += chunk) {
            const int n = (int)std::min<size_t>(chunk, x.size() - i);
            rack.process(&x[i], side ? side + i : nullptr, &y[i], n);
        }
        return y;
    }
};

static FxSettings fx_chain(std::initializer_list<int> types) {
    FxSettings s;
    s.n = 0;
    for (int t : types) FxSettings::defaults(s.slot[s.n++], t);
    return s;
}

static void fx_set(FxSlot& sl, int param, float plain) { sl.p[param] = fx_to_norm(fx_params(sl.type)[param], plain); }

static std::vector<float> sine(int n, float f, float a, float fs = 48000.0f) {
    std::vector<float> v(n);
    for (int i = 0; i < n; ++i) v[i] = a * std::sin(6.28318530718f * f * (float)i / fs);
    return v;
}

// Amplitude of frequency f in x[from..from+len) (correlation with a sine).
static double tone_amp(const std::vector<float>& x, int from, int len, double f, double fs = 48000.0) {
    double c = 0, s = 0;
    for (int i = 0; i < len; ++i) {
        const double w = 0.5 - 0.5 * std::cos(6.283185307179586 * i / len);
        c += w * x[from + i] * std::cos(6.283185307179586 * f * i / fs);
        s += w * x[from + i] * std::sin(6.283185307179586 * f * i / fs);
    }
    return 4.0 * std::sqrt(c * c + s * s) / len;
}

static void test_fx_mailbox_trivial() {
    std::printf("Effects rack: mailbox, default chain = the response alone\n");
    FxMailbox mb;
    CHECK(mb.fetch() == nullptr, "nothing yet");
    FxSettings s;
    for (int v = 1; v <= 5; ++v) {
        s.macro[0] = (float)v;
        mb.publish(s);
    }
    const FxSettings* got = mb.fetch();
    CHECK(got && got->macro[0] == 5.0f && mb.fetch() == nullptr, "newest copy once");
    s.macro[0] = 6.0f;
    mb.publish(s);
    got = mb.fetch();
    CHECK(got && got->macro[0] == 6.0f, "next copy");

    FxRig r;
    r.main_gain = 0.5f;
    auto x = noise(5000, 3);
    auto y0 = r.run(x);  // nothing published: the response alone
    r.rack.mailbox().publish(FxSettings());
    auto y1 = r.run(x);
    double e = 0;
    for (size_t i = 0; i < x.size(); ++i) e = std::max(e, (double)std::fabs(y0[i] - 0.5f * x[i]) + std::fabs(y1[i] - 0.5f * x[i]));
    CHECK(e == 0.0 && r.rack.trivial() && r.rack.latency() == 0, "default chain is exact (err %g)", e);
}

static void test_fx_shaper() {
    std::printf("Effects rack: shaper (drawn curve, first-order ADAA)\n");
    {
        FxRig r;
        FxSettings s = fx_chain({kFxShaper});
        r.rack.mailbox().publish(s);
        auto x = noise(9600, 4);
        auto y = r.run(x);
        // ADAA of y = x is the average of two samples; then the 10 Hz DC block.
        const double R = 1.0 - 6.283185307179586 * 10.0 / 48000.0;
        double px = 0, py = 0, e = 0;
        for (int i = 0; i < 9600; ++i) {
            const double v = 0.5 * (x[i] + (i ? x[i - 1] : 0.0f));
            const double o = v - px + R * py;
            px = v;
            py = o;
            e = std::max(e, std::fabs(o - y[i]));
        }
        std::printf("  identity curve: max diff %.2e vs two-sample average\n", e);
        CHECK(e < 2e-4, "identity curve");  // float table integral
    }
    // Hard clip of a loud 4987 Hz sine: energy away from the harmonics
    // (aliases) with ADAA vs a plain lookup.
    const float fs = 48000.0f, f = 4987.0f;
    const int N = 16384, from = 8192, len = 8192;
    auto x = sine(N + from, f, 0.9f);
    FxRig r;
    FxSettings s = fx_chain({kFxShaper});
    for (int i = 0; i < kFxCurveN; ++i) {
        const float u = -1.0f + 2.0f * i / (kFxCurveN - 1);
        s.curve[0][i] = std::clamp(4.0f * u, -1.0f, 1.0f);
    }
    r.rack.mailbox().publish(s);
    auto ya = r.run(x);
    std::vector<float> yn(x.size());
    for (size_t i = 0; i < x.size(); ++i) yn[i] = std::clamp(4.0f * x[i], -1.0f, 1.0f);
    auto alias_db = [&](const std::vector<float>& y) {
        double a = 0;
        int cnt = 0;
        for (double g = 300; g < 23500; g += 97.0) {
            bool near = false;
            for (int k = 1; k < 10; ++k) {
                double h = std::fmod(k * f, fs);
                if (h > fs / 2) h = fs - h;
                if (k * f < fs / 2 && std::fabs(g - h) < 250) near = true;
            }
            if (near) continue;
            a += tone_amp(y, from, len, g);
            ++cnt;
        }
        return 20 * std::log10(a / cnt + 1e-12);
    };
    const double an = alias_db(yn), aa = alias_db(ya);
    std::printf("  hard clip x4 of %.0f Hz: aliases %.1f dB plain, %.1f dB ADAA\n", f, an, aa);
    CHECK(aa < an - 6.0, "ADAA reduces aliasing");
}

static void test_fx_motion_filter() {
    std::printf("Effects rack: motion (modulated delay), filter\n");
    {
        FxRig r;
        FxSettings s = fx_chain({kFxMotion});
        FxSlot& m = s.slot[0];
        m.mix = 1.0f;
        fx_set(m, 1, 0.0f);                     // depth 0
        m.p[2] = fx_to_norm(fx_params(kFxMotion)[2], 10.0f * 1000.0f / 48000.0f);  // 10 samples
        fx_set(m, 3, 1.0f);                     // one voice
        r.rack.mailbox().publish(s);
        auto x = noise(4000, 5);
        auto y = r.run(x);
        double e = 0;
        for (int i = 100; i < 4000; ++i) e = std::max(e, (double)std::fabs(y[i] - x[i - 10]));
        std::printf("  depth 0, delay 10 samples: max err %.2e\n", e);
        CHECK(e < 1e-4, "motion delay exact");
    }
    auto gain_at = [](int mode, float fc, float reso, float pk, float f) {
        FxRig r;
        FxSettings s = fx_chain({kFxFilter});
        fx_set(s.slot[0], 0, (float)mode);
        fx_set(s.slot[0], 1, fc);
        fx_set(s.slot[0], 2, reso);
        fx_set(s.slot[0], 3, pk);
        r.rack.mailbox().publish(s);
        auto x = sine(24000, f, 0.5f);
        auto y = r.run(x);
        return tone_amp(y, 12000, 12000, f) / 0.5;
    };
    const double lp_lo = gain_at(0, 1000, 0.0f, 0, 100), lp_hi = gain_at(0, 1000, 0.0f, 0, 10000);
    const double hp_lo = gain_at(2, 1000, 0.0f, 0, 100), hp_hi = gain_at(2, 1000, 0.0f, 0, 10000);
    const double pk = gain_at(4, 2000, 0.3f, 6.0f, 2000);
    std::printf("  low-pass 1 kHz: %.3f at 100 Hz, %.4f at 10 kHz; high-pass: %.4f / %.3f; peak +6 dB: x%.3f\n",
                lp_lo, lp_hi, hp_lo, hp_hi, pk);
    CHECK(std::fabs(lp_lo - 1) < 0.05 && lp_hi < 0.02 && hp_lo < 0.02 && std::fabs(hp_hi - 1) < 0.05 &&
              std::fabs(pk - 1.995) < 0.05,
          "filter responses");
}

static void test_fx_spectral() {
    std::printf("Effects rack: spectral (STFT)\n");
    for (int sz = 0; sz < 4; ++sz) {
        FxRig r;
        FxSettings s = fx_chain({kFxSpectral});
        fx_set(s.slot[0], 0, (float)sz);
        r.rack.mailbox().publish(s);
        auto x = noise(20000, 7);
        auto y = r.run(x);
        const int L = r.rack.latency();
        const int N = 256 << sz;
        double e = 0, pk = 0;
        for (int i = L + 2 * N; i < 20000; ++i) {
            e = std::max(e, (double)std::fabs(y[i] - x[i - L]));
            pk = std::max(pk, (double)std::fabs(x[i - L]));
        }
        std::printf("  N %4d: latency %4d, identity rel err %.2e\n", N, L, e / pk);
        CHECK(L == N && e / pk < 1e-4, "spectral identity N=%d", N);
    }
    {
        FxRig r;
        FxSettings s = fx_chain({kFxSpectral});
        for (float& g : s.map[0]) g = -40.0f;
        r.rack.mailbox().publish(s);
        auto x = sine(24000, 1000.0f, 0.5f);
        auto y = r.run(x);
        const double a = tone_amp(y, 12000, 8192, 1000.0) / 0.5;
        std::printf("  map -40 dB: gain %.4f\n", a);
        CHECK(std::fabs(a - 0.01) < 0.002, "gain map");
    }
    {
        FxRig r;
        FxSettings s = fx_chain({kFxSpectral});
        fx_set(s.slot[0], 7, 12.0f);
        r.rack.mailbox().publish(s);
        auto x = sine(48000, 440.0f, 0.5f);
        auto y = r.run(x);
        const double a1 = tone_amp(y, 24000, 16384, 440.0), a2 = tone_amp(y, 24000, 16384, 880.0);
        std::printf("  shift +12 st, 440 Hz in: 440 Hz %.4f, 880 Hz %.4f\n", a1, a2);
        CHECK(a2 > 0.2 && a2 > 20 * a1, "pitch shift");
    }
    {
        FxRig r;
        FxSettings s = fx_chain({kFxSpectral});
        r.rack.mailbox().publish(s);
        auto x = sine(24000, 700.0f, 0.5f);
        r.run(x);
        fx_set(s.slot[0], 4, 1.0f);  // freeze
        r.rack.mailbox().publish(s);
        r.run(sine(4800, 700.0f, 0.5f));
        auto y = r.run(std::vector<float>(24000, 0.0f));  // silence in
        const double a = tone_amp(y, 12000, 8192, 700.0);
        std::printf("  freeze, then silence: 700 Hz still at %.3f\n", a);
        CHECK(a > 0.2, "freeze holds");
    }
    {
        FxRig r;
        FxSettings s = fx_chain({kFxSpectral, kFxSpectral});
        fx_set(s.slot[0], 0, 1.0f);
        fx_set(s.slot[1], 0, 0.0f);
        r.rack.mailbox().publish(s);
        r.run(std::vector<float>(64, 0.0f));
        CHECK(r.rack.latency() == 512 + 256, "latency adds up (%d)", r.rack.latency());
    }
}

static void fx_settle(FxConvBank& b) {
    float z[32] = {}, o[32];
    for (int k = 0; k < b.count(); ++k)
        while (b.conv(k).busy()) b.conv(k).process(z, o, 32);
    b.reset_state();
}

// Fast and efficient frame changes: the same sound once settled, and a changed
// frame is fully in earlier with the fast one.
static void test_fx_fast_frames() {
    std::printf("Effects rack: fast and efficient frame changes\n");
    auto ha = noise(20000, 21), hb = noise(20000, 22);
    auto x = noise(60000, 23);
    const auto ref = direct_conv(x, hb);
    double pk = 0;
    for (float v : ref) pk = std::max(pk, (double)std::fabs(v));
    int settled[2] = {};
    for (int harmonic = 0; harmonic < 2; ++harmonic) {
        for (int fast = 0; fast < 2; ++fast) {
            FxRig r(24000, fast != 0);
            CHECK(r.rack.fast_frames() == (fast != 0), "setting kept");
            FxConvBank& b = harmonic ? r.rack.harmonic_bank() : r.rack.morph_bank();
            CHECK(b.try_load(0, ha.data(), (int)ha.size()), "load");
            fx_settle(b);
            FxSettings s = fx_chain({harmonic ? kFxHarmonic : kFxMorph});
            fx_set(s.slot[0], harmonic ? 1 : 0, harmonic ? 1.0f : 0.0f);
            if (harmonic)
                for (int k = 2; k < 5; ++k) fx_set(s.slot[0], k, 0.0f);
            else
                fx_set(s.slot[0], 2, 0.0f);  // no glide
            r.rack.mailbox().publish(s);
            const int at = 30000;
            std::vector<float> a(x.begin(), x.begin() + at), c(x.begin() + at, x.end());
            r.run(a);
            CHECK(b.try_load(0, hb.data(), (int)hb.size()), "change the frame while playing");
            const auto y = r.run(c);
            int last = 0;
            for (int i = 0; i < (int)y.size(); ++i)
                if (std::fabs(y[i] - ref[at + i]) > 1e-3 * pk) last = i;
            settled[fast] = last;
            double e = 0;
            for (int i = 20000; i < (int)y.size(); ++i) e = std::max(e, (double)std::fabs(y[i] - ref[at + i]));
            std::printf("  %s, %s: settled after %.1f ms, then rel err %.2e\n", harmonic ? "harmonic" : "morph",
                        fast ? "fast" : "efficient", last / 48.0, e / pk);
            CHECK(e / pk < 1e-4, "same sound once settled");
        }
        CHECK(settled[1] < 48 * 40 && settled[0] < 48 * 110 && settled[1] < settled[0], "fast settles first");
    }
}

static void test_fx_morph_harmonic() {
    std::printf("Effects rack: morph (frames), harmonic (Chebyshev Hammerstein)\n");
    auto ha = noise(700, 11), hb = noise(900, 12);
    auto x = noise(6000, 13);
    for (int pos = 0; pos <= 1; ++pos) {
        FxRig r;
        CHECK(r.rack.morph_bank().try_load(0, ha.data(), (int)ha.size()) &&
                  r.rack.morph_bank().try_load(3, hb.data(), (int)hb.size()),
              "load frames");
        fx_settle(r.rack.morph_bank());
        FxSettings s = fx_chain({kFxMorph});
        fx_set(s.slot[0], 0, (float)pos);
        fx_set(s.slot[0], 2, 0.0f);  // no glide
        r.rack.mailbox().publish(s);
        auto y = r.run(x);
        auto ref = direct_conv(x, pos ? hb : ha);
        double e = 0, pk = 0;
        for (size_t i = 0; i < x.size(); ++i) {
            e = std::max(e, std::fabs(y[i] - ref[i]));
            pk = std::max(pk, std::fabs(ref[i]));
        }
        std::printf("  position %d: rel err %.2e vs frame %s\n", pos, e / pk, pos ? "4" : "1");
        CHECK(e / pk < 1e-5, "morph end positions");
    }
    {
        // No frames, only the 3rd order: a full-scale sine becomes its 3rd harmonic.
        FxRig r;
        FxSettings s = fx_chain({kFxHarmonic});
        fx_set(s.slot[0], 1, 0.0f);
        fx_set(s.slot[0], 2, 0.0f);
        fx_set(s.slot[0], 3, 1.0f);
        fx_set(s.slot[0], 4, 0.0f);
        r.rack.mailbox().publish(s);
        auto in = sine(24000, 500.0f, 1.0f);
        auto y = r.run(in);
        const double a1 = tone_amp(y, 12000, 8192, 500), a3 = tone_amp(y, 12000, 8192, 1500);
        std::printf("  T3 of a full-scale 500 Hz sine: 500 Hz %.4f, 1500 Hz %.4f\n", a1, a3);
        CHECK(a3 > 0.95 && a1 < 0.01, "Chebyshev order");
    }
    {
        // Order 1 through a response = linear convolution.
        FxRig r;
        CHECK(r.rack.harmonic_bank().try_load(0, ha.data(), (int)ha.size()), "load h1");
        fx_settle(r.rack.harmonic_bank());
        FxSettings s = fx_chain({kFxHarmonic});
        for (int k = 2; k <= 4; ++k) fx_set(s.slot[0], k, 0.0f);
        r.rack.mailbox().publish(s);
        std::vector<float> xs(x);
        for (float& v : xs) v *= 0.5f;
        auto y = r.run(xs);
        auto ref = direct_conv(xs, ha);
        double e = 0, pk = 0;
        for (size_t i = 0; i < xs.size(); ++i) {
            e = std::max(e, std::fabs(y[i] - ref[i]));
            pk = std::max(pk, std::fabs(ref[i]));
        }
        std::printf("  order 1 with a response: rel err %.2e\n", e / pk);
        CHECK(e / pk < 1e-5, "harmonic linear path");
    }
}

static void test_fx_kernel() {
    std::printf("Effects rack: kernel (2nd-order Volterra via eigenvectors)\n");
    const int n = 12;
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> d(-1, 1);
    std::vector<float> K(n * n);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j <= i; ++j) K[i * n + j] = K[j * n + i] = d(rng);
    FxRig r;
    FxSettings s = fx_chain({kFxKernel});
    std::vector<float> scratch(2 * n * n);
    fx_kernel_from_matrix(K.data(), n, n, s, scratch.data());
    fx_set(s.slot[0], 1, 3.0f);   // spacing 3
    fx_set(s.slot[0], 2, (float)n);  // full rank
    float total = 0;
    for (int k = 0; k < n; ++k) total += std::fabs(s.kernel_lambda[k]);
    // Undo the normalisation for the reference: sum |lambda| of K.
    double lam_sum = 0;
    {
        FxSettings t;
        std::vector<float> sc(2 * n * n);
        fx_kernel_from_matrix(K.data(), n, n, t, sc.data());
        (void)t;
    }
    r.rack.mailbox().publish(s);
    auto x = noise(3000, 22);
    for (float& v : x) v *= 0.5f;
    auto y = r.run(x);
    // Reference: y2 = sum_ij Kn_ij x(t - 3i) x(t - 3j), Kn = sum lambda v v^T, then the same DC block.
    std::vector<double> Kn(n * n, 0.0);
    for (int k = 0; k < n; ++k)
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) Kn[i * n + j] += (double)s.kernel_lambda[k] * s.kernel_v[k][i] * s.kernel_v[k][j];
    // Kn must be K scaled.
    double ratio = 0;
    for (int i = 0; i < n * n; ++i)
        if (std::fabs(K[i]) > 0.1) ratio = Kn[i] / K[i];
    double kerr = 0;
    for (int i = 0; i < n * n; ++i) kerr = std::max(kerr, std::fabs(Kn[i] - ratio * K[i]));
    lam_sum = 1.0 / ratio;
    const double R = 1.0 - 6.283185307179586 * 10.0 / 48000.0;
    double px = 0, py = 0, e = 0, pk = 0;
    for (int t = 0; t < 3000; ++t) {
        double v = 0;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const int a = t - 3 * i, b = t - 3 * j;
                if (a >= 0 && b >= 0) v += Kn[i * n + j] * x[a] * x[b];
            }
        const double o = v - px + R * py;
        px = v;
        py = o;
        e = std::max(e, std::fabs(o - y[t]));
        pk = std::max(pk, std::fabs(o));
    }
    std::printf("  12 x 12 kernel, spacing 3: eigen reconstruction err %.1e (sum |lambda| %.2f), output rel err %.2e\n",
                kerr, lam_sum, e / pk);
    CHECK(kerr < 1e-4 && e / pk < 1e-4 && std::fabs(total - 1.0f) < 1e-4f, "kernel");
}

static void test_fx_feedback_mods() {
    std::printf("Effects rack: feedback loop, modulation\n");
    {
        FxRig r;
        FxSettings s;
        s.feedback.on = true;
        fx_set(s.feedback, 0, 0.5f);
        s.feedback.p[1] = fx_to_norm(fx_params(kFxFeedback)[1], 100.0f * 1000.0f / 48000.0f);  // 100 samples
        fx_set(s.feedback, 2, 20000.0f);
        fx_set(s.feedback, 3, 0.0f);
        fx_set(s.feedback, 4, 10.0f);
        r.rack.mailbox().publish(s);
        std::vector<float> x(1000, 0.0f);
        x[10] = 0.01f;
        auto y = r.run(x);
        auto peak_near = [&](int c) {
            int best = c;
            for (int i = c - 4; i <= c + 4; ++i)
                if (std::fabs(y[i]) > std::fabs(y[best])) best = i;
            double e = 0;
            for (int i = c - 4; i <= c + 4; ++i) e += (double)y[i] * y[i];
            return std::make_pair(best, std::sqrt(e));
        };
        auto p0 = peak_near(10), p1 = peak_near(110), p2 = peak_near(210);
        std::printf("  delay 100: echoes at %d, %d, %d; ratios %.3f, %.3f\n", p0.first, p1.first, p2.first,
                    p1.second / p0.second, p2.second / p1.second);
        CHECK(std::abs(p1.first - 110) <= 1 && std::abs(p2.first - 210) <= 2 &&
                  std::fabs(p1.second / p0.second - 0.5) < 0.1 && std::fabs(p2.second / p1.second - 0.5) < 0.1,
              "feedback echoes");
    }
    {
        FxRig r;
        FxSettings s;
        s.lfo[0].shape = kLfoSine;
        s.lfo[0].rate_hz = 4.0f;
        s.mod[0].src = kModLfo1;
        s.mod[0].slot = 0;
        s.mod[0].param = 0;   // response gain
        s.mod[0].amount = 0.25f;  // +-12 dB
        s.env[0].attack_ms = 1.0f;
        r.rack.mailbox().publish(s);
        std::vector<float> x(48000, 0.5f);
        std::vector<float> y(x.size());
        int crossings = 0;
        float prev = 0;
        for (size_t i = 0; i < x.size(); i += 64) {
            r.rack.process(&x[i], nullptr, &y[i], 64);
            const float v = r.rack.mod_value(kModLfo1);
            if (i > 0 && ((v > 0) != (prev > 0))) ++crossings;
            prev = v;
        }
        float lo = 1e9f, hi = 0;
        for (size_t i = 24000; i < x.size(); ++i) {
            lo = std::min(lo, y[i]);
            hi = std::max(hi, y[i]);
        }
        const float env = r.rack.mod_value(kModEnv1);
        std::printf("  LFO 4 Hz: %d zero crossings in 1 s; gain swing %.2f .. %.2f (expect 0.126 .. 1.99); envelope %.3f\n",
                    crossings, lo, hi, env);
        CHECK(crossings >= 7 && crossings <= 9 && std::fabs(lo - 0.1259f) < 0.01f && std::fabs(hi - 1.9905f) < 0.03f &&
                  std::fabs(env - 0.5f) < 0.01f,
              "modulation");
    }
    // Offsets: LFO offset +1 swings 0..2; a cable's offset shifts it, also at amount 0.
    for (int mode = 0; mode < 3; ++mode) {
        FxRig r;
        FxSettings s;
        s.lfo[0].rate_hz = 4.0f;
        s.lfo[0].offset = mode == 0 ? 1.0f : 0.0f;
        s.mod[0].src = kModLfo1;
        s.mod[0].amount = mode == 2 ? 0.0f : 0.125f;
        s.mod[0].offset = mode == 0 ? 0.0f : -0.125f;
        r.rack.mailbox().publish(s);
        std::vector<float> x(48000, 0.5f), y(x.size());
        for (size_t i = 0; i < x.size(); i += 64) r.rack.process(&x[i], nullptr, &y[i], 64);
        const auto mm = std::minmax_element(y.begin() + 24000, y.end());
        // The response gain's whole travel is 48 dB.
        const float lo = mode == 0 ? 0.5f : mode == 1 ? 0.1259f : 0.2506f, hi = mode == 0 ? 1.9905f : mode == 1 ? 0.5f : 0.2506f;
        CHECK(std::fabs(*mm.first - lo) < 0.01f && std::fabs(*mm.second - hi) < 0.03f, "offset %d: %.3f .. %.3f", mode,
              *mm.first, *mm.second);
    }
}

static void test_fx() {
    test_fx_mailbox_trivial();
    test_fx_shaper();
    test_fx_motion_filter();
    test_fx_spectral();
    test_fx_morph_harmonic();
    test_fx_fast_frames();
    test_fx_kernel();
    test_fx_feedback_mods();
}
