#include "spectral_mac.h"

#if defined(__x86_64__) || defined(_M_X64)
#define KC_X64 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define KC_AVX2_FN
#else
#include <cpuid.h>
#define KC_AVX2_FN __attribute__((target("avx2,fma")))
#endif
#endif

namespace kc {
namespace {

// ------------------------------------------------------------- portable

void mac1_portable(const MacRing& x, int p0, int p1, int k0, int k1,
                   const float* hr_, const float* hi_, float* ar_, float* ai_) {
    const int K = x.K;
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        // restrict: no aliasing, so the loop vectorises without overlap checks.
        const float* __restrict xr = x.xr + (long)slot * K;
        const float* __restrict xi = x.xi + (long)slot * K;
        const float* __restrict hr = hr_ + (long)p * K;
        const float* __restrict hi = hi_ + (long)p * K;
        float* __restrict ar = ar_;
        float* __restrict ai = ai_;
        for (int k = k0; k < k1; ++k) {
            ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
            ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
}

void mac2_portable(const MacRing& x, int p0, int p1, int k0, int k1,
                   const float* hr0_, const float* hi0_, float* ar0_, float* ai0_,
                   const float* hr1_, const float* hi1_, float* ar1_, float* ai1_) {
    const int K = x.K;
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        const float* __restrict xr = x.xr + (long)slot * K;
        const float* __restrict xi = x.xi + (long)slot * K;
        const float* __restrict hr0 = hr0_ + (long)p * K;
        const float* __restrict hi0 = hi0_ + (long)p * K;
        const float* __restrict hr1 = hr1_ + (long)p * K;
        const float* __restrict hi1 = hi1_ + (long)p * K;
        float* __restrict ar0 = ar0_;
        float* __restrict ai0 = ai0_;
        float* __restrict ar1 = ar1_;
        float* __restrict ai1 = ai1_;
        for (int k = k0; k < k1; ++k) {
            const float a = xr[k], b = xi[k];
            ar0[k] += a * hr0[k] - b * hi0[k];
            ai0[k] += a * hi0[k] + b * hr0[k];
            ar1[k] += a * hr1[k] - b * hi1[k];
            ai1[k] += a * hi1[k] + b * hr1[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
}

const MacKernels kPortable = {mac1_portable, mac2_portable, "portable"};

#ifdef KC_X64
// ------------------------------------------------------------- AVX2 + FMA
// Register tiles: a tile of bins keeps its accumulators in registers for
// the whole partition loop (loaded and stored once, not once per
// partition); N8 vectors of 8 bins plus `tail` (< 8) scalar bins.

template <int N8>
KC_AVX2_FN void tile1(const MacRing& x, int p0, int p1, int k0, int tail,
                      const float* hr_, const float* hi_, float* ar, float* ai) {
    const int K = x.K;
    __m256 r[N8 > 0 ? N8 : 1], i[N8 > 0 ? N8 : 1];
    float tr[8], ti[8];
    for (int j = 0; j < N8; ++j) {
        r[j] = _mm256_loadu_ps(ar + k0 + 8 * j);
        i[j] = _mm256_loadu_ps(ai + k0 + 8 * j);
    }
    const int kt = k0 + 8 * N8;
    for (int t = 0; t < tail; ++t) {
        tr[t] = ar[kt + t];
        ti[t] = ai[kt + t];
    }
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        const float* xr = x.xr + (long)slot * K + k0;
        const float* xi = x.xi + (long)slot * K + k0;
        const float* hr = hr_ + (long)p * K + k0;
        const float* hi = hi_ + (long)p * K + k0;
        for (int j = 0; j < N8; ++j) {
            const __m256 a = _mm256_loadu_ps(xr + 8 * j), b = _mm256_loadu_ps(xi + 8 * j);
            const __m256 c = _mm256_loadu_ps(hr + 8 * j), d = _mm256_loadu_ps(hi + 8 * j);
            r[j] = _mm256_fnmadd_ps(b, d, _mm256_fmadd_ps(a, c, r[j]));
            i[j] = _mm256_fmadd_ps(b, c, _mm256_fmadd_ps(a, d, i[j]));
        }
        for (int t = 0; t < tail; ++t) {
            const int k = 8 * N8 + t;
            tr[t] += xr[k] * hr[k] - xi[k] * hi[k];
            ti[t] += xr[k] * hi[k] + xi[k] * hr[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
    for (int j = 0; j < N8; ++j) {
        _mm256_storeu_ps(ar + k0 + 8 * j, r[j]);
        _mm256_storeu_ps(ai + k0 + 8 * j, i[j]);
    }
    for (int t = 0; t < tail; ++t) {
        ar[kt + t] = tr[t];
        ai[kt + t] = ti[t];
    }
}

// Long spectra (large partitions): partition by partition, streaming each
// row once; the accumulator row stays in L1. Register tiles would walk the
// rows once per tile instead.
constexpr int kTileMaxBins = 72;

KC_AVX2_FN void rows1(const MacRing& x, int p0, int p1, int k0, int k1,
                      const float* hr_, const float* hi_, float* ar, float* ai) {
    const int K = x.K, n8 = (k1 - k0) / 8 * 8;
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        const float* xr = x.xr + (long)slot * K;
        const float* xi = x.xi + (long)slot * K;
        const float* hr = hr_ + (long)p * K;
        const float* hi = hi_ + (long)p * K;
        int k = k0;
        for (; k < k0 + n8; k += 8) {
            const __m256 a = _mm256_loadu_ps(xr + k), b = _mm256_loadu_ps(xi + k);
            const __m256 c = _mm256_loadu_ps(hr + k), d = _mm256_loadu_ps(hi + k);
            _mm256_storeu_ps(ar + k, _mm256_fnmadd_ps(b, d, _mm256_fmadd_ps(a, c, _mm256_loadu_ps(ar + k))));
            _mm256_storeu_ps(ai + k, _mm256_fmadd_ps(b, c, _mm256_fmadd_ps(a, d, _mm256_loadu_ps(ai + k))));
        }
        for (; k < k1; ++k) {
            ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
            ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
}

KC_AVX2_FN void rows2(const MacRing& x, int p0, int p1, int k0, int k1,
                      const float* hr0_, const float* hi0_, float* ar0, float* ai0,
                      const float* hr1_, const float* hi1_, float* ar1, float* ai1) {
    const int K = x.K, n8 = (k1 - k0) / 8 * 8;
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        const float* xr = x.xr + (long)slot * K;
        const float* xi = x.xi + (long)slot * K;
        const float* hr0 = hr0_ + (long)p * K;
        const float* hi0 = hi0_ + (long)p * K;
        const float* hr1 = hr1_ + (long)p * K;
        const float* hi1 = hi1_ + (long)p * K;
        int k = k0;
        for (; k < k0 + n8; k += 8) {
            const __m256 a = _mm256_loadu_ps(xr + k), b = _mm256_loadu_ps(xi + k);
            const __m256 c0 = _mm256_loadu_ps(hr0 + k), d0 = _mm256_loadu_ps(hi0 + k);
            const __m256 c1 = _mm256_loadu_ps(hr1 + k), d1 = _mm256_loadu_ps(hi1 + k);
            _mm256_storeu_ps(ar0 + k, _mm256_fnmadd_ps(b, d0, _mm256_fmadd_ps(a, c0, _mm256_loadu_ps(ar0 + k))));
            _mm256_storeu_ps(ai0 + k, _mm256_fmadd_ps(b, c0, _mm256_fmadd_ps(a, d0, _mm256_loadu_ps(ai0 + k))));
            _mm256_storeu_ps(ar1 + k, _mm256_fnmadd_ps(b, d1, _mm256_fmadd_ps(a, c1, _mm256_loadu_ps(ar1 + k))));
            _mm256_storeu_ps(ai1 + k, _mm256_fmadd_ps(b, c1, _mm256_fmadd_ps(a, d1, _mm256_loadu_ps(ai1 + k))));
        }
        for (; k < k1; ++k) {
            const float a = xr[k], b = xi[k];
            ar0[k] += a * hr0[k] - b * hi0[k];
            ai0[k] += a * hi0[k] + b * hr0[k];
            ar1[k] += a * hr1[k] - b * hi1[k];
            ai1[k] += a * hi1[k] + b * hr1[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
}

KC_AVX2_FN void mac1_avx2(const MacRing& x, int p0, int p1, int k0, int k1,
                          const float* hr, const float* hi, float* ar, float* ai) {
    if (p1 <= p0 || k1 <= k0) return;
    if (k1 - k0 > kTileMaxBins) {
        rows1(x, p0, p1, k0, k1, hr, hi, ar, ai);
        return;
    }
    int k = k0;
    // Tiles of 32 bins; the last tile takes the rest (8..39 bins), so a
    // short spectrum (block 32: 33 bins) is one pass over the partitions.
    while (k1 - k >= 40) {
        tile1<4>(x, p0, p1, k, 0, hr, hi, ar, ai);
        k += 32;
    }
    const int rem = k1 - k, tail = rem % 8;
    switch (rem / 8) {
        case 0: tile1<0>(x, p0, p1, k, tail, hr, hi, ar, ai); break;
        case 1: tile1<1>(x, p0, p1, k, tail, hr, hi, ar, ai); break;
        case 2: tile1<2>(x, p0, p1, k, tail, hr, hi, ar, ai); break;
        case 3: tile1<3>(x, p0, p1, k, tail, hr, hi, ar, ai); break;
        default: tile1<4>(x, p0, p1, k, tail, hr, hi, ar, ai); break;
    }
}

template <int N8>
KC_AVX2_FN void tile2(const MacRing& x, int p0, int p1, int k0, int tail,
                      const float* hr0_, const float* hi0_, float* ar0, float* ai0,
                      const float* hr1_, const float* hi1_, float* ar1, float* ai1) {
    const int K = x.K;
    __m256 r0[N8 > 0 ? N8 : 1], i0[N8 > 0 ? N8 : 1], r1[N8 > 0 ? N8 : 1], i1[N8 > 0 ? N8 : 1];
    float tr0[8], ti0[8], tr1[8], ti1[8];
    for (int j = 0; j < N8; ++j) {
        r0[j] = _mm256_loadu_ps(ar0 + k0 + 8 * j);
        i0[j] = _mm256_loadu_ps(ai0 + k0 + 8 * j);
        r1[j] = _mm256_loadu_ps(ar1 + k0 + 8 * j);
        i1[j] = _mm256_loadu_ps(ai1 + k0 + 8 * j);
    }
    const int kt = k0 + 8 * N8;
    for (int t = 0; t < tail; ++t) {
        tr0[t] = ar0[kt + t];
        ti0[t] = ai0[kt + t];
        tr1[t] = ar1[kt + t];
        ti1[t] = ai1[kt + t];
    }
    int slot = x.head - p0;
    if (slot < 0) slot += x.slots;
    for (int p = p0; p < p1; ++p) {
        const float* xr = x.xr + (long)slot * K + k0;
        const float* xi = x.xi + (long)slot * K + k0;
        const float* hr0 = hr0_ + (long)p * K + k0;
        const float* hi0 = hi0_ + (long)p * K + k0;
        const float* hr1 = hr1_ + (long)p * K + k0;
        const float* hi1 = hi1_ + (long)p * K + k0;
        for (int j = 0; j < N8; ++j) {
            const __m256 a = _mm256_loadu_ps(xr + 8 * j), b = _mm256_loadu_ps(xi + 8 * j);
            const __m256 c0 = _mm256_loadu_ps(hr0 + 8 * j), d0 = _mm256_loadu_ps(hi0 + 8 * j);
            const __m256 c1 = _mm256_loadu_ps(hr1 + 8 * j), d1 = _mm256_loadu_ps(hi1 + 8 * j);
            r0[j] = _mm256_fnmadd_ps(b, d0, _mm256_fmadd_ps(a, c0, r0[j]));
            i0[j] = _mm256_fmadd_ps(b, c0, _mm256_fmadd_ps(a, d0, i0[j]));
            r1[j] = _mm256_fnmadd_ps(b, d1, _mm256_fmadd_ps(a, c1, r1[j]));
            i1[j] = _mm256_fmadd_ps(b, c1, _mm256_fmadd_ps(a, d1, i1[j]));
        }
        for (int t = 0; t < tail; ++t) {
            const int k = 8 * N8 + t;
            const float a = xr[k], b = xi[k];
            tr0[t] += a * hr0[k] - b * hi0[k];
            ti0[t] += a * hi0[k] + b * hr0[k];
            tr1[t] += a * hr1[k] - b * hi1[k];
            ti1[t] += a * hi1[k] + b * hr1[k];
        }
        if (--slot < 0) slot = x.slots - 1;
    }
    for (int j = 0; j < N8; ++j) {
        _mm256_storeu_ps(ar0 + k0 + 8 * j, r0[j]);
        _mm256_storeu_ps(ai0 + k0 + 8 * j, i0[j]);
        _mm256_storeu_ps(ar1 + k0 + 8 * j, r1[j]);
        _mm256_storeu_ps(ai1 + k0 + 8 * j, i1[j]);
    }
    for (int t = 0; t < tail; ++t) {
        ar0[kt + t] = tr0[t];
        ai0[kt + t] = ti0[t];
        ar1[kt + t] = tr1[t];
        ai1[kt + t] = ti1[t];
    }
}

KC_AVX2_FN void mac2_avx2(const MacRing& x, int p0, int p1, int k0, int k1,
                          const float* hr0, const float* hi0, float* ar0, float* ai0,
                          const float* hr1, const float* hi1, float* ar1, float* ai1) {
    if (p1 <= p0 || k1 <= k0) return;
    if (k1 - k0 > kTileMaxBins) {
        rows2(x, p0, p1, k0, k1, hr0, hi0, ar0, ai0, hr1, hi1, ar1, ai1);
        return;
    }
    int k = k0;
    // Two responses: tiles of 16 bins (16 accumulators); the last takes 8..23.
    while (k1 - k >= 24) {
        tile2<2>(x, p0, p1, k, 0, hr0, hi0, ar0, ai0, hr1, hi1, ar1, ai1);
        k += 16;
    }
    const int rem = k1 - k, tail = rem % 8;
    switch (rem / 8) {
        case 0: tile2<0>(x, p0, p1, k, tail, hr0, hi0, ar0, ai0, hr1, hi1, ar1, ai1); break;
        case 1: tile2<1>(x, p0, p1, k, tail, hr0, hi0, ar0, ai0, hr1, hi1, ar1, ai1); break;
        default: tile2<2>(x, p0, p1, k, tail, hr0, hi0, ar0, ai0, hr1, hi1, ar1, ai1); break;
    }
}

const MacKernels kAvx2 = {mac1_avx2, mac2_avx2, "avx2+fma"};

// AVX2 and FMA in the CPU, and the OS saves the YMM registers.
bool cpu_avx2_fma() {
#if defined(_MSC_VER) && !defined(__clang__)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const unsigned c = (unsigned)r[2];
    if (!(c >> 12 & 1) || !(c >> 27 & 1) || !(c >> 28 & 1)) return false;  // FMA, OSXSAVE, AVX
    if ((_xgetbv(0) & 6) != 6) return false;                                // XMM + YMM state
    __cpuidex(r, 7, 0);
    return ((unsigned)r[1] >> 5 & 1) != 0;                                  // AVX2
#else
    unsigned a, b, c, d;
    if (!__get_cpuid(0, &a, &b, &c, &d) || a < 7) return false;
    __get_cpuid(1, &a, &b, &c, &d);
    if (!(c >> 12 & 1) || !(c >> 27 & 1) || !(c >> 28 & 1)) return false;
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return false;
    __cpuid_count(7, 0, a, b, c, d);
    return (b >> 5 & 1) != 0;
#endif
}
#endif  // KC_X64

}  // namespace

const MacKernels& mac_kernels_portable() { return kPortable; }

const MacKernels& mac_kernels() {
#ifdef KC_X64
    static const MacKernels& k = cpu_avx2_fma() ? kAvx2 : kPortable;
    return k;
#else
    return kPortable;
#endif
}

}  // namespace kc
