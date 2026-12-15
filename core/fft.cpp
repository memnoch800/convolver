#include "fft.h"

#include <cmath>
#include <cstdint>

#include "../third_party/pffft/pffft.h"

namespace kc {

static const double kPi = 3.14159265358979323846;

bool ComplexFft::init(Arena& a, int n) {
    if (n < 2 || (n & (n - 1)) != 0) return false;
    n_ = n;
    log2n_ = 0;
    while ((1 << log2n_) < n) ++log2n_;
    cos_ = a.alloc<float>(n / 2);
    sin_ = a.alloc<float>(n / 2);
    rev_ = a.alloc<int>(n);
    if (a.failed()) return false;
    for (int k = 0; k < n / 2; ++k) {
        double t = 2.0 * kPi * k / n;
        cos_[k] = (float)std::cos(t);
        sin_[k] = (float)std::sin(t);
    }
    for (int i = 0; i < n; ++i) {
        int r = 0;
        for (int b = 0; b < log2n_; ++b) r |= ((i >> b) & 1) << (log2n_ - 1 - b);
        rev_[i] = r;
    }
    return true;
}

void ComplexFft::run(float* re, float* im, float sign) const {
    const int n = n_;
    for (int i = 0; i < n; ++i) {
        int j = rev_[i];
        if (j > i) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const int half = len >> 1;
        const int step = n / len;
        for (int start = 0; start < n; start += len) {
            for (int k = 0; k < half; ++k) {
                const float wr = cos_[k * step];
                const float wi = sign * sin_[k * step];
                const int i0 = start + k;
                const int i1 = i0 + half;
                const float tr = re[i1] * wr - im[i1] * wi;
                const float ti = re[i1] * wi + im[i1] * wr;
                re[i1] = re[i0] - tr;
                im[i1] = im[i0] - ti;
                re[i0] += tr;
                im[i0] += ti;
            }
        }
    }
}

void ComplexFft::inverse(float* re, float* im) const {
    run(re, im, +1.0f);
    const float s = 1.0f / (float)n_;
    for (int i = 0; i < n_; ++i) {
        re[i] *= s;
        im[i] *= s;
    }
}

// Build with KC_FFT_REFERENCE to use the radix-2 code everywhere (A/B).
#ifdef KC_FFT_REFERENCE
static bool use_pffft(int) { return false; }
#else
static bool use_pffft(int n) { return n >= 32; }
#endif

std::size_t RealFft::bytes(int n) {
    const std::size_t ref = ComplexFft::bytes(n / 2) + 4 * 64 + (std::size_t)(2 * n + 2) * 4;
    if (!use_pffft(n)) return ref;
    // The reference tables are still built (they are small and keep the
    // fallback); plus the pffft setup and two aligned buffers.
    return ref + pffft_setup_bytes(n, PFFFT_REAL) + 64 + 2 * ((std::size_t)n * 4 + 64);
}

bool RealFft::init(Arena& a, int n, bool reference) {
    if (n < 4 || (n & (n - 1)) != 0) return false;
    n_ = n;
    pf_ = nullptr;
    if (use_pffft(n) && !reference) {
        const std::size_t sb = pffft_setup_bytes(n, PFFFT_REAL);
        unsigned char* mem = a.alloc<unsigned char>(sb, 64);
        buf_ = a.alloc<float>((std::size_t)n);
        work_ = a.alloc<float>((std::size_t)n);
        if (a.failed()) return false;
        pf_ = pffft_init_setup(mem, sb, n, PFFFT_REAL);
        if (!pf_) return false;
    }
    if (!half_.init(a, n / 2)) return false;
    wr_ = a.alloc<float>(n / 2 + 1);
    wi_ = a.alloc<float>(n / 2 + 1);
    zr_ = a.alloc<float>(n / 2);
    zi_ = a.alloc<float>(n / 2);
    if (a.failed()) return false;
    for (int k = 0; k <= n / 2; ++k) {
        double t = -2.0 * kPi * k / n;
        wr_[k] = (float)std::cos(t);
        wi_[k] = (float)std::sin(t);
    }
    return true;
}

// Pack z[m] = x[2m] + j x[2m+1], Z = FFT_{n/2}(z), then for k = 0..n/2:
//   E[k] = (Z[k] + conj(Z[M-k])) / 2
//   O[k] = (Z[k] - conj(Z[M-k])) / (2j)
//   X[k] = E[k] + W^k O[k],   W = e^{-j 2 pi / n},  Z[M] := Z[0]
void RealFft::forward(const float* x, float* re, float* im) const {
    const int M = n_ / 2;
    if (pf_) {
        // pffft wants 16-byte aligned buffers; input and output may alias.
        const float* src = x;
        if (((std::uintptr_t)x & 15) != 0) {
            for (int i = 0; i < n_; ++i) buf_[i] = x[i];
            src = buf_;
        }
        pffft_transform_ordered(pf_, src, buf_, work_, PFFFT_FORWARD);
        // Ordered real spectrum: [X0, X(n/2), Re X1, Im X1, Re X2, Im X2, ...]
        re[0] = buf_[0];
        im[0] = 0.0f;
        re[M] = buf_[1];
        im[M] = 0.0f;
        for (int k = 1; k < M; ++k) {
            re[k] = buf_[2 * k];
            im[k] = buf_[2 * k + 1];
        }
        return;
    }
    for (int m = 0; m < M; ++m) {
        zr_[m] = x[2 * m];
        zi_[m] = x[2 * m + 1];
    }
    half_.forward(zr_, zi_);
    for (int k = 0; k <= M; ++k) {
        const int a = (k == M) ? 0 : k;
        const int b = (k == 0) ? 0 : M - k;
        const float zr = zr_[a], zi = zi_[a];
        const float cr = zr_[b], ci = -zi_[b];  // conj(Z[M-k])
        const float er = 0.5f * (zr + cr), ei = 0.5f * (zi + ci);
        // (Z - conj) / (2j) = (dr + j di) / (2j) = (di - j dr) / 2
        const float dr = zr - cr, di = zi - ci;
        const float orr = 0.5f * di, oi = -0.5f * dr;
        re[k] = er + wr_[k] * orr - wi_[k] * oi;
        im[k] = ei + wr_[k] * oi + wi_[k] * orr;
    }
}

// Inverse of the above: for k = 0..M-1
//   E[k] = (X[k] + conj(X[M-k])) / 2
//   O[k] = (X[k] - conj(X[M-k])) / 2 * W^{-k}
//   Z[k] = E[k] + j O[k],  z = IFFT_{n/2}(Z),  x[2m] = Re z, x[2m+1] = Im z
void RealFft::inverse(const float* re, const float* im, float* x) const {
    const int M = n_ / 2;
    if (pf_) {
        // pffft's inverse is unscaled: fold the 1/n in here.
        const float s = 1.0f / (float)n_;
        buf_[0] = re[0] * s;
        buf_[1] = re[M] * s;
        for (int k = 1; k < M; ++k) {
            buf_[2 * k] = re[k] * s;
            buf_[2 * k + 1] = im[k] * s;
        }
        if (((std::uintptr_t)x & 15) == 0) {
            pffft_transform_ordered(pf_, buf_, x, work_, PFFFT_BACKWARD);
        } else {
            pffft_transform_ordered(pf_, buf_, buf_, work_, PFFFT_BACKWARD);
            for (int i = 0; i < n_; ++i) x[i] = buf_[i];
        }
        return;
    }
    for (int k = 0; k < M; ++k) {
        const float xr = re[k], xi = im[k];
        const float cr = re[M - k], ci = -im[M - k];
        const float er = 0.5f * (xr + cr), ei = 0.5f * (xi + ci);
        const float dr = 0.5f * (xr - cr), di = 0.5f * (xi - ci);
        // multiply by W^{-k} = conj(W^k)
        const float orr = dr * wr_[k] + di * wi_[k];
        const float oi = di * wr_[k] - dr * wi_[k];
        zr_[k] = er - oi;  // E + j O
        zi_[k] = ei + orr;
    }
    half_.inverse(zr_, zi_);  // includes 1/M
    // Overall scale must be 1/n: half_.inverse gave 1/M = 2/n, and the
    // E/O split above already halved, so the result is exactly 1/n.
    for (int m = 0; m < M; ++m) {
        x[2 * m] = zr_[m];
        x[2 * m + 1] = zi_[m];
    }
}

}  // namespace kc
