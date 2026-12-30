// test_core.cpp - checks the portable core against reference computations.
// Build: cmake -B build && cmake --build build && ./build/test_core
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <climits>

#include "../core/convolver.h"
#include "../core/fft.h"
#include "../core/ir_switcher.h"
#include "../core/kspace_ir.h"
#include "../core/live_ir.h"
#include "../core/zl_convolver.h"
#include "../core/zl_dual.h"
#include "../core/instant_live.h"
#include "../core/fx.h"
#include "../core/denormals.h"
#include "../core/spectral_mac.h"
#include <atomic>
#include <thread>

using namespace kc;

static int g_fail = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            std::printf("  FAIL: " __VA_ARGS__); \
            std::printf("\n");                   \
            ++g_fail;                            \
        }                                        \
    } while (0)

struct Mem {
    std::vector<unsigned char> buf;
    Arena arena;
    explicit Mem(std::size_t bytes) : buf(bytes) { arena.reset(buf.data(), buf.size()); }
};

static std::vector<float> noise(int n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(n);
    for (auto& x : v) x = d(rng);
    return v;
}

static std::vector<double> direct_conv(const std::vector<float>& x, const std::vector<float>& h) {
    std::vector<double> y(x.size() + h.size() - 1, 0.0);
    for (size_t i = 0; i < x.size(); ++i)
        for (size_t j = 0; j < h.size(); ++j) y[i + j] += (double)x[i] * h[j];
    return y;
}

static void test_fft() {
    std::printf("RealFft vs naive DFT, and round trip\n");
    for (int n : {4, 16, 512, 4096}) {
        Mem m(1 << 20);
        RealFft f;
        CHECK(f.init(m.arena, n), "init n=%d", n);
        auto x = noise(n, 1 + n);
        std::vector<float> re(n / 2 + 1), im(n / 2 + 1), back(n);
        f.forward(x.data(), re.data(), im.data());
        double maxerr = 0.0, scale = 0.0;
        for (int k = 0; k <= n / 2; ++k) {
            double sr = 0, si = 0;
            for (int t = 0; t < n; ++t) {
                double a = -2.0 * M_PI * k * t / n;
                sr += x[t] * std::cos(a);
                si += x[t] * std::sin(a);
            }
            maxerr = std::fmax(maxerr, std::hypot(re[k] - sr, im[k] - si));
            scale = std::fmax(scale, std::hypot(sr, si));
        }
        f.inverse(re.data(), im.data(), back.data());
        double rt = 0.0;
        for (int t = 0; t < n; ++t) rt = std::fmax(rt, std::fabs(back[t] - x[t]));
        std::printf("  n=%5d  spectrum rel err %.2e   round-trip max err %.2e\n", n,
                    maxerr / scale, rt);
        CHECK(maxerr / scale < 1e-5, "spectrum n=%d", n);
        CHECK(rt < 1e-5, "round trip n=%d", n);
    }
}

static void test_fft_simd() {
    std::printf("RealFft: SIMD (pffft) vs radix-2 reference, aligned and unaligned buffers\n");
    double worst_f = 0, worst_i = 0;
    bool simd = true;
    for (int n = 32; n <= 32768; n *= 2) {
        Mem m(2 * RealFft::bytes(n) + 4096);
        RealFft fs, fr;
        CHECK(fs.init(m.arena, n) && fr.init(m.arena, n, true), "init n=%d", n);
        simd = simd && fs.simd() && !fr.simd();
        const int K = n / 2 + 1;
        auto x = noise(n + 1, 90 + n);
        std::vector<float> ar(K), ai(K), br(K), bi(K), y(n + 1), z(n + 1);
        for (int off = 0; off < 2; ++off) {  // off 1: unaligned input / output
            fs.forward(x.data() + off, ar.data(), ai.data());
            fr.forward(x.data() + off, br.data(), bi.data());
            double e = 0, pk = 0;
            for (int k = 0; k < K; ++k) {
                e = std::fmax(e, std::hypot(ar[k] - br[k], ai[k] - bi[k]));
                pk = std::fmax(pk, std::hypot(br[k], bi[k]));
            }
            worst_f = std::fmax(worst_f, e / pk);
            fs.inverse(ar.data(), ai.data(), y.data() + off);
            double ei = 0;
            for (int i = 0; i < n; ++i) ei = std::fmax(ei, std::fabs(y[i + off] - x[i + off]));
            worst_i = std::fmax(worst_i, ei);
        }
    }
    std::printf("  n = 32..32768: SIMD used %d, spectrum rel err vs reference %.2e, round trip max err %.2e\n",
                (int)simd, worst_f, worst_i);
    CHECK(simd && worst_f < 1e-5 && worst_i < 1e-5, "simd fft");
}

static void test_convolver() {
    std::printf("PartitionedConvolver vs direct convolution\n");
    struct Case { int B, hlen, blocks; };
    for (Case c : {Case{64, 1000, 40}, Case{128, 4096, 64}, Case{256, 48000 / 4, 80},
                   Case{32, 1, 10}, Case{64, 64, 10}}) {
        Mem m(64 << 20);
        PartitionedConvolver pc;
        const int P = (c.hlen + c.B - 1) / c.B;
        CHECK(pc.init(m.arena, c.B, P), "init");
        auto h = noise(c.hlen, 7);
        pc.load_ir(0, h.data(), c.hlen);
        auto x = noise(c.B * c.blocks, 9);
        std::vector<float> y(x.size());
        for (int b = 0; b < c.blocks; ++b) pc.process(0, &x[b * c.B], &y[b * c.B]);
        auto ref = direct_conv(x, h);
        double err = 0.0, pk = 0.0;
        for (size_t n = 0; n < y.size(); ++n) {
            err = std::fmax(err, std::fabs(y[n] - ref[n]));
            pk = std::fmax(pk, std::fabs(ref[n]));
        }
        std::printf("  B=%4d  h=%6d  P=%4d  max rel err %.2e\n", c.B, c.hlen, P, err / pk);
        CHECK(err / pk < 1e-5, "conv B=%d h=%d", c.B, c.hlen);
    }
}

static void test_partition_split() {
    std::printf("Partition ranges summed across 'cores' equal the full sum\n");
    const int B = 128, hlen = 128 * 37;
    Mem m(16 << 20);
    PartitionedConvolver pc;
    pc.init(m.arena, B, 37);
    auto h = noise(hlen, 3);
    pc.load_ir(0, h.data(), hlen);
    Spectrum full = pc.make_acc(m.arena), a = pc.make_acc(m.arena), b = pc.make_acc(m.arena),
             c = pc.make_acc(m.arena);
    auto x = noise(B * 50, 4);
    std::vector<float> y1(B), y2(B);
    double err = 0.0;
    for (int blk = 0; blk < 50; ++blk) {
        pc.push_input(&x[blk * B]);
        pc.clear_acc(full);
        pc.accumulate(0, 0, 37, full);
        // three "cores": [0,4) head, [4,20), [20,37) tail
        pc.clear_acc(a); pc.clear_acc(b); pc.clear_acc(c);
        pc.accumulate(0, 0, 4, a);
        pc.accumulate(0, 4, 20, b);
        pc.accumulate(0, 20, 37, c);
        for (int k = 0; k < pc.bins(); ++k) {
            a.re[k] += b.re[k] + c.re[k];
            a.im[k] += b.im[k] + c.im[k];
        }
        pc.finish(full, y1.data());
        pc.finish(a, y2.data());
        for (int i = 0; i < B; ++i) err = std::fmax(err, std::fabs(y1[i] - y2[i]));
    }
    std::printf("  max abs difference %.2e\n", err);
    CHECK(err < 1e-4, "split");
}

static void test_switcher() {
    std::printf("IrSwitcher: crossfade, then exact convolution with the new response\n");
    const int B = 64, fade = 8;
    const int h1len = 2000, h2len = 3500;
    const int P = (h2len + B - 1) / B;
    Mem m(32 << 20);
    IrSwitcher sw;
    CHECK(sw.init(m.arena, B, P, fade), "init");
    auto h1 = noise(h1len, 11), h2 = noise(h2len, 12);
    CHECK(sw.try_load(h1.data(), h1len), "first load");
    // Run the first fade to completion on silence.
    std::vector<float> zero(B, 0.0f), tmp(B);
    for (int i = 0; i < fade; ++i) sw.process(zero.data(), tmp.data());
    CHECK(!sw.busy(), "idle after first fade");

    const int blocks = 120, switch_at = 50;
    auto x = noise(B * blocks, 13);
    std::vector<float> y(x.size());
    for (int b = 0; b < blocks; ++b) {
        if (b == switch_at) CHECK(sw.try_load(h2.data(), h2len), "second load");
        if (b == switch_at + 1) CHECK(!sw.try_load(h1.data(), h1len), "refuse while fading");
        sw.process(&x[b * B], &y[b * B]);
    }
    auto r1 = direct_conv(x, h1), r2 = direct_conv(x, h2);
    double e_before = 0, e_after = 0, e_fade = 0, pk = 0;
    for (int n = 0; n < blocks * B; ++n) {
        pk = std::fmax(pk, std::fabs(r2[n]));
        const int blk = n / B;
        if (blk < switch_at) e_before = std::fmax(e_before, std::fabs(y[n] - r1[n]));
        else if (blk >= switch_at + fade) e_after = std::fmax(e_after, std::fabs(y[n] - r2[n]));
        else {
            const double g = (double)((blk - switch_at) * B + (n % B) + 1) / (fade * B);
            e_fade = std::fmax(e_fade, std::fabs(y[n] - ((1 - g) * r1[n] + g * r2[n])));
        }
    }
    std::printf("  rel err before %.2e  during fade %.2e  after %.2e\n", e_before / pk,
                e_fade / pk, e_after / pk);
    CHECK(e_before / pk < 1e-5 && e_fade / pk < 1e-5 && e_after / pk < 1e-5, "switcher");
}

static void test_fade_shapes() {
    std::printf("IrSwitcher fade options: equal-power (cos/sin) and a different length\n");
    const int B = 64, P = 40;
    Mem m(16 << 20);
    IrSwitcher sw;
    sw.init(m.arena, B, P, 8);
    auto h1 = noise(1500, 41), h2 = noise(2200, 42);
    std::vector<float> z(B, 0.0f), t(B);
    sw.try_load(h1.data(), (int)h1.size());
    while (sw.busy()) sw.process(z.data(), t.data());
    const int fade = 5, at = 30, blocks = 60;
    sw.set_fade(fade, FadeShape::EqualPower);
    auto x = noise(B * blocks, 43);
    std::vector<float> y(x.size());
    int busy_blocks = 0;
    for (int b = 0; b < blocks; ++b) {
        if (b == at) CHECK(sw.try_load(h2.data(), (int)h2.size()), "load");
        if (sw.busy()) ++busy_blocks;
        sw.process(&x[b * B], &y[b * B]);
    }
    auto r1 = direct_conv(x, h1), r2 = direct_conv(x, h2);
    double e = 0, pk = 0;
    for (int n = 0; n < blocks * B; ++n) {
        const int blk = n / B;
        double ref = r1[n];
        if (blk >= at + fade) ref = r2[n];
        else if (blk >= at) {
            const double g = (double)((blk - at) * B + n % B + 1) / (fade * B);
            ref = std::cos(M_PI / 2 * g) * r1[n] + std::sin(M_PI / 2 * g) * r2[n];
        }
        e = std::fmax(e, std::fabs(y[n] - ref));
        pk = std::fmax(pk, std::fabs(ref));
    }
    std::printf("  equal-power over %d blocks: busy %d blocks, max rel err vs cos/sin %.2e\n", fade,
                busy_blocks, e / pk);
    CHECK(busy_blocks == fade && e / pk < 2e-5, "equal-power fade");
}

static void test_live_rate() {
    std::printf("LiveIr: playback rate resamples the snapshot; force() snapshots at once\n");
    const int B = 64, W = 1000;
    Mem m(16 << 20);
    IrSwitcher sw;
    sw.init(m.arena, B, (W + B - 1) / B, 1);
    LiveIr live;
    live.init(m.arena, W);
    std::vector<float> z(B, 0.0f), o(B);
    float t = 0.0f;
    for (int i = 0; i < 3000; ++i) live.push1(0.001f * t++);  // a ramp: interpolation is exact
    const float newest = 0.001f * (t - 1.0f);
    LiveIrParams lp;
    lp.window = 200;
    lp.update = 1000000;
    lp.edge = 0;
    lp.gate_rms = 0.0f;
    lp.normalize = false;
    const float rates[3] = {2.0f, 0.5f, 4.0f};
    const int wins[3] = {200, 200, 1000};
    const int expect_len[3] = {200, 200, 250};  // 1000 * 4 > max window: shortened
    double err = 0.0;
    bool lens = true, forced = true;
    for (int k = 0; k < 3; ++k) {
        lp.rate = rates[k];
        lp.window = wins[k];
        if (k > 0) {
            // The update period has not passed: only force() takes a new one.
            forced = forced && live.poll(sw, lp) == LiveIr::kWaiting;
            live.force();
        }
        const int r = live.poll(sw, lp);
        forced = forced && r == LiveIr::kLoaded;
        while (sw.busy()) sw.process(z.data(), o.data());
        const int L = live.last_len();
        lens = lens && L == expect_len[k];
        for (int i = 0; i < L; ++i) {
            const double want = newest - 0.001 * (L - 1 - i) * rates[k];
            err = std::max(err, std::fabs(live.last_ir()[i] - want));
        }
    }
    std::printf("  rates 2, 0.5, 4: max err %.2e, lengths ok %d, force ok %d\n", err, (int)lens, (int)forced);
    CHECK(err < 1e-5 && lens && forced, "live rate / force");
}

static void test_live_ir() {
    std::printf("LiveIr: snapshots of a second signal become the response, at most once per update\n");
    const int B = 64, W = 1000, P = (W + B - 1) / B;
    Mem m(16 << 20);
    IrSwitcher sw;
    sw.init(m.arena, B, P, 4);
    LiveIr live;
    CHECK(live.init(m.arena, W), "init");
    LiveIrParams lp;
    lp.window = W;
    lp.update = 3000;
    lp.edge = 50;
    lp.gate_rms = 1e-3f;
    // Second signal: noise, pushed in odd-sized chunks; long enough to wrap the ring.
    auto s = noise(20000, 51);
    for (auto& v : s) v *= 0.3f;
    int loads = 0, pos = 0;
    std::vector<float> zb(B, 0.0f), ob(B);
    unsigned pushed = 0;
    while (pos < (int)s.size()) {
        const int n = std::min(77, (int)s.size() - pos);
        live.push(&s[pos], n);
        pos += n;
        pushed += n;
        const int r = live.poll(sw, lp);
        if (r == LiveIr::kLoaded) ++loads;
        sw.process(zb.data(), ob.data());  // let fades finish
    }
    // 20000 samples with update 3000: about one load per 3000 (+ rounding to chunks).
    std::printf("  %d loads for %u samples (update every %d)\n", loads, pushed, lp.update);
    CHECK(loads >= 6 && loads <= 7, "update rate");
    // The last snapshot is the last W samples, edges shaped, unit energy.
    while (sw.busy()) sw.process(zb.data(), ob.data());
    live.push(&s[0], 3000);  // 3000 new samples: s[0..3000)
    CHECK(live.poll(sw, lp) == LiveIr::kLoaded, "load after update");
    std::vector<double> ref(W);
    double e = 0;
    for (int i = 0; i < W; ++i) {
        double g = 1.0;
        if (i < lp.edge) g = 0.5 - 0.5 * std::cos(M_PI * (i + 0.5) / lp.edge);
        if (W - 1 - i < lp.edge) g = 0.5 - 0.5 * std::cos(M_PI * (W - 1 - i + 0.5) / lp.edge);
        ref[i] = s[3000 - W + i] * g;
        e += ref[i] * ref[i];
    }
    double err = 0;
    for (int i = 0; i < W; ++i) err = std::fmax(err, std::fabs(live.last_ir()[i] - ref[i] / std::sqrt(e)));
    std::printf("  snapshot vs last %d samples (shaped, unit energy): max err %.2e\n", W, err);
    CHECK(live.last_len() == W && err < 1e-6, "snapshot content");
    // After the fade, the output is exactly the convolution with that snapshot.
    while (sw.busy()) sw.process(zb.data(), ob.data());
    sw.reset_state();
    auto x = noise(B * 40, 52);
    std::vector<float> y(x.size());
    for (int b = 0; b < 40; ++b) sw.process(&x[b * B], &y[b * B]);
    std::vector<float> h(live.last_ir(), live.last_ir() + W);
    auto r = direct_conv(x, h);
    double ce = 0, pk = 0;
    for (size_t n = 0; n < y.size(); ++n) {
        ce = std::fmax(ce, std::fabs(y[n] - r[n]));
        pk = std::fmax(pk, std::fabs(r[n]));
    }
    std::printf("  convolution with the live snapshot: rel err %.2e\n", ce / pk);
    CHECK(ce / pk < 1e-5, "live convolution");
    // Silence: hold keeps the last response; mute loads an empty one once.
    std::vector<float> quiet(3000, 0.0f);
    live.push(quiet.data(), 3000);
    CHECK(live.poll(sw, lp) == LiveIr::kSilentHold && !sw.busy(), "hold on silence");
    lp.mute_on_silence = true;
    live.push(quiet.data(), 3000);
    CHECK(live.poll(sw, lp) == LiveIr::kSilentMuted && sw.busy(), "mute on silence");
    while (sw.busy()) sw.process(zb.data(), ob.data());
    sw.process(x.data(), y.data());
    double mx = 0;
    for (int i = 0; i < B; ++i) mx = std::fmax(mx, std::fabs(y[i]));
    live.push(quiet.data(), 3000);
    CHECK(live.poll(sw, lp) == LiveIr::kSilentMuted && !sw.busy() && mx == 0.0, "muted output silent");
    // Busy switcher: poll waits and retries without losing the update.
    live.push(&s[0], 3000);
    sw.try_load(h.data(), W);
    CHECK(live.poll(sw, lp) == LiveIr::kBusy, "busy");
    while (sw.busy()) sw.process(zb.data(), ob.data());
    CHECK(live.poll(sw, lp) == LiveIr::kLoaded, "retry after busy");
    std::printf("  silence hold / mute and busy retry ok\n");
}

static void test_raster() {
    std::printf("Raster mapping: one painted point is one echo at the predicted sample\n");
    const int nx = 256, ny = 256;
    Mem m(8 << 20);
    KGrid g;
    g.nx = nx; g.ny = ny;
    g.re = m.arena.alloc<float>(nx * ny);
    g.im = m.arena.alloc<float>(nx * ny);
    std::vector<int> order(ny);
    std::vector<float> h(nx * ny);
    ShapeParams s;
    s.normalize = false;
    const int kx = 37, ky = 200;
    g.r(kx, ky) = 1.0f;
    int len = raster_ir(g, LineOrder::Linear, s, h.data(), (int)h.size(), order.data());
    int at = -1;
    for (int n = 0; n < len; ++n) if (h[n] != 0.0f) at = n;
    std::printf("  linear:  point (kx=%d, ky=%d) -> sample %d (expected %d)\n", kx, ky, at,
                ky * nx + kx);
    CHECK(at == ky * nx + kx, "linear position");
    len = raster_ir(g, LineOrder::Centric, s, h.data(), (int)h.size(), order.data());
    line_order(LineOrder::Centric, ny, order.data());
    int row = -1;
    for (int mm = 0; mm < ny; ++mm) if (order[mm] == ky) row = mm;
    for (int n = 0; n < len; ++n) if (h[n] != 0.0f) at = n;
    std::printf("  centric: -> sample %d (expected %d)\n", at, row * nx + kx);
    CHECK(at == row * nx + kx, "centric position");
}

static void test_cell_spacing() {
    std::printf("Cell spacing: one cell lands at n * Delta; spacing 1 equals the plain raster\n");
    const int nx = 256, ny = 256;
    Mem m(16 << 20);
    KGrid g;
    g.nx = nx; g.ny = ny;
    g.re = m.arena.alloc<float>(nx * ny);
    g.im = m.arena.alloc<float>(nx * ny);
    std::vector<int> order(ny);
    std::vector<float> scratch(2 * nx * ny);
    const int cap = 1 << 19;
    std::vector<float> h1(cap + 1024), h2(cap + 1024);
    ShapeParams s;
    s.normalize = false;

    // (1) spacing 1, native layout == raster_ir, on dense random data.
    auto rnd = noise(2 * nx * ny, 31);
    for (int i = 0; i < nx * ny; ++i) { g.re[i] = rnd[i]; g.im[i] = rnd[nx * ny + i]; }
    for (LineOrder o : {LineOrder::Linear, LineOrder::Centric}) {
        ShapeParams sh;  // normalised, with decay and pre-delay, as the app uses it
        sh.decay_s = 0.3f; sh.predelay_s = 0.01f;
        CellLayout lay;
        int n1 = raster_ir(g, o, sh, h1.data(), 70000, order.data());
        int n2 = raster_ir_spaced(g, o, lay, sh, h2.data(), 70000, scratch.data(), order.data());
        bool same = n1 == n2;
        for (int i = 0; same && i < n1; ++i) same = h1[i] == h2[i];
        std::printf("  %s: spacing 1 vs raster: lengths %d/%d, identical %d\n",
                    o == LineOrder::Linear ? "linear " : "centric", n1, n2, (int)same);
        CHECK(same, "spacing 1 == raster");
    }

    // (2) single cells, several spacings, layouts and orders.
    for (int i = 0; i < nx * ny; ++i) g.re[i] = g.im[i] = 0.0f;
    struct C { int cpr; float d; LineOrder o; int kx, ky; };
    const C cases[] = {{0, 1.0f, LineOrder::Linear, 37, 200},   {0, 7.0f, LineOrder::Linear, 37, 9},
                       {0, 2.5f, LineOrder::Centric, 3, 140},   {16, 6000.0f, LineOrder::Linear, 5 * 16, 3 * 16},
                       {16, 8000.0f, LineOrder::Centric, 15 * 16, 9 * 16}, {64, 1234.5f, LineOrder::Linear, 4 * 7, 4 * 2},
                       {32, 4800.0f, LineOrder::Linear, 8 * 31, 8 * 31}};
    for (const C& c : cases) {
        CellLayout lay;
        lay.cells_per_row = c.cpr;
        lay.samples_per_cell = c.d;
        const int bx = c.cpr ? nx / c.cpr : 1, by = c.cpr ? ny / c.cpr : 1;
        // Fill the whole block of the coarse cell with 1 (its mean is 1).
        for (int y = c.ky; y < c.ky + by; ++y)
            for (int x = c.kx; x < c.kx + bx; ++x) g.r(x, y) = 1.0f;
        const int n = cell_index(g, c.o, lay, c.kx, c.ky, order.data());
        int cx, cy;
        cell_coords(g, c.o, lay, n, &cx, &cy, order.data());
        // Expected index straight from the definition n = C row(ky) + kx.
        const int cols = c.cpr ? c.cpr : nx, rows = c.cpr ? c.cpr : ny;
        std::vector<int> ord(rows);
        line_order(c.o, rows, ord.data());
        int row = 0;
        for (int k = 0; k < rows; ++k) if (ord[k] == c.ky / by) row = k;
        const int n_exp = row * cols + c.kx / bx;
        long full = 0;
        const int len = raster_ir_spaced(g, c.o, lay, s, h1.data(), cap, scratch.data(), order.data(), &full);
        int at = -1, nz = 0;
        for (int t = 0; t < len; ++t) if (h1[t] != 0.0f) { at = t; ++nz; }
        const long t_exp = (long)std::floor((double)n_exp * c.d + 0.5);
        std::printf("  C=%3d  Delta=%7.1f  cell (%3d,%3d) -> n=%5d, sample %7d (expected %7ld), "
                    "value %.3f, canvas %.2f s\n", cols, c.d, c.kx, c.ky, n, at, t_exp,
                    at >= 0 ? h1[at] : 0.0f, full / 48000.0);
        CHECK(n == n_exp && cx == c.kx && cy == c.ky, "cell index / coords");
        if (t_exp < cap) CHECK(at == t_exp && nz == 1 && std::fabs(h1[at] - 1.0f) < 1e-6f, "position");
        else CHECK(at == -1 && len == cap, "beyond the cap is cut");
        for (int y = c.ky; y < c.ky + by; ++y)
            for (int x = c.kx; x < c.kx + bx; ++x) g.r(x, y) = 0.0f;
    }

    // (3) tempo: 1/16 at 120 BPM = 6000 samples at 48 kHz, 1/8 triplet = 8000.
    const float q = note_samples(48000.0f, 120.0f, 16, false), t8 = note_samples(48000.0f, 120.0f, 8, true);
    std::printf("  1/16 @ 120 BPM = %.1f samples, 1/8T = %.1f samples\n", q, t8);
    CHECK(std::fabs(q - 6000.0f) < 1e-3f && std::fabs(t8 - 8000.0f) < 1e-3f, "note lengths");

    // (4) sonified: spacing up to the stretch is unchanged; a wide spacing puts
    //     a grain (carrier 0: the kernel itself, peak 1) centred on n * Delta.
    SonifyParams sp;
    sp.gamma = 1.0f; sp.stretch = 4; sp.carrier_hz = 0.0f; sp.order = LineOrder::Linear;
    for (int i = 0; i < nx * ny; ++i) g.re[i] = rnd[i], g.im[i] = rnd[nx * ny + i];
    CellLayout lay;
    lay.samples_per_cell = 3.0f;
    int a = sonified_ir(g, sp, s, h1.data(), cap, scratch.data(), order.data());
    int b = sonified_ir_spaced(g, sp, lay, s, h2.data(), cap, scratch.data(), order.data());
    bool same = a == b;
    for (int i = 0; same && i < a; ++i) same = h1[i] == h2[i];
    CHECK(same, "sonified spacing <= stretch unchanged");
    for (int i = 0; i < nx * ny; ++i) g.re[i] = g.im[i] = 0.0f;
    lay.cells_per_row = 16;
    lay.samples_per_cell = 3000.0f;
    for (int y = 16; y < 32; ++y) for (int x = 32; x < 48; ++x) g.r(x, y) = 1.0f;  // cell n = 16 + 2
    int len = sonified_ir_spaced(g, sp, lay, s, h1.data(), cap, scratch.data(), order.data());
    int pk = 0;
    for (int t = 0; t < len; ++t) if (std::fabs(h1[t]) > std::fabs(h1[pk])) pk = t;
    std::printf("  sonified grain peak at %d (expected %d), value %.4f\n", pk, 18 * 3000, h1[pk]);
    CHECK(pk == 18 * 3000 && std::fabs(h1[pk] - 1.0f) < 1e-5f, "sonified grain position");
}

static void test_phantom() {
    std::printf("Shepp-Logan k-space -> image (written to phantom.pgm)\n");
    const int n = 256;
    Mem m(16 << 20);
    KGrid g;
    g.nx = n; g.ny = n;
    g.re = m.arena.alloc<float>(n * n);
    g.im = m.arena.alloc<float>(n * n);
    shepp_logan_kspace(g, m.arena);
    KspaceImage img;
    CHECK(img.init(m.arena, n, n), "image init");
    std::vector<float> mag(n * n);
    img.reconstruct(g, mag.data());
    // Outer skull ring (intensity 1.0) and brain interior (1.0 - 0.8 = 0.2).
    const float centre = mag[(n / 2) * n + n / 2];
    float mx = 0;
    for (float v : mag) mx = std::fmax(mx, v);
    std::printf("  max %.3f   brain interior %.3f (expected ~0.2)\n", mx, centre);
    CHECK(centre > 0.12f && centre < 0.3f, "phantom interior");
    FILE* f = std::fopen("phantom.pgm", "wb");
    if (f) {
        std::fprintf(f, "P5 %d %d 255\n", n, n);
        for (float v : mag) std::fputc((int)std::fmin(255.0f, 255.0f * v / mx), f);
        std::fclose(f);
    }
}

static void test_additive() {
    std::printf("Additive (spectrogram) mapping: one horizontal stroke rings at its row's pitch\n");
    const int nx = 256, ny = 256;
    Mem m(8 << 20);
    KGrid g;
    g.nx = nx; g.ny = ny;
    g.re = m.arena.alloc<float>(nx * ny);
    g.im = m.arena.alloc<float>(nx * ny);
    const int ky = 128;
    for (int kx = 0; kx < nx; ++kx) g.r(kx, ky) = 1.0f;
    AdditiveParams a;  // 55 Hz .. 7040 Hz over 256 rows
    ShapeParams s;
    s.fs = 48000.0f;
    std::vector<float> h(48000);
    int len = additive_ir(g, a, s, h.data(), (int)h.size());
    const double t = (double)(ny - 1 - ky) / (ny - 1);
    const double fexp = a.f_min * std::pow(a.f_max / a.f_min, t);
    // Zero-crossing frequency estimate over the middle of the response.
    int zc = 0;
    for (int n = 1000; n < len - 1000; ++n) if ((h[n - 1] < 0) != (h[n] < 0)) ++zc;
    const double fest = zc / 2.0 / ((len - 2000) / s.fs);
    std::printf("  row %d -> %.1f Hz measured, %.1f Hz expected\n", ky, fest, fexp);
    CHECK(std::fabs(fest - fexp) / fexp < 0.01, "additive pitch");
}

static void test_sonified() {
    std::printf("Sonified mapping: reduces to raster; stretch and carrier match analytic signals\n");
    const int nx = 64, ny = 64, L = nx * ny;
    Mem m(16 << 20);
    KGrid g;
    g.nx = nx; g.ny = ny;
    g.re = m.arena.alloc<float>(L);
    g.im = m.arena.alloc<float>(L);
    std::vector<int> order(ny);
    std::vector<float> scratch(sonified_scratch_floats(g));
    std::vector<float> h1(L * 8), h2(L * 8);
    ShapeParams sh;
    sh.fs = 48000.0f;

    // (1) gamma = 1, stretch = 1, carrier = 0 is exactly the raster mapping.
    auto rnd = noise(2 * L, 21);
    for (int i = 0; i < L; ++i) { g.re[i] = rnd[i]; g.im[i] = rnd[L + i]; }
    SonifyParams p;
    p.gamma = 1.0f; p.stretch = 1; p.carrier_hz = 0.0f; p.order = LineOrder::Centric;
    int n1 = sonified_ir(g, p, sh, h1.data(), (int)h1.size(), scratch.data(), order.data());
    int n2 = raster_ir(g, LineOrder::Centric, sh, h2.data(), (int)h2.size(), order.data());
    double e1 = 0;
    for (int i = 0; i < n1; ++i) e1 = std::fmax(e1, std::fabs(h1[i] - h2[i]));
    std::printf("  vs raster: lengths %d/%d, max diff %.2e\n", n1, n2, e1);
    CHECK(n1 == n2 && e1 < 1e-6, "sonified == raster");

    // (2) stretch: a slow complex tone s[n] = e^{j 2 pi f0 n} upsampled by 4
    //     must equal cos(2 pi f0 j / 4) (real part, carrier 0), away from edges.
    const double f0 = 0.013;
    for (int n = 0; n < L; ++n) {
        g.re[n % nx + (n / nx) * nx] = (float)std::cos(2 * M_PI * f0 * n);
        g.im[n % nx + (n / nx) * nx] = (float)std::sin(2 * M_PI * f0 * n);
    }
    ShapeParams raw = sh;
    raw.normalize = false;
    p.order = LineOrder::Linear; p.stretch = 4; p.gamma = 1.0f; p.carrier_hz = 0.0f;
    int n3 = sonified_ir(g, p, raw, h1.data(), (int)h1.size(), scratch.data(), order.data());
    double e2 = 0;
    for (int j = 200; j < n3 - 200; ++j)
        e2 = std::fmax(e2, std::fabs(h1[j] - std::cos(2 * M_PI * f0 * j / 4.0)));
    std::printf("  stretch x4: length %d (expected %d), max err vs analytic %.2e\n", n3, 4 * L, e2);
    CHECK(n3 == 4 * L && e2 < 2e-3, "stretch");

    // (3) carrier: constant s = 1 on a 1 kHz carrier is cos(2 pi 1000 n / fs).
    for (int i = 0; i < L; ++i) { g.re[i] = 1.0f; g.im[i] = 0.0f; }
    p.stretch = 1; p.carrier_hz = 1000.0f;
    int n4 = sonified_ir(g, p, raw, h1.data(), (int)h1.size(), scratch.data(), order.data());
    double e3 = 0;
    for (int j = 0; j < n4; ++j)
        e3 = std::fmax(e3, std::fabs(h1[j] - std::cos(2 * M_PI * 1000.0 * j / 48000.0)));
    std::printf("  carrier 1 kHz: max err vs analytic %.2e\n", e3);
    CHECK(e3 < 1e-5, "carrier");

    // (4) compander: gamma 0.35 maps the max to 1 and a sample at 1/275 of
    //     the max to (1/275)^0.35 = e^{-0.35 ln 275} = 0.140.
    for (int i = 0; i < L; ++i) { g.re[i] = 0.0f; g.im[i] = 0.0f; }
    g.re[0] = 275.0f;
    g.re[1] = 1.0f;
    p.gamma = 0.35f; p.carrier_hz = 0.0f;
    sonified_ir(g, p, raw, h1.data(), (int)h1.size(), scratch.data(), order.data());
    std::printf("  compander: %.4f, %.4f (expected 1, %.4f)\n", h1[0], h1[1],
                std::pow(1.0 / 275.0, 0.35));
    CHECK(std::fabs(h1[0] - 1.0f) < 1e-5 && std::fabs(h1[1] - std::pow(1.0 / 275.0, 0.35)) < 1e-5,
          "compander");
}

// ---------------------------------------------------------------- ZlConvolver
// Runs x through z in irregular chunks (like host buffers), loading h2 just
// before the block `switch_at` starts (if h2 is given).
static std::vector<float> zl_run(ZlConvolver& z, const std::vector<float>& x, unsigned seed,
                                 const std::vector<float>* h2 = nullptr, long switch_at = -1,
                                 bool paced = false) {
    std::vector<float> y(x.size());
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> d(1, 300);
    const int B = z.block_size();
    size_t i = 0;
    bool loaded = false;
    while (i < x.size()) {
        int n = d(rng);
        if (h2 && !loaded) {
            // Stop at the block boundary where the switch happens.
            const size_t at = (size_t)switch_at * B;
            if (i == at) {
                CHECK(z.try_load(h2->data(), (int)h2->size()), "load h2");
                loaded = true;
            } else if (i + n > at) {
                n = (int)(at - i);
            }
        }
        if (i + n > x.size()) n = (int)(x.size() - i);
        z.process(&x[i], &y[i], n);
        i += n;
        // Like a real audio thread, leave time between callbacks, so a helper
        // thread gets to run even on a busy machine with few cores.
        if (paced) std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    return y;
}

static void zl_settle(ZlConvolver& z, const std::vector<float>& h) {
    CHECK(z.try_load(h.data(), (int)h.size()), "load");
    std::vector<float> zero(z.block_size(), 0.0f), o(z.block_size());
    int guard = 0;
    while (z.busy() && guard++ < 100000) z.process(zero.data(), o.data(), z.block_size());
    CHECK(!z.busy(), "settles");
    z.reset_state();
}

static std::vector<float> decaying(int n, unsigned seed, float tau) {
    auto h = noise(n, seed);
    for (int i = 0; i < n; ++i) h[i] *= std::exp(-(float)i / tau);
    return h;
}

static void test_zl_plan() {
    std::printf("ZlConvolver layout and memory\n");
    const ZlConvolver::Plan p = ZlConvolver::plan(128, 1 << 19);
    std::printf("  B=128, 524288 taps: head %d, sync to %d (%d partitions)", p.head, p.sync_end, p.sync_P);
    for (int k = 0; k < p.n_async; ++k)
        std::printf(", L=%d [%d, %d) %d partitions", p.L[k], p.offset[k], p.end[k], p.P[k]);
    std::printf("\n");
    CHECK(p.head == 128 && p.sync_end == 2048 && p.n_async == 2 && p.L[0] == 1024 && p.offset[0] == 2048 &&
          p.end[0] == 16384 && p.L[1] == 8192 && p.offset[1] == 16384 && p.end[1] == (1 << 19) && p.P[1] == 62,
          "plan");
    for (int len : {100, 128, 1000, 2048, 20000, 1 << 19}) {
        const std::size_t need = ZlConvolver::bytes_needed(128, len);
        Mem m(need);
        ZlConvolver z;
        const bool ok = z.init(m.arena, 128, len, 4);
        CHECK(ok && m.arena.used() <= need, "bytes_needed len %d (%zu used of %zu)", len, m.arena.used(), need);
    }
}

static void test_zl_exact() {
    std::printf("ZlConvolver: zero latency, exact vs direct convolution, irregular buffers\n");
    for (int B : {64, 128}) {
        const int hlen = 20000;
        Mem m(ZlConvolver::bytes_needed(B, hlen));
        ZlConvolver z;
        CHECK(z.init(m.arena, B, hlen, 4), "init");
        auto h = decaying(hlen, 21, 6000.0f);
        zl_settle(z, h);
        // Impulse: out = h from sample 0.
        std::vector<float> imp(hlen + 500, 0.0f);
        imp[0] = 1.0f;
        auto yi = zl_run(z, imp, 3);
        double ie = 0;
        for (int i = 0; i < hlen; ++i) ie = std::fmax(ie, std::fabs(yi[i] - h[i]));
        for (int i = hlen; i < (int)imp.size(); ++i) ie = std::fmax(ie, std::fabs(yi[i]));
        z.reset_state();
        auto x = noise(40000, 22);
        auto y = zl_run(z, x, 4);
        auto r = direct_conv(x, h);
        double e = 0, pk = 0;
        for (size_t i = 0; i < x.size(); ++i) {
            e = std::fmax(e, std::fabs(y[i] - r[i]));
            pk = std::fmax(pk, std::fabs(r[i]));
        }
        std::printf("  B=%d: impulse out[0] %.6f (h[0] %.6f), max err vs h %.2e; noise rel err %.2e; %d async stages\n",
                    B, yi[0], h[0], ie, e / pk, z.layout().n_async);
        CHECK(ie < 1e-5 && e / pk < 1e-5, "zero latency exact B=%d", B);
    }
}

// Exact reference for a switch: every stage crossfades linearly, starting
// at the block the class's rule gives (see zl_convolver.h).
static void test_zl_switch(bool with_helper) {
    std::printf("ZlConvolver switch, staged crossfade vs exact reference%s\n", with_helper ? ", helper thread" : "");
    const int B = 64, hlen = 20000, fade = 6;
    Mem m(ZlConvolver::bytes_needed(B, hlen));
    ZlConvolver z;
    CHECK(z.init(m.arena, B, hlen, fade), "init");
    auto h1 = decaying(hlen, 31, 5000.0f), h2 = decaying(hlen - 3000, 32, 3000.0f);
    zl_settle(z, h1);
    std::atomic<bool> quit{false};
    std::thread helper;
    if (with_helper)
        helper = std::thread([&] {
            while (!quit.load()) {
                if (z.help(4) == 0) std::this_thread::yield();
            }
        });
    const long t = 211;  // switch before block t
    auto x = noise(40000, 33);
    auto y = zl_run(z, x, 5, &h2, t, with_helper);
    if (with_helper) {
        quit = true;
        helper.join();
    }
    const ZlConvolver::Plan p = z.layout();
    // Stage tap ranges: 0 = head + sync, then each async stage.
    std::vector<int> lo{0}, hi{p.sync_end}, R{1};
    for (int k = 0; k < p.n_async; ++k) {
        lo.push_back(p.offset[k]);
        hi.push_back(p.end[k]);
        R.push_back(p.L[k] / B);
    }
    double e = 0, pk = 0;
    std::vector<double> yr(x.size(), 0.0);
    for (size_t k = 0; k < lo.size(); ++k) {
        auto part = [&](const std::vector<float>& h) {
            std::vector<float> s(hi[k] - lo[k], 0.0f);
            for (int i = lo[k]; i < hi[k] && i < (int)h.size(); ++i) s[i - lo[k]] = h[i];
            std::vector<float> d(lo[k] + s.size(), 0.0f);
            for (size_t i = 0; i < s.size(); ++i) d[lo[k] + i] = s[i];
            return direct_conv(x, d);
        };
        auto r1 = part(h1), r2 = part(h2);
        bool new_empty = (int)h2.size() <= lo[k];
        long fs = t + 1;
        if (k > 0 && !new_empty)
            while (!(fs < 2L * R[k] || (fs / R[k] - 1) * R[k] - 1 >= t)) ++fs;
        for (size_t n = 0; n < x.size(); ++n) {
            const long c = (long)n / B;
            double g = c < fs ? 0.0 : std::fmin(1.0, (double)((c - fs) * B + (long)(n % B) + 1) / (fade * B));
            yr[n] += (1 - g) * r1[n] + g * r2[n];
        }
        std::printf("  stage %zu taps [%d, %d): crossfade starts %ld blocks after the load\n", k, lo[k], hi[k],
                    fs - t);
    }
    for (size_t n = 0; n < x.size(); ++n) {
        e = std::fmax(e, std::fabs(y[n] - yr[n]));
        pk = std::fmax(pk, std::fabs(yr[n]));
    }
    std::printf("  rel err %.2e, idle again %d, units by audio %ld / helper %ld\n", e / pk, (int)!z.busy(),
                z.units_audio(), z.units_helped());
    CHECK(e / pk < 1e-5 && !z.busy(), "staged switch");
    if (with_helper) CHECK(z.units_helped() > 0, "helper ran units");
}

static void test_zl_equal_power() {
    std::printf("ZlConvolver: equal-power fade (short responses: head + sync only)\n");
    const int B = 32, fade = 5;
    Mem m(ZlConvolver::bytes_needed(B, 400));
    ZlConvolver z;
    CHECK(z.init(m.arena, B, 400, fade), "init");
    auto h1 = noise(300, 41), h2 = noise(400, 42);
    zl_settle(z, h1);
    z.set_fade(fade, FadeShape::EqualPower);
    const long t = 40;
    auto x = noise(3000, 43);
    auto y = zl_run(z, x, 6, &h2, t);
    auto r1 = direct_conv(x, h1), r2 = direct_conv(x, h2);
    double e = 0, pk = 0;
    for (size_t n = 0; n < x.size(); ++n) {
        const long c = (long)n / B;
        const double g = c <= t ? 0.0 : std::fmin(1.0, (double)((c - t - 1) * B + (long)(n % B) + 1) / (fade * B));
        const double ref = std::cos(M_PI / 2 * g) * r1[n] + std::sin(M_PI / 2 * g) * r2[n];
        e = std::fmax(e, std::fabs(y[n] - ref));
        pk = std::fmax(pk, std::fabs(ref));
    }
    std::printf("  rel err %.2e (sine table interpolation)\n", e / pk);
    CHECK(e / pk < 1e-4, "equal power");
}

static void test_zl_live() {
    std::printf("LiveIr drives ZlConvolver (IrTarget)\n");
    const int B = 64, W = 4800;
    Mem m(ZlConvolver::bytes_needed(B, W) + (1 << 20));
    ZlConvolver z;
    LiveIr live;
    CHECK(z.init(m.arena, B, W, 3) && live.init(m.arena, W), "init");
    auto s = noise(20000, 51);
    live.push(s.data(), (int)s.size());
    LiveIrParams lp;
    lp.window = W;
    lp.update = 1000;
    lp.edge = 0;
    lp.normalize = false;
    CHECK(live.poll(z, lp) == LiveIr::kLoaded, "loaded");
    std::vector<float> zero(B, 0.0f), o(B);
    while (z.busy()) z.process(zero.data(), o.data(), B);
    z.reset_state();
    std::vector<float> imp(W, 0.0f);
    imp[0] = 1.0f;
    auto y = zl_run(z, imp, 7);
    double e = 0;
    for (int i = 0; i < W; ++i) e = std::fmax(e, std::fabs(y[i] - s[20000 - W + i]));
    std::printf("  impulse response = last window of the second sound, max err %.2e\n", e);
    CHECK(e < 1e-5, "live snapshot through ZlConvolver");
}

// Writer, audio and helper threads at once (run under ThreadSanitizer too).
// Window loads (snapshots by reference, spectra reused from the previous
// snapshot) against the copy path, on the same input: same output.
static void test_instant_window_loads() {
    std::printf("InstantLive window loads (spectra reused) vs full loads: same output\n");
    for (int W : {2400, 24000}) {
        const int B = 32;
        Mem ma(InstantLive::bytes_needed(B, W) + (4 << 20)), mb(InstantLive::bytes_needed(B, W) + (4 << 20));
        LiveIr la, lb;
        InstantLive ia, ib;
        CHECK(la.init(ma.arena, W) && lb.init(mb.arena, W) && ia.init(ma.arena, B, W) && ib.init(mb.arena, B, W), "init");
        lb.set_window_loads(false);
        LiveIrParams lp;
        lp.window = W;
        lp.edge = 240;
        lp.gate_rms = 1e-6f;
        ia.configure(lp, 2);
        ib.configure(lp, 2);
        double e = 0.0, pk = 0.0;
        long n_total = 0;
        auto run = [&](const std::vector<float>& x, const std::vector<float>& sc, int chunk, unsigned seed) {
            std::vector<float> ya(x.size()), yb(x.size());
            std::mt19937 rng(seed);
            std::uniform_int_distribution<int> d(1, 300);
            size_t i = 0;
            while (i < x.size()) {
                const int n = (int)std::min<size_t>(chunk > 0 ? (size_t)chunk : (size_t)d(rng), x.size() - i);
                ia.process(la, x.data() + i, sc.data() + i, ya.data() + i, n);
                ib.process(lb, x.data() + i, sc.data() + i, yb.data() + i, n);
                i += n;
            }
            for (size_t t = 0; t < x.size(); ++t) {
                e = std::fmax(e, std::fabs((double)ya[t] - yb[t]));
                pk = std::fmax(pk, std::fabs((double)yb[t]));
            }
            n_total += (long)x.size();
        };
        run(noise(30000, 11), noise(30000, 12), 64, 0);           // regular host buffers
        const long reused = ia.convolver().partitions_reused(), fresh = ia.convolver().partitions_transformed();
        run(noise(20000, 13), noise(20000, 14), 0, 5);            // irregular: misaligned windows fall back
        lp.window = W / 2 + 37;                                   // new window and edge lengths
        lp.edge = 100;
        ia.configure(lp, 2);
        ib.configure(lp, 2);
        run(noise(20000, 15), noise(20000, 16), 128, 0);
        lp.mute_on_silence = true;                                // silence, mute, then sound again
        ia.configure(lp, 4);
        ib.configure(lp, 4);
        std::vector<float> sc = noise(30000, 18);
        for (int t = 8000; t < 18000; ++t) sc[t] = 0.0f;
        run(noise(30000, 17), sc, 64, 0);
        ia.set_freeze(true);                                      // frozen while the ring wraps
        ib.set_freeze(true);
        run(noise(4 * W + 5000, 19), noise(4 * W + 5000, 20), 64, 0);
        bool same_ir = la.last_len() == lb.last_len();
        double eir = 0.0;
        for (int t = 0; same_ir && t < la.last_len(); ++t) eir = std::fmax(eir, std::fabs((double)la.last_ir()[t] - lb.last_ir()[t]));
        std::vector<float> cp(la.last_len());
        la.copy_last(cp.data(), (int)cp.size());
        for (int t = 0; t < la.last_len(); ++t) eir = std::fmax(eir, std::fabs((double)cp[t] - lb.last_ir()[t]));
        std::printf("  W=%5d: %ld window loads; regular buffers: %ld partitions reused, %ld transformed; "
                    "max output diff %.2e (rel %.2e) over %ld samples; frozen snapshot diff %.2e\n",
                    W, la.window_loads(), reused, fresh, e, e / pk, n_total, eir);
        CHECK(la.window_loads() > 0 && lb.window_loads() == 0, "window loads used W=%d", W);
        CHECK(W < 10000 || reused > 10 * fresh, "spectra reused W=%d", W);
        CHECK(e / pk < 2e-6 && same_ir && eir < 1e-6, "window loads exact W=%d", W);
    }
}

// Spectral kernels: this CPU's (AVX2 + FMA when available) against the
// portable ones, every tile shape and remainder, ring wrap, bin ranges.
static void test_spectral_kernels() {
    const MacKernels& best = mac_kernels();
    const MacKernels& port = mac_kernels_portable();
    std::printf("Spectral kernels: %s vs %s\n", best.name, port.name);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    double worst = 0.0;
    int cases = 0;
    for (int K : {1, 2, 3, 7, 8, 9, 15, 16, 17, 23, 24, 25, 33, 39, 40, 41, 47, 65, 129, 257, 513}) {
        const int slots = 37, P = 30;
        std::vector<float> xr(slots * K), xi(slots * K), h[4];
        for (auto& v : xr) v = u(rng);
        for (auto& v : xi) v = u(rng);
        for (auto& b : h) {
            b.resize(P * K);
            for (auto& v : b) v = u(rng);
        }
        for (int t = 0; t < 4; ++t) {
            const int head = (int)(rng() % slots), p0 = (int)(rng() % 5), p1 = P - (int)(rng() % 5);
            const int k0 = t < 2 ? 0 : (int)(rng() % K), k1 = t < 2 ? K : k0 + (int)(rng() % (K - k0 + 1));
            const MacRing x{xr.data(), xi.data(), head, slots, K};
            std::vector<float> a[8];
            for (auto& v : a) {
                v.resize(K);
                for (auto& s : v) s = u(rng);
            }
            for (int j = 4; j < 8; ++j) a[j] = a[j - 4];
            // best: mac2 for banks 0/1; portable: mac1 twice.
            best.mac2(x, p0, p1, k0, k1, h[0].data(), h[1].data(), a[0].data(), a[1].data(), h[2].data(), h[3].data(),
                      a[2].data(), a[3].data());
            port.mac1(x, p0, p1, k0, k1, h[0].data(), h[1].data(), a[4].data(), a[5].data());
            port.mac1(x, p0, p1, k0, k1, h[2].data(), h[3].data(), a[6].data(), a[7].data());
            // best mac1 vs portable mac1
            std::vector<float> b1r(K), b1i(K);
            for (int k = 0; k < K; ++k) {
                b1r[k] = 0.25f * k;
                b1i[k] = -0.5f * k;
            }
            std::vector<float> p1r(b1r), p1i(b1i);
            best.mac1(x, p0, p1, k0, k1, h[2].data(), h[3].data(), b1r.data(), b1i.data());
            port.mac1(x, p0, p1, k0, k1, h[2].data(), h[3].data(), p1r.data(), p1i.data());
            for (int k = 0; k < K; ++k) {
                const bool in = k >= k0 && k < k1;
                for (int j = 0; j < 4; ++j) {
                    const double d = std::fabs((double)a[j][k] - a[j + 4][k]) / std::fmax(1.0, std::fabs(a[j + 4][k]));
                    worst = std::fmax(worst, d);
                    if (!in) CHECK(a[j][k] == a[j + 4][k], "kernel touched bin %d outside [%d,%d) K=%d", k, k0, k1, K);
                }
                worst = std::fmax(worst, std::fabs((double)b1r[k] - p1r[k]) / std::fmax(1.0, std::fabs(p1r[k])));
                worst = std::fmax(worst, std::fabs((double)b1i[k] - p1i[k]) / std::fmax(1.0, std::fabs(p1i[k])));
                if (!in) CHECK(b1r[k] == p1r[k] && b1i[k] == p1i[k], "mac1 outside range K=%d", K);
            }
            ++cases;
        }
    }
    std::printf("  %d cases, max diff %.2e (relative to max(1, |value|); FMA rounding)\n", cases, worst);
    CHECK(worst < 1e-5, "spectral kernels agree");  // ~30 terms * float eps

    // Whole path: instant mode (fading all the time, both banks) with this
    // CPU's kernels against the portable ones.
    const int B = 32, W = 24000;
    Mem ma(InstantLive::bytes_needed(B, W) + (4 << 20)), mb(InstantLive::bytes_needed(B, W) + (4 << 20));
    LiveIr la, lb;
    InstantLive ia, ib;
    CHECK(la.init(ma.arena, W) && lb.init(mb.arena, W) && ia.init(ma.arena, B, W) && ib.init(mb.arena, B, W), "init");
    ib.convolver().use_portable_kernels(true);
    LiveIrParams lp;
    lp.window = W;
    lp.gate_rms = 1e-6f;
    ia.configure(lp, 2);
    ib.configure(lp, 2);
    auto x = noise(40000, 31), s = noise(40000, 32);
    std::vector<float> ya(x.size()), yb(x.size());
    for (size_t i = 0; i < x.size(); i += 64) {
        ia.process(la, x.data() + i, s.data() + i, ya.data() + i, 64);
        ib.process(lb, x.data() + i, s.data() + i, yb.data() + i, 64);
    }
    double e = 0, pk = 0;
    for (size_t t = 0; t < x.size(); ++t) {
        e = std::fmax(e, std::fabs((double)ya[t] - yb[t]));
        pk = std::fmax(pk, std::fabs((double)yb[t]));
    }
    std::printf("  instant mode, 0.5 s window, %ld snapshots: %s vs portable rel diff %.2e\n", ia.loads(), best.name, e / pk);
    CHECK(e / pk < 1e-5 && ia.loads() > 500, "kernels in instant mode");
}

static void test_zl_threads() {
    std::printf("ZlConvolver: writer + audio + helper threads, repeated switches\n");
    const int B = 64, hlen = 20000;
    Mem m(ZlConvolver::bytes_needed(B, hlen));
    ZlConvolver z;
    CHECK(z.init(m.arena, B, hlen, 2), "init");
    auto h1 = decaying(hlen, 61, 4000.0f), h2 = decaying(9000, 62, 2000.0f);
    std::atomic<bool> quit{false};
    std::atomic<int> loads{0};
    std::thread writer([&] {
        int k = 0;
        while (!quit.load()) {
            const auto& h = (k & 1) ? h2 : h1;
            if (z.try_load(h.data(), (int)h.size())) {
                ++k;
                loads.fetch_add(1);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
    });
    std::thread helper([&] {
        while (!quit.load())
            if (z.help(3) == 0) std::this_thread::yield();
    });
    // Until there were enough switches: a short sleep takes 1 to 16 ms on
    // Windows, so a fixed amount of audio can be over after the first one.
    const auto x = noise(B * 3000, 63);
    std::vector<float> y, part(37);
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < x.size() || (loads.load() < 15 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(20));
         i += 37) {
        float in[37];
        for (int j = 0; j < 37; ++j) in[j] = x[(i + j) % x.size()];
        z.process(in, part.data(), 37);
        y.insert(y.end(), part.begin(), part.end());
    }
    quit = true;
    writer.join();
    helper.join();
    double pk = 0;
    bool finite = true;
    for (float v : y) {
        finite = finite && std::isfinite(v);
        pk = std::fmax(pk, std::fabs(v));
    }
    std::printf("  %d switches in %zu samples, output finite %d, peak %.1f\n", loads.load(), y.size(), (int)finite, pk);
    CHECK(loads.load() >= 5 && finite && pk < 200.0, "threads");
}

static void test_denormals() {
    std::printf("ScopedFlushDenormals: denormals become zero inside the scope only\n");
    volatile float tiny = 1e-39f, one = 1.0f;
    const float before = tiny * one;
    float inside;
    {
        ScopedFlushDenormals f;
        inside = tiny * one;
    }
    const float after = tiny * one;
    std::printf("  1e-39 * 1: before %g, inside %g, after %g\n", before, inside, after);
    CHECK(before != 0.0f && inside == 0.0f && after != 0.0f, "flush to zero");
}

static void bench_zl() {
    std::printf("Benchmark: uniform (IrSwitcher, latency B-1) vs zero-latency non-uniform (ZlConvolver)\n");
    for (int hlen : {65536, 262144, 524288}) {
        auto h = noise(hlen, 5);
        double u_avg = 0, u_max = 0;
        {
            Mem m(64 << 20);
            IrSwitcher sw;
            sw.init(m.arena, 128, hlen / 128, 16);
            sw.try_load(h.data(), hlen);
            auto x = noise(128, 6);
            std::vector<float> y(128);
            const int iters = 1024;
            double tot = 0;
            for (int i = 0; i < iters; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                sw.process(x.data(), y.data());
                const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                tot += us;
                if (i > 64) u_max = std::fmax(u_max, us);
            }
            u_avg = tot / iters;
        }
        for (int B : {128, 64, 32}) {
            Mem m(ZlConvolver::bytes_needed(B, hlen));
            ZlConvolver z;
            z.init(m.arena, B, hlen, 16);
            zl_settle(z, h);
            auto x = noise(B, 6);
            std::vector<float> y(B);
            const int iters = std::max(1024, 3 * 8192 * 8 / B);
            double tot = 0, mx = 0;
            std::vector<double> all;
            for (int i = 0; i < iters; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                z.process(x.data(), y.data(), B);
                const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                tot += us;
                all.push_back(us);
                if (i > 64) mx = std::fmax(mx, us);
            }
            std::sort(all.begin(), all.end());
            const double budget = 1e6 * B / 48000.0, avg = tot / iters;
            if (B == 128)
                std::printf("  %6d taps: uniform B=128  avg %6.1f us, max %6.1f us per 128 samples (%4.1f%% of a core)\n",
                            hlen, u_avg, u_max, 100.0 * u_avg / 2666.7);
            std::printf("  %6d taps: zero-lat B=%-3d avg %6.1f us, 99.9%% %6.1f, max %6.1f us per %d samples (%4.1f%%)\n",
                        hlen, B, avg, all[(size_t)(all.size() * 0.999)], mx, B, 100.0 * avg / budget);
        }
    }
}

static void bench() {
    std::printf("Benchmark: cost per block (single core, this machine)\n");
    struct BC { int B, hlen; };
    for (BC bc : {BC{128, 65536}, BC{256, 65536}, BC{128, 262144}, BC{128, 524288}}) {
        const int B = bc.B, hlen = bc.hlen;
        const int P = hlen / B;
        Mem m(64 << 20);
        IrSwitcher sw;
        sw.init(m.arena, B, P, 16);
        auto h = noise(hlen, 5);
        sw.try_load(h.data(), hlen);
        auto x = noise(B, 6);
        std::vector<float> y(B);
        const int iters = 2000;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < iters; ++i) sw.process(x.data(), y.data());
        auto t1 = std::chrono::steady_clock::now();
        double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / iters;
        double budget = 1e6 * B / 48000.0;
        std::printf("  B=%d, h=%d (P=%d): %.1f us/block of %.0f us budget at 48 kHz (%.0f%%)\n", B,
                    hlen, P, us, budget, 100.0 * us / budget);
    }
}

static void test_zl_silence() {
    std::printf("ZlConvolver: silent input is skipped exactly (gaps, a load during silence)\n");
    const int B = 64, hlen = 20000;
    Mem m(ZlConvolver::bytes_needed(B, hlen, 512));
    ZlConvolver z;
    CHECK(z.init(m.arena, B, hlen, 4, 512), "init");
    auto h = decaying(hlen, 31, 6000.0f);
    zl_settle(z, h);
    // Bursts of noise between silences longer and shorter than the response.
    std::vector<float> x(120000, 0.0f);
    auto nz = noise((int)x.size(), 32);
    for (int i = 0; i < (int)x.size(); ++i)
        if ((i >= 100 && i < 3100) || (i >= 40000 && i < 40001) || (i >= 47000 && i < 47500) ||
            (i >= 90000 && i < 91234))
            x[i] = nz[i];
    auto y = zl_run(z, x, 5);
    auto r = direct_conv(x, h);
    double e = 0, pk = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        e = std::fmax(e, std::fabs(y[i] - r[i]));
        pk = std::fmax(pk, std::fabs(r[i]));
    }
    // A new response loaded during silence, then sound: after the fade,
    // exactly the new convolution.
    auto h2 = decaying(hlen, 33, 3000.0f);
    std::vector<float> zero(B, 0.0f), o(B);
    for (int i = 0; i < 500; ++i) z.process(zero.data(), o.data(), B);
    bool zero_out = true;
    for (int i = 0; i < B; ++i) zero_out = zero_out && o[i] == 0.0f;
    CHECK(z.try_load(h2.data(), hlen), "load in silence");
    while (z.busy()) z.process(zero.data(), o.data(), B);
    auto x2 = noise(30000, 34);
    auto y2 = zl_run(z, x2, 6);
    auto r2 = direct_conv(x2, h2);
    double e2 = 0, pk2 = 0;
    for (size_t i = 0; i < x2.size(); ++i) {
        e2 = std::fmax(e2, std::fabs(y2[i] - r2[i]));
        pk2 = std::fmax(pk2, std::fabs(r2[i]));
    }
    std::printf("  gaps: rel err %.2e; output exactly 0 after the tail %d; new response after silence rel err %.2e\n",
                e / pk, (int)zero_out, e2 / pk2);
    CHECK(e / pk < 1e-5 && zero_out && e2 / pk2 < 1e-5, "silence exact");
}

static void test_zl_dual() {
    std::printf("ZlDual: short responses on the fast layout, long ones on the cheap one, crossfade between\n");
    const int B = 64, maxlen = 60000, split = 20000;
    Mem m(ZlDual::bytes_needed(B, maxlen, split, 300));
    ZlDual d;
    CHECK(d.init(m.arena, B, maxlen, split, 4, 300), "init");
    std::vector<float> zero(B, 0.0f), o(B);
    auto run = [&](const std::vector<float>& x, unsigned seed) {
        std::vector<float> y(x.size());
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> dist(1, 300);
        size_t i = 0;
        while (i < x.size()) {
            const int n = (int)std::min<size_t>((size_t)dist(rng), x.size() - i);
            d.process(x.data() + i, y.data() + i, n);
            i += n;
        }
        return y;
    };
    auto settle = [&](const std::vector<float>& h) {
        bool ok = d.try_load(h.data(), (int)h.size());
        auto x = noise(70000, 40 + (unsigned)h.size());  // keep sound going through the switch
        size_t i = 0;
        while (d.busy() && i + B <= x.size()) {
            d.process(x.data() + i, o.data(), B);
            i += B;
        }
        return ok && !d.busy();
    };
    // Exact after each switch: the new layout had the whole input history.
    const int lens[4] = {12000, 50000, 8000, 59000};
    const bool want_long[4] = {false, true, false, true};
    double worst = 0;
    bool layouts = true, settled = true;
    for (int k = 0; k < 4; ++k) {
        auto h = decaying(lens[k], 50 + k, lens[k] / 4.0f);
        settled = settled && settle(h);
        layouts = layouts && d.long_active() == want_long[k];
        // Prefix of the measured input: history that is already in.
        auto x = noise(90000, 60 + k);
        auto y = run(x, 70 + k);
        auto r = direct_conv(x, h);
        double e = 0, pk = 0;
        for (size_t i = 0; i < x.size(); ++i) {
            if ((int)i < lens[k]) continue;  // before the response is full of this input
            e = std::fmax(e, std::fabs(y[i] - r[i]));
            pk = std::fmax(pk, std::fabs(r[i]));
        }
        worst = std::fmax(worst, e / pk);
    }
    // In-place processing.
    auto x = noise(5000, 80);
    auto y = x;
    d.reset_state();
    std::vector<float> yr(x.size());
    for (size_t i = 0; i < x.size(); i += 250) d.process(y.data() + i, y.data() + i, 250);
    d.reset_state();
    for (size_t i = 0; i < x.size(); i += 250) d.process(x.data() + i, yr.data() + i, 250);
    double ip = 0;
    for (size_t i = 0; i < x.size(); ++i) ip = std::fmax(ip, std::fabs(y[i] - yr[i]));
    std::printf("  12000 / 50000 / 8000 / 59000 taps (split 20000): layouts ok %d, settled %d, "
                "rel err after each switch %.2e, in place diff %.1e\n",
                (int)layouts, (int)settled, worst, ip);
    CHECK(layouts && settled && worst < 1e-5 && ip == 0.0, "dual layout");
}

static void test_instant_live() {
    std::printf("InstantLive: snapshots every 2 blocks in the audio path; exact once frozen; response time\n");
    for (int B : {16, 32, 64}) {
        const int W = 3000;
        Mem m(InstantLive::bytes_needed(B, W) + (1 << 20));
        LiveIr live;
        CHECK(live.init(m.arena, W), "live init");
        InstantLive il;
        CHECK(il.init(m.arena, B, W), "init");
        CHECK(il.convolver().layout().n_async == 0, "sync only");
        LiveIrParams lp;
        lp.window = W;
        lp.edge = 20;
        lp.gate_rms = 1e-6f;
        il.configure(lp, 2);
        // Following: irregular host buffers, sound in both inputs.
        auto x = noise(40000, 100 + B), s = noise(40000, 200 + B);
        std::vector<float> y(x.size());
        std::mt19937 rng(B);
        std::uniform_int_distribution<int> d(1, 300);
        size_t i = 0;
        while (i < x.size()) {
            const int n = (int)std::min<size_t>((size_t)d(rng), x.size() - i);
            il.process(live, x.data() + i, s.data() + i, y.data() + i, n);
            i += n;
        }
        const long loads_following = il.loads();
        // Frozen: after the last fade, exactly the last snapshot.
        il.set_freeze(true);
        std::vector<float> h(live.last_ir(), live.last_ir() + live.last_len());
        auto x2 = noise(8000, 300 + B), s2 = noise(8000, 400 + B);
        std::vector<float> y2(x2.size());
        il.process(live, x2.data(), s2.data(), y2.data(), (int)x2.size());
        // Reference: the whole main input so far through h (history matters).
        std::vector<float> xa(x);
        xa.insert(xa.end(), x2.begin(), x2.end());
        double e = 0, pk = 0;
        for (size_t t = x.size() + 4 * B; t < xa.size(); t += 3) {
            double c = 0;
            for (size_t j = 0; j < h.size() && j <= t; ++j) c += (double)xa[t - j] * h[j];
            e = std::fmax(e, std::fabs(y2[t - x.size()] - c));
            pk = std::fmax(pk, std::fabs(c));
        }
        const bool same = live.last_len() == (int)h.size() && il.loads() == loads_following;
        // Response time: sidechain silent (muted), then one click; the
        // main input is constant, so the output turns on as soon as a
        // snapshot holding the click is heard.
        il.set_freeze(false);
        lp.mute_on_silence = true;
        il.configure(lp, 2);
        std::vector<float> one(12000, 1.0f), side(12000, 0.0f), out(12000);
        const int click = 9000 + B / 3;  // mid-block, long after the window went silent
        side[click] = 1.0f;
        int first = -1;
        for (size_t k = 0; k < one.size(); k += 7) {
            const int n = (int)std::min<size_t>(7, one.size() - k);
            il.process(live, one.data() + k, side.data() + k, out.data() + k, n);
            for (int q = 0; q < n && first < 0; ++q)
                if ((int)(k + q) >= click && std::fabs(out[k + q]) > 1e-3f) first = (int)(k + q);
        }
        float before = 0.0f;
        for (int t = click - 500; t < click; ++t) before = std::fmax(before, std::fabs(out[t]));
        CHECK(before == 0.0f, "muted before the click B=%d", B);
        std::printf("  B=%2d: %ld snapshots in %zu samples (every %d), frozen rel err %.2e; "
                    "sidechain click heard after %d samples (%.2f ms)\n",
                    B, loads_following, x.size(), 2 * B, e / pk, first - click, (first - click) / 48.0);
        CHECK(loads_following >= (long)(x.size() / (2 * B)) - 2 && same && e / pk < 1e-5, "instant exact B=%d", B);
        CHECK(first > click && first - click <= 3 * B, "instant response B=%d", B);
    }
}

static void test_live_force_at() {
    std::printf("LiveIr: force_at() snapshots the window ending at a given ring position\n");
    const int B = 64, W = 1000;
    Mem m(16 << 20);
    IrSwitcher sw;
    sw.init(m.arena, B, (W + B - 1) / B, 1);
    LiveIr live;
    live.init(m.arena, W);  // ring 2048
    std::vector<float> z(B, 0.0f), o(B);
    LiveIrParams lp;
    lp.window = 200;
    lp.update = 1000000;
    lp.edge = 0;
    lp.gate_rms = 0.0f;
    lp.normalize = false;
    float t = 0.0f;
    for (int i = 0; i < 3000; ++i) live.push1(0.001f * t++);
    CHECK(live.poll(sw, lp) == LiveIr::kLoaded, "first load");
    while (sw.busy()) sw.process(z.data(), o.data());
    // Asked at position 3100, polled at 3400: the window ends at 3100.
    const unsigned at = live.position() + 100;
    live.force_at(at);
    for (int i = 0; i < 50; ++i) live.push1(0.001f * t++);
    const bool wait_ahead = live.poll(sw, lp) == LiveIr::kWaiting;  // 3050: not there yet
    for (int i = 0; i < 350; ++i) live.push1(0.001f * t++);
    const bool loaded = live.poll(sw, lp) == LiveIr::kLoaded;
    while (sw.busy()) sw.process(z.data(), o.data());
    const bool end_ok = std::fabs(live.last_ir()[199] - 0.001f * 3099.0f) < 1e-4f;
    // Too old (more than (2048 - 1000) / 2 samples back): the newest window.
    const unsigned old = live.position();
    for (int i = 0; i < 700; ++i) live.push1(0.001f * t++);
    live.force_at(old);
    const bool loaded2 = live.poll(sw, lp) == LiveIr::kLoaded;
    const bool newest_ok = std::fabs(live.last_ir()[199] - 0.001f * (t - 1.0f)) < 1e-4f;
    std::printf("  waits for the position %d, window ends there %d, too old falls back to newest %d\n",
                (int)wait_ahead, (int)(loaded && end_ok), (int)(loaded2 && newest_ok));
    CHECK(wait_ahead && loaded && end_ok && loaded2 && newest_ok, "live force_at");
}

#include "fx_tests.inc"

int main() {
    test_fft();
    test_fft_simd();
    test_convolver();
    test_partition_split();
    test_switcher();
    test_fade_shapes();
    test_live_ir();
    test_live_rate();
    test_live_force_at();
    test_raster();
    test_cell_spacing();
    test_phantom();
    test_additive();
    test_sonified();
    test_zl_plan();
    test_zl_exact();
    test_zl_switch(false);
    test_zl_switch(true);
    test_zl_equal_power();
    test_zl_live();
    test_zl_silence();
    test_zl_dual();
    test_instant_live();
    test_instant_window_loads();
    test_spectral_kernels();
    test_zl_threads();
    test_denormals();
    test_fx();
    bench();
    bench_zl();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
