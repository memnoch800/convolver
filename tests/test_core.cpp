// test_core.cpp - checks the portable core against reference computations.
// Build: cmake -B build && cmake --build build && ./build/test_core
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "../core/convolver.h"
#include "../core/fft.h"
#include "../core/ir_switcher.h"
#include "../core/kspace_ir.h"
#include "../core/live_ir.h"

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

int main() {
    test_fft();
    test_convolver();
    test_partition_split();
    test_switcher();
    test_fade_shapes();
    test_live_ir();
    test_live_rate();
    test_raster();
    test_cell_spacing();
    test_phantom();
    test_additive();
    test_sonified();
    bench();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
