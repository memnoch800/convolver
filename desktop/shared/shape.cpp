#include "shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>
#include <functional>
#include <map>
#include <random>

namespace kcui {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kPhi = 1.61803398874989484820;
constexpr int kMaxDims = 8;
constexpr int kLambdaMax = 4096;  // lattice shapes: notes up to 64 times the lowest

const kc::FxParamInfo kKnobs[kc::kShapeKnobs] = {
    {"Size", 10.0f, 4000.0f, 110.0f, 1, "Hz", nullptr},
    {"Dimension", 2.0f, 8.0f, 3.0f, 0, "D", nullptr},
    {"Turn", 0.0f, 360.0f, 0.0f, 0, "deg", nullptr},
    {"Twist", 0.0f, 360.0f, 0.0f, 0, "deg", nullptr},
    {"Speed", 0.0f, 2.0f, 0.1f, 0, "turns/s", nullptr},
    {"Motion", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Ring / Room", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Morph", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Time", 0.05f, 10.0f, 1.5f, 1, "s", nullptr},
    {"Damping", 0.0f, 1.0f, 0.3f, 0, "", nullptr},
    {"Stiffness", 0.0f, 1.0f, 0.0f, 0, "", nullptr},
    {"Strike X", 0.0f, 1.0f, 0.3f, 0, "", nullptr},
    {"Strike Y", 0.0f, 1.0f, 0.4f, 0, "", nullptr},
    {"Listen X", 0.0f, 1.0f, 0.62f, 0, "", nullptr},
    {"Listen Y", 0.0f, 1.0f, 0.57f, 0, "", nullptr},
    {"Harmony", 0.0f, 1.0f, 0.5f, 0, "", nullptr},
    {"Bloom", 0.0f, 1.0f, 0.15f, 0, "", nullptr},
    {"Strike", 0.0f, 1.0f, 0.8f, 0, "", nullptr},
};

std::uint32_t hash(std::uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}

void scale_weights(int scale, int key, float* pc) {
    // Steps above the key, one bit each.
    static const int bits[kShapeScales] = {0b010010101001, 0b101010110101, 0b010110101101, 0b001010010101, 0b010010101001,
                                           0b000010000001, 0b011010101101, 0b010101010101, 0b111111111111};
    const int b = bits[std::clamp(scale, 0, (int)kShapeScales - 1)];
    for (int i = 0; i < 12; ++i) pc[((key + i) % 12 + 12) % 12] = b >> i & 1 ? 1.0f : 0.0f;
}

// Rotates the coordinate pairs (a, b), (a + 4, b + 4).
void turn_pairs(double* x, int n, double angle, std::initializer_list<std::array<int, 2>> pairs) {
    const double c = std::cos(angle), s = std::sin(angle);
    for (const auto& q : pairs)
        if (q[0] < n && q[1] < n) {
            const double a = x[q[0]], b = x[q[1]];
            x[q[0]] = c * a - s * b;
            x[q[1]] = s * a + c * b;
        }
}
// The turn of the knobs Turn and Twist in n dimensions. In three, Turn is about the
// upright axis; from four on every coordinate takes part (a double rotation).
void turn(double* x, int n, double turn_deg, double twist_deg) {
    const double a = turn_deg * kPi / 180.0, b = twist_deg * kPi / 180.0;
    turn_pairs(x, n, a, {{{0, 1}}, {{2, 3}}, {{4, 5}}, {{6, 7}}});
    turn_pairs(x, n, b, {{{0, 2}}, {{1, 3}}, {{4, 6}}, {{5, 7}}});
}

// Too many notes for the ear and the processor: above 12 times the lowest one only the
// strongest of every 280th of an octave is kept, as loud as all of them together. The limits
// are fixed in pitch, so that a new note does not change which others are heard.
void thin(std::vector<ShapeTone>& t) {
    if (t.size() < 400) return;
    std::vector<ShapeTone> o;
    o.reserve(1200);
    int bin = -1;
    float best = 0.0f, e = 0.0f;
    auto close = [&] {
        if (bin >= 0) o.back().amp = o.back().amp < 0.0f ? -std::sqrt(e) : std::sqrt(e);
    };
    for (const ShapeTone& x : t) {
        if (x.ratio < 12.0f) { o.push_back(x); continue; }
        const int b = (int)(std::log2(x.ratio / 12.0f) * 280.0f);
        if (b != bin) {
            close();
            o.push_back(x);
            bin = b;
            best = std::fabs(x.amp);
            e = 0.0f;
        } else if (std::fabs(x.amp) > best) {
            best = std::fabs(x.amp);
            o.back() = x;
        }
        e += x.amp * x.amp;
    }
    close();
    t.swap(o);
}

int whole_dims(float dim, double& frac) {
    const int d = std::clamp((int)std::floor(dim + 1e-4f), 2, kMaxDims);
    frac = std::clamp((double)dim - d, 0.0, 1.0);
    if (frac < 0.02 || d == kMaxDims) frac = 0.0;
    return d;
}

// Strike and listening point of a shape with sides, 0..1 in each dimension.
void box_points(const ShapeNow& s, double* a, double* b, bool turning) {
    static const double pa[kMaxDims] = {0, 0, 0.37, 0.61, 0.43, 0.56, 0.39, 0.58};
    static const double pb[kMaxDims] = {0, 0, 0.58, 0.40, 0.60, 0.44, 0.57, 0.42};
    for (int i = 0; i < kMaxDims; ++i) a[i] = pa[i], b[i] = pb[i];
    a[0] = s.v[kSkStrikeX]; a[1] = s.v[kSkStrikeY];
    b[0] = s.v[kSkListenX]; b[1] = s.v[kSkListenY];
    if (!turning) return;
    for (int i = 0; i < kMaxDims; ++i) b[i] -= 0.5;
    turn(b, kMaxDims, s.v[kSkTurn], s.v[kSkTwist]);
    for (int i = 0; i < kMaxDims; ++i) b[i] = std::clamp(b[i] + 0.5, 0.0, 1.0);
}

// ---- lattice shapes: torus, Moebius strip, Klein bottle, box
// lambda in units of pi^2 (a side or a loop is 1 long): box n^2, circle 4 n^2; the
// twisted pair of dimensions is solved on its double cover.
void lattice_tones(int kind, const ShapeNow& s, std::vector<ShapeTone>& out) {
    double frac = 0.0;
    const int D = whole_dims(s.v[kSkDim], frac);
    double a[kMaxDims], b[kMaxDims];
    box_points(s, a, b, kind == kShCube);
    if (kind != kShCube) {  // turning a torus slides along its loops
        b[0] += s.v[kSkTurn] / 360.0;
        b[kind == kShMoebius ? 0 : 1] += s.v[kSkTwist] / 360.0;
    }
    const bool box = kind == kShCube;
    std::vector<double> P(kLambdaMax + 1, 0.0), Q;
    std::vector<unsigned char> has(kLambdaMax + 1, 0), hq;  // whether a note exists at all
    auto factor = [&](int i, int n) {
        if (n == 0) return 1.0;
        return box ? 2.0 * std::cos(kPi * n * a[i]) * std::cos(kPi * n * b[i]) : 2.0 * std::cos(2.0 * kPi * n * (a[i] - b[i]));
    };
    auto add_dim = [&](int i) {
        Q.assign(P.size(), 0.0);
        hq.assign(P.size(), 0);
        for (int n = 0;; ++n) {
            const int l = box ? n * n : 4 * n * n;
            if (l > kLambdaMax) break;
            const double f = factor(i, n);
            for (int k = 0; k + l <= kLambdaMax; ++k)
                if (has[k]) Q[k + l] += f * P[k], hq[k + l] = 1;
        }
        P.swap(Q);
        has.swap(hq);
    };
    if (kind == kShKlein || kind == kShMoebius) {
        // (x + 1, y) is the same point as (x, 1 - y).
        for (int n = 0; n * n <= kLambdaMax; ++n) {
            const double fx = n == 0 ? 1.0 : 2.0 * std::cos(kPi * n * (a[0] - b[0]));
            for (int m = 0;; ++m) {
                const int l = n * n + (kind == kShKlein ? 4 * m * m : m * m);
                if (l > kLambdaMax) break;
                double fy = 0.0;
                bool there = false;
                if (kind == kShKlein) {
                    const double u = 2.0 * kPi * m;  // about the line y = 1/2
                    if (n % 2 == 0) fy = m ? 2.0 * std::cos(u * (a[1] - 0.5)) * std::cos(u * (b[1] - 0.5)) : 1.0, there = true;
                    else if (m) fy = 2.0 * std::sin(u * (a[1] - 0.5)) * std::sin(u * (b[1] - 0.5)), there = true;
                } else if ((n + m) % 2 == 0) {
                    fy = m ? 2.0 * std::cos(kPi * m * a[1]) * std::cos(kPi * m * b[1]) : 1.0, there = true;
                }
                if (there) P[l] += fx * fy, has[l] = 1;
            }
        }
        for (int i = 2; i < D; ++i) add_dim(i);
    } else {
        P[0] = 1.0;
        has[0] = 1;
        for (int i = 0; i < D; ++i) add_dim(i);
    }
    // A dimension on its way in: a side between 0 and 1, whose notes come down from
    // infinity. At 0 the shape is the lower one, at 1 the next.
    struct T { double l, a; };
    std::vector<T> t;
    for (int n = 0;; ++n) {
        const double l = n == 0 ? 0.0 : (box ? 1.0 : 4.0) * n * n / (frac * frac);
        if (l > kLambdaMax || (n && frac == 0.0)) break;
        const double f = frac > 0.0 ? factor(D, n) : 1.0;
        for (int k = 0; k + l <= kLambdaMax; ++k)
            if (has[k] && k + l > 0.0) t.push_back({k + l, P[k] * f});
        if (frac == 0.0) break;
    }
    std::sort(t.begin(), t.end(), [](const T& x, const T& y) { return x.l < y.l; });
    const double low = t.empty() ? 1.0 : t[0].l, e = -0.25 * std::max(0.0, D + frac - 2.0);
    out.reserve(t.size());
    for (const T& x : t) {
        const float r = (float)std::sqrt(x.l / low), g = (float)(x.a * std::pow(x.l / low, e));
        if (!out.empty() && r - out.back().ratio < 1e-6f * r) out.back().amp += g;
        else out.push_back({r, g});
    }
    thin(out);
}

// ---- sphere S^(D-1): lambda = l (l + D - 2), the sum over all harmonics of one l
// is a Gegenbauer polynomial of the angle between the two points.
double sphere_angle(const ShapeNow& s) {
    auto point = [&](float x, float y, double* p) {
        const double u = 2.0 * kPi * x, w = std::acos(std::clamp(1.0 - 2.0 * (double)y, -1.0, 1.0));
        const double q[4] = {std::sin(w) * std::cos(u), std::sin(w) * std::sin(u), std::cos(w), 0.0};
        std::copy(q, q + 4, p);
    };
    double a[4], b[4];
    point(s.v[kSkStrikeX], s.v[kSkStrikeY], a);
    point(s.v[kSkListenX], s.v[kSkListenY], b);
    turn(b, s.v[kSkDim] > 3.02f ? 4 : 3, s.v[kSkTurn], s.v[kSkTwist]);
    return std::acos(std::clamp(a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1.0, 1.0));
}
void sphere_tones(const ShapeNow& s, std::vector<ShapeTone>& out) {
    const double D = std::max(2.0f, s.v[kSkDim]), al = 0.5 * (D - 2.0), c = std::cos(sphere_angle(s));
    const double low = D - 1.0, e = -0.25 * (D - 2.0) - (D > 2.0 ? 0.25 : 0.0);
    // g_l = C_l(c) / C_l(1) obeys a recursion that is fine for al = 0 too; the number
    // of harmonics N_l grows like l^(D-2).
    double g0 = 1.0, g1 = c, N = D;
    for (int l = 1; l <= 400; ++l) {
        const double lam = l * (l + D - 2.0);
        if (lam > 64.0 * 64.0 * low) break;
        out.push_back({(float)std::sqrt(lam / low), (float)(std::min(N, 1e12) * g1 * std::pow(lam / low, e))});
        const double g2 = (2.0 * (l + al) * c * g1 - l * g0) / (l + 2.0 * al);
        g0 = g1;
        g1 = g2;
        N *= (2.0 * l + D) / (2.0 * l + D - 2.0) * (l + D - 2.0) / (l + 1.0);
    }
    thin(out);
}

// ---- shapes known at points
// Loudness of each mode under a soft mallet at the strike and the listening point.
void point_weights(const ShapeModes& m, const double* c, double width, std::vector<double>& w) {
    w.assign((std::size_t)m.n, 0.0);
    double best = 1e30, sum = 0.0;
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < m.n; ++i) {
            double d = 0.0;
            for (int k = 0; k < m.dims; ++k) {
                const double e = m.pos[(std::size_t)(i * m.dims + k)] - c[k];
                d += e * e;
            }
            if (pass == 0) best = std::min(best, d);
            else sum += w[(std::size_t)i] = std::exp(-(d - best) / (2.0 * width * width));
        }
    for (double& v : w) v /= sum;
}
void surface_points(int kind, const ShapeModes& m, const ShapeNow& s, double* a, double* b) {
    std::fill(a, a + 4, 0.0);
    std::fill(b, b + 4, 0.0);
    if (kind == kShHyperbolic || kind == kShFractal) {  // flat drums
        const double r = kind == kShHyperbolic ? 0.9 : 0.8;
        a[0] = r * (2.0 * s.v[kSkStrikeX] - 1.0); a[1] = r * (2.0 * s.v[kSkStrikeY] - 1.0);
        b[0] = r * (2.0 * s.v[kSkListenX] - 1.0); b[1] = r * (2.0 * s.v[kSkListenY] - 1.0);
        for (double* p : {a, b}) {
            const double q = std::hypot(p[0], p[1]);
            if (q > r) p[0] *= r / q, p[1] *= r / q;
        }
        turn(b, 2, s.v[kSkTurn], 0.0);
        const double in = std::cos(s.v[kSkTwist] * kPi / 180.0);  // towards the middle and out on the other side
        b[0] *= in;
        b[1] *= in;
        return;
    }
    auto dir = [](float x, float y, double* p) {
        const double u = 2.0 * kPi * x, w = std::acos(std::clamp(1.0 - 2.0 * (double)y, -1.0, 1.0));
        p[0] = std::sin(w) * std::cos(u); p[1] = std::sin(w) * std::sin(u); p[2] = std::cos(w);
    };
    dir(s.v[kSkStrikeX], s.v[kSkStrikeY], a);
    dir(s.v[kSkListenX], s.v[kSkListenY], b);
    if (m.dims == 4) a[3] = 0.35, b[3] = -0.25;
    turn(b, m.dims, s.v[kSkTurn], s.v[kSkTwist]);
}
void mode_tones(int kind, const ShapeModes& m, const ShapeNow& s, std::vector<ShapeTone>& out) {
    if (m.m == 0) return;
    double a[4], b[4];
    surface_points(kind, m, s, a, b);
    std::vector<double> wa, wb;
    const double width = m.dims == 4 ? 0.35 : 0.05;
    point_weights(m, a, width, wa);
    point_weights(m, b, width, wb);
    for (int k = 0; k < m.m; ++k) {
        const float* f = &m.phi[(std::size_t)k * m.n];
        double x = 0.0, y = 0.0;
        for (int i = 0; i < m.n; ++i) x += wa[(std::size_t)i] * f[i], y += wb[(std::size_t)i] * f[i];
        const float r = std::sqrt(m.lambda[(std::size_t)k] / m.lambda[0]);
        if (!out.empty() && r - out.back().ratio < 1e-5f * r) out.back().amp += (float)(x * y);
        else out.push_back({r, (float)(x * y)});
    }
}

// ---- knots: a wire bent into a (2, 3) to (3, 7) torus knot. The closed string has
// harmonic notes; seen from one side each is as loud as its motion along the view.
void knot_point(double u, int p, int q, double* x) {
    const double r = 0.66 + 0.28 * std::cos(q * u);
    x[0] = r * std::cos(p * u); x[1] = r * std::sin(p * u); x[2] = 0.34 * std::sin(q * u);
}
void knot_kind(const ShapeNow& s, int& p, int& q) {  // strike X chooses the knot
    static const int k[5][2] = {{2, 3}, {2, 5}, {3, 4}, {3, 5}, {3, 7}};
    const int i = std::clamp((int)(s.v[kSkStrikeX] * 5.0f), 0, 4);
    p = k[i][0]; q = k[i][1];
}
void view_dir(const ShapeNow& s, double* v) {
    const double u = 2.0 * kPi * s.v[kSkListenX], w = std::acos(std::clamp(1.0 - 2.0 * (double)s.v[kSkListenY], -1.0, 1.0));
    v[0] = std::sin(w) * std::cos(u); v[1] = std::sin(w) * std::sin(u); v[2] = std::cos(w);
    turn(v, 3, s.v[kSkTurn], s.v[kSkTwist]);
}
void knot_tones(const ShapeNow& s, std::vector<ShapeTone>& out) {
    int p, q;
    knot_kind(s, p, q);
    double v[3];
    view_dir(s, v);
    constexpr int N = 512;
    std::vector<double> f(N);
    for (int i = 0; i < N; ++i) {
        double a[3], b[3];
        knot_point(2.0 * kPi * i / N, p, q, a);
        knot_point(2.0 * kPi * (i + 1) / N, p, q, b);
        double L = 0.0, d = 0.0;
        for (int k = 0; k < 3; ++k) L += (b[k] - a[k]) * (b[k] - a[k]), d += (b[k] - a[k]) * v[k];
        const double along = d / std::sqrt(L);
        f[(std::size_t)i] = along * along * along + 0.4 * std::fabs(along);  // bends make overtones
    }
    for (int n = 1; n <= 64; ++n) {
        std::complex<double> c;
        for (int i = 0; i < N; ++i) c += f[(std::size_t)i] * std::polar(1.0, 2.0 * kPi * n * i / N);
        out.push_back({(float)n, (float)(std::abs(c) / N * std::cos(2.0 * kPi * n * s.v[kSkStrikeY]))});
    }
}

// ---- quasicrystal: the Fibonacci chain. Its diffraction peaks sit at a + b phi; the
// turn slides the window the chain is cut out with (a phason), which changes their signs.
void quasi_tones(const ShapeNow& s, std::vector<ShapeTone>& out) {
    const double shift = s.v[kSkTurn] / 360.0 + s.v[kSkListenX], sh2 = s.v[kSkTwist] / 360.0 + s.v[kSkStrikeX];
    for (int a = -40; a <= 64; ++a)
        for (int b = -40; b <= 40; ++b) {
            const double k = a + b * kPhi, c = a - b / kPhi;  // c: the same number on the hidden axis
            if (k < 0.3 || k > 48.0 || std::fabs(c) > 3.2) continue;
            const double z = 0.5 * kPi * c, w = std::fabs(z) < 1e-9 ? 1.0 : std::sin(z) / z;
            out.push_back({(float)k, (float)(w * std::cos(2.0 * kPi * c * shift) * (0.6 + 0.4 * std::cos(2.0 * kPi * k * sh2)))});
        }
    std::sort(out.begin(), out.end(), [](const ShapeTone& x, const ShapeTone& y) { return x.ratio < y.ratio; });
}

// ---- zeta: the heights of the zeros as notes. Listening at u weights zero g with
// cos(g u), the wave it adds to the primes near e^u.
void zeta_tones(const ShapeNow& s, std::vector<ShapeTone>& out) {
    const auto& z = zeta_zeros();
    const double u = 0.2 * s.v[kSkListenX] + 0.5 * s.v[kSkTurn] / 360.0, w = 0.1 * s.v[kSkStrikeX] + 0.3 * s.v[kSkTwist] / 360.0;
    for (double g : z) out.push_back({(float)(g / z[0]), (float)(std::cos(g * u) * (0.7 + 0.3 * std::cos(g * w)) * std::sqrt(z[0] / g))});
}

// ---- attractor: the Lorenz system
struct Lorenz {
    std::vector<ShapeEcho> hit;         // tops of z: time, height
    std::vector<std::array<float, 3>> tone;  // ratio, spectrum of x, of z
    std::vector<float> path;            // 3 per point, for the drawing
};
void fft(std::vector<std::complex<double>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t b = n >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> w = std::polar(1.0, -2.0 * kPi / (double)len);
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> u = 1.0;
            for (std::size_t k = 0; k < len / 2; ++k, u *= w) {
                const auto x = a[i + k], y = a[i + k + len / 2] * u;
                a[i + k] = x + y;
                a[i + k + len / 2] = x - y;
            }
        }
    }
}
const Lorenz& lorenz() {
    static const Lorenz L = [] {
        Lorenz o;
        double x = 1.0, y = 1.0, z = 20.0;
        const double dt = 0.004;
        auto step = [&] {
            auto f = [](double X, double Y, double Z, double* d) {
                d[0] = 10.0 * (Y - X); d[1] = X * (28.0 - Z) - Y; d[2] = X * Y - 8.0 / 3.0 * Z;
            };
            double a[3], b[3], c[3], d[3];
            f(x, y, z, a);
            f(x + 0.5 * dt * a[0], y + 0.5 * dt * a[1], z + 0.5 * dt * a[2], b);
            f(x + 0.5 * dt * b[0], y + 0.5 * dt * b[1], z + 0.5 * dt * b[2], c);
            f(x + dt * c[0], y + dt * c[1], z + dt * c[2], d);
            x += dt / 6.0 * (a[0] + 2 * b[0] + 2 * c[0] + d[0]);
            y += dt / 6.0 * (a[1] + 2 * b[1] + 2 * c[1] + d[1]);
            z += dt / 6.0 * (a[2] + 2 * b[2] + 2 * c[2] + d[2]);
        };
        for (int i = 0; i < 5000; ++i) step();
        constexpr int N = 32768;
        std::vector<std::complex<double>> sx(N), sz(N);
        double z1 = z, z2 = z;
        for (int i = 0; i < 400000; ++i) {
            step();
            if (i < N) {
                const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / N);
                sx[(std::size_t)i] = w * x / 20.0;
                sz[(std::size_t)i] = w * (z - 23.5) / 20.0;
            }
            if (i < 9000 && i % 4 == 0)
                for (double v : {x / 30.0, y / 30.0, (z - 25.0) / 30.0}) o.path.push_back((float)v);
            if (z1 > z2 && z1 >= z) o.hit.push_back({(float)(i * dt), (float)((z1 - 23.5) / 20.0 * (x > 0 ? 1.0 : -1.0))});
            z2 = z1;
            z1 = z;
        }
        fft(sx);
        fft(sz);
        // One note per group of bins; the lowest is one turn round a lobe (about 1.5 Hz in its own time).
        const double base = 1.3 * N * dt;
        for (double c = base; c < 48.0 * base && c < N / 2 - 4; c *= 1.018) {
            const int b0 = (int)c, b1 = std::max(b0 + 1, (int)(c * 1.018));
            double top = 0.0, px = 0.0, pz = 0.0;
            int at = b0;
            for (int b = b0; b < b1; ++b) {
                const double e = std::norm(sx[(std::size_t)b]) + std::norm(sz[(std::size_t)b]);
                px += std::norm(sx[(std::size_t)b]);
                pz += std::norm(sz[(std::size_t)b]);
                if (e > top) top = e, at = b;
            }
            o.tone.push_back({(float)(at / base), (float)std::sqrt(px), (float)std::sqrt(pz)});
        }
        for (auto& t : o.tone) t[0] = std::max(1.0f, t[0]);
        return o;
    }();
    return L;
}
void attractor_tones(const ShapeNow& s, std::vector<ShapeTone>& out) {
    const double a = s.v[kSkTurn] * kPi / 180.0, b = s.v[kSkTwist] * kPi / 180.0;
    int i = 0;
    for (const auto& t : lorenz().tone) {
        const double k = ++i * (0.05 + 0.2 * s.v[kSkListenX]);  // every note takes the turn at its own place
        out.push_back({t[0], (float)((t[1] * std::cos(a + k) + t[2] * std::sin(a + k)) * std::cos(0.5 * b + 0.3 * k * s.v[kSkStrikeX]) *
                                     std::pow((double)t[0], 0.8))});
    }
}

// ---- film: rows are notes (10 to the octave, low at the bottom), seen through a slit
// at Listen X; the turn runs the film.
void film_frame(const ShapeFilm& f, const ShapeNow& s, std::vector<float>& px) {
    const double at = (s.v[kSkTurn] / 360.0 - std::floor(s.v[kSkTurn] / 360.0)) * f.frames;
    const int i = std::min((int)at, f.frames - 1), j = (i + 1) % f.frames;
    const float t = (float)(at - i);
    px.resize((std::size_t)kFilmW * kFilmH);
    for (int k = 0; k < kFilmW * kFilmH; ++k)
        px[(std::size_t)k] = ((1.0f - t) * f.px[(std::size_t)(i * kFilmW * kFilmH + k)] + t * f.px[(std::size_t)(j * kFilmW * kFilmH + k)]) / 255.0f;
}
void film_tones(const ShapeFilm& f, const ShapeNow& s, std::vector<ShapeTone>& out) {
    std::vector<float> px;
    film_frame(f, s, px);
    float w[kFilmW], sum = 0.0f;
    for (int x = 0; x < kFilmW; ++x) {
        const float d = ((x + 0.5f) / kFilmW - s.v[kSkListenX]) / 0.12f;
        sum += w[x] = std::exp(-0.5f * d * d);
    }
    for (int r = 0; r < kFilmH; ++r) {
        const float* q = &px[(std::size_t)((kFilmH - 1 - r) * kFilmW)];
        float a = 0.0f;
        for (int x = 0; x < kFilmW; ++x) a += w[x] * q[x];
        a /= sum;
        out.push_back({std::pow(2.0f, r / 10.0f), a * a * (r % 2 ? -1.0f : 1.0f)});
    }
}

// ------------------------------------------------------------------ echoes
// Late echoes: random times, the energy per unit of time of the listed ones.
void add_late(std::vector<ShapeEcho>& e, float t_end, float t_max, float rate) {
    std::sort(e.begin(), e.end(), [](const ShapeEcho& a, const ShapeEcho& b) { return a.t < b.t; });
    if (t_end >= t_max || !(t_end > 0.0f)) return;
    double en = 0.0;
    for (const ShapeEcho& x : e)
        if (x.t > 0.5f * t_end) en += (double)x.amp * x.amp;
    if (!(en > 0.0)) en = 1.0;
    const float amp = (float)std::sqrt(en / (0.5 * t_end) / rate);
    std::mt19937 g(7);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (float t = t_end; t < t_max; t += 2.0f * u(g) / rate) e.push_back({t, u(g) < 0.5f ? amp : -amp});
}

// Images of the strike point in flat space.
void lattice_echoes(int kind, const ShapeNow& s, float t_max, float rate, std::vector<ShapeEcho>& out) {
    double frac = 0.0;
    const int D0 = whole_dims(s.v[kSkDim], frac), D = D0 + (frac > 0.0);
    double a[kMaxDims], b[kMaxDims];
    box_points(s, a, b, kind == kShCube);
    if (kind != kShCube) {
        b[0] += s.v[kSkTurn] / 360.0;
        b[kind == kShMoebius ? 0 : 1] += s.v[kSkTwist] / 360.0;
    }
    const bool twisted = kind == kShKlein || kind == kShMoebius;
    double R = 0.0;
    std::vector<double> off[kMaxDims][2];  // squared distances per dimension; [1]: after an odd number of twists
    std::vector<ShapeEcho> e;
    for (double r = 0.5; r <= t_max * 1.3; r *= 1.15) {
        for (int i = 0; i < D; ++i) {
            const double L = i == D0 ? std::max(frac, 0.1) : 1.0;
            for (int odd = 0; odd < 2; ++odd) {
                off[i][odd].clear();
                const int N = (int)(r / L) + 2;
                const double y = odd && i == 1 ? 1.0 - a[i] : a[i];
                for (int n = -N; n <= N; ++n) {
                    if (kind == kShCube || (kind == kShMoebius && i == 1)) {
                        for (double sg : {1.0, -1.0}) {
                            const double d = L * (2.0 * n + sg * y - b[i]);
                            off[i][odd].push_back(d * d);
                        }
                    } else if (!(twisted && i == 0) || ((n % 2 != 0) == (odd == 1))) {
                        const double d = L * (n + y - b[i]);
                        off[i][odd].push_back(d * d);
                    }
                }
                std::sort(off[i][odd].begin(), off[i][odd].end());
            }
        }
        std::vector<ShapeEcho> f;
        bool full = false;
        const double r2 = r * r, p = -0.5 * (D0 + frac - 1.0);
        for (int odd = 0; odd < (twisted ? 2 : 1); ++odd) {
            std::function<void(int, double)> go = [&](int i, double d2) {
                if (i == D) {
                    f.push_back({(float)std::sqrt(d2), (float)std::pow(std::max(d2, 0.02), 0.5 * p)});
                    full = f.size() > 12000;
                    return;
                }
                for (double v : off[i][odd]) {
                    if (d2 + v > r2 || full) return;
                    go(i + 1, d2 + v);
                }
            };
            go(0, 0.0);
        }
        if (full && !e.empty()) break;
        e.swap(f);
        R = r;
        if (e.size() > 4000) break;
    }
    add_late(e, (float)R, t_max, rate);
    out.swap(e);
}

void sphere_echoes(const ShapeNow& s, float t_max, std::vector<ShapeEcho>& out) {
    // Sound runs round the sphere both ways and meets again at every pass.
    const double g = sphere_angle(s) / kPi, D = s.v[kSkDim];
    const float amp = (float)std::pow(std::max(0.05, std::sin(kPi * g)), -0.5 * (D - 2.0));
    for (int k = 0; 2 * k < t_max; ++k) {
        out.push_back({(float)(2 * k + g), amp});
        out.push_back({(float)(2 * k + 2 - g), amp});
    }
    std::sort(out.begin(), out.end(), [](const ShapeEcho& a, const ShapeEcho& b) { return a.t < b.t; });
}

// The Bolza surface: the regular octagon with angles of 45 degrees, opposite sides
// joined. Echoes are the images of the strike point under its group.
void hyperbolic_echoes(const ShapeNow& s, float t_max, float rate, std::vector<ShapeEcho>& out) {
    using C = std::complex<double>;
    struct G { C a, b; };
    static const std::vector<G> group = [] {
        const double r2 = std::sqrt(2.0), al = std::sqrt(r2 - 1.0);
        std::vector<G> gen, all{{1.0, 0.0}};
        for (int k = 0; k < 8; ++k) gen.push_back({1.0 + r2, (2.0 + r2) * al * std::polar(1.0, k * kPi / 4.0)});
        std::size_t from = 0;
        for (int depth = 0; depth < 4; ++depth) {
            const std::size_t to = all.size();
            for (std::size_t i = from; i < to; ++i)
                for (const G& g : gen) {
                    const G n{all[i].a * g.a + all[i].b * std::conj(g.b), all[i].a * g.b + all[i].b * std::conj(g.a)};
                    bool known = false;  // up to the sign
                    for (std::size_t j = depth ? (from > 400 ? from - 400 : 0) : 0; j < all.size() && !known; ++j)
                        known = std::min(std::abs(all[j].a - n.a) + std::abs(all[j].b - n.b),
                                         std::abs(all[j].a + n.a) + std::abs(all[j].b + n.b)) < 1e-6 * std::abs(n.a);
                    if (!known) all.push_back(n);
                }
            from = to;
        }
        return all;
    }();
    auto disc = [](float x, float y) {
        C z(1.2 * x - 0.6, 1.2 * y - 0.6);
        return z;
    };
    const C z = disc(s.v[kSkStrikeX], s.v[kSkStrikeY]);
    const double in = std::cos(s.v[kSkTwist] * kPi / 180.0);
    const C w = disc(s.v[kSkListenX], s.v[kSkListenY]) * std::polar(in, s.v[kSkTurn] * kPi / 180.0);
    std::vector<ShapeEcho> e;
    for (const G& g : group) {
        const C q = (g.a * z + g.b) / (std::conj(g.b) * z + std::conj(g.a));
        const double u = std::min(std::abs((q - w) / (1.0 - std::conj(w) * q)), 1.0 - 1e-15);
        const double d = std::log((1.0 + u) / (1.0 - u));  // distance
        if (d < 9.0) e.push_back({(float)d, (float)(1.0 / std::sqrt(std::sinh(std::max(d, 0.1))))});
    }
    // Complete up to about the distance four copies away in any direction.
    const float end = 7.0f;
    e.erase(std::remove_if(e.begin(), e.end(), [&](const ShapeEcho& x) { return x.t > end; }), e.end());
    add_late(e, end, t_max, rate);
    // The number of echoes grows like e^t: after the first ones the field is dense at once.
    out.swap(e);
}

// Points that scatter: from the strike point to a point, on to others, each time some of
// it reaches the listener.
void scatter_echoes(const std::vector<float>& pos, int n, int dims, const double* a, const double* b, double scale, float t_max,
                    float rate, std::vector<ShapeEcho>& out) {
    if (n <= 0) return;
    auto dist = [&](int i, const double* c) {
        double d = 0.0;
        for (int k = 0; k < dims; ++k) {
            const double e = pos[(std::size_t)(i * dims + k)] - c[k];
            d += e * e;
        }
        return std::sqrt(d);
    };
    const int first = std::min(n, 600);
    std::mt19937 g(11);
    double t_end = 0.0;
    std::vector<ShapeEcho> e;
    for (int q = 0; q < first; ++q) {
        const int i = (int)((long long)q * n / first);
        const double d1 = dist(i, a), d2 = dist(i, b);
        e.push_back({(float)(scale * (d1 + d2)), (float)(1.0 / std::sqrt((double)first) / ((0.3 + d1) * (0.3 + d2)))});
        // Two more bounces, each to a random point.
        double d = d1, amp = 1.0;
        int at = i;
        for (int k = 0; k < 2; ++k) {
            const int to = (int)(g() % (unsigned)n);
            double c[8];
            for (int j = 0; j < dims; ++j) c[j] = pos[(std::size_t)(to * dims + j)];
            d += dist(at, c);
            at = to;
            amp *= 0.8;
            const double l = dist(at, b);
            e.push_back({(float)(scale * (d + l)), (float)((g() & 1 ? 1 : -1) * amp / std::sqrt((double)first) / (0.3 + l))});
        }
        t_end = std::max(t_end, scale * (d1 + d2));
    }
    add_late(e, (float)(2.0 * t_end), t_max, rate);
    std::sort(e.begin(), e.end(), [](const ShapeEcho& x, const ShapeEcho& y) { return x.t < y.t; });
    out.swap(e);
}

void quasi_echoes(const ShapeNow& s, float t_max, std::vector<ShapeEcho>& out) {
    const double sh = s.v[kSkTurn] / 360.0 + s.v[kSkListenX], g = s.v[kSkTwist] / 360.0 + s.v[kSkStrikeX];
    double t = 0.25;
    for (int n = 1; t < t_max; ++n) {
        const double c = (n + sh) / kPhi, f = c - std::floor(c);
        out.push_back({(float)t, (float)(0.6 + 0.4 * std::cos(2.0 * kPi * (f + g)))});
        t += f < 1.0 / kPhi ? 1.0 : 1.0 / kPhi;  // long and short steps in Fibonacci order
    }
}

void zeta_echoes(const ShapeNow& s, float t_max, float rate, std::vector<ShapeEcho>& out) {
    // The primes: an echo at log p (and log p^k) with weight log p / sqrt(p^k), the
    // other side of the explicit formula.
    static const std::vector<ShapeEcho> primes = [] {
        constexpr int N = 60000;
        std::vector<unsigned char> comp(N + 1, 0);
        std::vector<ShapeEcho> e;
        for (int p = 2; p <= N; ++p) {
            if (comp[(std::size_t)p]) continue;
            for (long long q = (long long)p * p; q <= N; q += p) comp[(std::size_t)q] = 1;
            for (long long q = p; q <= N; q *= p) e.push_back({(float)std::log((double)q), (float)(std::log((double)p) / std::sqrt((double)q))});
        }
        std::sort(e.begin(), e.end(), [](const ShapeEcho& a, const ShapeEcho& b) { return a.t < b.t; });
        return e;
    }();
    const double a = s.v[kSkTurn] * kPi / 180.0, k = 3.0 + 6.0 * s.v[kSkListenX], stretch = 20.0;
    for (const ShapeEcho& p : primes) out.push_back({(float)(stretch * p.t), (float)(p.amp * (0.7 + 0.3 * std::cos(a + k * p.t)))});
    add_late(out, (float)(stretch * std::log(60000.0)), t_max, rate);
}

}  // namespace

// ------------------------------------------------------------------ names and knobs
const char* shape_name(int k) {
    static const char* n[kShapeKinds] = {"Sphere", "Torus", "M\xc3\xb6" "bius strip", "Klein bottle", "Hypercube", "24-cell", "600-cell",
                                         "Hyperbolic", "Your 3D file", "Your film", "Lorenz attractor", "Fractal drum",
                                         "Quasicrystal", "Knot", "Zeta zeros"};
    return k >= 0 && k < kShapeKinds ? n[k] : "?";
}
const char* shape_help(int k) {
    static const char* n[kShapeKinds] = {
        "Ring: the overtones of a bubble. Room: sound runs round it and meets itself again, a flutter echo.",
        "A space that wraps round: leave on one side, come back on the other. Turn slides the listener along it.",
        "A strip with one side and one edge. Half of an ordinary strip's notes are missing.",
        "A torus glued with a twist, so it has no inside. Some of the torus's notes cannot exist on it.",
        "From a square (2) over a cube (3) to eight dimensions. More dimensions crowd the notes until they blur.",
        "A 4D crystal of 24 octahedra with no cousin in 3D: a few pure, widely spaced notes.",
        "A 4D crystal of 600 tetrahedra on 120 points.",
        "Space that gets roomier the further you go. Ring: a drum in it. Room: the Bolza surface, whose echoes multiply.",
        "An STL file: struck like a bell, or as a room that scatters sound.",
        "A GIF or MP4. Ring: each row of pixels is a note, bright is loud. Room: pixels are echoes, read like a page. Speed runs the film.",
        "Lorenz's butterfly. Ring: its spectrum. Room: an echo every time it swings round, never in the same rhythm.",
        "A drum with Koch's snowflake as its rim, infinitely long in theory.",
        "Order without repetition (the Fibonacci chain): notes and echoes in golden-ratio steps.",
        "A wire tied into a knot; Strike X picks which. What you hear depends on the side you listen from.",
        "Ring: the zeros of the Riemann zeta function as notes. Room: the primes as echoes. Mathematically, two sides of one thing.",
    };
    return k >= 0 && k < kShapeKinds ? n[k] : "";
}
const kc::FxParamInfo& shape_knob(int k) { return kKnobs[std::clamp(k, 0, kc::kShapeKnobs - 1)]; }
bool shape_uses(int kind, int k) {
    if (k == kSkDim) return kind == kShSphere || kind == kShTorus || kind == kShMoebius || kind == kShKlein || kind == kShCube;
    if (k == kSkTwist) return kind != kShFilm;
    if (k == kSkStrikeX || k == kSkStrikeY || k == kSkListenY)
        return !(kind == kShFilm || (k != kSkStrikeX && (kind == kShQuasi || kind == kShZeta || kind == kShAttractor)));
    return true;
}
const std::vector<ShapeStart>& shape_starts() {
    //                                                 size  dim   turn twist speed motion room morph time damp stiff
    static const std::vector<ShapeStart> s = {
        {"Turning cube", "A cube of sound, slowly turning.", kShCube, kShTorus, 0, {110, 3, 0, 0, 0.14f, 0, 0, 0, 1.3f, 0.25f, 0}, 0.50f, 0.15f, kScFollow},
        {"Hypercube cloud", "Five dimensions: so many notes that they blur into a shimmer.", kShCube, kShKlein, 0, {98, 5, 0, 0, 0.18f, 0, 0, 0, 3.0f, 0.15f, 0}, 0.60f, 0.70f, kScFollow},
        {"Klein drone", "A low bottle with no inside, gliding.", kShKlein, kShTorus, 0, {55, 2, 0, 0, 0.10f, 0, 0.15f, 0, 5.0f, 0.3f, 0}, 0.40f, 0.60f, kScFollow},
        {"4D bells", "The 600-cell, struck like metal.", kSh600Cell, kSh24Cell, 0, {330, 3, 0, 0, 0.25f, 0, 0, 0, 3.0f, 0.25f, 0.6f}, 0.30f, 0.00f, kScFollow},
        {"Stepping torus", "Sixteen steps a turn, one turn every four beats.", kShTorus, kShCube, 4, {147, 3, 0, 0, 0.1f, 0.5f, 0, 0, 1.4f, 0.2f, 0}, 0.55f, 0.00f, kScMinorPenta},
        {"Glitch crystal", "A quasicrystal that jumps in time with the beat.", kShQuasi, kSh24Cell, 2, {196, 3, 0, 0, 0.1f, 1.0f, 0, 0, 1.0f, 0.1f, 0.2f}, 0.35f, 0.00f, kScMinorPenta},
        {"Hyperbolic cavern", "A room that gets roomier the further the sound goes.", kShHyperbolic, kShSphere, 0, {45, 3, 0, 0, 0.05f, 0, 0.6f, 0, 4.0f, 0.4f, 0}, 0.50f, 0.20f, kScFollow},
        {"Cube room", "An ordinary room, to compare.", kShCube, kShSphere, 0, {17, 3, 0, 0, 0, 0, 1.0f, 0, 1.2f, 0.5f, 0}, 0.00f, 0.00f, kScFollow},
        {"Room in six dimensions", "Six walls more than usual.", kShCube, kShSphere, 0, {17, 6, 0, 0, 0.05f, 0, 1.0f, 0, 2.5f, 0.4f, 0}, 0.00f, 0.10f, kScFollow},
        {"Butterfly echoes", "Lorenz's chaos as an echo that never repeats.", kShAttractor, kShQuasi, 0, {12, 3, 0, 0, 0.05f, 0, 1.0f, 0, 3.0f, 0.3f, 0}, 0.00f, 0.00f, kScFollow},
        {"Prime echoes", "An echo at the logarithm of every prime.", kShZeta, kShQuasi, 0, {20, 3, 0, 0, 0.1f, 0, 1.0f, 0, 3.0f, 0.4f, 0}, 0.00f, 0.00f, kScFollow},
        {"Zeta choir", "The zeros of the zeta function, singing.", kShZeta, kShKnot, 0, {110, 3, 0, 0, 0.12f, 0, 0, 0, 3.0f, 0.2f, 0}, 0.70f, 0.60f, kScFollow},
        {"Snowflake drum", "A drum with an endless rim.", kShFractal, kShHyperbolic, 0, {90, 3, 0, 0, 0.15f, 0, 0, 0, 0.8f, 0.2f, 0}, 0.35f, 0.00f, kScMinorPenta},
        {"Sphere into Klein bottle", "Turn Morph, or plug an LFO into it.", kShSphere, kShKlein, 0, {110, 3, 0, 0, 0.12f, 0, 0, 0.5f, 2.0f, 0.25f, 0}, 0.50f, 0.30f, kScFollow},
    };
    return s;
}
void apply_shape_start(const ShapeStart& s, ShapeChoice& c, float* knobs) {
    const ShapeChoice was = c;
    c = ShapeChoice();
    c.keys = was.keys;
    c.scale = s.scale;
    c.key = was.key;
    c.a = s.a;
    c.b = s.b;
    c.sync = s.beats > 0.0f;
    if (c.sync) c.beats = s.beats;
    for (int k = 0; k < kc::kShapeKnobs; ++k)
        knobs[k] = kc::fx_to_norm(kKnobs[k], k < kSkStrikeX ? s.v[k] : k == kSkHarmony ? s.harmony : k == kSkBloom ? s.bloom : k == kSkHit && !(s.v[kSkRoom] < 1.0f) ? 0.0f : kKnobs[k].def);  // (nobody strikes a room)
}
bool ShapeChoice::operator==(const ShapeChoice& o) const {
    return a == o.a && b == o.b && sync == o.sync && beats == o.beats && keys == o.keys && scale == o.scale && key == o.key &&
           std::equal(src, src + kc::kShapeKnobs, o.src) && std::equal(amt, amt + kc::kShapeKnobs, o.amt);
}
ShapeNow::ShapeNow() {
    for (int k = 0; k < kc::kShapeKnobs; ++k) v[k] = kKnobs[k].def;
    scale_weights(kScMinorPenta, 9, pc);
}
double shape_motion(double turns, float m) {
    if (!(m > 0.01f)) return turns;
    const double x = turns * 16.0, i = std::floor(x), f = x - i;
    // Up to 0.5 the glide between steps gets shorter; above, steps jump anywhere.
    const double glide = std::max(0.02, 1.0 - 2.0 * m), g = std::clamp(f / glide, 0.0, 1.0);
    auto place = [&](double k) {
        const std::uint32_t h = hash((std::uint32_t)(std::int64_t)k * 2654435761u + 17u);
        const double jump = std::clamp((m - 0.5) * 2.0, 0.0, 1.0);
        return (h & 1023) / 1024.0 < jump ? k / 16.0 + (double)(h >> 12 & 15) / 16.0 : k / 16.0;
    };
    return place(i) * (1.0 - g) + place(i + 1.0) * g;
}

const char* shape_scale_name(int s) {
    static const char* const n[kShapeScales] = {"What you play", "Major", "Minor", "Major pentatonic", "Minor pentatonic", "Fifths",
                                                "Dorian", "Whole tones", "Every semitone"};
    return n[std::clamp(s, 0, (int)kShapeScales - 1)];
}

// ------------------------------------------------------------------ both ways
void shape_tones(int kind, const ShapeNow& s, const ShapeMesh* mesh, const ShapeFilm* film, std::vector<ShapeTone>& out) {
    out.clear();
    switch (kind) {
        case kShSphere: sphere_tones(s, out); break;
        case kShTorus: case kShMoebius: case kShKlein: case kShCube: lattice_tones(kind, s, out); break;
        case kSh24Cell: case kSh600Cell: mode_tones(kind, polytope_modes(kind), s, out); break;
        case kShHyperbolic: mode_tones(kind, hyperbolic_modes(), s, out); break;
        case kShFractal: mode_tones(kind, fractal_modes(), s, out); break;
        case kShMesh:
            if (mesh) {
                // The last mesh's notes are kept: they take a moment to find.
                static thread_local std::pair<const ShapeMesh*, ShapeModes> kept{nullptr, {}};
                static thread_local std::vector<float> key;
                if (kept.first != mesh || key != mesh->p) {
                    mesh_modes(*mesh, 120, kept.second);
                    kept.first = mesh;
                    key = mesh->p;
                }
                mode_tones(kind, kept.second, s, out);
            }
            break;
        case kShFilm: if (film && film->frames > 0) film_tones(*film, s, out); break;
        case kShAttractor: attractor_tones(s, out); break;
        case kShQuasi: quasi_tones(s, out); break;
        case kShKnot: knot_tones(s, out); break;
        case kShZeta: zeta_tones(s, out); break;
        default: break;
    }
}

void shape_echoes(int kind, const ShapeNow& s, const ShapeMesh* mesh, const ShapeFilm* film, float t_max, float rate,
                  std::vector<ShapeEcho>& out) {
    out.clear();
    double a[4], b[4];
    switch (kind) {
        case kShSphere: sphere_echoes(s, t_max, out); break;
        case kShTorus: case kShMoebius: case kShKlein: case kShCube: lattice_echoes(kind, s, t_max, rate, out); break;
        case kShHyperbolic: hyperbolic_echoes(s, t_max, rate, out); break;
        case kSh24Cell: case kSh600Cell: case kShFractal: {
            const ShapeModes& m = kind == kShFractal ? fractal_modes() : polytope_modes(kind);
            surface_points(kind, m, s, a, b);
            scatter_echoes(m.pos, m.n, m.dims, a, b, 1.5, t_max, rate, out);
            break;
        }
        case kShMesh:
            if (mesh) {
                ShapeModes m;
                m.dims = 3;
                surface_points(kind, m, s, a, b);
                for (int k = 0; k < 3; ++k) a[k] *= 0.35, b[k] *= 0.45;  // inside
                scatter_echoes(mesh->p, (int)mesh->p.size() / 3, 3, a, b, 3.0, t_max, rate, out);
            }
            break;
        case kShKnot: {
            int p, q;
            knot_kind(s, p, q);
            std::vector<float> w(3 * 400);
            for (int i = 0; i < 400; ++i) {
                double x[3];
                knot_point(2.0 * kPi * i / 400, p, q, x);
                for (int k = 0; k < 3; ++k) w[(std::size_t)(3 * i + k)] = (float)x[k];
            }
            view_dir(s, b);
            a[0] = 0.0; a[1] = 0.0; a[2] = 2.0 * s.v[kSkStrikeY] - 1.0;
            for (int k = 0; k < 3; ++k) b[k] *= 1.6;
            scatter_echoes(w, 400, 3, a, b, 3.0, t_max, rate, out);
            break;
        }
        case kShFilm:
            if (film && film->frames > 0) {
                std::vector<float> px;
                film_frame(*film, s, px);
                // Read like a page, in the time the sound lasts.
                for (int i = 0; i < kFilmW * kFilmH; ++i) {
                    const float v = px[(std::size_t)i];
                    if (v > 0.02f) out.push_back({0.7f * t_max * i / (kFilmW * kFilmH), v * v * (hash((std::uint32_t)i) & 1 ? 1.0f : -1.0f)});
                }
            }
            break;
        case kShAttractor: {
            const double w = s.v[kSkTurn] * kPi / 180.0;
            const auto& hit = lorenz().hit;
            const std::size_t from = (std::size_t)(s.v[kSkListenX] * 40.0f);  // where on the butterfly it starts
            for (std::size_t i = from; i < hit.size(); ++i) {
                const float t = 2.5f * (hit[i].t - hit[from].t) + 0.5f;
                if (t > t_max) break;
                out.push_back({t, (float)(hit[i].amp * (0.65 + 0.35 * std::cos(w + 2.4 * (double)(i - from))))});
            }
            break;
        }
        case kShQuasi: quasi_echoes(s, t_max, out); break;
        case kShZeta: zeta_echoes(s, t_max, rate, out); break;
        default: break;
    }
}

// ------------------------------------------------------------------ rendering
namespace {
// Sum of decaying sines, eight at a time: amp sin(w n) e^(-n / tau).
struct Partial { float w, tau, amp, phase = 0.0f; };
void render_partials(const std::vector<Partial>& ps, std::vector<float>& h) {
    const int N = (int)h.size();
    constexpr int kLanes = 8, kRun = 256;
    std::vector<Partial> p(ps);
    std::sort(p.begin(), p.end(), [](const Partial& a, const Partial& b) { return a.tau > b.tau; });  // equal lengths together
    for (std::size_t at = 0; at < p.size(); at += kLanes) {
        const int lanes = (int)std::min<std::size_t>(kLanes, p.size() - at);
        const int len = std::min(N, (int)(9.0f * p[at].tau) + 1);  // to -78 dB
        float cr[kLanes] = {}, ci[kLanes] = {}, re[kLanes] = {}, im[kLanes] = {};
        for (int l = 0; l < lanes; ++l) {
            const Partial& q = p[at + (std::size_t)l];
            const float d = std::exp(-1.0f / q.tau);
            cr[l] = d * std::cos(q.w);
            ci[l] = d * std::sin(q.w);
        }
        for (int n0 = 0; n0 < len; n0 += kRun) {
            for (int l = 0; l < lanes; ++l) {  // exact again at every run
                const Partial& q = p[at + (std::size_t)l];
                const float e = q.amp * std::exp(-(float)n0 / q.tau);
                const double ph = (double)q.w * n0 + q.phase;
                re[l] = e * (float)std::cos(ph);
                im[l] = e * (float)std::sin(ph);
            }
            const int n1 = std::min(len, n0 + kRun);
            for (int n = n0; n < n1; ++n) {
                float s = 0.0f;
                for (int l = 0; l < kLanes; ++l) {
                    s += im[l];
                    const float r = re[l] * cr[l] - im[l] * ci[l];
                    im[l] = re[l] * ci[l] + im[l] * cr[l];
                    re[l] = r;
                }
                h[(std::size_t)n] += s;
            }
        }
    }
}

// A note that starts at one pitch and bends into another, swelling in at its own pace:
// amp e^(-n / tau) (1 - e^(-n / attack)) sin(phase(n)), w(n) = w1 + (w0 - w1) e^(-n / glide).
struct Voice { float w0, w1, glide, tau, attack, amp, phase; };
void render_voices(std::vector<Voice> p, std::vector<float>& h) {
    const int N = (int)h.size();
    constexpr int kLanes = 8, kRun = 192;
    // What nobody can hear is left out: together at most a thousandth of the energy.
    {
        double all = 0.0;
        for (const Voice& q : p) all += (double)q.amp * q.amp * q.tau;
        const double least = 1e-3 * all / (double)std::max<std::size_t>(1, p.size());
        p.erase(std::remove_if(p.begin(), p.end(), [&](const Voice& q) { return (double)q.amp * q.amp * q.tau < least; }), p.end());
    }
    std::sort(p.begin(), p.end(), [](const Voice& a, const Voice& b) { return a.tau > b.tau; });
    for (std::size_t at = 0; at < p.size(); at += kLanes) {
        const int lanes = (int)std::min<std::size_t>(kLanes, p.size() - at), len = std::min(N, (int)(9.0f * p[at].tau) + 1);
        float cr[kLanes] = {}, ci[kLanes] = {}, re[kLanes] = {}, im[kLanes] = {}, g[kLanes] = {}, dg[kLanes] = {};
        double ph[kLanes] = {};
        for (int l = 0; l < lanes; ++l) ph[l] = p[at + (std::size_t)l].phase;
        float bends = 0.0f, shortest = 1e9f;
        for (int l = 0; l < lanes; ++l) bends = std::max(bends, p[at + (std::size_t)l].glide), shortest = std::min(shortest, p[at + (std::size_t)l].tau);
        for (int n0 = 0, n1 = 0; n0 < len; n0 = n1) {
            n1 = std::min(len, n0 + ((float)n0 > 6.0f * bends && shortest > 3000.0f ? 4 * kRun : kRun));  // arrived: longer runs
            const int n = n1 - n0;
            for (int l = 0; l < lanes; ++l) {
                const Voice& q = p[at + (std::size_t)l];
                auto env = [&](int t) { return q.amp * std::exp(-(float)t / q.tau) * (1.0f - std::exp(-(float)t / q.attack)); };
                // The phase is exact at both ends of a run, the pitch steady in between.
                const double to = q.phase + (double)q.w1 * n1 + (double)(q.w0 - q.w1) * q.glide * (1.0 - std::exp(-(double)n1 / q.glide)), w = (to - ph[l]) / n;
                re[l] = (float)std::cos(ph[l]);
                im[l] = (float)std::sin(ph[l]);
                cr[l] = (float)std::cos(w);
                ci[l] = (float)std::sin(w);
                g[l] = env(n0);
                dg[l] = (env(n1) - g[l]) / (float)n;
                ph[l] = to;
            }
            for (int t = n0; t < n1; ++t) {
                float y[kLanes], r[kLanes], i[kLanes];  // (separate loops: the compiler does eight at once)
                for (int l = 0; l < kLanes; ++l) y[l] = g[l] * im[l];
                for (int l = 0; l < kLanes; ++l) r[l] = re[l] * cr[l] - im[l] * ci[l];
                for (int l = 0; l < kLanes; ++l) i[l] = re[l] * ci[l] + im[l] * cr[l];
                for (int l = 0; l < kLanes; ++l) g[l] += dg[l];
                for (int l = 0; l < kLanes; ++l) re[l] = r[l];
                for (int l = 0; l < kLanes; ++l) im[l] = i[l];
                h[(std::size_t)t] += ((y[0] + y[4]) + (y[1] + y[5])) + ((y[2] + y[6]) + (y[3] + y[7]));
            }
        }
    }
}

// Harmony: as with a bell, the strike belongs to the object and the tail to the music. Every
// note of the shape starts where the geometry puts it and bends into the nearest note that may
// ring. It stops a little beside it, on its own side and by its own amount, so that the crowd
// round one note beats in a way only this shape does. Loudness and decay stay the shape's.
// Less Harmony: longer bends, wider crowds, and more of the strike left as it was.
// Returns the largest gain at one pitch.
float tune(const std::vector<Partial>& ps, const ShapeNow& s, float harmony, float fs, int ear, std::vector<Voice>& out) {
    constexpr int kLo = 12, kHi = 132;
    double crowd[kHi + 1] = {}, sum[kHi + 1] = {};
    const float loose = 1.0f - harmony, bloom = std::clamp(s.v[kSkBloom], 0.0f, 1.0f), motion = std::clamp(s.v[kSkMotion], 0.0f, 1.0f);
    // Each note has its place around the shape, and each ear hears best those on its side:
    // turning sends them round the listener. (Arrangement, not geometry.)
    const float focus = 0.45f + 2.2f * motion, look = (float)(kPi / 180.0) * (s.v[kSkTurn] + (ear ? 48.0f : -55.0f)),
                tilted = (float)(kPi / 180.0) * s.v[kSkTwist];
    std::uint32_t id = 0;
    for (const Partial& p : ps) {
        ++id;
        const float x = 69.0f + 12.0f * std::log2(p.w * fs / 6.2831853f / 440.0f);
        if (x < kLo || x > kHi) continue;
        int to = -1;
        float best = 0.0f;
        for (int n = std::max(kLo, (int)x - 6); n <= std::min(kHi, (int)x + 7); ++n) {
            const float d = (float)n - x, v = s.pc[n % 12] * std::exp(-d * d / 4.5f);
            if (v > best) best = v, to = n;
        }
        if (to < 0) continue;
        const std::uint32_t a = hash(id * 2), b = hash(id * 2 + 1 + 65536u * (std::uint32_t)(ear + 1));
        const float ra = (float)(a & 1023) / 1023.0f, d = x - (float)to, rest = (0.07f + 0.33f * loose) * std::tanh(0.6f * d) + 0.03f * (ra - 0.5f);
        const float w1 = 6.2831853f * 440.0f * std::pow(2.0f, ((float)to + rest - 69.0f) / 12.0f) / fs;
        if (w1 > 2.9f) continue;
        const float place = std::exp(focus * (std::cos(look - 2.3999632f * (float)to) - 1.0f) + 0.5f * focus * (std::cos(tilted - 3.883222f * (float)to) - 1.0f));
        const float phase = 6.2831853f * (float)(b & 4095) / 4096.0f, bite = std::pow(std::clamp(p.w * fs / 6.2831853f / 200.0f, 0.5f, 12.0f), 0.35f), amp = p.amp * place * bite;
        const float glide = fs * (0.006f + 0.16f * loose * loose * (0.4f + 1.2f * ra)) * std::min(1.0f, 3.0f * p.tau / (0.3f * fs) + 0.2f);
        const float attack = 1.0f + 0.7f * bloom * std::sqrt(bloom) * p.tau * 6.9f * (float)(a >> 10 & 1023) / 1023.0f;
        out.push_back({p.w, w1, glide, p.tau, attack, amp, phase});
        crowd[to] += 0.25 * amp * amp * p.tau * p.tau;
        sum[to] += 0.5 * std::fabs(amp) * p.tau;
        // The strike: the shape's own pitch, gone quickly.
        if (loose > 0.0f) out.push_back({p.w, p.w, 1.0f, std::min(p.tau * 0.3f, 0.09f * fs), 1.0f, amp * 0.9f * std::sqrt(loose), phase + 1.0f});
    }
    // A crowd adds up to something between its energies and its loudnesses.
    double top = 0.0;
    for (int n = 0; n <= kHi; ++n) top = std::max(top, std::sqrt(std::sqrt(crowd[n]) * sum[n]));
    return (float)top;
}
}  // namespace

ShapeNow shape_now(const ShapeChoice& c, const float* knobs, const float* mod, double turns, int note, const float* heard) {
    ShapeNow s;
    float n[kc::kShapeKnobs];
    for (int k = 0; k < kc::kShapeKnobs; ++k) {
        n[k] = knobs[k];
        if (k == kSkSize && c.keys && note >= 0)
            n[k] = kc::fx_to_norm(kKnobs[k], 440.0f * std::pow(2.0f, (note - 69) / 12.0f));
        if (mod && c.src[k] > kc::kModNone && c.src[k] < kc::kModSources && std::isfinite(mod[c.src[k]])) n[k] += c.amt[k] * mod[c.src[k]];
        if (k != kSkTurn && k != kSkTwist) s.v[k] = kc::fx_to_plain(kKnobs[k], std::clamp(n[k], 0.0f, 1.0f));
    }
    const double p = shape_motion(turns, s.v[kSkMotion]);
    auto wrap = [](double t) { return (float)(360.0 * (t - std::floor(t))); };
    s.v[kSkTurn] = wrap(n[kSkTurn] + p);
    // Never the same picture twice; but what somebody modelled stays on its feet.
    const bool stands = c.a == kShMesh || c.b == kShMesh;
    s.v[kSkTwist] = wrap(n[kSkTwist] + (stands ? 0.0 : p * (kPhi - 1.0) * 0.618));
    if (c.scale != kScFollow) scale_weights(c.scale, c.key, s.pc);
    else if (heard) std::copy(heard, heard + 12, s.pc);
    else scale_weights(kScMinorPenta, c.key, s.pc);
    return s;
}

void shape_response(const ShapeChoice& c, const ShapeNow& now, const ShapeMesh* mesh, const ShapeFilm* film, float fs,
                    int max_len, std::vector<float>& h, int ear) {
    ShapeNow s = now;
    if (ear) {
        s.v[kSkTurn] = std::fmod(s.v[kSkTurn] + 7.0f, 360.0f);
        s.v[kSkListenX] += s.v[kSkListenX] < 0.5f ? 0.05f : -0.05f;
    }
    auto there = [&](int k) { return (k != kShMesh || mesh) && (k != kShFilm || (film && film->frames > 0)); };
    const float morph = std::clamp(s.v[kSkMorph], 0.0f, 1.0f), room = std::clamp(s.v[kSkRoom], 0.0f, 1.0f);
    const int A = c.a, B = c.b;
    if (!(there(A) || (morph > 0.0f && there(B)))) {  // nothing chosen yet: the sound passes through
        h.assign(1, 1.0f);
        return;
    }
    const float T = std::clamp(s.v[kSkTime], 0.01f, 20.0f), f0 = std::clamp(s.v[kSkSize], 5.0f, 5000.0f);
    const int N = std::clamp((int)(1.15f * T * fs), 64, std::max(64, max_len));
    const float tau0 = T / 6.9078f, damp = std::clamp(s.v[kSkMaterial], 0.0f, 1.0f);
    h.assign((std::size_t)N, 0.0f);

    const float harmony = std::clamp(s.v[kSkHarmony], 0.0f, 1.0f), bloom = std::clamp(s.v[kSkBloom], 0.0f, 1.0f);
    if (room < 0.999f) {
        std::vector<ShapeTone> a, b;
        if (morph < 0.999f) shape_tones(A, s, mesh, film, a);
        if (morph > 0.001f) shape_tones(B, s, mesh, film, b);
        // Both equally loud, then note by note from one to the other.
        auto even = [](std::vector<ShapeTone>& t) {
            double e = 0.0;
            for (const ShapeTone& x : t) e += (double)x.amp * x.amp / std::max(0.2f, x.ratio);
            const float g = e > 0.0 ? (float)(1.0 / std::sqrt(e)) : 0.0f;
            for (ShapeTone& x : t) x.amp *= g;
        };
        even(a);
        even(b);
        const std::size_t n = std::max(a.size(), b.size());
        std::vector<Partial> ps;
        ps.reserve(n);
        const float power = 1.0f + std::clamp(s.v[kSkStiff], 0.0f, 1.0f), dd = 6.0f * damp * damp;
        for (std::size_t i = 0; i < n; ++i) {
            const ShapeTone x = i < a.size() ? a[i] : ShapeTone{b[i].ratio, 0.0f};
            const ShapeTone y = i < b.size() ? b[i] : ShapeTone{x.ratio, 0.0f};
            const float mr = b.empty() ? 0.0f : a.empty() ? 1.0f : morph;
            const float r = mr <= 0.0f ? x.ratio : mr >= 1.0f ? y.ratio : std::exp((1.0f - mr) * std::log(x.ratio) + mr * std::log(y.ratio));
            const float amp = (1.0f - mr) * x.amp + mr * y.amp;
            const float q = std::pow(r, power), f = f0 * q;
            if (f >= 0.47f * fs || f < 4.0f || amp == 0.0f) continue;
            const float edge = std::min(1.0f, (0.47f * fs - f) / (0.07f * fs));
            ps.push_back({6.2831853f * f / fs, tau0 * fs / (1.0f + dd * std::max(0.0f, q - 1.0f)), amp * edge});
        }
        float top = 0.0f;  // the largest gain at one pitch
        if (harmony < 0.4f) render_partials(ps, h);  // (from there on only the tuned ones are heard)
        for (const Partial& p : ps) top = std::max(top, 0.5f * std::fabs(p.amp) * p.tau);
        std::vector<Voice> tuned;
        const float top_tuned = harmony > 0.0f ? tune(ps, s, harmony, fs, ear, tuned) : 0.0f;
        if (!tuned.empty()) {
            // Both equally loud; the tuned ones have taken over well before half way.
            std::vector<float> t(h.size(), 0.0f);
            render_voices(std::move(tuned), t);
            double eh = 0.0, et = 0.0;
            for (float v : h) eh += (double)v * v;
            for (float v : t) et += (double)v * v;
            const float over = 0.5f * (float)kPi * std::min(1.0f, 2.5f * harmony);
            const float gh = eh > 0.0 ? std::cos(over) / (float)std::sqrt(eh) : 0.0f, gt = et > 0.0 ? std::sin(over) / (float)std::sqrt(et) : 0.0f;
            for (std::size_t i = 0; i < h.size(); ++i) h[i] = gh * h[i] + gt * t[i];
            top = std::max(top * gh, top_tuned * gt);
        }
        double e = 0.0;
        for (float v : h) e += (double)v * v;
        // A few long notes at unit energy answer their own pitch a hundred times louder
        // than anything else: go half the way (in dB) to a gain of at most 4 (6 when tuned, which
        // sets what you play against fewer notes).
        const float cap = harmony > 0.0f ? 6.0f : 4.0f, unit = e > 0.0 ? (float)(1.0 / std::sqrt(e)) : 0.0f;
        const float g = std::sqrt(unit * std::min(unit, cap / std::max(top, 1e-9f)));
        const float mix = std::cos(0.5f * (float)kPi * room);
        for (float& v : h) v *= g * mix;
    }
    if (room > 0.001f) {
        const float unit = 0.5f / f0 * fs;  // samples
        const float t_max = (float)N / unit, rate = std::min(6000.0f / fs * unit, 60000.0f / t_max);
        std::vector<ShapeEcho> a, b;
        if (morph < 0.999f) shape_echoes(A, s, mesh, film, t_max, rate, a);
        if (morph > 0.001f) shape_echoes(B, s, mesh, film, t_max, rate, b);
        std::vector<float> r((std::size_t)N + 2, 0.0f);
        auto put = [&](double t, float amp) {
            if (!(t >= 0.0) || t >= N) return;
            const int i = (int)t;
            const float f = (float)(t - i);
            r[(std::size_t)i] += amp * (1.0f - f);
            r[(std::size_t)i + 1] += amp * f;
        };
        auto even = [](std::vector<ShapeEcho>& t) {
            double e = 0.0;
            for (const ShapeEcho& x : t) e += (double)x.amp * x.amp;
            const float g = e > 0.0 ? (float)(1.0 / std::sqrt(e)) : 0.0f;
            for (ShapeEcho& x : t) x.amp *= g;
        };
        even(a);
        even(b);
        const std::size_t n = std::max(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i) {
            const ShapeEcho x = i < a.size() ? a[i] : ShapeEcho{b[i].t, 0.0f}, y = i < b.size() ? b[i] : ShapeEcho{x.t, 0.0f};
            const float mr = b.empty() ? 0.0f : a.empty() ? 1.0f : morph;
            put(((1.0 - mr) * x.t + mr * y.t) * unit, (1.0f - mr) * x.amp + mr * y.amp);
        }
        r.resize((std::size_t)N);
        // Decay, a dulling that grows with the distance travelled, and no rumble.
        float lp = 0.0f, lx = 0.0f, hp = 0.0f;
        const float hk = std::exp(-6.2831853f * 25.0f / fs);
        double e = 0.0;
        float k = 1.0f, env = 1.0f;
        for (int i = 0; i < N; ++i) {
            if (i % 64 == 0) {
                const float t = (float)i / fs;
                env = std::exp(-t / tau0);
                const float cut = 20000.0f * std::pow(0.03f, damp * (0.35f + 1.3f * std::min(1.0f, t / T)));
                k = 1.0f - std::exp(-6.2831853f * std::min(cut, 0.45f * fs) / fs);
            }
            lp += k * (r[(std::size_t)i] * env - lp);
            hp = hk * (hp + lp - lx);
            lx = lp;
            r[(std::size_t)i] = hp;
            e += (double)hp * hp;
        }
        const float g = e > 0.0 ? (float)(std::sin(0.5 * kPi * room) / std::sqrt(e)) : 0.0f;
        for (int i = 0; i < N; ++i) h[(std::size_t)i] += g * r[(std::size_t)i];
    }
    if (bloom > 0.0f) {
        // Swells instead of striking; as loud as before.
        const float ta = bloom * bloom * (harmony > 0.0f ? 0.08f : 0.3f) * T * fs + 1.0f;
        double e0 = 0.0, e1 = 0.0;
        float g = 1.0f;
        const float k = std::exp(-1.0f / ta);
        for (float& v : h) {
            e0 += (double)v * v;
            v *= 1.0f - g;
            g *= k;
            e1 += (double)v * v;
        }
        const float up = e1 > 0.0 ? (float)std::min(8.0, std::sqrt(e0 / e1)) : 1.0f;
        for (float& v : h) v *= up;
    }
    const int fade = std::min(N / 8, (int)(0.01f * fs));
    for (int i = 0; i < fade; ++i) h[(std::size_t)(N - 1 - i)] *= (float)i / fade;
}

// ------------------------------------------------------------------ drawing
void shape_wire(int kind, float dim, const ShapeMesh* mesh, ShapeWire& w) {
    w = ShapeWire();
    auto grid = [&](int nu, int nv, bool wrap_u, bool wrap_v, const std::function<void(double, double, float*)>& f) {
        for (int i = 0; i < nu; ++i)
            for (int j = 0; j < nv; ++j) {
                float q[4] = {};
                f((double)i / (wrap_u ? nu : nu - 1), (double)j / (wrap_v ? nv : nv - 1), q);
                w.p.insert(w.p.end(), q, q + w.dims);
                const int at = i * nv + j;
                if (j + 1 < nv || wrap_v) w.line.insert(w.line.end(), {at, i * nv + (j + 1) % nv});
                if (i + 1 < nu || wrap_u) w.line.insert(w.line.end(), {at, (i + 1) % nu * nv + j});
            }
    };
    const double tau = 2.0 * kPi;
    switch (kind) {
        case kShSphere:
            grid(24, 13, true, false, [&](double u, double v, float* q) {
                q[0] = (float)(std::sin(kPi * v) * std::cos(tau * u)); q[1] = (float)(std::sin(kPi * v) * std::sin(tau * u)); q[2] = (float)std::cos(kPi * v);
            });
            break;
        case kShTorus:
            grid(36, 14, true, true, [&](double u, double v, float* q) {
                const double r = 0.68 + 0.3 * std::cos(tau * v);
                q[0] = (float)(r * std::cos(tau * u)); q[1] = (float)(r * std::sin(tau * u)); q[2] = (float)(0.3 * std::sin(tau * v));
            });
            break;
        case kShMoebius:
            grid(49, 6, false, false, [&](double u, double v, float* q) {
                const double t = 0.7 * (v - 0.5), r = 0.72 + t * std::cos(kPi * u);
                q[0] = (float)(r * std::cos(tau * u)); q[1] = (float)(r * std::sin(tau * u)); q[2] = (float)(t * std::sin(kPi * u));
            });
            break;
        case kShKlein:  // in four dimensions it does not cut through itself
            w.dims = 4;
            grid(37, 14, false, true, [&](double u, double v, float* q) {
                const double r = 0.62 + 0.34 * std::cos(tau * v), t = 0.34 * std::sin(tau * v);
                q[0] = (float)(r * std::cos(tau * u)); q[1] = (float)(r * std::sin(tau * u));
                q[2] = (float)(t * std::cos(kPi * u)); q[3] = (float)(t * std::sin(kPi * u));
            });
            break;
        case kShCube: {
            double frac;
            const int d0 = whole_dims(dim, frac), d = d0 + (frac > 0.0);
            w.dims = std::max(3, d);
            const float a = 1.0f / std::sqrt((float)d);
            for (int i = 0; i < 1 << d; ++i)
                for (int k = 0; k < w.dims; ++k) w.p.push_back(k >= d ? 0.0f : (i >> k & 1 ? a : -a) * (k == d0 ? (float)frac : 1.0f));
            for (int i = 0; i < 1 << d; ++i)
                for (int k = 0; k < d; ++k)
                    if (!(i >> k & 1)) w.line.insert(w.line.end(), {i, i | 1 << k});
            break;
        }
        case kSh24Cell: case kSh600Cell:
            w.dims = 4;
            polytope_points(kind, w.p, w.line);
            break;
        case kShHyperbolic: {  // the octagon tiling's first circles and rays in Poincare's disc
            grid(32, 9, true, false, [&](double u, double v, float* q) {
                const double r = std::tanh(0.5 * 3.4 * v);
                q[0] = (float)(r * std::cos(tau * u)); q[1] = (float)(r * std::sin(tau * u)); q[2] = (float)(0.35 * r * r);
            });
            break;
        }
        case kShFractal: {
            std::vector<std::complex<double>> p;
            for (int k = 0; k < 3; ++k) p.push_back(std::polar(0.98, tau * (0.25 - k / 3.0)));
            for (int d = 0; d < 4; ++d) {
                std::vector<std::complex<double>> q;
                for (std::size_t i = 0; i < p.size(); ++i) {
                    const auto a = p[i], e = (p[(i + 1) % p.size()] - a) / 3.0;
                    q.insert(q.end(), {a, a + e, a + e + e * std::polar(1.0, kPi / 3.0), a + 2.0 * e});
                }
                p.swap(q);
            }
            for (std::size_t i = 0; i < p.size(); ++i) {
                w.p.insert(w.p.end(), {(float)p[i].real(), (float)p[i].imag(), 0.0f});
                w.line.insert(w.line.end(), {(int)i, (int)((i + 1) % p.size())});
            }
            break;
        }
        case kShMesh:
            if (mesh) {
                w.p = mesh->p;
                for (std::size_t i = 0; i + 2 < mesh->t.size(); i += 3)
                    for (int k = 0; k < 3; ++k) {
                        const int a = mesh->t[i + (std::size_t)k], b = mesh->t[i + (std::size_t)((k + 1) % 3)];
                        if (a < b) w.line.insert(w.line.end(), {a, b});
                    }
            }
            break;
        case kShAttractor: {
            w.p = lorenz().path;
            for (int i = 0; i + 1 < (int)w.p.size() / 3; ++i) w.line.insert(w.line.end(), {i, i + 1});
            break;
        }
        case kShQuasi: {  // the strip cut out of the square lattice, and its long and short steps
            int last = -1;
            for (int i = -14; i <= 14; ++i)
                for (int j = -14; j <= 14; ++j) {
                    const double n = std::sqrt(1.0 + kPhi * kPhi), x = (kPhi * i + j) / n, y = (kPhi * j - i) / n;
                    if (std::fabs(x) > 8.0 || y < -0.7 || y > 0.68) continue;
                    w.p.insert(w.p.end(), {(float)(x / 8.0), (float)(y / 8.0), 0.0f});
                }
            std::vector<std::array<float, 2>> q;
            for (std::size_t i = 0; i < w.p.size(); i += 3) q.push_back({w.p[i], w.p[i + 1]});
            std::sort(q.begin(), q.end());
            w.p.clear();
            for (const auto& x : q) {
                const int at = (int)w.p.size() / 3;
                w.p.insert(w.p.end(), {x[0], x[1], 0.0f, x[0], -0.25f, 0.0f, x[0], 0.25f, 0.0f});
                if (last >= 0) w.line.insert(w.line.end(), {last, at});
                w.line.insert(w.line.end(), {at + 1, at + 2});
                last = at;
            }
            break;
        }
        case kShKnot:
            for (int i = 0; i < 240; ++i) {
                double x[3];
                int p = 2, q = 3;
                ShapeNow n;
                n.v[kSkStrikeX] = dim;  // the caller passes Strike X
                knot_kind(n, p, q);
                knot_point(tau * i / 240, p, q, x);
                w.p.insert(w.p.end(), {(float)x[0], (float)x[1], (float)x[2]});
                w.line.insert(w.line.end(), {i, (i + 1) % 240});
            }
            break;
        case kShZeta: {  // the curve zeta(1/2 + i t) passes 0 at every zero: a stem each
            const auto& z = zeta_zeros();
            for (int i = 0; i < 60 && i < (int)z.size(); ++i) {
                const float x = (float)(2.0 * z[(std::size_t)i] / z[59] - 1.0), y = (float)(0.55 * std::pow(0.97, i));
                w.p.insert(w.p.end(), {x, 0.0f, -0.4f * y, x, 0.0f, y});
                w.line.insert(w.line.end(), {2 * i, 2 * i + 1});
            }
            break;
        }
        default: break;
    }
}

void shape_project(const ShapeWire& w, float turn_deg, float twist_deg, std::vector<float>& xyz) {
    const std::size_t n = w.p.size() / (std::size_t)w.dims;
    xyz.resize(3 * n);
    for (std::size_t i = 0; i < n; ++i) {
        double x[kMaxDims] = {};
        for (int k = 0; k < w.dims; ++k) x[k] = w.p[i * (std::size_t)w.dims + (std::size_t)k];
        turn(x, w.dims, turn_deg, twist_deg);
        // Each dimension above the third towards the viewer, one after the other, then a tilt.
        for (int d = w.dims - 1; d >= 3; --d) {
            const double f = 1.9 / (1.9 - x[d]);
            for (int k = 0; k < d; ++k) x[k] *= f * 0.94;
        }
        const double c = std::cos(-1.05), s = std::sin(-1.05), y = c * x[1] - s * x[2], z = s * x[1] + c * x[2];
        const double f = 3.2 / (3.2 - z);
        xyz[3 * i] = (float)(x[0] * f);
        xyz[3 * i + 1] = (float)(-y * f);
        xyz[3 * i + 2] = (float)std::clamp(z, -1.0, 1.0);
    }
}

}  // namespace kcui
