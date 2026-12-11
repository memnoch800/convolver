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
            m->clear();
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
        const double d = std::fmax(max_diff(a.cv.re, b.cv.re), max_diff(a.cv.im, b.cv.im));
        const int i = 81 * NX + 100;
        const float db = 20.0f * std::log10(std::hypot(a.cv.re[i], a.cv.im[i]) / a.cv.peak);
        // From empty (-80 dB) 35 % of the way to -20 dB is -59 dB at the centre.
        std::printf("  %s edge: 1 frame vs 200 frames max diff %.2e; centre %.1f dB\n",
                    hard ? "hard" : "soft", d, db);
        CHECK(d == 0.0, "held stroke differs");
        if (hard) CHECK(std::fabs(db - (-80.0f + 0.35f * 60.0f)) < 0.05f, "hard edge level");
    }
    // A second stroke over the same cells moves them on again.
    CanvasModel m;
    m.clear();
    m.brush.hard = true;
    m.stroke_begin(50, 50, false);
    m.stroke_end();
    const float m1 = std::hypot(m.cv.re[50 * NX + 50], m.cv.im[50 * NX + 50]);
    m.stroke_begin(50, 50, false);
    m.stroke_end();
    const float m2 = std::hypot(m.cv.re[50 * NX + 50], m.cv.im[50 * NX + 50]);
    CHECK(m2 > m1, "second stroke adds");
}

static void test_hard_edge() {
    std::printf("Hard-edged brush: every cell inside the radius gets the same level\n");
    CanvasModel m;
    m.clear();
    m.brush.hard = true;
    m.brush.radius = 5.0f;
    m.brush.strength = 1.0f;
    m.brush.level_db = -20.0f;
    m.stroke_begin(128, 128, false);
    m.stroke_end();
    int inside = 0, wrong = 0, outside = 0;
    for (int y = 0; y < NY; ++y)
        for (int x = 0; x < NX; ++x) {
            const float v = std::hypot(m.cv.re[y * NX + x], m.cv.im[y * NX + x]);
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
    const std::vector<float> start = m.cv.re;
    m.stroke_begin(30, 30, false);
    m.stroke_end();
    const std::vector<float> painted = m.cv.re;
    CHECK(m.undo() && m.cv.re == start, "undo");
    CHECK(m.can_redo() && m.redo() && m.cv.re == painted, "redo");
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

int main() {
    test_per_stroke_strength();
    test_hard_edge();
    test_undo_redo();
    test_layout();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL PAINTER TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
