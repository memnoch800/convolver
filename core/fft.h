// fft.h - portable radix-2 FFTs with no allocation after init().
//
// ComplexFft: in-place, split real/imaginary arrays, power-of-two size.
// RealFft:    size-n real transform computed with one n/2 complex FFT.
//             Spectra are n/2+1 bins in split re/im arrays.
// Forward transforms are unscaled; inverse transforms scale by 1/n, so
// inverse(forward(x)) == x.
//
// RealFft uses pffft (third_party/pffft: SSE on x86-64, NEON on AArch64,
// set up in arena memory, no malloc) for n >= 32, and the portable radix-2
// reference code below 32 or when asked for (tests compare the two).
#pragma once
#include "arena.h"

struct PFFFT_Setup;  // third_party/pffft (C)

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
    // n must be a power of two >= 4. reference: use the radix-2 code even
    // where pffft could run.
    bool init(Arena& a, int n, bool reference = false);
    // x[n] -> re[n/2+1], im[n/2+1]
    void forward(const float* x, float* re, float* im) const;
    // re[n/2+1], im[n/2+1] -> x[n], includes 1/n
    void inverse(const float* re, const float* im, float* x) const;
    int size() const { return n_; }
    int bins() const { return n_ / 2 + 1; }
    static std::size_t bytes(int n);
    bool simd() const { return pf_ != nullptr; }

private:
    int n_ = 0;
    PFFFT_Setup* pf_ = nullptr;
    float* buf_ = nullptr;   // n, aligned: ordered spectrum / staging
    float* work_ = nullptr;  // n, aligned: pffft scratch
    ComplexFft half_;
    float* wr_ = nullptr;  // e^{-j 2 pi k / n}, k = 0..n/2
    float* wi_ = nullptr;
    float* zr_ = nullptr;  // n/2 scratch
    float* zi_ = nullptr;
};

}  // namespace kc
