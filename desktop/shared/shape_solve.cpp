// Finite elements, eigenvalues and the other numbers shape.cpp needs once.
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>

#include "shape.h"

namespace kcui {
namespace {
constexpr double kPi = 3.14159265358979323846;
}

void symmetric_eigen(std::vector<double>& a, int n, std::vector<double>& w, std::vector<double>& v) {
    v.assign((std::size_t)n * n, 0.0);
    for (int i = 0; i < n; ++i) v[(std::size_t)(i * n + i)] = 1.0;
    auto A = [&](int i, int j) -> double& { return a[(std::size_t)(i * n + j)]; };
    for (int sweep = 0; sweep < 30; ++sweep) {  // Jacobi
        double off = 0.0, diag = 0.0;
        for (int i = 0; i < n; ++i) {
            diag += A(i, i) * A(i, i);
            for (int j = i + 1; j < n; ++j) off += A(i, j) * A(i, j);
        }
        if (off <= 1e-22 * (diag + 1e-300)) break;
        const double skip = 1e-3 * std::sqrt(off) / n;  // the small ones can wait
        for (int p = 0; p < n; ++p)
            for (int q = p + 1; q < n; ++q) {
                const double g = A(p, q);
                if (std::fabs(g) < skip) continue;
                const double th = 0.5 * (A(q, q) - A(p, p)) / g;
                const double t = (th >= 0.0 ? 1.0 : -1.0) / (std::fabs(th) + std::sqrt(th * th + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                double *rp = &A(p, 0), *rq = &A(q, 0), *vp = &v[(std::size_t)(p * n)], *vq = &v[(std::size_t)(q * n)];
                for (int k = 0; k < n; ++k) {
                    const double x = rp[k], y = rq[k];
                    rp[k] = c * x - s * y;
                    rq[k] = s * x + c * y;
                }
                for (int k = 0; k < n; ++k) {
                    const double x = vp[k], y = vq[k];
                    vp[k] = c * x - s * y;
                    vq[k] = s * x + c * y;
                }
                for (int k = 0; k < n; ++k) {
                    const double x = A(k, p), y = A(k, q);
                    A(k, p) = c * x - s * y;
                    A(k, q) = s * x + c * y;
                }
            }
    }
    std::vector<int> o((std::size_t)n);
    for (int i = 0; i < n; ++i) o[(std::size_t)i] = i;
    std::sort(o.begin(), o.end(), [&](int x, int y) { return A(x, x) < A(y, y); });
    w.resize((std::size_t)n);
    std::vector<double> u((std::size_t)n * n);
    for (int i = 0; i < n; ++i) {
        w[(std::size_t)i] = A(o[(std::size_t)i], o[(std::size_t)i]);
        std::copy_n(&v[(std::size_t)(o[(std::size_t)i] * n)], n, &u[(std::size_t)(i * n)]);
    }
    v.swap(u);
}

// Subspace iteration with (K + s M)^-1 M: a banded Cholesky factor after reordering the
// points, then Rayleigh-Ritz in the block. Finds equal eigenvalues as often as they occur.
void lowest_modes(const std::vector<SparseRow>& K, const std::vector<double>& M, int want, std::vector<double>& lambda,
                  std::vector<std::vector<double>>& X) {
    const int n = (int)K.size();
    lambda.clear();
    X.clear();
    if (n < 3) return;
    want = std::min(want, n - 1);
    const int p = std::min(n, want + 24);
    // Cuthill-McKee order.
    std::vector<int> order, at((std::size_t)n, -1);
    std::vector<int> byd((std::size_t)n);
    for (int i = 0; i < n; ++i) byd[(std::size_t)i] = i;
    std::sort(byd.begin(), byd.end(), [&](int a, int b) { return K[(std::size_t)a].j.size() < K[(std::size_t)b].j.size(); });
    for (int s : byd) {
        if (at[(std::size_t)s] >= 0) continue;
        int start = s;
        for (int turn = 0; turn < 3; ++turn) {  // from the far end of this piece
            std::vector<int> q{start};
            std::set<int> seen{start};
            for (std::size_t h = 0; h < q.size(); ++h)
                for (int j : K[(std::size_t)q[h]].j)
                    if (seen.insert(j).second) q.push_back(j);
            start = q.back();
        }
        std::size_t h = order.size();
        order.push_back(start);
        at[(std::size_t)start] = (int)h;
        for (; h < order.size(); ++h) {
            std::vector<int> nb;
            for (int j : K[(std::size_t)order[h]].j)
                if (at[(std::size_t)j] < 0) nb.push_back(j);
            std::sort(nb.begin(), nb.end(), [&](int a, int b) { return K[(std::size_t)a].j.size() < K[(std::size_t)b].j.size(); });
            for (int j : nb)
                if (at[(std::size_t)j] < 0) {
                    at[(std::size_t)j] = (int)order.size();
                    order.push_back(j);
                }
        }
    }
    int band = 0;
    double mass = 0.0, tr = 0.0;
    for (int i = 0; i < n; ++i) {
        mass += M[(std::size_t)i];
        for (std::size_t k = 0; k < K[(std::size_t)i].j.size(); ++k) {
            const int j = K[(std::size_t)i].j[k];
            band = std::max(band, std::abs(at[(std::size_t)i] - at[(std::size_t)j]));
            if (j == i) tr += K[(std::size_t)i].v[k];
        }
    }
    const double shift = std::max(1e-12, 2.0 * tr / mass / n);  // about the lowest eigenvalue (Weyl)
    const std::size_t B = (std::size_t)band + 1;
    std::vector<double> L((std::size_t)n * B, 0.0);  // row i holds columns i - band .. i
    auto Lat = [&](int i, int j) -> double& { return L[(std::size_t)i * B + (std::size_t)(j - i + band)]; };
    std::vector<double> m((std::size_t)n);
    for (int i = 0; i < n; ++i) m[(std::size_t)at[(std::size_t)i]] = M[(std::size_t)i];
    for (int i = 0; i < n; ++i) {
        const int a = at[(std::size_t)i];
        for (std::size_t k = 0; k < K[(std::size_t)i].j.size(); ++k) {
            const int b = at[(std::size_t)K[(std::size_t)i].j[k]];
            if (b <= a) Lat(a, b) += K[(std::size_t)i].v[k];
        }
        Lat(a, a) += shift * m[(std::size_t)a];
    }
    for (int i = 0; i < n; ++i)
        for (int j = std::max(0, i - band); j <= i; ++j) {
            const int k0 = std::max(0, std::max(i, j) - band);
            double s = Lat(i, j);
            if (j > k0) {
                const double *x = &Lat(i, k0), *y = &Lat(j, k0);
                for (int k = 0; k < j - k0; ++k) s -= x[k] * y[k];
            }
            Lat(i, j) = i == j ? std::sqrt(std::max(s, 1e-300)) : s / Lat(j, j);
        }
    // Blocks are stored point by point (p values each), which keeps the solves fast.
    std::mt19937 g(3);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    std::vector<double> x((std::size_t)n * p), y(x.size()), G, H, w, V, old;
    for (double& q : x) q = u(g);
    for (int it = 0; it < 40; ++it) {
        // y = A^-1 M x
        for (int i = 0; i < n; ++i) {
            double* r = &y[(std::size_t)i * p];
            for (int c = 0; c < p; ++c) r[c] = m[(std::size_t)i] * x[(std::size_t)i * p + (std::size_t)c];
            for (int k = std::max(0, i - band); k < i; ++k) {
                const double l = Lat(i, k), *q = &y[(std::size_t)k * p];
                if (l != 0.0) for (int c = 0; c < p; ++c) r[c] -= l * q[c];
            }
            const double d = 1.0 / Lat(i, i);
            for (int c = 0; c < p; ++c) r[c] *= d;
        }
        for (int i = n - 1; i >= 0; --i) {
            double* r = &y[(std::size_t)i * p];
            const double d = 1.0 / Lat(i, i);
            for (int c = 0; c < p; ++c) r[c] *= d;
            for (int k = std::max(0, i - band); k < i; ++k) {
                const double l = Lat(i, k);
                double* q = &y[(std::size_t)k * p];
                if (l != 0.0) for (int c = 0; c < p; ++c) q[c] -= l * r[c];
            }
        }
        // G = y' M y, H = y' M x = y' A y; orthonormalize through G, then diagonalize.
        G.assign((std::size_t)p * p, 0.0);
        H.assign((std::size_t)p * p, 0.0);
        for (int i = 0; i < n; ++i) {
            const double *a = &y[(std::size_t)i * p], *b = &x[(std::size_t)i * p], mi = m[(std::size_t)i];
            for (int r = 0; r < p; ++r) {
                const double q = mi * a[r];
                double *gr = &G[(std::size_t)(r * p)], *hr = &H[(std::size_t)(r * p)];
                for (int c = 0; c < p; ++c) gr[c] += q * a[c], hr[c] += q * b[c];
            }
        }
        std::vector<double> C(G);  // G = C C'
        for (int i = 0; i < p; ++i)
            for (int j = 0; j <= i; ++j) {
                double s = C[(std::size_t)(i * p + j)];
                for (int k = 0; k < j; ++k) s -= C[(std::size_t)(i * p + k)] * C[(std::size_t)(j * p + k)];
                C[(std::size_t)(i * p + j)] = i == j ? std::sqrt(std::max(s, 1e-280)) : s / C[(std::size_t)(j * p + j)];
            }
        auto lower = [&](std::vector<double>& R) {  // R <- C^-1 R (rows)
            for (int i = 0; i < p; ++i) {
                double* r = &R[(std::size_t)(i * p)];
                for (int k = 0; k < i; ++k) {
                    const double l = C[(std::size_t)(i * p + k)], *q = &R[(std::size_t)(k * p)];
                    for (int c = 0; c < p; ++c) r[c] -= l * q[c];
                }
                for (int c = 0; c < p; ++c) r[c] /= C[(std::size_t)(i * p + i)];
            }
        };
        auto flip = [&](std::vector<double>& R) {
            for (int i = 0; i < p; ++i)
                for (int j = 0; j < i; ++j) std::swap(R[(std::size_t)(i * p + j)], R[(std::size_t)(j * p + i)]);
        };
        for (int i = 0; i < p; ++i)
            for (int j = 0; j < i; ++j)
                H[(std::size_t)(i * p + j)] = H[(std::size_t)(j * p + i)] = 0.5 * (H[(std::size_t)(i * p + j)] + H[(std::size_t)(j * p + i)]);
        lower(H);
        flip(H);
        lower(H);
        symmetric_eigen(H, p, w, V);  // rows of V: coefficients in the orthonormal basis
        // x = y C^-T V'
        for (int r = 0; r < p; ++r) {
            double* q = &V[(std::size_t)(r * p)];
            for (int i = p - 1; i >= 0; --i) {
                for (int k = i + 1; k < p; ++k) q[i] -= C[(std::size_t)(k * p + i)] * q[k];
                q[i] /= C[(std::size_t)(i * p + i)];
            }
        }
        for (int i = 0; i < n; ++i) {
            const double* a = &y[(std::size_t)i * p];
            double* b = &x[(std::size_t)i * p];
            for (int r = 0; r < p; ++r) {
                double s = 0.0;
                const double* q = &V[(std::size_t)(r * p)];
                for (int c = 0; c < p; ++c) s += a[c] * q[c];
                b[r] = s;
            }
        }
        double change = old.empty() ? 1.0 : 0.0;
        for (int i = 0; i < want && !old.empty(); ++i)
            change = std::max(change, std::fabs(w[(std::size_t)i] - old[(std::size_t)i]) / std::fabs(w[(std::size_t)i]));
        old = w;
        if (change < 3e-4) break;
    }
    lambda.resize((std::size_t)want);
    X.assign((std::size_t)want, std::vector<double>((std::size_t)n));
    for (int k = 0; k < want; ++k) {
        lambda[(std::size_t)k] = w[(std::size_t)k] - shift;
        for (int i = 0; i < n; ++i) X[(std::size_t)k][(std::size_t)i] = x[(std::size_t)at[(std::size_t)i] * p + (std::size_t)k];
    }
}

namespace {
void take(const std::vector<double>& l, const std::vector<std::vector<double>>& x, ShapeModes& o) {
    o.lambda.clear();
    o.phi.clear();
    const double top = l.empty() ? 1.0 : l.back();
    for (std::size_t k = 0; k < l.size(); ++k) {
        if (!(l[k] > 1e-6 * top)) continue;  // moves as a whole
        o.lambda.push_back((float)l[k]);
        for (double v : x[k]) o.phi.push_back((float)v);
    }
    o.m = (int)o.lambda.size();
}

// Linear finite elements on triangles: K from the cotangents, M lumped and scaled.
void triangles(const std::vector<float>& p, const std::vector<int>& t, const std::vector<double>& scale,
               const std::vector<char>& fixed, int want, ShapeModes& o) {
    const int n = (int)p.size() / 3;
    std::vector<std::map<int, double>> K((std::size_t)n);
    std::vector<double> M((std::size_t)n, 0.0);
    for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
        double e[3][3], l[3];
        for (int k = 0; k < 3; ++k) {  // edge opposite corner k
            l[k] = 0.0;
            for (int c = 0; c < 3; ++c) {
                e[k][c] = p[(std::size_t)(3 * t[i + (std::size_t)((k + 2) % 3)] + c)] - p[(std::size_t)(3 * t[i + (std::size_t)((k + 1) % 3)] + c)];
                l[k] += e[k][c] * e[k][c];
            }
        }
        const double cx = e[0][1] * e[1][2] - e[0][2] * e[1][1], cy = e[0][2] * e[1][0] - e[0][0] * e[1][2],
                     cz = e[0][0] * e[1][1] - e[0][1] * e[1][0], area = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
        // Slivers would bind their points together; the limit keeps each triangle a valid element.
        const double soft = std::max(area, 0.02 * std::max({l[0], l[1], l[2]}));
        if (!(area > 1e-10)) continue;
        for (int k = 0; k < 3; ++k) {
            const int a = t[i + (std::size_t)((k + 1) % 3)], b = t[i + (std::size_t)((k + 2) % 3)], q = t[i + (std::size_t)k];
            const double w = (l[(k + 1) % 3] + l[(k + 2) % 3] - l[k]) / (8.0 * soft);
            K[(std::size_t)a][b] -= w;
            K[(std::size_t)b][a] -= w;
            K[(std::size_t)a][a] += w;
            K[(std::size_t)b][b] += w;
            M[(std::size_t)q] += area / 3.0 * (scale.empty() ? 1.0 : scale[(std::size_t)q]);
        }
    }
    std::vector<int> id((std::size_t)n, -1), back;
    for (int i = 0; i < n; ++i)
        if (M[(std::size_t)i] > 0.0 && (fixed.empty() || !fixed[(std::size_t)i])) {
            id[(std::size_t)i] = (int)back.size();
            back.push_back(i);
        }
    std::vector<SparseRow> R(back.size());
    std::vector<double> m(back.size());
    o.dims = 3;
    o.n = (int)back.size();
    o.pos.clear();
    for (std::size_t r = 0; r < back.size(); ++r) {
        m[r] = M[(std::size_t)back[r]];
        for (int c = 0; c < 3; ++c) o.pos.push_back(p[(std::size_t)(3 * back[r] + c)]);
        for (const auto& kv : K[(std::size_t)back[r]])
            if (id[(std::size_t)kv.first] >= 0) {
                R[r].j.push_back(id[(std::size_t)kv.first]);
                R[r].v.push_back(kv.second);
            }
    }
    std::vector<double> l;
    std::vector<std::vector<double>> x;
    lowest_modes(R, m, want, l, x);
    take(l, x, o);
}
}  // namespace

void mesh_modes(const ShapeMesh& s, int want, ShapeModes& o) {
    triangles(s.p, std::vector<int>(s.t.begin(), s.t.end()), {}, {}, want, o);
}

// A disc of radius 3.2 in the hyperbolic plane, held at its rim. In Poincare's picture the
// Laplacian is the flat one divided by the area scale, so only the masses change.
const ShapeModes& hyperbolic_modes() {
    static const ShapeModes m = [] {
        constexpr int kRings = 12;
        const double R = 3.2, d = R / kRings;
        std::vector<float> p{0, 0, 0};
        std::vector<int> t, first{0}, count{1};
        for (int r = 1; r <= kRings; ++r) {
            const int n = std::max(6, (int)std::lround(2.0 * kPi * std::sinh(r * d) / d));
            first.push_back((int)p.size() / 3);
            count.push_back(n);
            for (int i = 0; i < n; ++i) {
                const double a = 2.0 * kPi * (i + 0.5 * (r & 1)) / n, q = std::tanh(0.5 * r * d);
                p.insert(p.end(), {(float)(q * std::cos(a)), (float)(q * std::sin(a)), 0.0f});
            }
        }
        for (int i = 0; i < count[1]; ++i) t.insert(t.end(), {0, 1 + i, 1 + (i + 1) % count[1]});
        for (int r = 1; r < kRings; ++r) {  // a strip between two rings
            const int a = first[(std::size_t)r], na = count[(std::size_t)r], b = first[(std::size_t)r + 1], nb = count[(std::size_t)r + 1];
            const double oa = 0.5 * (r & 1) / na, ob = 0.5 * ((r + 1) & 1) / nb;
            int i = 0, j = 0;
            while (i < na || j < nb) {
                const bool in = j >= nb || (i < na && (i + 1.0) / na + oa < (j + 1.0) / nb + ob);
                if (in) t.insert(t.end(), {a + i % na, a + (i + 1) % na, b + j % nb}), ++i;
                else t.insert(t.end(), {a + i % na, b + j % nb, b + (j + 1) % nb}), ++j;
            }
        }
        const int n = (int)p.size() / 3;
        std::vector<double> scale((std::size_t)n);
        std::vector<char> fixed((std::size_t)n, 0);
        for (int i = 0; i < n; ++i) {
            const double r2 = p[(std::size_t)(3 * i)] * p[(std::size_t)(3 * i)] + p[(std::size_t)(3 * i + 1)] * p[(std::size_t)(3 * i + 1)];
            scale[(std::size_t)i] = 4.0 / ((1.0 - r2) * (1.0 - r2));
            fixed[(std::size_t)i] = i >= first.back();
        }
        ShapeModes o;
        triangles(p, t, scale, fixed, 120, o);
        return o;
    }();
    return m;
}

// Koch's snowflake, four times refined, on a triangular grid held still outside it.
const ShapeModes& fractal_modes() {
    static const ShapeModes m = [] {
        std::vector<std::complex<double>> rim;
        for (int k = 0; k < 3; ++k) rim.push_back(std::polar(0.98, 2.0 * kPi * (0.25 - k / 3.0)));
        for (int d = 0; d < 4; ++d) {
            std::vector<std::complex<double>> q;
            for (std::size_t i = 0; i < rim.size(); ++i) {
                const auto a = rim[i], e = (rim[(i + 1) % rim.size()] - a) / 3.0;
                q.insert(q.end(), {a, a + e, a + e + e * std::polar(1.0, kPi / 3.0), a + 2.0 * e});
            }
            rim.swap(q);
        }
        auto inside = [&](double x, double y) {
            bool in = false;
            for (std::size_t i = 0, j = rim.size() - 1; i < rim.size(); j = i++)
                if ((rim[i].imag() > y) != (rim[j].imag() > y) &&
                    x < (rim[j].real() - rim[i].real()) * (y - rim[i].imag()) / (rim[j].imag() - rim[i].imag()) + rim[i].real())
                    in = !in;
            return in;
        };
        const double h = 0.045;
        std::map<std::array<int, 2>, int> id;
        ShapeModes o;
        for (int j = -30; j <= 30; ++j)
            for (int i = -40; i <= 40; ++i) {
                const double x = h * (i + 0.5 * j), y = h * j * std::sqrt(0.75);
                if (!inside(x, y)) continue;
                id[{i, j}] = o.n++;
                o.pos.insert(o.pos.end(), {(float)x, (float)y, 0.0f});
            }
        std::vector<SparseRow> K((std::size_t)o.n);
        const double c = 2.0 / (3.0 * h * h);
        for (const auto& q : id) {
            SparseRow& r = K[(std::size_t)q.second];
            r.j.push_back(q.second);
            r.v.push_back(6.0 * c);
            for (const auto& d : {std::array<int, 2>{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, -1}, {-1, 1}}) {
                const auto f = id.find({q.first[0] + d[0], q.first[1] + d[1]});
                if (f != id.end()) r.j.push_back(f->second), r.v.push_back(-c);
            }
        }
        std::vector<double> l;
        std::vector<std::vector<double>> x;
        lowest_modes(K, std::vector<double>((std::size_t)o.n, 1.0), 120, l, x);
        take(l, x, o);
        return o;
    }();
    return m;
}

void polytope_points(int kind, std::vector<float>& p, std::vector<int>& edges) {
    std::vector<std::array<double, 4>> v;
    if (kind == kSh24Cell) {
        for (int i = 0; i < 4; ++i)
            for (int j = i + 1; j < 4; ++j)
                for (int s = 0; s < 4; ++s) {
                    std::array<double, 4> q{};
                    q[(std::size_t)i] = (s & 1 ? -1 : 1) * std::sqrt(0.5);
                    q[(std::size_t)j] = (s & 2 ? -1 : 1) * std::sqrt(0.5);
                    v.push_back(q);
                }
    } else {  // the 120 unit icosians
        for (int i = 0; i < 4; ++i)
            for (double s : {1.0, -1.0}) {
                std::array<double, 4> q{};
                q[(std::size_t)i] = s;
                v.push_back(q);
            }
        for (int s = 0; s < 16; ++s) v.push_back({s & 1 ? 0.5 : -0.5, s & 2 ? 0.5 : -0.5, s & 4 ? 0.5 : -0.5, s & 8 ? 0.5 : -0.5});
        const double f = 0.5 * (1.0 + std::sqrt(5.0)), b[4] = {0.5 * f, 0.5, 0.5 / f, 0.0};
        std::array<int, 4> o{0, 1, 2, 3};
        do {
            int inv = 0;
            for (int i = 0; i < 4; ++i)
                for (int j = i + 1; j < 4; ++j) inv += o[(std::size_t)i] > o[(std::size_t)j];
            if (inv % 2) continue;  // even permutations only
            for (int s = 0; s < 8; ++s) {
                std::array<double, 4> q{};
                for (int i = 0; i < 4; ++i) q[(std::size_t)o[(std::size_t)i]] = b[i] * (i < 3 && (s >> i & 1) ? -1.0 : 1.0);
                v.push_back(q);
            }
        } while (std::next_permutation(o.begin(), o.end()));
    }
    double near = 1e9;
    auto d2 = [&](std::size_t i, std::size_t j) {
        double d = 0.0;
        for (std::size_t k = 0; k < 4; ++k) d += (v[i][k] - v[j][k]) * (v[i][k] - v[j][k]);
        return d;
    };
    for (std::size_t j = 1; j < v.size(); ++j) near = std::min(near, d2(0, j));
    p.clear();
    edges.clear();
    for (std::size_t i = 0; i < v.size(); ++i) {
        for (double x : v[i]) p.push_back((float)x);
        for (std::size_t j = i + 1; j < v.size(); ++j)
            if (d2(i, j) < 1.01 * near) edges.insert(edges.end(), {(int)i, (int)j});
    }
}

const ShapeModes& polytope_modes(int kind) {
    auto make = [](int k) {  // equal weights joined by equal springs
        ShapeModes o;
        std::vector<int> e;
        polytope_points(k, o.pos, e);
        o.dims = 4;
        o.n = (int)o.pos.size() / 4;
        std::vector<double> a((std::size_t)o.n * o.n, 0.0), w, v;
        for (std::size_t i = 0; i < e.size(); i += 2) {
            const std::size_t p = (std::size_t)e[i], q = (std::size_t)e[i + 1], n = (std::size_t)o.n;
            a[p * n + q] = a[q * n + p] = -1.0;
            a[p * n + p] += 1.0;
            a[q * n + q] += 1.0;
        }
        symmetric_eigen(a, o.n, w, v);
        std::vector<std::vector<double>> x;
        for (int i = 0; i < o.n; ++i) x.emplace_back(v.begin() + i * o.n, v.begin() + (i + 1) * o.n);
        take(w, x, o);
        return o;
    };
    static const ShapeModes a = make(kSh24Cell);
    static const ShapeModes b = make(kSh600Cell);
    return kind == kSh24Cell ? a : b;
}

// Zeros of zeta on the critical line: sign changes of Hardy's Z(t), with zeta from the
// Euler-Maclaurin formula.
const std::vector<double>& zeta_zeros() {
    static const std::vector<double> z = [] {
        using C = std::complex<double>;
        constexpr int kMax = 260;
        std::vector<double> ln((std::size_t)kMax + 1, 0.0), sq((std::size_t)kMax + 1, 1.0);
        for (int k = 1; k <= kMax; ++k) ln[(std::size_t)k] = std::log((double)k), sq[(std::size_t)k] = 1.0 / std::sqrt((double)k);
        auto Z = [&](double t) {
            const int N = std::min(kMax, 20 + (int)(t / 2.0));
            C s(0.5, t), sum = 0.0;
            for (int k = 1; k < N; ++k) sum += std::polar(sq[(std::size_t)k], -t * ln[(std::size_t)k]);
            const C ns = std::polar(sq[(std::size_t)N], -t * ln[(std::size_t)N]);
            sum += ns * (double)N / (s - 1.0) + 0.5 * ns;
            static const double b[8] = {1.0 / 12, -1.0 / 720, 1.0 / 30240, -1.0 / 1209600, 1.0 / 47900160, -691.0 / 1307674368000.0,
                                        1.0 / 74724249600.0, -3617.0 / 10670622842880000.0};
            C f = s * ns / (double)N;
            for (int k = 0; k < 8; ++k) {
                sum += b[k] * f;
                f *= (s + (2.0 * k + 1.0)) * (s + (2.0 * k + 2.0)) / ((double)N * N);
            }
            const double th = 0.5 * t * std::log(t / (2.0 * kPi)) - 0.5 * t - kPi / 8 + 1.0 / (48.0 * t) + 7.0 / (5760.0 * t * t * t);
            return (std::polar(1.0, th) * sum).real();
        };
        std::vector<double> o;
        double a = 10.0, fa = Z(a);
        for (double t = 10.05; t < 450.0; t += 0.05) {
            const double ft = Z(t);
            if ((fa < 0.0) != (ft < 0.0)) {
                double lo = a, hi = t, fl = fa;
                for (int i = 0; i < 24; ++i) {
                    const double c = 0.5 * (lo + hi), fc = Z(c);
                    if ((fl < 0.0) != (fc < 0.0)) hi = c;
                    else lo = c, fl = fc;
                }
                o.push_back(0.5 * (lo + hi));
            }
            a = t;
            fa = ft;
        }
        return o;
    }();
    return z;
}

// ------------------------------------------------------------------ STL
bool load_stl(const std::string& path, ShapeMesh& out, std::string& error) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    std::vector<char> b;
    {
        std::error_code ec;
        const auto p = std::filesystem::u8path(path);
        const std::uintmax_t n = std::filesystem::is_regular_file(p, ec) ? std::filesystem::file_size(p, ec) : 0;
        std::ifstream f(p, std::ios::binary);
        if (ec || !f || n == 0) { error = "Cannot open " + name + "."; return false; }
        if (n > 400u << 20) { error = name + " is too large (over 400 MB)."; return false; }
        b.resize((std::size_t)n);
        f.read(b.data(), (std::streamsize)n);
        b.resize((std::size_t)std::max<std::streamsize>(0, f.gcount()));
    }
    std::vector<float> v;  // 9 per triangle
    std::uint32_t count = 0;
    if (b.size() >= 84) std::memcpy(&count, &b[80], 4);
    if (b.size() >= 84 && count > 0 && (std::uint64_t)count * 50 + 84 <= b.size()) {
        v.resize((std::size_t)count * 9);
        for (std::size_t i = 0; i < count; ++i) std::memcpy(&v[9 * i], &b[84 + 50 * i + 12], 36);
    } else {
        b.push_back(0);
        for (const char* s = b.data(); (s = std::strstr(s, "vertex")) != nullptr;) {
            s += 6;
            for (int k = 0; k < 3; ++k) {
                char* e = nullptr;
                v.push_back(std::strtof(s, &e));
                if (e == s) { v.clear(); s = b.data() + b.size() - 1; break; }
                s = e;
            }
        }
        v.resize(v.size() / 9 * 9);
    }
    for (float x : v)
        if (!std::isfinite(x) || std::fabs(x) > 1e9f) { error = name + " is damaged."; return false; }
    if (v.size() < 9 * 4) { error = "No 3D shape found in " + name + "."; return false; }
    // Middle and size.
    double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
    for (std::size_t i = 0; i < v.size(); ++i) lo[i % 3] = std::min(lo[i % 3], (double)v[i]), hi[i % 3] = std::max(hi[i % 3], (double)v[i]);
    double size = 0.0;
    for (int k = 0; k < 3; ++k) size = std::max(size, hi[k] - lo[k]);
    if (!(size > 0.0)) { error = "No 3D shape found in " + name + "."; return false; }
    for (std::size_t i = 0; i < v.size(); ++i) v[i] = (float)((v[i] - 0.5 * (lo[i % 3] + hi[i % 3])) * 1.9 / size);
    // Points closer than a cell become one; the cell grows until few enough are left.
    for (double cell = 1e-5;; cell *= cell < 0.01 ? 4.0 : 1.12) {
        struct Acc { double x[3] = {}; int n = 0, id = 0; };
        std::map<std::array<int, 3>, Acc> at;
        std::vector<Acc*> of(v.size() / 3);
        bool many = false;
        for (std::size_t i = 0; i < of.size() && !many; ++i) {
            std::array<int, 3> k;
            for (std::size_t c = 0; c < 3; ++c) k[c] = (int)std::floor(v[3 * i + c] / cell + 0.5);
            Acc& a = at[k];
            if (a.n++ == 0) a.id = (int)at.size() - 1;
            for (std::size_t c = 0; c < 3; ++c) a.x[c] += v[3 * i + c];
            of[i] = &a;
            many = (int)at.size() > kMeshMaxVerts;
        }
        if (many) continue;
        ShapeMesh m;
        m.name = name;
        m.p.resize(3 * at.size());
        for (const auto& q : at)
            for (std::size_t c = 0; c < 3; ++c) m.p[3 * (std::size_t)q.second.id + c] = (float)(q.second.x[c] / q.second.n);
        std::set<std::array<int, 3>> seen;
        for (std::size_t i = 0; i + 2 < of.size(); i += 3) {
            std::array<int, 3> t{of[i]->id, of[i + 1]->id, of[i + 2]->id}, s = t;
            if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
            std::sort(s.begin(), s.end());
            if (seen.insert(s).second)
                for (int x : t) m.t.push_back((std::uint16_t)x);
        }
        if (m.t.size() < 12) { error = "No 3D shape found in " + name + "."; return false; }
        out = std::move(m);
        return true;
    }
}

}  // namespace kcui
