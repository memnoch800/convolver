// test_painter.cpp - checks the canvas model: strokes, layers, brushes,
// undo/redo and the saved-state blob. No UI or OpenGL needed.
// Build: cmake -B build && cmake --build build && ./build/test_painter
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../desktop/shared/canvas_model.h"
#include "../desktop/shared/layout.h"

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

static double max_diff(const std::vector<float>& a, const std::vector<float>& b) {
    double d = 0.0;
    for (size_t i = 0; i < a.size(); ++i) d = std::fmax(d, std::fabs((double)a[i] - b[i]));
    return d;
}

static void test_per_stroke_strength() {
    std::printf("Per-stroke strength: holding the mouse still changes a cell once\n");
    for (int hard = 0; hard < 2; ++hard) {
        CanvasModel a, b;
        for (CanvasModel* m : {&a, &b}) {
            m->clear_all();
            m->brush.hard = hard != 0;
            m->brush.strength = 0.35f;
        }
        // a: one frame. b: the same press held for 200 frames, with jitter
        // smaller than a stamp step, then released.
        a.stroke_begin(100.3f, 80.6f, false);
        a.stroke_end();
        b.stroke_begin(100.3f, 80.6f, false);
        for (int f = 0; f < 200; ++f) b.stroke_to(100.3f + 0.1f * (f % 3), 80.6f);
        b.stroke_end();
        const double d = std::fmax(max_diff(a.cv.pt_re, b.cv.pt_re), max_diff(a.cv.pt_im, b.cv.pt_im));
        const int i = 81 * NX + 100;
        const float db = 20.0f * std::log10(std::hypot(a.cv.pt_re[i], a.cv.pt_im[i]) / a.cv.peak);
        // From empty (-80 dB) 35 % of the way to -20 dB is -59 dB at the centre.
        std::printf("  %s edge: 1 frame vs 200 frames max diff %.2e; centre %.1f dB\n",
                    hard ? "hard" : "soft", d, db);
        CHECK(d == 0.0, "held stroke differs");
        if (hard) CHECK(std::fabs(db - (-80.0f + 0.35f * 60.0f)) < 0.05f, "hard edge level");
    }
    // A second stroke over the same cells moves them on again.
    CanvasModel m;
    m.clear_all();
    m.brush.hard = true;
    m.stroke_begin(50, 50, false);
    m.stroke_end();
    const float m1 = std::hypot(m.cv.pt_re[50 * NX + 50], m.cv.pt_im[50 * NX + 50]);
    m.stroke_begin(50, 50, false);
    m.stroke_end();
    const float m2 = std::hypot(m.cv.pt_re[50 * NX + 50], m.cv.pt_im[50 * NX + 50]);
    CHECK(m2 > m1, "second stroke adds");
}

static void test_hard_edge() {
    std::printf("Hard-edged brush: every cell inside the radius gets the same level\n");
    CanvasModel m;
    m.clear_all();
    m.brush.hard = true;
    m.brush.radius = 5.0f;
    m.brush.strength = 1.0f;
    m.brush.level_db = -20.0f;
    m.stroke_begin(128, 128, false);
    m.stroke_end();
    int inside = 0, wrong = 0, outside = 0;
    for (int y = 0; y < NY; ++y)
        for (int x = 0; x < NX; ++x) {
            const float v = std::hypot(m.cv.pt_re[y * NX + x], m.cv.pt_im[y * NX + x]);
            const float d2 = (float)((x - 128) * (x - 128) + (y - 128) * (y - 128));
            if (d2 <= 25.0f) {
                ++inside;
                if (std::fabs(20.0f * std::log10(v / m.cv.peak) + 20.0f) > 1e-3f) ++wrong;
            } else if (v != 0.0f) {
                ++outside;
            }
        }
    std::printf("  %d cells inside, %d off level, %d painted outside\n", inside, wrong, outside);
    CHECK(inside == 81 && wrong == 0 && outside == 0, "hard edge");
}

static void test_undo_redo() {
    std::printf("Undo / redo: redo restores, a new edit clears the redo stack\n");
    CanvasModel m;
    const Canvas start = m.cv;
    m.stroke_begin(30, 30, false);
    m.stroke_end();
    const Canvas painted = m.cv;
    CHECK(!(painted == start), "stroke paints");
    CHECK(m.undo() && m.cv == start, "undo");
    CHECK(m.can_redo() && m.redo() && m.cv == painted, "redo");
    m.undo();
    m.stroke_begin(60, 60, false);
    m.stroke_end();
    CHECK(!m.can_redo(), "new edit clears redo");
    CHECK(!m.brush.conj_sym, "conjugate symmetry off by default");
}

static void test_layout() {
    std::printf("Layout: views square and filling, plot gets the rest, panel 300..420 px\n");
    struct W { float w, h; };
    for (W win : {W{900, 600}, W{1180, 760}, W{2400, 700}, W{1000, 1400}, W{3000, 1800}}) {
        const float panel = panel_width(win.w);
        const float vw = win.w - panel - 16, vh = win.h - 16;
        const ViewLayout l = view_layout(vw, vh, 80.0f, 8.0f);
        const float used_h = 80.0f + l.side + l.ir_h;
        std::printf("  %4.0fx%-4.0f panel %3.0f  views 2 x %3.0f  plot %4.0f  indent %4.0f\n", win.w,
                    win.h, panel, l.side, l.ir_h, l.x_off);
        CHECK(panel >= 300 && panel <= 420, "panel width");
        CHECK(l.ir_h >= 80 && std::fabs(used_h - vh) < 0.5f, "height filled");
        CHECK(2 * l.side + 8 + 2 * l.x_off <= vw + 0.5f, "width fits");
        // Either the width or the height is the binding constraint.
        CHECK(l.x_off < 0.5f || l.ir_h < 80.5f, "no slack on both axes");
    }
}

// Raster IR of a model's composite canvas (what the worker builds).
static std::vector<float> raster_of(const CanvasModel& m, float fs) {
    std::vector<float> re, im;
    m.cv.composite(m.prm.background_gain(), re, im);
    kc::KGrid g;
    g.nx = NX; g.ny = NY;
    g.re = re.data(); g.im = im.data();
    kc::RasterParams rp;
    rp.order = m.prm.mapping == 0 ? kc::LineOrder::Linear : kc::LineOrder::Centric;
    rp.samples_per_cell = m.prm.spacing(fs, m.bpm());
    rp.cells_per_row = m.prm.cells_per_row();
    kc::ShapeParams s;
    s.fs = fs;
    s.normalize = false;
    std::vector<int> order(NY);
    std::vector<float> h(kMaxIr);
    h.resize(kc::raster_ir(g, rp, s, h.data(), kMaxIr, order.data()));
    return h;
}

static void test_layers() {
    std::printf("Paint layer: b = 0 gives only painted cells; b = 1 with no paint is the background\n");
    CanvasModel m;  // phantom background
    m.prm.mapping = 0;
    std::vector<float> re, im;
    // b = 1, empty paint layer: the composite is the background exactly.
    m.cv.composite(1.0f, re, im);
    CHECK(re == m.cv.bg_re && im == m.cv.bg_im, "b=1 empty paint == background");
    // Paint two cells with the pencil, phase 0.
    m.brush.tool = kToolPencil;
    m.brush.level_db = -6.0f;
    m.pencil_click(10, 3);
    m.pencil_click(200, 40);
    m.prm.painted_only = true;
    std::vector<float> h = raster_of(m, 48000.0f);
    int nz = 0;
    for (size_t n = 0; n < h.size(); ++n) if (h[n] != 0.0f) ++nz;
    const float lvl = m.cv.peak * std::pow(10.0f, -6.0f / 20.0f);
    std::printf("  painted only: %d impulses at %.4g and %.4g (expected 2 at %.4g)\n", nz,
                h[3 * NX + 10], h[40 * NX + 200], lvl);
    CHECK(nz == 2 && h[3 * NX + 10] == lvl && h[40 * NX + 200] == lvl, "painted only");
    m.prm.painted_only = false;
    m.prm.bg_level = 0.0f;
    CHECK(raster_of(m, 48000.0f) == h, "b = 0 slider == painted only");
    // b = 0.5: the background at half level plus the paint.
    m.prm.bg_level = 0.5f;
    std::vector<float> h2 = raster_of(m, 48000.0f);
    const int n0 = 100 * NX + 77;
    CHECK(h2[n0] == 0.5f * m.cv.bg_re[n0], "b = 0.5 scales the background");
    // Erase acts on the paint layer only, unless asked.
    m.brush.tool = kToolRound;
    m.brush.hard = true;
    m.brush.strength = 1.0f;
    m.brush.radius = 3.0f;
    const std::vector<float> bg = m.cv.bg_re;
    m.stroke_begin(10, 3, true);
    m.stroke_end();
    CHECK(m.cv.bg_re == bg && m.cv.pt_re[3 * NX + 10] == 0.0f, "erase paint only");
    m.brush.erase_bg = true;
    m.stroke_begin(128, 128, true);
    m.stroke_end();
    CHECK(m.cv.bg_re[128 * NX + 128] == 0.0f && m.cv.bg_re[0] == bg[0], "erase background too");
}

static void test_pencil_and_spacing() {
    std::printf("Pencil on a 16-cell grid, tempo-synced spacing: a step sequencer\n");
    CanvasModel m;
    m.clear_all();
    m.prm.mapping = 0;  // linear rows
    m.prm.cell_grid = 0;  // 16 cells per row
    m.prm.cell_sync = true;
    m.prm.cell_note = 2;  // 1/16
    m.prm.bpm = 120.0f;
    m.brush.tool = kToolPencil;
    m.brush.level_db = 0.0f;
    // Steps 0, 4, 8, 12 of the first bar (cells are 16 x 16 canvas cells).
    for (int k = 0; k < 4; ++k) m.pencil_click(4 * k * 16 + 3.0f, 5.0f);
    const float fs = 48000.0f;
    std::vector<float> h = raster_of(m, fs);
    std::vector<int> at;
    for (size_t n = 0; n < h.size(); ++n) if (h[n] != 0.0f) at.push_back((int)n);
    // 1/16 at 120 BPM = 0.125 s = 6000 samples; one beat = 4 cells = 24000.
    std::printf("  impulses at");
    for (int n : at) std::printf(" %d", n);
    std::printf(" (expected 0 24000 48000 72000)\n");
    CHECK(at == std::vector<int>({0, 24000, 48000, 72000}), "step positions");
    // Clicking a painted cell removes it.
    m.pencil_click(3.0f, 5.0f);
    h = raster_of(m, fs);
    CHECK(h[0] == 0.0f && h[24000] != 0.0f, "pencil toggles");
    // The host tempo wins over the BPM field.
    m.host_bpm = 60.0f;
    CHECK(std::fabs(m.prm.spacing(fs, m.bpm()) - 12000.0) < 1e-9, "host tempo");
    // Echo list at 60 BPM (1/16 = 0.25 s): events at 1, 2 and 3 s = beats 1, 2, 3.
    std::vector<Event> ev = m.events(fs);
    std::printf("  echo list:");
    for (const Event& e : ev) std::printf(" %.0f ms / %.2f beats / %.1f dB;", e.time_s * 1000, e.beats, e.level_db);
    std::printf("\n");
    CHECK(ev.size() == 3 && std::fabs(ev[0].time_s - 1.0) < 1e-9 && std::fabs(ev[0].beats - 1.0) < 1e-9 &&
              std::fabs(ev[0].level_db) < 1e-4f, "echo list");
    // Moving an event to 0.25 s puts it on step 1.
    m.event_set_time(ev[0], 0.25, fs);
    h = raster_of(m, fs);
    CHECK(h[12000] != 0.0f && h[48000] == 0.0f, "move event");
    ev = m.events(fs);
    m.event_set_level(ev[0], -12.0f);
    ev = m.events(fs);
    CHECK(std::fabs(ev[0].level_db + 12.0f) < 1e-3f, "event level");
    m.event_delete(ev[0]);
    CHECK(m.events(fs).size() == 2, "event delete");
}

// A version-1 blob, written the way v0.2 wrote it.
static std::vector<std::uint8_t> v1_blob(const Params& p, const std::vector<float>& re,
                                         const std::vector<float>& im, float peak) {
    std::vector<std::uint8_t> o;
    auto put = [&](const void* v, size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(v);
        o.insert(o.end(), b, b + n);
    };
    const std::uint32_t magic = 0x3156434B, ver = 1, n = NX * NY;
    const std::uint8_t snap = p.spec_snap, cen = p.son_centric;
    put(&magic, 4); put(&ver, 4);
    put(&p.mapping, 4); put(&p.max_len_s, 4); put(&p.decay_s, 4); put(&p.predelay_ms, 4);
    put(&p.spec_duration_s, 4); put(&p.spec_fmin, 4); put(&p.spec_fmax, 4); put(&snap, 1);
    put(&p.spec_threshold, 4); put(&p.son_gamma, 4); put(&p.son_stretch, 4); put(&p.son_carrier, 4);
    put(&cen, 1); put(&n, 4);
    put(re.data(), n * 4); put(im.data(), n * 4); put(&peak, 4);
    return o;
}

static void test_state() {
    std::printf("State: version-1 blobs still load; version-2 round trip is exact\n");
    Params p;
    p.mapping = 3; p.max_len_s = 4.5f; p.decay_s = 1.25f; p.predelay_ms = 12.0f;
    p.spec_duration_s = 3.0f; p.spec_fmin = 40.0f; p.spec_fmax = 9000.0f; p.spec_snap = true;
    p.spec_threshold = 0.05f; p.son_gamma = 0.5f; p.son_stretch = 3; p.son_carrier = 4000.0f;
    p.son_centric = true;
    CanvasModel src;
    std::vector<std::uint8_t> blob = v1_blob(p, src.cv.bg_re, src.cv.bg_im, src.cv.peak);
    CanvasModel a;
    a.clear_all();
    const bool ok1 = a.deserialize(blob.data(), blob.size());
    Params expect = p;  // new fields keep their defaults: same sound as v0.2
    std::printf("  v1 blob (%zu bytes): load %s, params %s, background %s, paint layer %s\n",
                blob.size(), ok1 ? "ok" : "FAILED", a.prm == expect ? "equal" : "DIFFER",
                a.cv.bg_re == src.cv.bg_re && a.cv.bg_im == src.cv.bg_im ? "equal" : "DIFFERS",
                a.events(48000.0f).empty() ? "empty" : "NOT EMPTY");
    CHECK(ok1 && a.prm == expect && a.cv.bg_re == src.cv.bg_re && a.cv.bg_im == src.cv.bg_im &&
              a.cv.peak == src.cv.peak, "v1 load");
    CHECK(a.prm.background_gain() == 1.0f && a.prm.spacing(48000, 120) == 1.0 &&
              a.prm.cells_per_row() == NX, "v1 defaults keep the old raster");

    // v2: change everything, paint, save, load into a fresh model.
    a.prm.cell_samples = 333.0f; a.prm.cell_sync = true; a.prm.cell_note = 5; a.prm.bpm = 97.5f;
    a.prm.cell_grid = 2; a.prm.bg_level = 0.3f; a.prm.painted_only = true;
    a.stroke_begin(40, 50, false);
    a.stroke_to(90, 60);
    a.stroke_end();
    std::vector<std::uint8_t> b2;
    a.serialize(b2);
    CanvasModel b;
    const bool ok2 = b.deserialize(b2.data(), b2.size());
    std::vector<std::uint8_t> b3;
    b.serialize(b3);
    std::printf("  v2 blob (%zu bytes): load %s, params %s, canvas %s, re-saved blob %s\n", b2.size(),
                ok2 ? "ok" : "FAILED", b.prm == a.prm ? "equal" : "DIFFER",
                b.cv == a.cv ? "equal" : "DIFFERS", b3 == b2 ? "identical" : "DIFFERS");
    CHECK(ok2 && b.prm == a.prm && b.cv == a.cv && b3 == b2, "v2 round trip");
    // Truncated or foreign blobs are refused and leave the model alone.
    CHECK(!b.deserialize(b2.data(), b2.size() - 1) && b.cv == a.cv, "truncated blob refused");
}

int main() {
    test_per_stroke_strength();
    test_hard_edge();
    test_undo_redo();
    test_layout();
    test_layers();
    test_pencil_and_spacing();
    test_state();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL PAINTER TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
