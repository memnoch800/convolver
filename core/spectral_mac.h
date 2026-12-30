// Spectral multiply-accumulate kernels for the partitioned convolvers:
//   acc[k] += sum_p X_{slot(p)}[k] * H_p[k]   for k in [k0, k1), p in [p0, p1)
// with the input spectra in a ring (frequency-domain delay line).
//
// Two implementations, chosen once at run time: portable C++ (the compiler
// vectorises it for the build's baseline, SSE2 / NEON), and on x86-64 an
// AVX2 + FMA one, used only when the CPU and OS support it; on AArch64 a
// NEON one. One binary
// runs everywhere; no special compiler flags are needed.
#pragma once

namespace kc {

struct MacRing {
    const float* xr;  // input spectra: slot s at xr + s * K
    const float* xi;
    int head;         // slot of partition 0 (the newest input)
    int slots;        // ring size
    int K;            // bins per spectrum (and the stride)
};

struct MacKernels {
    // acc += sum over p in [p0, p1) of X(head - p) * H_p, bins [k0, k1).
    // h: partition p at h + p * K.
    void (*mac1)(const MacRing& x, int p0, int p1, int k0, int k1,
                 const float* hr, const float* hi, float* ar, float* ai);
    // The same for two responses at once (one pass over the input spectra).
    void (*mac2)(const MacRing& x, int p0, int p1, int k0, int k1,
                 const float* hr0, const float* hi0, float* ar0, float* ai0,
                 const float* hr1, const float* hi1, float* ar1, float* ai1);
    // Packed spectra: rows of W real then W imaginary bins, one row per
    // partition, stored one after another. acc[k] += sum of rows x[i] * h[i]
    // for i in [0, rows), k in [0, W). Both inputs are read front to back,
    // so the memory system can stream them.
    void (*macp)(const float* x, const float* h, int rows, int W, float* ar, float* ai);
    const char* name;
};

// The fastest kernels this machine supports (detected on first call; call
// it once outside the audio thread, e.g. at init).
const MacKernels& mac_kernels();
// The portable kernels (tests compare against them).
const MacKernels& mac_kernels_portable();

}  // namespace kc
