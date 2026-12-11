// test_core.cpp - checks the portable core against reference computations.
// Build: cmake -B build && cmake --build build && ./build/test_core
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
    std::printf("Cell spacing: one painted cell lands at n * D; spacing 1 is the old raster\n");
    const int nx = 256, ny = 256;
    Mem m(8 << 20);
    KGrid g;
    g.nx = nx; g.ny = ny;
    g.re = m.arena.alloc<float>(nx * ny);
    g.im = m.arena.alloc<float>(nx * ny);
    std::vector<int> order(ny);
    ShapeParams s;
    s.normalize = false;
    const int max_len = 1 << 19;
    std::vector<float> h(max_len), ref(nx * ny);

    // (1) D = 1, C = nx on a random grid equals the plain raster, as the
    //     raster was computed before cell spacing existed.
    auto rnd = noise(2 * nx * ny, 31);
    for (int i = 0; i < nx * ny; ++i) { g.re[i] = rnd[i]; g.im[i] = rnd[nx * ny + i]; }
    for (LineOrder o : {LineOrder::Linear, LineOrder::Centric}) {
        line_order(o, ny, order.data());
        for (int mm = 0, n = 0; mm < ny; ++mm)
            for (int kx = 0; kx < nx; ++kx) ref[n++] = g.re[order[mm] * nx + kx];
        RasterParams rp;
        rp.order = o;
        rp.samples_per_cell = 1.0;
        int len = raster_ir(g, rp, s, h.data(), nx * ny, order.data());
        double e = 0;
        for (int n = 0; n < len; ++n) e = std::fmax(e, std::fabs(h[n] - ref[n]));
        std::printf("  D = 1 (%s): length %d, max diff vs old raster %.1e\n",
                    o == LineOrder::Linear ? "linear" : "centric", len, e);
        CHECK(len == nx * ny && e == 0.0, "spacing 1 == raster");
    }

    // (2) single cells at (kx, ky) with several spacings and grids.
    for (int i = 0; i < nx * ny; ++i) { g.re[i] = 0.0f; g.im[i] = 0.0f; }
    struct C { int cells; double d; int cx, cy; LineOrder o; };
    for (C c : {C{256, 7.0, 37, 5, LineOrder::Linear}, C{256, 2.5, 200, 3, LineOrder::Linear},
                C{16, 6000.0, 3, 2, LineOrder::Linear}, C{16, 1500.0, 9, 11, LineOrder::Centric},
                C{64, 333.3, 63, 1, LineOrder::Linear}}) {
        const int b = nx / c.cells;
        for (int i = 0; i < nx * ny; ++i) g.re[i] = 0.0f;
        for (int y = c.cy * b; y < (c.cy + 1) * b; ++y)
            for (int x = c.cx * b; x < (c.cx + 1) * b; ++x) g.r(x, y) = 0.5f;
        RasterParams rp;
        rp.order = c.o;
        rp.samples_per_cell = c.d;
        rp.cells_per_row = c.cells;
        int len = raster_ir(g, rp, s, h.data(), max_len, order.data());
        const int rows = ny / b;
        line_order(c.o, rows, order.data());
        int row = -1;
        for (int mm = 0; mm < rows; ++mm) if (order[mm] == c.cy) row = mm;
        const long long n = (long long)row * c.cells + c.cx;
        const long long expect = std::llround(n * c.d);
        int at = -1, count = 0;
        for (int k = 0; k < len; ++k) if (h[k] != 0.0f) { at = k; ++count; }
        std::printf("  %3d cells/row, D = %7.1f: cell (%d, %d) -> sample %d (expected %lld), "
                    "%d impulse(s), level %.2f\n", c.cells, c.d, c.cx, c.cy, at, expect, count,
                    at >= 0 ? h[at] : 0.0f);
        CHECK(at == expect && count == 1 && std::fabs(h[at] - 0.5f) < 1e-6f, "cell position");
    }
    // (3) the span and the cap.
    CHECK(raster_span(256 * 256, 1.0) == 65536, "span D=1");
    CHECK(raster_span(16 * 16, 6000.0) == 255LL * 6000 + 1, "span 16x16");
    RasterParams rp;
    rp.samples_per_cell = 100.0;
    int len = raster_ir(g, rp, s, h.data(), max_len, order.data());
    CHECK(len == max_len, "capped at 2^19");

    // (4) sonified with spacing: gamma 1, stretch 1, carrier 0 puts each
    //     cell at round(n D) exactly, as the raster does.
    for (int i = 0; i < nx * ny; ++i) { g.re[i] = 0.0f; g.im[i] = 0.0f; }
    g.r(5, 3) = 1.0f;
    g.r(10, 0) = -0.25f;
    SonifyParams sp;
    sp.gamma = 1.0f; sp.stretch = 1; sp.carrier_hz = 0.0f;
    sp.samples_per_cell = 3.0;
    std::vector<float> scratch(sonified_scratch_floats(g)), h2(max_len);
    int ls = sonified_ir(g, sp, s, h2.data(), max_len, scratch.data(), order.data());
    rp = RasterParams();
    rp.samples_per_cell = 3.0;
    int lr = raster_ir(g, rp, s, h.data(), max_len, order.data());
    double e = 0;
    for (int n = 0; n < std::min(ls, lr); ++n) e = std::fmax(e, std::fabs(h[n] - h2[n]));
    std::printf("  sonified D = 3 vs raster D = 3: lengths %d/%d, max diff %.1e\n", ls, lr, e);
    CHECK(ls == lr && e < 1e-7, "sonified spacing");
    // and with stretch 4, the burst peaks at round(n D) * 4.
    sp.stretch = 4;
    ls = sonified_ir(g, sp, s, h2.data(), max_len, scratch.data(), order.data());
    int pk = 0;
    for (int n = 0; n < ls; ++n) if (std::fabs(h2[n]) > std::fabs(h2[pk])) pk = n;
    std::printf("  sonified D = 3, stretch 4: peak at %d (expected %d)\n", pk, (3 * 256 + 5) * 3 * 4);
    CHECK(pk == (3 * 256 + 5) * 3 * 4, "sonified stretch with spacing");
}

static void test_image_roundtrip() {
    std::printf("Image -> k-space -> image matches the input to 8-bit rounding\n");
    const int n = 256;
    Mem m(16 << 20);
    KGrid g;
    g.nx = n; g.ny = n;
    g.re = m.arena.alloc<float>(n * n);
    g.im = m.arena.alloc<float>(n * n);
    KspaceImage img;
    CHECK(img.init(m.arena, n, n), "init");
    // An 8-bit picture: smooth gradient, a disc, and noise.
    std::mt19937 rng(77);
    std::vector<float> in(n * n), mag(n * n);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            double v = 0.4 * x / n + 0.2 * y / n + 0.2 * (rng() % 64) / 64.0;
            if ((x - 140) * (x - 140) + (y - 100) * (y - 100) < 40 * 40) v += 0.2;
            in[y * n + x] = (float)std::round(std::fmin(v, 1.0) * 255.0) / 255.0f;
        }
    img.from_image(in.data(), g);
    // DC sits at (n/2, n/2) and is the image sum.
    double sum = 0;
    for (float v : in) sum += v;
    const double dc = g.r(n / 2, n / 2);
    img.reconstruct(g, mag.data());
    int wrong = 0;
    double e = 0;
    for (int i = 0; i < n * n; ++i) {
        e = std::fmax(e, std::fabs(mag[i] - in[i]));
        if (std::lround(mag[i] * 255.0f) != std::lround(in[i] * 255.0f)) ++wrong;
    }
    // Conjugate symmetry of a real image's k-space.
    double cs = 0, pk = 0;
    for (int y = 1; y < n; ++y)
        for (int x = 1; x < n; ++x) {
            const int j = (n - y) * n + (n - x);
            cs = std::fmax(cs, std::hypot(g.re[y * n + x] - g.re[j], g.im[y * n + x] + g.im[j]));
            pk = std::fmax(pk, std::hypot(g.re[y * n + x], g.im[y * n + x]));
        }
    std::printf("  DC %.1f (sum %.1f); max err %.2e; %d of %d pixels off after 8-bit rounding; "
                "conjugate symmetry rel err %.1e\n", dc, sum, e, wrong, n * n, cs / pk);
    CHECK(wrong == 0 && std::fabs(dc - sum) / sum < 1e-5 && cs / pk < 1e-5, "image round trip");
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
    test_raster();
    test_cell_spacing();
    test_image_roundtrip();
    test_phantom();
    test_additive();
    test_sonified();
    bench();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
