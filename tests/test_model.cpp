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
    return std::hypot(m.cv.re[i], m.cv.im[i]);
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
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL MODEL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
