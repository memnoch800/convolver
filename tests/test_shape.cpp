// Shapes against what mathematics says about them, then as responses.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "canvas_model.h"
#include "chord_ear.h"
#include "shape.h"
using namespace kcui;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)
static const double PI = 3.14159265358979;
static double ms_since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }

static ShapeMesh ball(int n) {  // points on a sphere, as a grid closed at the poles
    ShapeMesh m;
    m.p = {0, 0, 1, 0, 0, -1};
    for (int j = 1; j < n; ++j)
        for (int i = 0; i < 2 * n; ++i) {
            const double a = PI * (i + 0.5 * (j & 1)) / n, b = PI * j / n;
            m.p.insert(m.p.end(), {(float)(std::sin(b) * std::cos(a)), (float)(std::sin(b) * std::sin(a)), (float)std::cos(b)});
        }
    auto id = [&](int j, int i) { return (std::uint16_t)(j == 0 ? 0 : j == n ? 1 : 2 + (j - 1) * 2 * n + i % (2 * n)); };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < 2 * n; ++i) {
            const int o = j & 1;  // odd rows are half a step further
            if (j > 0) { for (auto q : {id(j, i), o ? id(j + 1, i + 1) : id(j + 1, i), id(j, i + 1)}) m.t.push_back(q); }
            if (j < n - 1) { for (auto q : {id(j + 1, i), id(j + 1, i + 1), o ? id(j, i) : id(j, i + 1)}) m.t.push_back(q); }
        }
    return m;
}
static void write_stl(const ShapeMesh& m, const std::string& path, bool text) {
    std::ofstream f(path, std::ios::binary);
    const std::uint32_t n = (std::uint32_t)m.t.size() / 3;
    if (text) {
        f << "solid x\n";
        for (std::uint32_t i = 0; i < n; ++i) {
            f << "facet normal 0 0 0\n outer loop\n";
            for (int k = 0; k < 3; ++k) { f << "  vertex"; for (int c = 0; c < 3; ++c) f << ' ' << 40.0f * m.p[3 * m.t[3 * i + k] + c] + 7.0f; f << "\n"; }
            f << " endloop\nendfacet\n";
        }
        f << "endsolid\n";
        return;
    }
    char head[80] = "solid, but binary";
    f.write(head, 80);
    f.write((const char*)&n, 4);
    for (std::uint32_t i = 0; i < n; ++i) {
        float t[12] = {};
        for (int k = 0; k < 9; ++k) t[3 + k] = m.p[3 * m.t[3 * i + k / 3] + k % 3] * 40.0f + 7.0f;
        f.write((const char*)t, 48);
        f.write("\0", 2);
    }
}

int main(int argc, char** argv) {
    std::vector<ShapeTone> t, u;
    std::vector<ShapeEcho> e;
    ShapeNow s;
    s.v[kSkSpeed] = 0.0f;
    // ---- notes of a sphere: sqrt(l (l + 1) / 2); with both points the same, all in phase
    shape_tones(kShSphere, s, nullptr, nullptr, t);
    for (int l = 1; l <= 20; ++l) CHECK(std::fabs(t[l - 1].ratio - std::sqrt(l * (l + 1) / 2.0)) < 1e-4, "sphere note %d", l);
    s.v[kSkDim] = 2.0f;
    shape_tones(kShSphere, s, nullptr, nullptr, t);
    for (int l = 1; l <= 20; ++l) CHECK(std::fabs(t[l - 1].ratio - l) < 1e-4, "a circle is a string: %d", l);
    // Legendre: the sum over the 2l+1 harmonics is (2l+1) P_l(cos g); check P_2 through the ratio of two angles.
    {
        ShapeNow a;
        a.v[kSkListenX] = a.v[kSkStrikeX];
        a.v[kSkStrikeY] = a.v[kSkListenY] = 0.5f;
        shape_tones(kShSphere, a, nullptr, nullptr, t);
        a.v[kSkTurn] = 60.0f;
        shape_tones(kShSphere, a, nullptr, nullptr, u);
        const double p[4] = {1, 0.5, -0.125, -0.4375};
        for (int l = 1; l <= 3; ++l) CHECK(std::fabs(u[l - 1].amp / t[l - 1].amp - p[l]) < 1e-4, "Legendre %d: %g", l, u[l - 1].amp / t[l - 1].amp);
        for (int l = 0; l < 10; ++l) CHECK(t[l].ratio == u[l].ratio, "turning keeps the notes");
    }
    // ---- boxes: brute force over all standing waves
    for (int D = 2; D <= 4; ++D) {
        ShapeNow a;
        a.v[kSkDim] = (float)D;
        shape_tones(kShCube, a, nullptr, nullptr, t);
        const double x[4] = {0.3, 0.4, 0.37, 0.61}, y[4] = {0.62, 0.57, 0.58, 0.40};
        std::map<int, double> want;
        std::vector<int> n((size_t)D, 0);
        for (;;) {
            int l = 0; double f = 1.0;
            for (int i = 0; i < D; ++i) { l += n[i] * n[i]; if (n[i]) f *= 2 * std::cos(PI * n[i] * x[i]) * std::cos(PI * n[i] * y[i]); }
            if (l && l <= 30) want[l] += f;
            int i = 0;
            while (i < D && ++n[i] > 6) n[i++] = 0;
            if (i == D) break;
        }
        size_t k = 0;
        for (auto& w : want) {
            const double amp = w.second * std::pow(w.first, -0.25 * (D - 2));
            CHECK(std::fabs(t[k].ratio - std::sqrt(w.first)) < 1e-4 && std::fabs(t[k].amp - amp) < 1e-3, "%d-cube note %d: %g %g for %g %g", D, w.first, t[k].ratio, t[k].amp, std::sqrt(w.first), amp);
            ++k;
        }
    }
    // ---- a Klein bottle lacks notes of the torus it is made of (double cover: 2 x 1)
    {
        ShapeNow a;
        a.v[kSkDim] = 2.0f;
        shape_tones(kShKlein, a, nullptr, nullptr, t);
        // lambda / pi^2: n^2 + 4 m^2, odd n only with m > 0: lowest 4 (n=2), then 5 (1,1), 8 (2,1) ...; 1 and 9 alone never
        CHECK(std::fabs(t[0].ratio - 1) < 1e-6 && std::fabs(t[1].ratio - std::sqrt(5.0 / 4)) < 1e-5 && std::fabs(t[2].ratio - std::sqrt(8.0 / 4)) < 1e-5, "Klein: %g %g %g", t[0].ratio, t[1].ratio, t[2].ratio);
        for (auto& q : t) CHECK(std::fabs(q.ratio * q.ratio * 4 - 9) > 1e-3, "no note 3 on a Klein bottle");
        shape_tones(kShTorus, a, nullptr, nullptr, u);
        CHECK(std::fabs(u[1].ratio - std::sqrt(2.0)) < 1e-5, "torus");
    }
    // ---- dimensions come in without a jump
    for (int kind : {(int)kShCube, (int)kShTorus, (int)kShKlein, (int)kShSphere})
        for (float d : {3.0f, 4.0f, 6.0f}) {
            ShapeChoice c; c.a = kind;
            ShapeNow a, b; a.v[kSkDim] = d; b.v[kSkDim] = d + 0.03f;
            std::vector<float> h, g;
            shape_response(c, a, nullptr, nullptr, 48000, 1 << 18, h);
            shape_response(c, b, nullptr, nullptr, 48000, 1 << 18, g);
            double x = 0, y = 0, z = 0;
            for (size_t i = 0; i < h.size(); ++i) x += h[i] * g[i], y += h[i] * h[i], z += g[i] * g[i];
            if (kind != kShSphere) CHECK(x / std::sqrt(y * z) > 0.95, "%s from %g on: %.3f alike", shape_name(kind), d, x / std::sqrt(y * z));
        }
    // ---- finite elements against the sphere, and the eigenvalue solver against a square drum
    {
        ShapeMesh m = ball(22);
        ShapeModes o;
        auto t0 = std::chrono::steady_clock::now();
        mesh_modes(m, 120, o);
        std::printf("mesh of %d points: %d modes in %.0f ms\n", o.n, o.m, ms_since(t0));
        int k = 0;
        for (int l = 1; l <= 6; ++l)
            for (int i = 0; i < 2 * l + 1; ++i, ++k) CHECK(std::fabs(o.lambda[k] / (l * (l + 1)) - 1) < 0.02 + 0.012 * l, "ball l=%d: %g", l, o.lambda[k]);
        // orthonormal and a real answer
        const int N = 20;
        std::vector<SparseRow> K(N * N);
        for (int j = 0; j < N; ++j) for (int i = 0; i < N; ++i) {
            auto& r = K[j * N + i]; r.j = {j * N + i}; r.v = {4};
            if (i) r.j.push_back(j * N + i - 1), r.v.push_back(-1); if (i < N - 1) r.j.push_back(j * N + i + 1), r.v.push_back(-1);
            if (j) r.j.push_back(j * N + i - N), r.v.push_back(-1); if (j < N - 1) r.j.push_back(j * N + i + N), r.v.push_back(-1);
        }
        std::vector<double> l, want; std::vector<std::vector<double>> x;
        lowest_modes(K, std::vector<double>(N * N, 1.0), 60, l, x);
        for (int a = 1; a <= N; ++a) for (int b = 1; b <= N; ++b) want.push_back(4 - 2 * std::cos(PI * a / (N + 1)) - 2 * std::cos(PI * b / (N + 1)));
        std::sort(want.begin(), want.end());
        for (int i = 0; i < 60; ++i) CHECK(std::fabs(l[i] / want[i] - 1) < 1e-3, "square drum %d: %g for %g", i, l[i], want[i]);
        for (int a = 0; a < 60; a += 7) for (int b = 0; b <= a; b += 7) { double d = 0; for (int i = 0; i < N * N; ++i) d += x[a][i] * x[b][i]; CHECK(std::fabs(d - (a == b)) < 1e-6, "orthonormal %d %d: %g", a, b, d); }
    }
    // ---- hyperbolic drum: the lowest note lies above 1/4 + (pi / R)^2 / ... and below the flat disc's share
    {
        auto t0 = std::chrono::steady_clock::now();
        const ShapeModes& o = hyperbolic_modes();
        std::printf("hyperbolic drum: %d points, %d modes, %.0f ms, lowest %g\n", o.n, o.m, ms_since(t0), o.lambda[0]);
        // Reference: solve the radial equation u'' + coth(r) u' + L u = 0, u'(0) = 0, u(3.2) = 0.
        double lo = 0.25, hi = 5;
        for (int it = 0; it < 50; ++it) {
            const double L = 0.5 * (lo + hi); double v = 1, d = 0; bool cross = false; const double h = 1e-4;
            for (double r = h; r < 3.2; r += h) { d += h * (-L * v - d / std::tanh(r)); v += h * d; if (v < 0) { cross = true; break; } }
            (cross ? hi : lo) = L;
        }
        CHECK(std::fabs(o.lambda[0] / lo - 1) < 0.04, "hyperbolic: %g for %g", o.lambda[0], lo);
        t0 = std::chrono::steady_clock::now();
        const ShapeModes& f = fractal_modes();
        std::printf("fractal drum: %d points, %d modes, %.0f ms; second / first %.3f\n", f.n, f.m, ms_since(t0), f.lambda[1] / f.lambda[0]);
        CHECK(std::fabs(f.lambda[1] / f.lambda[2] - 1) < 0.01, "the snowflake's second note is double");
    }
    // ---- polytopes: known graphs
    {
        std::vector<float> p; std::vector<int> ed;
        polytope_points(kSh24Cell, p, ed);
        CHECK(p.size() == 96 && ed.size() == 2 * 96, "24-cell: %zu points, %zu edges", p.size() / 4, ed.size() / 2);
        polytope_points(kSh600Cell, p, ed);
        CHECK(p.size() == 480 && ed.size() == 2 * 720, "600-cell: %zu points, %zu edges", p.size() / 4, ed.size() / 2);
        const ShapeModes& a = polytope_modes(kSh24Cell);  // 8 - {4 x4, 0 x9, -2 x8, -4 x2}
        CHECK(a.m == 23 && std::fabs(a.lambda[0] - 4) < 1e-4 && std::fabs(a.lambda[4] - 8) < 1e-4 && std::fabs(a.lambda[13] - 10) < 1e-4 && std::fabs(a.lambda[22] - 12) < 1e-4, "24-cell notes");
    }
    // ---- zeta
    {
        auto t0 = std::chrono::steady_clock::now();
        const auto& z = zeta_zeros();
        std::printf("%zu zeros in %.0f ms\n", z.size(), ms_since(t0));
        const double k[6] = {14.134725, 21.022040, 25.010858, 30.424876, 32.935062, 37.586178};
        for (int i = 0; i < 6; ++i) CHECK(std::fabs(z[i] - k[i]) < 1e-4, "zero %d: %f", i, z[i]);
        CHECK(std::fabs(z[99] - 236.524230) < 1e-3, "the 100th zero: %f", z[99]);
    }
    // ---- rooms: brute-force images in a cube; a Klein bottle's first echoes
    {
        ShapeNow a;
        shape_echoes(kShCube, a, nullptr, nullptr, 300, 50, e);
        std::vector<double> d;
        const double x[3] = {0.3, 0.4, 0.37}, y[3] = {0.62, 0.57, 0.58};
        for (int i = -4; i <= 4; ++i) for (int j = -4; j <= 4; ++j) for (int k = -4; k <= 4; ++k) for (int q = 0; q < 8; ++q) {
            const double u0 = 2 * i + (q & 1 ? -x[0] : x[0]) - y[0], v = 2 * j + (q & 2 ? -x[1] : x[1]) - y[1], w = 2 * k + (q & 4 ? -x[2] : x[2]) - y[2];
            d.push_back(std::sqrt(u0 * u0 + v * v + w * w));
        }
        std::sort(d.begin(), d.end());
        for (int i = 0; i < 500; ++i) CHECK(std::fabs(e[i].t - d[i]) < 1e-4, "cube echo %d: %g for %g", i, e[i].t, d[i]);
        CHECK(e.back().t > 290, "late echoes reach the end");
        shape_echoes(kShHyperbolic, a, nullptr, nullptr, 20, 50, e);
        int near = 0, far = 0;
        for (auto& q : e) near += q.t < 3.5f, far += q.t >= 3.5f && q.t < 7.0f;
        CHECK(far > 15 * near, "hyperbolic echoes multiply: %d, then %d", near, far);
        // complete? the count within r is area / area of the surface (4 pi)
        int c = 0; for (auto& q : e) c += q.t < 6.0f;
        const double expect = 2 * PI * (std::cosh(6.0) - 1) / (4 * PI);
        CHECK(std::fabs(c / expect - 1) < 0.15, "Bolza surface: %d copies within 6, expected %.0f", c, expect);
    }
    // ---- motion
    CHECK(std::fabs(shape_motion(3.3, 0) - 3.3) < 1e-5, "smooth");
    for (float m : {0.0f, 0.3f, 0.5f, 0.75f, 1.0f})
        for (double x = 0; x < 3; x += 0.01) { const double q = shape_motion(x, m); CHECK(q >= 0 && q <= x + 1.1 && q == shape_motion(x, m), "motion %g %g: %g", m, x, q); }
    // ---- STL both ways, damage, simplification
    {
        const auto dir = std::filesystem::temp_directory_path();
        const std::string f = (dir / "kc_shape_test.stl").string();
        ShapeMesh m = ball(20), q;
        std::string err;
        for (bool text : {false, true}) {
            write_stl(m, f, text);
            CHECK(load_stl(f, q, err) && q.p.size() == m.p.size() && q.t.size() == m.t.size(), "STL %d: %zu of %zu points %s", text, q.p.size() / 3, m.p.size() / 3, err.c_str());
        }
        write_stl(ball(70), f, false);
        CHECK(load_stl(f, q, err) && (int)q.p.size() / 3 <= kMeshMaxVerts && q.p.size() / 3 > 500, "simplified to %zu", q.p.size() / 3);
        ShapeModes o;
        mesh_modes(q, 40, o);
        for (int i = 0; i < 8; ++i) CHECK(std::fabs(o.lambda[i] / o.lambda[0] / (i < 3 ? 1 : 3) - 1) < 0.05, "still a ball: %g", o.lambda[i] / o.lambda[0]);
        std::ifstream in(f, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(in)), {});
        in.close();
        std::mt19937 g(1);
        for (int k = 0; k < 24; ++k) {
            std::string b = raw.substr(0, 84 + 50 * 200);
            const std::uint32_t n = k % 3 ? 200 : g();
            std::memcpy(&b[80], &n, 4);
            for (int j = 0; j < 20; ++j) b[84 + g() % (b.size() - 84)] = (char)g();
            if (k % 4 == 0) b.resize(g() % b.size());
            std::ofstream(f, std::ios::binary | std::ios::trunc) << b;
            if (load_stl(f, q, err)) { mesh_modes(q, 20, o); for (float v : o.phi) if (!std::isfinite(v)) { CHECK(false, "damage %d", k); break; } }
            else CHECK(!err.empty(), "says why");
        }
        std::filesystem::remove(f);
    }
    // ---- every shape as a response, at every corner of its knobs
    ShapeMesh m = ball(16);
    ShapeFilm film;
    film.frames = 5;
    film.px.resize(5 * kFilmW * kFilmH);
    std::mt19937 g(4);
    for (auto& v : film.px) v = (std::uint8_t)g();
    double slowest = 0;
    for (int kind = 0; kind < kShapeKinds; ++kind) {
        ShapeChoice c;
        c.a = kind;
        for (int k = 0; k < 24; ++k) {
            ShapeNow a;
            for (int i = 0; k > 1 && i < kc::kShapeKnobs; ++i) {
                const int r = (int)(g() % 4);
                a.v[i] = kc::fx_to_plain(shape_knob(i), r == 0 ? 0.0f : r == 1 ? 1.0f : (g() % 1000) / 999.0f);
            }
            if (k > 1) a.v[kSkTime] = std::min(a.v[kSkTime], 2.0f);
            a.v[kSkRoom] = k == 0 ? 0.0f : k == 1 ? 1.0f : a.v[kSkRoom];
            c.b = k == 1 ? kind : (int)(g() % kShapeKinds);
            std::vector<float> h;
            if (k == 0) shape_response(c, a, &m, &film, 48000, kMaxIrSamples, h);  // (first: once-only work)
            auto t0 = std::chrono::steady_clock::now();
            shape_response(c, a, &m, &film, k % 5 == 4 ? 192000.0f : 48000.0f, kMaxIrSamples, h);
            const double ms = ms_since(t0);
            if (k < 2) std::printf("%-18s %s %6.1f ms\n", shape_name(kind), k ? "room" : "ring", ms), slowest = std::max(slowest, ms);
            double en = 0; bool ok = true;
            for (float v : h) ok = ok && std::isfinite(v), en += (double)v * v;
            CHECK(ok && en < 1.6 && h.size() <= (size_t)kMaxIrSamples, "%s %d: energy %g", shape_name(kind), k, en);
            CHECK(k > 1 || en > 1e-3, "%s %d is silent: %g", shape_name(kind), k, en);
        }
        // Turning is smooth: a degree changes little, 40 degrees changes something.
        for (float tuned : {0.0f, 1.0f}) {
        ShapeNow a, b; b.v[kSkTurn] = 1;
        a.v[kSkHarmony] = b.v[kSkHarmony] = tuned; a.v[kSkBloom] = b.v[kSkBloom] = 0;
        std::vector<float> x, y, z;
        shape_response(c, a, &m, &film, 48000, 1 << 18, x);
        shape_response(c, b, &m, &film, 48000, 1 << 18, y);
        b.v[kSkTurn] = 40;
        shape_response(c, b, &m, &film, 48000, 1 << 18, z);
        auto alike = [](const std::vector<float>& p, const std::vector<float>& q) { double i = 0, j = 0, k = 0; for (size_t n = 0; n < p.size(); ++n) i += p[n] * q[n], j += p[n] * p[n], k += q[n] * q[n]; return i / std::sqrt(j * k + 1e-30); };
        CHECK(alike(x, y) > 0.8, "%s jumps when turned a little: %.3f", shape_name(kind), alike(x, y));
        CHECK(kind == kShFilm && tuned > 0 ? true : alike(x, z) < 0.995, "%s does not notice turning: %.4f", shape_name(kind), alike(x, z));
        }  // (the film here is noise: every chord of it is the same)
        ShapeWire w; std::vector<float> pr;
        shape_wire(kind, 3.5f, &m, w);
        shape_project(w, 30, 50, pr);
        for (int i : w.line) CHECK(i >= 0 && (size_t)(3 * i + 2) < pr.size(), "%s wire", shape_name(kind));
        for (float v : pr) if (!(std::fabs(v) < 3.5f)) { CHECK(false, "%s drawing reaches %g", shape_name(kind), v); break; }
    }
    {
        ShapeChoice c; c.a = kShMesh; std::vector<float> h;
        shape_response(c, s, nullptr, nullptr, 48000, 1000, h);
        CHECK(h.size() == 1 && h[0] == 1, "no file yet: unchanged sound");
    }
    // ---- films
    if (argc > 1) {
        const std::string dir = std::string(argv[1]) + "/films/";
        for (const char* n : {"bar.gif", "bar.mp4"}) {  // a white bar at the left for a second, then at the right
            ShapeFilm f; std::string err;
            const bool ok = load_film(dir + n, f, err);
            if (!ok) std::printf("%s: %s\n", n, err.c_str());
#if !defined(_WIN32) && !defined(__APPLE__)
            if (n[4] == 'm') { CHECK(!ok && err.find("GIF") != std::string::npos, "says what works"); continue; }
#elif defined(_WIN32)
            if (n[4] == 'm' && !ok) { std::puts("(no Media Foundation here)"); continue; }
#endif
            CHECK(ok && f.frames >= 2, "%s: %d frames", n, f.frames);
            if (!ok) continue;
            auto at = [&](int k, int x) { return (int)f.px[(size_t)k * kFilmW * kFilmH + 32 * kFilmW + x]; };
            const int last = f.frames - 1;
            CHECK(at(0, 6) > 220 && at(0, 32) < 30 && at(0, 58) < 30 && at(last, 6) < 30 && at(last, 58) > 220, "%s: %d %d %d, %d %d %d", n, at(0, 6), at(0, 32), at(0, 58), at(last, 6), at(last, 32), at(last, 58));
        }
        std::ifstream in(dir + "bar.gif", std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(in)), {});
        const std::string tmp = (std::filesystem::temp_directory_path() / "kc_film_test.gif").string();
        for (int k = 0; k < 300; ++k) {
            std::string b = raw;
            for (int j = 0; j < 1 + k % 8; ++j) b[6 + g() % (b.size() - 6)] = (char)g();
            if (k % 3 == 0) b.resize(g() % b.size());
            std::ofstream(tmp, std::ios::binary | std::ios::trunc) << b;
            ShapeFilm f; std::string err;
            if (load_film(tmp, f, err)) CHECK(f.px.size() == (size_t)f.frames * kFilmW * kFilmH, "damaged film %d", k);
        }
        std::filesystem::remove(tmp);
    }
    // ---- frames are picked evenly however many come
    for (int n : {1, 2, 64, 65, 127, 128, 129, 1000, 4097}) {
        FilmMaker mk; ShapeFilm f;
        std::vector<std::uint8_t> px(3 * 8 * 8);
        for (int i = 0; i < n; ++i) { std::fill(px.begin(), px.end(), (std::uint8_t)(250.0 * i / std::max(1, n - 1))); const int rgb[3] = {0, 1, 2}; mk.add(px.data(), 8, 8, 3, 24, rgb); }
        CHECK(mk.finish(f) && f.frames >= std::min(n, 2) && f.frames <= kFilmMax && f.px[0] <= 1, "%d frames give %d", n, f.frames);
        for (int i = 1; i < f.frames; ++i) CHECK(std::abs(f.px[(size_t)i * 4096] - 250.0 * i / f.frames) < 9 || n < 3, "%d frames: %d is %d", n, i, f.px[(size_t)i * 4096]);
    }
    // ---- the model: saved and loaded, heard, and nothing added to projects without a shape
    {
        CanvasModel a, b;
        std::vector<std::uint8_t> plain, blob;
        a.serialize(plain);
        for (int k = 0; k < kc::kShapeKnobs; ++k) {
            CHECK(std::fabs(a.fx.s.shape[k] - kc::fx_to_norm(shape_knob(k), shape_knob(k).def)) < 2e-5, "default of knob %d", k);
            a.fx.s.shape[k] = 0.1f + 0.05f * k;
        }
        a.prm.ir_source = 2;
        a.prm.shape.a = kShMesh; a.prm.shape.b = kShFilm; a.prm.shape.sync = a.prm.shape.keys = true; a.prm.shape.beats = 8;
        a.prm.shape.src[kSkMorph] = kc::kModLfo2; a.prm.shape.amt[kSkMorph] = -0.5f;
        a.cv.mesh = std::make_shared<ShapeMesh>(m); a.cv.film = std::make_shared<ShapeFilm>(film);
        a.serialize(blob);
        CHECK(blob.size() > plain.size() + 20000, "shape saved");
        CHECK(b.deserialize(blob.data(), blob.size()), "loads");
        CHECK(b.prm == a.prm, "settings"); CHECK(b.cv.mesh && b.cv.mesh->t == m.t, "mesh"); CHECK(b.cv.film && b.cv.film->px == film.px, "film"); for (int k = 0; k < kc::kShapeKnobs; ++k) CHECK(a.fx.s.shape[k] == b.fx.s.shape[k], "knob %d", k);
        CHECK(b.prm == a.prm && std::equal(a.fx.s.shape, a.fx.s.shape + kc::kShapeKnobs, b.fx.s.shape) &&
              b.cv.mesh->p == m.p && b.cv.mesh->t == m.t && b.cv.film->px == film.px, "shape comes back");
        std::vector<std::uint8_t> again; b.serialize(again);
        CHECK(again == blob, "and is the same");
        for (int k = 0; k < 400; ++k) {  // damaged
            auto d = blob;
            for (int j = 0; j < 1 + k % 5; ++j) d[plain.size() + g() % std::min<size_t>(d.size() - plain.size(), k % 2 ? 300 : d.size())] = (std::uint8_t)g();
            if (k % 4 == 0) d.resize(plain.size() + g() % (d.size() - plain.size()));
            CanvasModel q;
            if (q.deserialize(d.data(), d.size()) && k % 8 == 0) { std::vector<float> h; build_ir(q.cv, q.prm, 48000, h); for (float v : h) if (!std::isfinite(v)) { CHECK(false, "damaged %d", k); break; } }
        }
        // Length, pre-delay and tone
        Params p; p.ir_source = 2; p.decay_s = 0.05f; p.predelay_ms = 20; p.tone = 0.5f;
        std::vector<float> h; build_ir(a.cv, p, 48000, h);
        CHECK(h[500] == 0 && h[959] == 0 && h.size() > 4800 && h.size() < 48000, "length, pre-delay: %zu", h.size());
        // cables, keys, motion
        ShapeChoice c; c.keys = true; c.src[kSkDim] = kc::kModLfo1; c.amt[kSkDim] = 0.5f;
        float mod[kc::kModSources] = {}; mod[kc::kModLfo1] = 1;
        const kc::FxSettings fs;
        ShapeNow n = shape_now(c, fs.shape, mod, 0.25, 69);
        CHECK(std::fabs(n.v[kSkSize] - 440) < 0.1 && std::fabs(n.v[kSkDim] - 6) < 1e-3 && std::fabs(n.v[kSkTurn] - 90) < 0.01, "%g Hz, %g D, %g degrees", n.v[kSkSize], n.v[kSkDim], n.v[kSkTurn]);
        for (const ShapeStart& q : shape_starts()) {
            float v[kc::kShapeKnobs]; apply_shape_start(q, c, v);
            n = shape_now(c, v, nullptr, 0, -1);
            CHECK(std::fabs(n.v[kSkSize] / q.v[0] - 1) < 1e-3 && std::fabs(n.v[kSkTime] / q.v[kSkTime] - 1) < 1e-3, "%s", q.name);
            auto t0 = std::chrono::steady_clock::now();
            shape_response(c, n, nullptr, nullptr, 48000, 480000, h);
            double e = 0, pk = 0; for (float x : h) e += x * x, pk = std::max<double>(pk, std::fabs(x));
            std::printf("%-26s %6.1f ms, %5.2f s, energy %.3f, peak %.3f\n", q.name, ms_since(t0), h.size() / 48000.0, e, pk);
        }
    }
    // ---- Harmony: only notes of the scale, two different ears; the chord ear
    {
        ShapeChoice c; c.scale = kScMajor; c.key = 2;
        kc::FxSettings fs; fs.shape[kSkBloom] = 0; fs.shape[kSkHarmony] = 1;
        ShapeNow n = shape_now(c, fs.shape, nullptr, 0, -1);
        CHECK(n.pc[2] == 1 && n.pc[6] == 1 && n.pc[9] == 1 && n.pc[5] == 0 && n.pc[0] == 0, "D major");
        std::vector<float> l, r;
        shape_response(c, n, nullptr, nullptr, 48000, 1 << 17, l);
        shape_response(c, n, nullptr, nullptr, 48000, 1 << 17, r, 1);
        auto at = [&](double f) { double a = 0, b = 0; for (size_t i = 0; i < l.size(); ++i) a += l[i] * std::cos(6.283185307 * f * i / 48000), b += l[i] * std::sin(6.283185307 * f * i / 48000); return std::hypot(a, b); };
        double in = 0, off = 0;
        for (int k = 50; k < 86; ++k) { const double v = at(440 * std::pow(2.0, (k - 69) / 12.0)); (n.pc[k % 12] > 0 ? in : off) += v * v; }
        CHECK(off < 0.03 * in, "outside the scale: %g of %g", off, in);
        double a = 0, b = 0, d = 0;
        for (size_t i = 0; i < std::min(l.size(), r.size()); ++i) a += l[i] * r[i], b += l[i] * l[i], d += r[i] * r[i];
        CHECK(std::fabs(a) < 0.8 * std::sqrt(b * d) && d > 0.5 * b && d < 2 * b, "ears: %g, %g, %g", a, b, d);
        // Half way the strike is the shape's own and the tail is in the scale.
        n.v[kSkHarmony] = 0.5f;
        shape_response(c, n, nullptr, nullptr, 48000, 1 << 17, l);
        auto fits = [&](size_t from, size_t len) {
            double in2 = 0, all = 0;
            for (int q = 50 * 5; q < 86 * 5; ++q) {
                double x = 0, y = 0; const double f = 440 * std::pow(2.0, (q / 5.0 - 69) / 12.0);
                for (size_t i = 0; i < len; ++i) { const double w = (0.5 - 0.5 * std::cos(6.283185307 * i / len)) * l[from + i]; x += w * std::cos(6.283185307 * f * i / 48000), y += w * std::sin(6.283185307 * f * i / 48000); }
                const int near = (q + 2) / 5; const double v = x * x + y * y; all += v; if (n.pc[near % 12] > 0) in2 += v;
            }
            return in2 / all;
        };
        const double strike = fits(0, 6000), tail = fits(24000, 24000);
        std::printf("in the scale: strike %.2f, tail %.2f\n", strike, tail);
        CHECK(tail > 0.9 && strike < tail - 0.05, "bends into the scale: %.2f, %.2f", strike, tail);
        // A chord of plucked-like notes, then noise, then silence, through the tap.
        static kc::InputTap tap;
        ChordEar ear;
        std::vector<float> x(48000);
        auto feed = [&] { for (size_t i = 0; i < x.size(); i += 480) { tap.push(&x[i], 480); ear.tick(tap, 48000, 0.01f); } };
        auto chord = [&](std::vector<int> notes) { for (size_t i = 0; i < x.size(); ++i) { x[i] = 0; for (int q : notes) for (int h = 1; h < 7; ++h) x[i] += (float)(0.1 / h * std::sin(6.283185307 * h * 440 * std::pow(2.0, (q - 69) / 12.0) * i / 48000)); } };
        auto is = [&](std::vector<int> want, const char* what) {
            const float* w = ear.heard();
            for (int k = 0; k < 12; ++k) { const bool on = std::find(want.begin(), want.end(), k) != want.end(); CHECK(on ? w[k] > 0.4f : w[k] < 0.3f, "%s: note %d %.2f", what, k, w[k]); }
        };
        CHECK(!ear.tick(tap, 48000, 0.1f), "hears nothing yet");
        chord({57, 60, 64}); feed(); is({9, 0, 4}, "A minor");
        chord({53, 57, 60}); feed(); is({5, 9, 0}, "F major");
        for (float& v : x) v = (float)((int)(g() % 2001) - 1000) * 3e-4f;
        feed(); is({5, 9, 0}, "noise changes nothing");
        std::fill(x.begin(), x.end(), 0.0f); feed(); is({5, 9, 0}, "silence changes nothing");
    }
    std::printf(fails ? "%d FAILED\n" : "SHAPES PASSED\n", fails);
    return fails != 0;
}
