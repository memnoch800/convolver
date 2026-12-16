#include <cstdint>
#include "kspace_ir.h"

#include <algorithm>
#include <cmath>

namespace kc {

static const double kPi = 3.14159265358979323846;

// Bessel J1 (Abramowitz & Stegun 9.4.4 and 9.4.6, |error| < 1e-7).
// Implemented here because libc++ (used for the Windows build) lacks
// std::cyl_bessel_j.
static double bessel_j1(double x) {
    const double ax = std::fabs(x);
    if (ax <= 3.0) {
        const double t = (x / 3.0) * (x / 3.0);
        const double p = 0.5 + t * (-0.56249985 + t * (0.21093573 + t * (-0.03954289 +
                         t * (0.00443319 + t * (-0.00031761 + t * 0.00001109)))));
        return x * p;
    }
    const double t = 3.0 / ax;
    const double f = 0.79788456 + t * (0.00000156 + t * (0.01659667 + t * (0.00017105 +
                     t * (-0.00249511 + t * (0.00113653 + t * -0.00020033)))));
    const double th = ax - 2.35619449 + t * (0.12499612 + t * (0.00005650 + t * (-0.00637879 +
                      t * (0.00074348 + t * (0.00079824 + t * -0.00029166)))));
    const double j = f * std::cos(th) / std::sqrt(ax);
    return x < 0 ? -j : j;
}

void line_order(LineOrder o, int ny, int* order) {
    if (o == LineOrder::Linear) {
        for (int m = 0; m < ny; ++m) order[m] = m;
        return;
    }
    // Centric: centre line first, then +1, -1, +2, -2, ...
    const int c = ny / 2;
    int m = 0;
    order[m++] = c;
    for (int d = 1; m < ny; ++d) {
        if (c + d < ny && m < ny) order[m++] = c + d;
        if (c - d >= 0 && m < ny) order[m++] = c - d;
    }
}

int shape_ir(float* h, int len, int max_len, const ShapeParams& s) {
    int pre = (int)(s.predelay_s * s.fs + 0.5f);
    if (pre < 0) pre = 0;
    if (pre > max_len) pre = max_len;
    if (len + pre > max_len) len = max_len - pre;
    if (pre > 0) {
        for (int n = len - 1; n >= 0; --n) h[n + pre] = h[n];
        for (int n = 0; n < pre; ++n) h[n] = 0.0f;
    }
    const int total = len + pre;
    if (s.decay_s > 0.0f) {
        const float k = 1.0f / (s.decay_s * s.fs);
        for (int n = pre; n < total; ++n) h[n] *= std::exp(-(float)(n - pre) * k);
    }
    if (s.normalize) {
        double e = 0.0;
        for (int n = 0; n < total; ++n) e += (double)h[n] * h[n];
        if (e > 0.0) {
            const float g = (float)(1.0 / std::sqrt(e));
            for (int n = 0; n < total; ++n) h[n] *= g;
        }
    }
    return total;
}

int raster_ir(const KGrid& g, LineOrder o, const ShapeParams& s, float* out, int max_len,
              int* order) {
    line_order(o, g.ny, order);
    int n = 0;
    for (int m = 0; m < g.ny && n < max_len; ++m) {
        const float* row = g.re + (std::size_t)order[m] * g.nx;
        for (int kx = 0; kx < g.nx && n < max_len; ++kx) out[n++] = row[kx];
    }
    return shape_ir(out, n, max_len, s);
}

int layout_cols(const KGrid& g, const CellLayout& lay) {
    int c = lay.cells_per_row;
    if (c <= 0 || c >= g.nx) return g.nx;
    return c;
}

int layout_count(const KGrid& g, const CellLayout& lay) {
    const int c = layout_cols(g, lay);
    return c == g.nx ? g.nx * g.ny : c * c;
}

// Native layout: rows are grid lines (ny of them, nx cells each). Coarse
// layout: C x C square cells, rows are groups of ny / C grid lines.
static void layout_shape(const KGrid& g, const CellLayout& lay, int* cols, int* rows, int* bx,
                         int* by) {
    const int c = layout_cols(g, lay);
    if (c == g.nx) {
        *cols = g.nx; *rows = g.ny; *bx = 1; *by = 1;
    } else {
        *cols = c; *rows = c; *bx = g.nx / c; *by = g.ny / c;
    }
}

int cell_index(const KGrid& g, LineOrder o, const CellLayout& lay, int kx, int ky, int* order) {
    int cols, rows, bx, by;
    layout_shape(g, lay, &cols, &rows, &bx, &by);
    line_order(o, rows, order);
    const int cy = ky / by, cx = kx / bx;
    int m = 0;
    for (int k = 0; k < rows; ++k)
        if (order[k] == cy) m = k;
    return m * cols + cx;
}

void cell_coords(const KGrid& g, LineOrder o, const CellLayout& lay, int n, int* cx, int* cy,
                 int* order) {
    int cols, rows, bx, by;
    layout_shape(g, lay, &cols, &rows, &bx, &by);
    line_order(o, rows, order);
    const int m = n / cols;
    *cx = (n % cols) * bx;
    *cy = order[m < rows ? m : rows - 1] * by;
}

int raster_sequence(const KGrid& g, LineOrder o, const CellLayout& lay, float* sr, float* si,
                    int* order) {
    int cols, rows, bx, by;
    layout_shape(g, lay, &cols, &rows, &bx, &by);
    line_order(o, rows, order);
    const float inv = 1.0f / (float)(bx * by);
    int n = 0;
    for (int m = 0; m < rows; ++m) {
        const int y0 = order[m] * by;
        for (int c = 0; c < cols; ++c, ++n) {
            const int x0 = c * bx;
            if (bx == 1 && by == 1) {
                sr[n] = g.re[(std::size_t)y0 * g.nx + x0];
                si[n] = g.im[(std::size_t)y0 * g.nx + x0];
                continue;
            }
            float ar = 0.0f, ai = 0.0f;
            for (int y = y0; y < y0 + by; ++y)
                for (int x = x0; x < x0 + bx; ++x) {
                    ar += g.re[(std::size_t)y * g.nx + x];
                    ai += g.im[(std::size_t)y * g.nx + x];
                }
            sr[n] = ar * inv;
            si[n] = ai * inv;
        }
    }
    return n;
}

float note_samples(float fs, float bpm, int division, bool triplet) {
    if (bpm <= 0.0f || division <= 0) return 1.0f;
    double v = (double)fs * 60.0 / bpm * 4.0 / division;
    if (triplet) v *= 2.0 / 3.0;
    return (float)v;
}

void mix_layers(const float* br, const float* bi, const float* pr, const float* pi, float b, int n,
                float* orr, float* oi) {
    for (int k = 0; k < n; ++k) {
        orr[k] = b * br[k] + pr[k];
        oi[k] = b * bi[k] + pi[k];
    }
}

int raster_ir_spaced(const KGrid& g, LineOrder o, const CellLayout& lay, const ShapeParams& s,
                     float* out, int max_len, float* scratch, int* order, long* full_len) {
    const float d = lay.samples_per_cell < 1.0f ? 1.0f : lay.samples_per_cell;
    const int count = raster_sequence(g, o, lay, scratch, scratch + (std::size_t)g.nx * g.ny, order);
    const long full = cell_sample(count - 1, d) + 1;
    if (full_len) *full_len = full;
    const int len = full < max_len ? (int)full : max_len;
    for (int t = 0; t < len; ++t) out[t] = 0.0f;
    for (int n = 0; n < count; ++n) {
        const long t = cell_sample(n, d);
        if (t >= len) break;
        out[t] += scratch[n];
    }
    return shape_ir(out, len, max_len, s);
}

int sonified_scratch_floats(const KGrid& g) { return 2 * g.nx * g.ny; }

int sonified_ir(const KGrid& g, const SonifyParams& p, const ShapeParams& s, float* out,
                int max_len, float* scratch, int* order) {
    const int L = g.nx * g.ny;
    float* ar = scratch;      // raster, real
    float* ai = scratch + L;  // raster, imaginary
    line_order(p.order, g.ny, order);
    int n = 0;
    for (int m = 0; m < g.ny; ++m) {
        const std::size_t row = (std::size_t)order[m] * g.nx;
        for (int kx = 0; kx < g.nx; ++kx, ++n) {
            ar[n] = g.re[row + kx];
            ai[n] = g.im[row + kx];
        }
    }
    // Compand.
    float mmax = 0.0f;
    for (int i = 0; i < L; ++i) {
        const float m = std::sqrt(ar[i] * ar[i] + ai[i] * ai[i]);
        if (m > mmax) mmax = m;
    }
    if (mmax > 0.0f && p.gamma != 1.0f) {
        for (int i = 0; i < L; ++i) {
            const float m = std::sqrt(ar[i] * ar[i] + ai[i] * ai[i]);
            if (m <= 0.0f) continue;
            const float k = std::pow(m / mmax, p.gamma) / m;  // new |s| / old |s|
            ar[i] *= k;
            ai[i] *= k;
        }
    }
    // Upsample by U with a Blackman-windowed sinc, 16 input samples per side:
    //   s_U[j] = sum_i s[i] sinc(j/U - i) w(j/U - i)
    // The kernel depends only on the phase j mod U, so it is tabulated once.
    const int U = p.stretch < 1 ? 1 : (p.stretch > 8 ? 8 : p.stretch);
    const int Q = 16;
    float kern[8][2 * 16];
    for (int ph = 0; ph < U; ++ph) {
        const double frac = (double)ph / U;
        for (int t = -Q + 1; t <= Q; ++t) {
            const double x = (double)t - frac;
            double v;
            if (std::fabs(x) < 1e-12) {
                v = 1.0;
            } else {
                const double sinc = std::sin(kPi * x) / (kPi * x);
                const double u = (x + Q) / (2.0 * Q);  // 0..1 across the window
                const double win = 0.42 - 0.5 * std::cos(2.0 * kPi * u) + 0.08 * std::cos(4.0 * kPi * u);
                v = sinc * win;
            }
            kern[ph][t + Q - 1] = (float)v;
        }
    }
    int len = L * U;
    if (len > max_len) len = max_len;
    const double w = 2.0 * kPi * p.carrier_hz / s.fs;
    const double cw = std::cos(w), sw = std::sin(w);
    double cph = 1.0, sph = 0.0;  // running carrier phasor, renormalised
    for (int j = 0; j < len; ++j) {
        const int i0 = j / U;
        const int ph = j % U;
        float sr, si;
        if (ph == 0) {
            sr = ar[i0];
            si = ai[i0];
        } else {
            float accr = 0.0f, acci = 0.0f;
            const float* k = kern[ph];
            for (int t = -Q + 1; t <= Q; ++t) {
                const int i = i0 + t;
                if (i < 0 || i >= L) continue;
                accr += ar[i] * k[t + Q - 1];
                acci += ai[i] * k[t + Q - 1];
            }
            sr = accr;
            si = acci;
        }
        // Carrier: Re{(sr + j si) e^{j w j}} = sr cos - si sin
        out[j] = (float)(sr * cph - si * sph);
        const double nc = cph * cw - sph * sw;
        const double ns = sph * cw + cph * sw;
        cph = nc;
        sph = ns;
        if ((j & 1023) == 1023) {  // keep |phasor| = 1
            const double r = 1.0 / std::sqrt(cph * cph + sph * sph);
            cph *= r;
            sph *= r;
        }
    }
    return shape_ir(out, len, max_len, s);
}

float sonified_period(const SonifyParams& p, const CellLayout& lay) {
    const int U = p.stretch < 1 ? 1 : (p.stretch > 8 ? 8 : p.stretch);
    return lay.samples_per_cell > (float)U ? lay.samples_per_cell : (float)U;
}

int sonified_ir_spaced(const KGrid& g, const SonifyParams& p, const CellLayout& lay,
                       const ShapeParams& s, float* out, int max_len, float* scratch, int* order,
                       long* full_len) {
    const int U = p.stretch < 1 ? 1 : (p.stretch > 8 ? 8 : p.stretch);
    const float period = sonified_period(p, lay);
    if (layout_cols(g, lay) == g.nx && period == (float)U) {
        if (full_len) *full_len = (long)g.nx * g.ny * U;
        return sonified_ir(g, p, s, out, max_len, scratch, order);
    }
    const int L = g.nx * g.ny;
    float* ar = scratch;
    float* ai = scratch + L;
    const int count = raster_sequence(g, p.order, lay, ar, ai, order);
    // Compand (as in sonified_ir).
    float mmax = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float m = std::sqrt(ar[i] * ar[i] + ai[i] * ai[i]);
        if (m > mmax) mmax = m;
    }
    if (mmax > 0.0f && p.gamma != 1.0f) {
        for (int i = 0; i < count; ++i) {
            const float m = std::sqrt(ar[i] * ar[i] + ai[i] * ai[i]);
            if (m <= 0.0f) continue;
            const float k = std::pow(m / mmax, p.gamma) / m;
            ar[i] *= k;
            ai[i] *= k;
        }
    }
    // Each cell: the stretch kernel (Blackman-windowed sinc, 16 input
    // samples per side, i.e. +-16 U output samples) centred on the cell,
    // times the carrier: y[t] += Re{ s_i k((t - t_i) / U) e^{j w t} }.
    const int Q = 16;
    const int half = Q * U;
    const long full = cell_sample(count - 1, period) + half + 1;
    if (full_len) *full_len = full;
    const int len = full < max_len ? (int)full : max_len;
    for (int t = 0; t < len; ++t) out[t] = 0.0f;
    const double w = 2.0 * kPi * p.carrier_hz / s.fs;
    for (int i = 0; i < count; ++i) {
        if (ar[i] == 0.0f && ai[i] == 0.0f) continue;
        const long ti = cell_sample(i, period);
        if (ti - half >= len) break;
        for (long t = ti - half + 1; t < ti + half; ++t) {
            if (t < 0 || t >= len) continue;
            const double x = (double)(t - ti) / U;
            double k;
            if (t == ti) {
                k = 1.0;
            } else {
                const double sinc = std::sin(kPi * x) / (kPi * x);
                const double u = (x + Q) / (2.0 * Q);
                k = sinc * (0.42 - 0.5 * std::cos(2.0 * kPi * u) + 0.08 * std::cos(4.0 * kPi * u));
            }
            const double ph = w * (double)t;
            out[t] += (float)(k * (ar[i] * std::cos(ph) - ai[i] * std::sin(ph)));
        }
    }
    return shape_ir(out, len, max_len, s);
}

double additive_row_freq(const AdditiveParams& a, int ny, int ky) {
    const double t = (double)(ny - 1 - ky) / (ny - 1);
    double f = a.f_min * std::pow((double)a.f_max / a.f_min, t);
    if (a.snap_semitones) {
        const double semis = std::round(12.0 * std::log2(f / 440.0));
        f = 440.0 * std::pow(2.0, semis / 12.0);
    }
    return f;
}

int additive_freq_row(const AdditiveParams& a, int ny, double f) {
    if (f <= 0.0) return ny - 1;
    const double t = std::log(f / a.f_min) / std::log((double)a.f_max / a.f_min);
    long ky = std::lround((ny - 1) - t * (ny - 1));
    if (ky < 0) ky = 0;
    if (ky > ny - 1) ky = ny - 1;
    return (int)ky;
}

int additive_ir(const KGrid& g, const AdditiveParams& a, const ShapeParams& s, float* out,
                int max_len) {
    int len = (int)(a.duration_s * s.fs);
    if (len > max_len) len = max_len;
    if (len < 1) len = 1;
    for (int n = 0; n < len; ++n) out[n] = 0.0f;

    // Magnitude per cell, and its maximum.
    float mmax = 0.0f;
    for (int i = 0; i < g.nx * g.ny; ++i) {
        float m = std::sqrt(g.re[i] * g.re[i] + g.im[i] * g.im[i]);
        if (m > mmax) mmax = m;
    }
    if (mmax <= 0.0f) return shape_ir(out, len, max_len, s);

    // Row ky = 0 is drawn at the top of the canvas, so the top row maps to
    // f_max and the bottom row (ky = ny - 1) to f_min.
    for (int ky = 0; ky < g.ny; ++ky) {
        float rowmax = 0.0f;
        for (int kx = 0; kx < g.nx; ++kx) {
            const int i = ky * g.nx + kx;
            float m = std::sqrt(g.re[i] * g.re[i] + g.im[i] * g.im[i]);
            if (m > rowmax) rowmax = m;
        }
        if (rowmax < a.threshold * mmax) continue;
        const double f = additive_row_freq(a, g.ny, ky);
        if (f >= 0.5 * s.fs) continue;
        const double w = 2.0 * kPi * f / s.fs;
        const double phase0 = 2.0 * kPi * (ky * 0.618033988749895);  // spread phases
        // The row's magnitude is interpolated linearly along x (time). Work
        // one cell span [x0, x0 + 1) at a time: two magnitudes per span, a
        // rotating phasor (exact sin / cos at the span start) instead of a
        // sin per sample, and silent spans skipped.
        const long span = g.nx - 1;  // 0 when nx = 1: one span, constant
        const float inv_m = 1.0f / mmax;
        for (int n0 = 0; n0 < len;) {
            const int x0 = span > 0 ? (int)(((long)n0 * span) / len) : 0;
            const int x1 = x0 + 1 < g.nx ? x0 + 1 : x0;
            const long nend = span > 0 ? (((long)(x0 + 1) * len + span - 1) / span) : len;
            const int n1 = nend < len ? (int)nend : len;
            const int i0 = ky * g.nx + x0, i1 = ky * g.nx + x1;
            const float m0 = std::sqrt(g.re[i0] * g.re[i0] + g.im[i0] * g.im[i0]) * inv_m;
            const float m1 = std::sqrt(g.re[i1] * g.re[i1] + g.im[i1] * g.im[i1]) * inv_m;
            if (m0 > 0.0f || m1 > 0.0f) {
                // 8 samples per step: sin(p + w k) = sin p cos wk + cos p sin wk,
                // with the base phase p rotated by 8 w (vectorises).
                float ck[8], sk[8];
                for (int k = 0; k < 8; ++k) {
                    ck[k] = (float)std::cos(w * k);
                    sk[k] = (float)std::sin(w * k);
                }
                const double c8 = std::cos(8.0 * w), s8 = std::sin(8.0 * w);
                double sn = std::sin(w * n0 + phase0), cs = std::cos(w * n0 + phase0);
                // fraction along the span at n: (n * span - x0 * len) / len
                const float fr0 = span > 0 ? (float)((long)n0 * span - (long)x0 * len) / (float)len : 0.0f;
                const float dfr = span > 0 ? (float)span / (float)len : 0.0f;
                const float a0 = m0 + (m1 - m0) * fr0, da = (m1 - m0) * dfr;
                for (int n = n0; n < n1; n += 8) {
                    const int cnt = n1 - n < 8 ? n1 - n : 8;
                    const float fs_ = (float)sn, fc = (float)cs;
                    const float an = a0 + da * (float)(n - n0);
                    for (int k = 0; k < cnt; ++k) {
                        const float amp = an + da * (float)k;
                        out[n + k] += (amp > 0.0f ? amp : 0.0f) * (fs_ * ck[k] + fc * sk[k]);
                    }
                    const double ns = sn * c8 + cs * s8;
                    cs = cs * c8 - sn * s8;
                    sn = ns;
                }
            }
            n0 = n1;
        }
    }
    return shape_ir(out, len, max_len, s);
}

bool KspaceImage::init(Arena& a, int nx, int ny) {
    nx_ = nx;
    ny_ = ny;
    if (!fx_.init(a, nx) || !fy_.init(a, ny)) return false;
    wr_ = a.alloc<float>((std::size_t)nx * ny);
    wi_ = a.alloc<float>((std::size_t)nx * ny);
    cr_ = a.alloc<float>(ny);
    ci_ = a.alloc<float>(ny);
    return !a.failed();
}

// With the k-space centre at (nx/2, ny/2), multiplying by (-1)^(x+y) before
// and after a plain inverse FFT gives a centred image (fftshift/ifftshift).
void KspaceImage::reconstruct(const KGrid& g, float* mag) {
    const int nx = nx_, ny = ny_;
    for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) {
            const int i = y * nx + x;
            const float s = ((x + y) & 1) ? -1.0f : 1.0f;
            wr_[i] = s * g.re[i];
            wi_[i] = s * g.im[i];
        }
    for (int y = 0; y < ny; ++y) fx_.inverse(wr_ + (std::size_t)y * nx, wi_ + (std::size_t)y * nx);
    for (int x = 0; x < nx; ++x) {
        for (int y = 0; y < ny; ++y) {
            cr_[y] = wr_[y * nx + x];
            ci_[y] = wi_[y * nx + x];
        }
        fy_.inverse(cr_, ci_);
        for (int y = 0; y < ny; ++y) {
            wr_[y * nx + x] = cr_[y];
            wi_[y * nx + x] = ci_[y];
        }
    }
    for (int i = 0; i < nx * ny; ++i) mag[i] = std::sqrt(wr_[i] * wr_[i] + wi_[i] * wi_[i]);
}

void KspaceImage::forward(const float* img, KGrid& g) {
    const int nx = nx_, ny = ny_;
    // (-1)^(x+y) before and after the transform centres both domains
    // (for even sizes it is the same as fftshift / ifftshift).
    for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) {
            const int i = y * nx + x;
            wr_[i] = ((x + y) & 1) ? -img[i] : img[i];
            wi_[i] = 0.0f;
        }
    for (int y = 0; y < ny; ++y) fx_.forward(wr_ + (std::size_t)y * nx, wi_ + (std::size_t)y * nx);
    for (int x = 0; x < nx; ++x) {
        for (int y = 0; y < ny; ++y) {
            cr_[y] = wr_[y * nx + x];
            ci_[y] = wi_[y * nx + x];
        }
        fy_.forward(cr_, ci_);
        for (int y = 0; y < ny; ++y) {
            const float s = ((x + y) & 1) ? -1.0f : 1.0f;
            g.re[y * nx + x] = s * cr_[y];
            g.im[y * nx + x] = s * ci_[y];
        }
    }
}

// Shepp-Logan: sum of ellipses. The analytic Fourier transform of a
// uniform ellipse is used, so the k-space is exact (no image-domain
// aliasing from an FFT of a rasterised phantom).
namespace {

// Sum of ellipses e[k] = {intensity, a, b, x0, y0, phi (deg)}: analytic k-space.
void ellipses_kspace(KGrid& g, const double (*E)[6], int count) {
    const int nx = g.nx, ny = g.ny;
    // Field of view spans [-1, 1] in x and y; k in cycles per unit length.
    for (int ky = 0; ky < ny; ++ky) {
        for (int kx = 0; kx < nx; ++kx) {
            const double u = (kx - nx / 2) / 2.0;  // cycles per unit (FOV = 2)
            const double v = (ky - ny / 2) / 2.0;
            double sr = 0.0, si = 0.0;
            for (int k = 0; k < count; ++k) {
                const double* e = E[k];
                const double A = e[0], a = e[1], b = e[2], x0 = e[3], y0 = e[4];
                const double ph = e[5] * kPi / 180.0;
                const double ur = u * std::cos(ph) + v * std::sin(ph);
                const double vr = -u * std::sin(ph) + v * std::cos(ph);
                const double r = std::sqrt((a * ur) * (a * ur) + (b * vr) * (b * vr));
                // FT of unit disc of radius 1 at radial frequency r: J1(2 pi r)/r
                double amp;
                if (r < 1e-9) {
                    amp = kPi;
                } else {
                    amp = bessel_j1(2.0 * kPi * r) / r;
                }
                amp *= A * a * b;
                const double shift = -2.0 * kPi * (u * x0 + v * y0);
                sr += amp * std::cos(shift);
                si += amp * std::sin(shift);
            }
            // Riemann sum: f(x) ~ sum F(k/2) e^{...} (1/2)^2, and the inverse FFT
            // divides by nx*ny, so S = F * nx * ny / 4 gives image values ~ A.
            const double scale = (double)nx * ny / 4.0;
            g.r(kx, ky) = (float)(sr * scale);
            g.i(kx, ky) = (float)(si * scale);
        }
    }
}

}  // namespace

void shepp_logan_kspace(KGrid& g, Arena&) {
    // intensity, a, b, x0, y0, phi(deg) -- modified Shepp-Logan (Toft)
    static const double E[10][6] = {
        {1.0, 0.69, 0.92, 0.0, 0.0, 0},       {-0.8, 0.6624, 0.874, 0.0, -0.0184, 0},
        {-0.2, 0.11, 0.31, 0.22, 0.0, -18},   {-0.2, 0.16, 0.41, -0.22, 0.0, 18},
        {0.1, 0.21, 0.25, 0.0, 0.35, 0},      {0.1, 0.046, 0.046, 0.0, 0.1, 0},
        {0.1, 0.046, 0.046, 0.0, -0.1, 0},    {0.1, 0.046, 0.023, -0.08, -0.605, 0},
        {0.1, 0.023, 0.023, 0.0, -0.606, 0},  {0.1, 0.023, 0.046, 0.06, -0.605, 0}};
    ellipses_kspace(g, E, 10);
}

void random_phantom_kspace(KGrid& g, unsigned seed) {
    // Small portable generator (same numbers on every platform and compiler).
    std::uint64_t st = 0x9E3779B97F4A7C15ull ^ seed;
    auto next = [&]() {
        st += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = st;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return (double)((z ^ (z >> 31)) >> 11) * (1.0 / 9007199254740992.0);  // [0, 1)
    };
    auto uni = [&](double lo, double hi) { return lo + (hi - lo) * next(); };
    double E[32][6];
    int n = 0;
    // Head and skull.
    const double ha = uni(0.55, 0.76), hb = uni(0.74, 0.93), hphi = uni(-12.0, 12.0);
    const double hx = uni(-0.04, 0.04), hy = uni(-0.04, 0.04), skull = uni(0.03, 0.07);
    const double e0[6] = {1.0, ha, hb, hx, hy, hphi};
    const double e1[6] = {-uni(0.7, 0.85), ha - skull, hb - skull * 1.3, hx, hy - 0.5 * skull, hphi};
    for (int k = 0; k < 6; ++k) {
        E[n][k] = e0[k];
        E[n + 1][k] = e1[k];
    }
    n += 2;
    // Features inside: small ones more often; some mirrored left / right.
    const int features = 5 + (int)(next() * 8.0);
    for (int f = 0; f < features && n < 31; ++f) {
        const double s = next();
        const double a = 0.02 + 0.30 * s * s, b = a * uni(0.4, 2.2);
        double x0, y0;
        do {  // centre well inside the skull
            x0 = uni(-1.0, 1.0);
            y0 = uni(-1.0, 1.0);
        } while ((x0 * x0) / (ha * ha * 0.55) + (y0 * y0) / (hb * hb * 0.55) > 1.0);
        double A = uni(-0.3, 0.35);
        if (std::fabs(A) < 0.06) A = A < 0 ? -0.06 : 0.06;
        const double phi = uni(-90.0, 90.0);
        const double e[6] = {A, a, std::min(b, 0.5), hx + x0, hy + y0, hphi + phi};
        for (int k = 0; k < 6; ++k) E[n][k] = e[k];
        ++n;
        if (next() < 0.45 && std::fabs(x0) > 0.05) {  // a mirrored twin
            const double m[6] = {A, a, std::min(b, 0.5), hx - x0, hy + y0, hphi - phi};
            for (int k = 0; k < 6; ++k) E[n][k] = m[k];
            ++n;
        }
    }
    ellipses_kspace(g, E, n);
}

}  // namespace kc
