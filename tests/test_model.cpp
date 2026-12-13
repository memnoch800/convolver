// test_model.cpp - checks the painter's canvas model (brushes, layers,
// undo, state) without any GUI. Build: see CMakeLists.txt; run ./test_model.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../desktop/shared/canvas_model.h"

using namespace kcui;

static int g_fail = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            std::printf("  FAIL: " __VA_ARGS__); \
            std::printf("\n");                   \
            ++g_fail;                            \
        }                                        \
    } while (0)

static float mag(const CanvasModel& m, int x, int y) {
    const int i = y * NX + x;
    return std::hypot(m.cv.paint.re[i], m.cv.paint.im[i]);
}

static void test_stroke_strength() {
    std::printf("Per-stroke strength: holding still for N frames changes a cell once\n");
    CanvasModel m;
    m.clear();
    m.cv.peak = 1.0f;
    m.brush.radius = 3.0f;
    m.brush.strength = 0.3f;
    m.brush.level_db = -20.0f;
    m.brush.hard = true;
    // Expected after one application from an empty cell: -80 + 0.3 * (-20 + 80) = -62 dB.
    const float expect = std::pow(10.0f, -62.0f / 20.0f);
    m.begin_stroke(100.0f, 100.0f, false);
    const float once = mag(m, 100, 100);
    for (int f = 0; f < 500; ++f) m.stroke_to(100.0f, 100.0f);
    const float held = mag(m, 100, 100);
    // Wiggle away and back over the same cell: still applied only once.
    m.stroke_to(110.0f, 100.0f);
    m.stroke_to(100.0f, 100.0f);
    const float crossed = mag(m, 100, 100);
    m.end_stroke();
    std::printf("  after press %.6f, after 500 frames %.6f, after re-crossing %.6f (expected %.6f)\n",
                once, held, crossed, expect);
    CHECK(std::fabs(once - expect) < 1e-6f, "single application");
    CHECK(held == once && crossed == once, "hold / re-cross changed the cell");
    // A second stroke applies again (from the new value).
    m.begin_stroke(100.0f, 100.0f, false);
    const float second = mag(m, 100, 100);
    m.end_stroke();
    const float expect2 = std::pow(10.0f, (-62.0f + 0.3f * (-20.0f + 62.0f)) / 20.0f);
    std::printf("  second stroke %.6f (expected %.6f)\n", second, expect2);
    CHECK(std::fabs(second - expect2) < 1e-6f, "second stroke");

    // Soft edge: the cell under the centre gets the full strength, an edge
    // cell less, and neither grows while held.
    CanvasModel s;
    s.clear();
    s.brush.radius = 4.0f;
    s.brush.hard = false;
    s.begin_stroke(50.0f, 50.0f, false);
    const float c0 = mag(s, 50, 50), e0 = mag(s, 53, 50);
    for (int f = 0; f < 100; ++f) s.stroke_to(50.0f, 50.0f);
    s.end_stroke();
    CHECK(c0 > e0 && e0 > 0.0f, "soft falloff");
    CHECK(mag(s, 50, 50) == c0 && mag(s, 53, 50) == e0, "soft brush grew while held");
    // Erase: one stroke with strength 0.5 halves the magnitude once.
    s.brush.strength = 0.5f;
    s.brush.hard = true;
    s.begin_stroke(50.0f, 50.0f, true);
    for (int f = 0; f < 100; ++f) s.stroke_to(50.0f, 50.0f);
    s.end_stroke();
    CHECK(std::fabs(mag(s, 50, 50) - 0.5f * c0) < 1e-7f, "erase once");
}

static void test_undo_redo() {
    std::printf("Undo / redo\n");
    CanvasModel m;
    m.clear();
    m.brush.hard = true;
    m.brush.strength = 1.0f;
    m.begin_stroke(10, 10, false);
    m.end_stroke();
    const float a = mag(m, 10, 10);
    CHECK(a > 0.0f, "painted");
    CHECK(m.undo() && mag(m, 10, 10) == 0.0f, "undo");
    CHECK(m.redo() && mag(m, 10, 10) == a, "redo");
    CHECK(m.undo(), "undo again");
    m.begin_stroke(20, 20, false);  // a new edit clears the redo stack
    m.end_stroke();
    CHECK(!m.can_redo(), "redo cleared by new edit");
    std::printf("  ok\n");
}

// Writes a version-1 state blob the way v0.2 did (one layer).
static std::vector<std::uint8_t> v1_blob(const Params& p, const std::vector<float>& re,
                                         const std::vector<float>& im, float peak) {
    std::vector<std::uint8_t> o;
    auto put = [&](const void* v, size_t n) {
        const auto* b = (const std::uint8_t*)v;
        o.insert(o.end(), b, b + n);
    };
    const std::uint32_t magic = 0x3156434B, ver = 1, n = (std::uint32_t)re.size();
    const std::uint8_t b1 = p.spec_snap, b2 = p.son_centric;
    put(&magic, 4); put(&ver, 4);
    put(&p.mapping, 4); put(&p.max_len_s, 4); put(&p.decay_s, 4); put(&p.predelay_ms, 4);
    put(&p.spec_duration_s, 4); put(&p.spec_fmin, 4); put(&p.spec_fmax, 4); put(&b1, 1);
    put(&p.spec_threshold, 4); put(&p.son_gamma, 4); put(&p.son_stretch, 4); put(&p.son_carrier, 4);
    put(&b2, 1); put(&n, 4);
    put(re.data(), 4 * n); put(im.data(), 4 * n); put(&peak, 4);
    return o;
}

static void test_state() {
    std::printf("State: version-1 blobs load; version-2 round trip is exact\n");
    // v1: canvas becomes the background, paint layer empty, parameters kept.
    CanvasModel ref;  // phantom
    Params p1;
    p1.mapping = 3;
    p1.decay_s = 0.7f;
    p1.son_gamma = 0.5f;
    p1.spec_snap = true;
    const auto blob = v1_blob(p1, ref.cv.bg.re, ref.cv.bg.im, ref.cv.peak);
    CanvasModel a;
    a.clear();
    const bool ok1 = a.deserialize(blob.data(), blob.size());
    bool paint_empty = true;
    for (float v : a.cv.paint.re) paint_empty = paint_empty && v == 0.0f;
    std::printf("  v1 blob %zu bytes: loaded %d, background equal %d, paint empty %d\n", blob.size(),
                (int)ok1, (int)(a.cv.bg.re == ref.cv.bg.re && a.cv.bg.im == ref.cv.bg.im),
                (int)paint_empty);
    CHECK(ok1 && a.cv.bg.re == ref.cv.bg.re && a.cv.bg.im == ref.cv.bg.im && paint_empty, "v1 load");
    CHECK(a.prm.mapping == 3 && a.prm.decay_s == 0.7f && a.prm.son_gamma == 0.5f && a.prm.spec_snap &&
          a.prm.cells_per_row == 256 && a.prm.cell_samples == 1.0f && a.prm.bg_level == 1.0f,
          "v1 params");
    // A v1 project sounds the same as before: S = background.
    std::vector<float> h_ref, h_new;
    build_ir(ref.cv, p1, 48000.0f, h_ref);
    build_ir(a.cv, a.prm, 48000.0f, h_new);
    CHECK(h_ref == h_new, "v1 project impulse response unchanged");

    // v2 round trip with both layers and every new field changed.
    CanvasModel b;
    b.prm.cells_per_row = 32; b.prm.cell_samples = 123.5f; b.prm.tempo_sync = true;
    b.prm.note_div = 8; b.prm.triplet = true; b.prm.bpm = 97.0f; b.prm.follow_host = false;
    b.prm.bg_level = 0.25f; b.prm.painted_only = true;
    b.brush.hard = true;
    b.begin_stroke(30, 40, false);
    b.stroke_to(60, 80);
    b.end_stroke();
    std::vector<std::uint8_t> s1, s2;
    b.serialize(s1);
    CanvasModel c;
    const bool ok2 = c.deserialize(s1.data(), s1.size());
    c.serialize(s2);
    std::printf("  v2 blob %zu bytes: loaded %d, re-serialised identical %d\n", s1.size(), (int)ok2,
                (int)(s1 == s2));
    CHECK(ok2 && s1 == s2 && c.prm == b.prm && c.cv.paint.re == b.cv.paint.re &&
          c.cv.bg.im == b.cv.bg.im && c.cv.peak == b.cv.peak, "v2 round trip");
    // Truncated or foreign blobs are refused without touching the model.
    CHECK(!c.deserialize(s1.data(), s1.size() - 1), "truncated blob refused");
    s1[4] = 9;
    CHECK(!c.deserialize(s1.data(), s1.size()), "unknown version refused");
}

static void test_layers() {
    std::printf("Paint layer: b = 0 gives only painted cells; b = 1 with no paint equals the background\n");
    CanvasModel m;  // phantom background
    Params p = m.prm;
    p.mapping = 0;
    // Background only, b = 1: the response equals the plain raster of the background.
    std::vector<float> h1, h2;
    build_ir(m.cv, p, 48000.0f, h1);
    {
        std::vector<int> order(NY);
        kc::KGrid g;
        g.nx = NX; g.ny = NY;
        g.re = m.cv.bg.re.data(); g.im = m.cv.bg.im.data();
        kc::ShapeParams s;
        h2.assign(NX * NY + 16, 0.0f);
        h2.resize(kc::raster_ir(g, kc::LineOrder::Linear, s, h2.data(), NX * NY, order.data()));
    }
    CHECK(h1 == h2, "b = 1, empty paint == background");
    // Painted only: two pencil cells give exactly two echoes, at their raster positions.
    m.brush.level_db = -6.0f;
    m.pencil_down(10.0f, 3.0f);
    m.pencil_up();
    m.pencil_down(200.0f, 100.0f);
    m.pencil_up();
    p.painted_only = true;
    kc::ShapeParams none;
    build_ir(m.cv, p, 48000.0f, h1);
    int nz = 0;
    for (size_t t = 0; t < h1.size(); ++t) if (h1[t] != 0.0f) ++nz;
    const bool at = h1.size() == (size_t)(100 * NX + 200 + 1) && h1[3 * NX + 10] != 0.0f &&
                    std::fabs(h1[3 * NX + 10] - h1[100 * NX + 200]) < 1e-6f;
    std::printf("  painted only: %d non-zero samples (expected 2), length %zu, equal levels %d\n", nz,
                h1.size(), (int)at);
    CHECK(nz == 2 && at, "painted only");
    // b = 0.5 scales the background part exactly.
    std::vector<float> re, im;
    p.painted_only = false;
    p.bg_level = 0.5f;
    composite(m.cv, p, re, im);
    const int i = 77 * NX + 91;
    CHECK(re[i] == 0.5f * m.cv.bg.re[i] + m.cv.paint.re[i], "b = 0.5 mix");
    // Erase acts on the paint layer only, unless asked.
    m.brush.strength = 1.0f;
    m.brush.hard = true;
    m.brush.radius = 2.0f;
    const float bg_before = m.cv.bg.re[3 * NX + 10];
    m.begin_stroke(10, 3, true);
    m.end_stroke();
    CHECK(m.cv.paint.re[3 * NX + 10] == 0.0f && m.cv.bg.re[3 * NX + 10] == bg_before, "erase paint only");
    m.brush.erase_bg = true;
    m.begin_stroke(10, 3, true);
    m.end_stroke();
    CHECK(m.cv.bg.re[3 * NX + 10] == 0.0f, "erase background too");
    CHECK(m.undo() && m.cv.bg.re[3 * NX + 10] == bg_before, "background erase undone");
    std::printf("  ok\n");
}

static void test_spacing_and_pencil() {
    std::printf("Coarse grid at 1/16 notes: a pencil cell is one echo at n * Delta\n");
    CanvasModel m;
    m.prm.mapping = 0;
    m.prm.painted_only = true;
    m.prm.cells_per_row = 16;
    m.prm.tempo_sync = true;
    m.prm.note_div = 16;
    m.prm.bpm = 120.0f;
    m.brush.level_db = 0.0f;
    // Coarse cell (3, 1) -> n = 16 * 1 + 3 = 19 -> 19 * 6000 samples.
    m.pencil_down(3 * 16 + 5.0f, 1 * 16 + 9.0f);
    m.pencil_up();
    std::vector<float> h;
    kc::ShapeParams none;
    Params p = m.prm;
    build_ir(m.cv, p, 48000.0f, h);
    int at = -1;
    for (size_t t = 0; t < h.size(); ++t) if (h[t] != 0.0f) at = (int)t;
    std::printf("  echo at sample %d (expected %d)\n", at, 19 * 6000);
    CHECK(at == 19 * 6000, "coarse tempo echo");
    // Host tempo overrides the BPM field when followed.
    build_ir(m.cv, p, 48000.0f, h, 60.0f);
    at = -1;
    for (size_t t = 0; t < h.size(); ++t) if (h[t] != 0.0f) at = (int)t;
    CHECK(at == 19 * 12000, "host tempo");
    // Span message numbers: 256 cells of 1/16 at 120 BPM = 255 * 0.125 s + 1 sample.
    const IrSpan sp = ir_span(p, 48000.0f, 0.0f);
    std::printf("  canvas covers %.3f s, kept %.3f s\n", sp.full / 48000.0, sp.kept / 48000.0);
    CHECK(std::fabs(sp.full - (255 * 6000.0 + 1)) < 1e-6 && sp.kept == 480000.0, "span");
    // Clicking the same cell again removes it.
    m.pencil_down(3 * 16 + 1.0f, 1 * 16 + 1.0f);
    m.pencil_up();
    bool empty = true;
    for (float v : m.cv.paint.re) empty = empty && v == 0.0f;
    CHECK(empty, "pencil toggle removes");
}

static void test_events() {
    std::printf("Echo list: events, move in time, change level, delete\n");
    CanvasModel m;
    m.clear();
    m.prm.mapping = 0;
    m.prm.cells_per_row = 32;
    m.prm.cell_samples = 480.0f;  // 10 ms per cell at 48 kHz
    m.fs = 48000.0f;
    m.brush.level_db = -12.0f;
    m.pencil_down(8 * 5 + 2.0f, 8 * 2 + 2.0f);  // cell n = 2 * 32 + 5 = 69 -> 690 ms
    m.pencil_up();
    m.brush.level_db = -30.0f;
    m.pencil_down(8 * 1 + 2.0f, 0.0f);  // n = 1 -> 10 ms
    m.pencil_up();
    auto ev = m.events();
    std::printf("  %zu events: %.1f ms %.1f dB, %.1f ms %.1f dB\n", ev.size(), ev[0].time_s * 1e3,
                ev[0].level_db, ev[1].time_s * 1e3, ev[1].level_db);
    CHECK(ev.size() == 2 && std::fabs(ev[0].time_s - 0.69) < 1e-9 && std::fabs(ev[0].level_db + 12) < 1e-3 &&
          std::fabs(ev[1].time_s - 0.01) < 1e-9, "event list");
    m.event_move_time(ev[0], 0.300);  // -> n = 30
    m.event_set_level(m.events()[0], -6.0f);
    ev = m.events();
    CHECK(ev.size() == 2 && std::fabs(ev[0].time_s - 0.30) < 1e-9 && std::fabs(ev[0].level_db + 6) < 1e-3 &&
          ev[0].n == 30, "move / level");
    m.event_delete(ev[1]);
    CHECK(m.events().size() == 1, "delete");
    // Spectrogram: event pitch and time; move in pitch.
    CanvasModel s;
    s.clear();
    s.prm.mapping = 2;
    s.pencil_down(51.0f, 128.0f);
    s.pencil_up();
    ev = s.events();
    const double f = kc::additive_row_freq(s.additive_params(), NY, 128);
    CHECK(ev.size() == 1 && ev[0].freq_hz == f && std::fabs(ev[0].time_s - 51.0 / 255 * 2.0) < 1e-9,
          "spectrogram event");
    s.event_move_freq(ev[0], 440.0);
    ev = s.events();
    CHECK(ev.size() == 1 && ev[0].y == kc::additive_freq_row(s.additive_params(), NY, 440.0), "move pitch");
    // The list is capped at the strongest 500.
    CanvasModel big;
    big.clear();
    big.prm.mapping = 2;
    big.brush.radius = 20.0f;
    big.begin_stroke(128, 128, false);
    big.end_stroke();
    ev = big.events();
    CHECK(ev.size() == 500 && ev.front().level_db >= ev.back().level_db, "500 strongest");
    std::printf("  ok\n");
}

static void test_beat_snap() {
    std::printf("Spectrogram beat snap: a dab fills exactly one grid cell in time\n");
    CanvasModel m;
    m.clear();
    m.prm.mapping = 2;
    m.prm.spec_duration_s = 2.0f;
    m.prm.bpm = 120.0f;
    m.prm.note_div = 4;  // grid = 0.5 s = 63.75 columns
    m.brush.beat_snap = true;
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.begin_stroke(100.0f, 60.0f, false);
    m.end_stroke();
    int x0 = -1, x1 = -1;
    for (int x = 0; x < NX; ++x)
        if (mag(m, x, 60) > 0.0f) { if (x0 < 0) x0 = x; x1 = x; }
    // Cell 1 spans t in [0.5, 1.0) s -> columns ceil(63.75) .. ceil(127.5) - 1 = 64 .. 127.
    std::printf("  columns %d..%d (expected 64..127)\n", x0, x1);
    CHECK(x0 == 64 && x1 == 127, "beat columns");
}

static void test_defaults() {
    std::printf("Defaults: conjugate symmetry off\n");
    CanvasModel m;
    CHECK(!m.brush.conj_sym, "conjugate symmetry should be off by default");
    m.clear();
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.begin_stroke(40, 60, false);
    m.end_stroke();
    CHECK(mag(m, 40, 60) > 0.0f && mag(m, NX - 40, NY - 60) == 0.0f, "no mirror cell");
    std::printf("  ok\n");
}

int main() {
    test_stroke_strength();
    test_undo_redo();
    test_defaults();
    test_state();
    test_layers();
    test_spacing_and_pencil();
    test_events();
    test_beat_snap();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL MODEL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
