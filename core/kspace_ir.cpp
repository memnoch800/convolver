#include "kspace_ir.h"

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

int cell_cols(const KGrid& g, int c) { return (c <= 0 || c > g.nx) ? g.nx : c; }

int cell_rows(const KGrid& g, int c) {
    const int b = g.nx / cell_cols(g, c);
    return g.ny / b;
}

void cell_value(const KGrid& g, int c, int cx, int cy, float* re, float* im) {
    const int b = g.nx / cell_cols(g, c);
    if (b == 1) {
        *re = g.re[(std::size_t)cy * g.nx + cx];
        *im = g.im[(std::size_t)cy * g.nx + cx];
        return;
    }
    double sr = 0.0, si = 0.0;
    for (int y = cy * b; y < (cy + 1) * b; ++y)
        for (int x = cx * b; x < (cx + 1) * b; ++x) {
            sr += g.re[(std::size_t)y * g.nx + x];
            si += g.im[(std::size_t)y * g.nx + x];
        }
    *re = (float)(sr / (b * b));
    *im = (float)(si / (b * b));
}

long long raster_span(int cells, double d, int stretch) {
    if (cells <= 0) return 0;
    if (d < 1.0) d = 1.0;
    return ((long long)std::llround((cells - 1) * d) + 1) * (stretch < 1 ? 1 : stretch);
}

int raster_ir(const KGrid& g, LineOrder o, const ShapeParams& s, float* out, int max_len,
              int* order) {
    RasterParams r;
    r.order = o;
    return raster_ir(g, r, s, out, max_len, order);
}

int raster_ir(const KGrid& g, const RasterParams& rp, const ShapeParams& s, float* out, int max_len,
              int* order) {
    const int C = cell_cols(g, rp.cells_per_row), R = cell_rows(g, rp.cells_per_row);
    const double d = rp.samples_per_cell < 1.0 ? 1.0 : rp.samples_per_cell;
    line_order(rp.order, R, order);
    const long long span = raster_span(C * R, d);
    const int len = (int)(span < max_len ? span : max_len);
    for (int n = 0; n < len; ++n) out[n] = 0.0f;
    for (int m = 0; m < R; ++m) {
        for (int cx = 0; cx < C; ++cx) {
            const long long pos = std::llround((double)(m * C + cx) * d);
            if (pos >= len) return shape_ir(out, len, max_len, s);
            float re, im;
            cell_value(g, C, cx, order[m], &re, &im);
            out[pos] = re;
        }
    }
    return shape_ir(out, len, max_len, s);
}

int sonified_scratch_floats(const KGrid& g) { return 2 * g.nx * g.ny; }

int sonified_ir(const KGrid& g, const SonifyParams& p, const ShapeParams& s, float* out,
                int max_len, float* scratch, int* order) {
    const int C = cell_cols(g, p.cells_per_row), R = cell_rows(g, p.cells_per_row);
    const int L = C * R;
    float* ar = scratch;      // raster, real
    float* ai = scratch + L;  // raster, imaginary
    line_order(p.order, R, order);
    int n = 0;
    for (int m = 0; m < R; ++m)
        for (int cx = 0; cx < C; ++cx, ++n) cell_value(g, C, cx, order[m], &ar[n], &ai[n]);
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
    const double D = p.samples_per_cell < 1.0 ? 1.0 : p.samples_per_cell;
    const long long span = raster_span(L, D, U);
    const int len = (int)(span < max_len ? span : max_len);
    const double w = 2.0 * kPi * p.carrier_hz / s.fs;
    const double cw = std::cos(w), sw = std::sin(w);
    double cph = 1.0, sph = 0.0;  // running carrier phasor, renormalised
    for (int j = 0; j < len; ++j) {
        const int i0 = j / U;
        const int ph = j % U;
        float sr, si;
        if (D != 1.0) {
            // Sparse: cell n sits at round(n * D); gather the cells whose
            // positions fall inside the kernel around i0.
            sr = si = 0.0f;
            long long nlo = (long long)std::floor((i0 - Q + 1) / D) - 1;
            long long nhi = (long long)std::ceil((i0 + Q) / D) + 1;
            if (nlo < 0) nlo = 0;
            if (nhi > L - 1) nhi = L - 1;
            for (long long c = nlo; c <= nhi; ++c) {
                const long long t = std::llround((double)c * D) - i0;
                if (ph == 0) {
                    if (t == 0) { sr = ar[c]; si = ai[c]; }
                } else if (t > -Q && t <= Q) {
                    sr += ar[c] * kern[ph][t + Q - 1];
                    si += ai[c] * kern[ph][t + Q - 1];
                }
            }
        } else if (ph == 0) {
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

double additive_row_freq(const AdditiveParams& a, int ny, int ky) {
    const double t = (double)(ny - 1 - ky) / (ny - 1);
    double f = a.f_min * std::pow((double)a.f_max / a.f_min, t);
    if (a.snap_semitones) {
        const double semis = std::round(12.0 * std::log2(f / 440.0));
        f = 440.0 * std::pow(2.0, semis / 12.0);
    }
    return f;
}

double additive_freq_row(const AdditiveParams& a, int ny, double f) {
    const double t = std::log(f / a.f_min) / std::log((double)a.f_max / a.f_min);
    return (ny - 1) - t * (ny - 1);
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
        for (int n = 0; n < len; ++n) {
            // Linear interpolation of the row's magnitude along x (time).
            const float xf = (float)n / (float)len * (float)(g.nx - 1);
            const int x0 = (int)xf;
            const int x1 = x0 + 1 < g.nx ? x0 + 1 : x0;
            const float fr = xf - (float)x0;
            const int i0 = ky * g.nx + x0, i1 = ky * g.nx + x1;
            const float m0 = std::sqrt(g.re[i0] * g.re[i0] + g.im[i0] * g.im[i0]);
            const float m1 = std::sqrt(g.re[i1] * g.re[i1] + g.im[i1] * g.im[i1]);
            const float amp = (m0 + (m1 - m0) * fr) / mmax;
            if (amp <= 0.0f) continue;
            out[n] += amp * (float)std::sin(w * n + phase0);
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

// S = s * FFT2(s * rho) with s = (-1)^(x+y): the forward counterpart of
// reconstruct(), equal to fftshift(fft2(ifftshift(rho))) for even sizes.
void KspaceImage::from_image(const float* img, KGrid& g) {
    const int nx = nx_, ny = ny_;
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
            const float sg = ((x + y) & 1) ? -1.0f : 1.0f;
            g.re[y * nx + x] = sg * cr_[y];
            g.im[y * nx + x] = sg * ci_[y];
        }
    }
}

// Shepp-Logan: sum of ellipses. The analytic Fourier transform of a
// uniform ellipse is used, so the k-space is exact (no image-domain
// aliasing from an FFT of a rasterised phantom).
void shepp_logan_kspace(KGrid& g, Arena&) {
    // intensity, a, b, x0, y0, phi(deg) -- modified Shepp-Logan (Toft)
    static const double E[10][6] = {
        {1.0, 0.69, 0.92, 0.0, 0.0, 0},       {-0.8, 0.6624, 0.874, 0.0, -0.0184, 0},
        {-0.2, 0.11, 0.31, 0.22, 0.0, -18},   {-0.2, 0.16, 0.41, -0.22, 0.0, 18},
        {0.1, 0.21, 0.25, 0.0, 0.35, 0},      {0.1, 0.046, 0.046, 0.0, 0.1, 0},
        {0.1, 0.046, 0.046, 0.0, -0.1, 0},    {0.1, 0.046, 0.023, -0.08, -0.605, 0},
        {0.1, 0.023, 0.023, 0.0, -0.606, 0},  {0.1, 0.023, 0.046, 0.06, -0.605, 0}};
    const int nx = g.nx, ny = g.ny;
    // Field of view spans [-1, 1] in x and y; k in cycles per unit length.
    for (int ky = 0; ky < ny; ++ky) {
        for (int kx = 0; kx < nx; ++kx) {
            const double u = (kx - nx / 2) / 2.0;  // cycles per unit (FOV = 2)
            const double v = (ky - ny / 2) / 2.0;
            double sr = 0.0, si = 0.0;
            for (const auto& e : E) {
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

}  // namespace kc
