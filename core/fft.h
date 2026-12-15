// fft.h - portable radix-2 FFTs with no allocation after init().
//
// ComplexFft: in-place, split real/imaginary arrays, power-of-two size.
// RealFft:    size-n real transform computed with one n/2 complex FFT.
//             Spectra are n/2+1 bins in split re/im arrays.
// Forward transforms are unscaled; inverse transforms scale by 1/n, so
// inverse(forward(x)) == x.
//
// This is the reference backend. A NEON or SSE backend (e.g. pffft) can
// replace it later behind the same interface.
#pragma once
#include "arena.h"

namespace kc {

class ComplexFft {
public:
    bool init(Arena& a, int n);  // n must be a power of two >= 2
    void forward(float* re, float* im) const { run(re, im, -1.0f); }
    void inverse(float* re, float* im) const;  // includes 1/n
    int size() const { return n_; }
    // Arena bytes init() takes (with alignment padding).
    static std::size_t bytes(int n) { return 3 * 64 + (std::size_t)n * 8; }

private:
    void run(float* re, float* im, float sign) const;
    int n_ = 0;
    int log2n_ = 0;
    float* cos_ = nullptr;  // n/2 twiddles
    float* sin_ = nullptr;
    int* rev_ = nullptr;    // bit-reversal permutation
};

class RealFft {
public:
    bool init(Arena& a, int n);  // n must be a power of two >= 4
    // x[n] -> re[n/2+1], im[n/2+1]
    void forward(const float* x, float* re, float* im) const;
    // re[n/2+1], im[n/2+1] -> x[n], includes 1/n
    void inverse(const float* re, const float* im, float* x) const;
    int size() const { return n_; }
    int bins() const { return n_ / 2 + 1; }
    static std::size_t bytes(int n) { return ComplexFft::bytes(n / 2) + 4 * 64 + (std::size_t)(2 * n + 2) * 4; }

private:
    int n_ = 0;
    ComplexFft half_;
    float* wr_ = nullptr;  // e^{-j 2 pi k / n}, k = 0..n/2
    float* wi_ = nullptr;
    float* zr_ = nullptr;  // n/2 scratch
    float* zi_ = nullptr;
};

}  // namespace kc
