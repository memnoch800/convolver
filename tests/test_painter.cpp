// test_painter.cpp - checks the canvas model: strokes, layers, brushes,
// undo/redo and the saved-state blob. No UI or OpenGL needed.
// Build: cmake -B build && cmake --build build && ./build/test_painter
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../desktop/shared/canvas_model.h"
#include "../desktop/image_io.h"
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

// Rows of the paint layer with anything painted in column x.
static std::vector<int> painted_rows(const CanvasModel& m, int x) {
    std::vector<int> rows;
    for (int y = 0; y < NY; ++y)
        if (std::hypot(m.cv.pt_re[y * NX + x], m.cv.pt_im[y * NX + x]) > 0.0f) rows.push_back(y);
    return rows;
}

static float level_db(const CanvasModel& m, int x, int y) {
    return 20.0f * std::log10(std::hypot(m.cv.pt_re[y * NX + x], m.cv.pt_im[y * NX + x]) / m.cv.peak);
}

static void test_harmonic() {
    std::printf("Harmonic brush: painted rows sit at k f0 within one row, levels k^-p\n");
    for (int odd = 0; odd < 2; ++odd) {
        CanvasModel m;
        m.clear_all();
        m.prm.mapping = 2;
        m.brush.tool = kToolHarmonic;
        m.brush.hard = true;
        m.brush.strength = 1.0f;
        m.brush.radius = 2.0f;
        m.brush.level_db = -10.0f;
        m.brush.harm_p = 1.0f;
        m.brush.harm_odd = odd != 0;
        const int row0 = 230;  // near the bottom: many harmonics fit
        const kc::AdditiveParams a = m.prm.additive();
        const double f0 = kc::additive_row_freq(a, NY, row0);
        m.stroke_begin(100.0f, (float)row0, false);
        m.stroke_end();
        std::vector<int> rows = painted_rows(m, 100);
        // Every harmonic below the top row is painted on its nearest row.
        // High harmonics are closer than one row on the log axis and share
        // rows; a shared row keeps the lowest harmonic's level.
        std::vector<int> expect_rows;
        double worst = 0.0, worst_db = 0.0;
        int harmonics = 0;
        for (int k = 1; k <= 64; ++k) {
            if (odd && k % 2 == 0) continue;
            const double r = kc::additive_freq_row(a, NY, k * f0);
            if (r < -0.5) break;
            ++harmonics;
            const int ri = (int)std::lround(r);
            const bool found = std::find(rows.begin(), rows.end(), ri) != rows.end();
            worst = std::fmax(worst, found ? std::fabs(r - ri) : 99.0);
            if (std::find(expect_rows.begin(), expect_rows.end(), ri) != expect_rows.end()) continue;
            expect_rows.push_back(ri);
            worst_db = std::fmax(worst_db, std::fabs(level_db(m, 100, ri) - (-10.0 - 20.0 * std::log10((double)k))));
        }
        std::printf("  f0 %.1f Hz%s: %d harmonics on %zu rows (%zu expected), max row error %.2f, "
                    "level error %.1e dB\n", f0, odd ? ", odd only" : "", harmonics, rows.size(),
                    expect_rows.size(), worst, worst_db);
        CHECK(rows.size() == expect_rows.size() && worst <= 0.5 && worst_db < 1e-3,
              "harmonic rows");
    }
}

static void test_chord() {
    std::printf("Chord brush: row frequencies match the interval ratios 2^(s/12)\n");
    for (int snap = 0; snap < 2; ++snap) {
        for (int c = 0; c < kNumChords; ++c) {
            CanvasModel m;
            m.clear_all();
            m.prm.mapping = 2;
            m.prm.spec_snap = snap != 0;
            m.brush.tool = kToolChord;
            m.brush.chord = c;
            std::snprintf(m.brush.chord_custom, sizeof m.brush.chord_custom, "0, 2 4 5 7 9 11 12");
            m.brush.hard = true;
            m.brush.strength = 1.0f;
            m.brush.radius = 1.0f;
            const kc::AdditiveParams a = m.prm.additive();
            const int row0 = 180;
            const double f0 = kc::additive_row_freq(a, NY, row0);
            m.stroke_begin(64.0f, (float)row0, false);
            m.stroke_end();
            std::vector<int> rows = painted_rows(m, 64);
            const std::vector<int> st = chord_semitones(c, m.brush.chord_custom);
            // Compare each interval with the painted row's frequency ratio.
            double worst = 0.0;  // in semitones
            bool all = rows.size() == st.size();
            for (size_t i = 0; i < st.size() && all; ++i) {
                const double f = kc::additive_row_freq(a, NY, rows[rows.size() - 1 - i]);
                worst = std::fmax(worst, std::fabs(12.0 * std::log2(f / f0) - st[i]));
            }
            // One row is 12 log2(f_max / f_min) / 255 = 0.33 semitones;
            // snapped rows are exact.
            const double tol = snap ? 1e-9 : 0.5 * 12.0 * std::log2(a.f_max / a.f_min) / (NY - 1);
            if (c == 0 || c == 5 || c == kNumChords - 1)
                std::printf("  %-12s %s: %zu rows, max interval error %.3f semitones\n", kChordNames[c],
                            snap ? "snapped" : "free   ", rows.size(), worst);
            CHECK(all && worst <= tol, "chord %s", kChordNames[c]);
        }
    }
}

static void test_fading_line() {
    std::printf("Fading line: h(t) = sum g^n d(t - n D), a feedback-delay echo train\n");
    CanvasModel m;
    m.clear_all();
    m.prm.mapping = 0;
    m.prm.cell_grid = 0;  // 16 cells per row, 16 canvas cells each
    m.prm.cell_samples = 1000.0f;
    m.brush.tool = kToolFadeLine;
    m.brush.strength = 1.0f;
    m.brush.level_db = 0.0f;
    m.brush.fade_db = 6.0f;
    // Drag along row 0 from cell 0 to cell 7, with the mouse jittering.
    m.stroke_begin(5.0f, 4.0f, false);
    for (int x = 5; x <= 7 * 16 + 5; x += 3) m.stroke_to((float)x, 4.0f + (x % 5) * 0.3f);
    m.stroke_end();
    std::vector<float> h = raster_of(m, 48000.0f);
    const double g = std::pow(10.0, -6.0 / 20.0);
    double worst = 0.0;
    int count = 0;
    for (size_t n = 0; n < h.size(); ++n) {
        if (h[n] == 0.0f) continue;
        ++count;
        const int k = (int)(n / 1000);
        worst = std::fmax(worst, (n % 1000) ? 9.0 : std::fabs(h[n] / m.cv.peak - std::pow(g, k)));
    }
    std::printf("  %d echoes, every 1000 samples, max error vs g^n %.1e (g = %.4f)\n", count, worst, g);
    CHECK(count == 8 && worst < 1e-6, "fading line");
}

static void test_spatter_comb_stamp() {
    std::printf("Spatter, comb and image stamp\n");
    // Spatter: dots inside the radius, levels within the jitter, same seed = same dots.
    CanvasModel a, b;
    for (CanvasModel* m : {&a, &b}) {
        m->clear_all();
        m->brush.tool = kToolSpatter;
        m->brush.radius = 10.0f;
        m->brush.sp_density = 12;
        m->brush.sp_dot = 0.5f;
        m->brush.sp_jitter_db = 6.0f;
        m->brush.hard = true;
        m->brush.strength = 1.0f;
        m->brush.level_db = -20.0f;
        m->stroke_begin(128, 128, false);
        m->stroke_to(140, 128);
        m->stroke_end();
    }
    int dots = 0, outside = 0, off = 0;
    for (int y = 0; y < NY; ++y)
        for (int x = 0; x < NX; ++x) {
            if (std::hypot(a.cv.pt_re[y * NX + x], a.cv.pt_im[y * NX + x]) == 0.0f) continue;
            ++dots;
            if (y < 128 - 11 || y > 128 + 11 || x < 128 - 11 || x > 140 + 11) ++outside;
            const float l = level_db(a, x, y);
            if (l > -14.0f + 1e-3f || l < -26.0f - 1e-3f) ++off;
        }
    std::printf("  spatter: %d cells, %d outside the stroke, %d outside the jitter, repeatable %s\n",
                dots, outside, off, a.cv == b.cv ? "yes" : "NO");
    CHECK(dots > 12 && outside == 0 && off == 0 && a.cv == b.cv, "spatter");

    // Comb (raster, 64 cells per row): 4 teeth 8 cells apart = echoes every 8 D.
    CanvasModel m;
    m.clear_all();
    m.prm.mapping = 0;
    m.prm.cell_grid = 2;
    m.prm.cell_samples = 10.0f;
    m.brush.tool = kToolComb;
    m.brush.comb_count = 4;
    m.brush.comb_spacing = 8;
    m.brush.strength = 1.0f;
    m.brush.level_db = 0.0f;
    m.stroke_begin(2 * 4.0f, 0.0f, false);
    m.stroke_end();
    std::vector<float> h = raster_of(m, 48000.0f);
    std::vector<int> at;
    for (size_t n = 0; n < h.size(); ++n) if (h[n] != 0.0f) at.push_back((int)n);
    std::printf("  comb: echoes at");
    for (int n : at) std::printf(" %d", n);
    std::printf(" (expected 20 100 180 260)\n");
    CHECK(at == std::vector<int>({20, 100, 180, 260}), "comb");

    // Stamp: a 4 x 4 image at radius 2 (4 x 4 cells), brightness -> level.
    CanvasModel s;
    s.clear_all();
    s.brush.tool = kToolStamp;
    s.brush.radius = 2.0f;
    s.brush.strength = 1.0f;
    s.brush.level_db = -10.0f;
    std::vector<float> img = {1.0f, 0.5f, 0.25f, 0.0f, 0.1f, 0.2f, 0.3f, 0.4f,
                              0.0f, 0.0f, 1.0f, 1.0f, 0.7f, 0.0f, 0.0f, 0.05f};
    s.set_stamp(img, 4, 4);
    s.stroke_begin(50.0f, 60.0f, false);
    s.stroke_end();
    double worst = 0.0;
    int painted = 0, expect = 0;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) {
            const float v = img[j * 4 + i];
            const float mg = std::hypot(s.cv.pt_re[(58 + j) * NX + 48 + i], s.cv.pt_im[(58 + j) * NX + 48 + i]);
            if (v > 0.0f) {
                ++expect;
                if (mg > 0.0f) ++painted;
                worst = std::fmax(worst, std::fabs(level_db(s, 48 + i, 58 + j) - (-10.0 + 20.0 * std::log10(v))));
            }
        }
    std::printf("  stamp: %d of %d bright cells painted, max level error %.1e dB\n", painted, expect, worst);
    CHECK(painted == expect && worst < 1e-3, "stamp");
}

// A 24-bit BMP with grey pixels v[y * w + x] (top row first).
static bool write_bmp(const char* path, int w, int h, const std::vector<unsigned char>& v) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const int row = (3 * w + 3) & ~3;
    const std::uint32_t size = 54 + row * h;
    unsigned char hd[54] = {'B', 'M'};
    auto u32 = [&](int at, std::uint32_t x) { for (int i = 0; i < 4; ++i) hd[at + i] = (unsigned char)(x >> (8 * i)); };
    u32(2, size); u32(10, 54); u32(14, 40); u32(18, (std::uint32_t)w); u32(22, (std::uint32_t)h);
    hd[26] = 1; hd[28] = 24;
    u32(34, row * h);
    std::fwrite(hd, 1, 54, f);
    std::vector<unsigned char> line(row, 0);
    for (int y = h - 1; y >= 0; --y) {  // bottom-up
        for (int x = 0; x < w; ++x) line[3 * x] = line[3 * x + 1] = line[3 * x + 2] = v[y * w + x];
        std::fwrite(line.data(), 1, row, f);
    }
    std::fclose(f);
    return true;
}

static void test_image_converter() {
    std::printf("Image converter: load, fit, FFT; reconstruct matches the input to 8-bit rounding\n");
    // (1) A 256 x 256 picture through the whole chain.
    const int n = 256;
    std::vector<unsigned char> px(n * n);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            int v = (x * 3 + y) % 256;
            if ((x - 100) * (x - 100) + (y - 150) * (y - 150) < 50 * 50) v = 255 - v / 3;
            if (x > 200 && y < 40) v = 0;
            px[y * n + x] = (unsigned char)v;
        }
    CHECK(write_bmp("test_image.bmp", n, n, px), "write bmp");
    GreyImage gi;
    std::string err;
    const bool ok = load_image_grey("test_image.bmp", gi, err);
    std::vector<float> img;
    fit_square(gi, n, false, img);
    std::vector<unsigned char> mem(16 << 20);
    kc::Arena arena(mem.data(), mem.size());
    kc::KspaceImage k;
    k.init(arena, n, n);
    std::vector<float> re(n * n), im(n * n), mag(n * n);
    kc::KGrid g;
    g.nx = n; g.ny = n; g.re = re.data(); g.im = im.data();
    k.from_image(img.data(), g);
    k.reconstruct(g, mag.data());
    int wrong = 0;
    for (int i = 0; i < n * n; ++i) if (std::lround(mag[i] * 255.0f) != px[i]) ++wrong;
    std::printf("  256 x 256 BMP: load %s, %d of %d pixels differ after 8-bit rounding\n",
                ok ? "ok" : err.c_str(), wrong, n * n);
    CHECK(ok && gi.w == n && gi.h == n && wrong == 0, "image round trip");

    // (2) Fitting: a 512 x 256 white picture letterboxed and cropped.
    GreyImage wide;
    wide.w = 512; wide.h = 256;
    wide.v.assign(512 * 256, 1.0f);
    std::vector<float> lb, cr;
    fit_square(wide, n, false, lb);
    fit_square(wide, n, true, cr);
    int lb_bad = 0, cr_bad = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const float want = (y >= 64 && y < 192) ? 1.0f : 0.0f;
            if (std::fabs(lb[y * n + x] - want) > 1e-6f) ++lb_bad;
            if (std::fabs(cr[y * n + x] - 1.0f) > 1e-6f) ++cr_bad;
        }
    std::printf("  512 x 256 white: letterbox %d pixels off (bars rows 0-63, 192-255), crop %d off\n",
                lb_bad, cr_bad);
    CHECK(lb_bad == 0 && cr_bad == 0, "fit");

    // (3) Downscaling averages: a 2 x 2 checkerboard at 512 x 512 becomes 0.5 grey.
    GreyImage chk;
    chk.w = chk.h = 512;
    chk.v.resize(512 * 512);
    for (int y = 0; y < 512; ++y) for (int x = 0; x < 512; ++x) chk.v[y * 512 + x] = (float)((x + y) & 1);
    std::vector<float> half;
    fit_square(chk, n, false, half);
    double e = 0;
    for (float v : half) e = std::fmax(e, std::fabs(v - 0.5));
    std::printf("  512 x 512 checkerboard -> 256 x 256: max deviation from 0.5 %.1e\n", e);
    CHECK(e < 1e-6, "area average");
    CHECK(is_image_path("a/b/Photo.JPG") && is_image_path("x.png") && !is_image_path("knee.cfl"), "extensions");
    std::remove("test_image.bmp");
}

int main() {
    test_per_stroke_strength();
    test_hard_edge();
    test_undo_redo();
    test_layout();
    test_layers();
    test_pencil_and_spacing();
    test_state();
    test_harmonic();
    test_chord();
    test_fading_line();
    test_spatter_comb_stamp();
    test_image_converter();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL PAINTER TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
