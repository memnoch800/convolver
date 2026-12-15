// denormals.h - flush denormal floats to zero for the scope of an audio
// callback.
//
// A reverb tail fading toward silence passes through denormal numbers,
// which x86 processes 10-100 times more slowly; the resulting CPU spikes
// force larger audio buffers. Setting flush-to-zero (and denormals-are-zero
// on x86) avoids them at no audible cost (they are below -700 dB).
// Only CPU control registers are touched: no OS calls, fine on bare metal.
#pragma once
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE__)
#include <xmmintrin.h>
#define KC_DENORMALS_X86 1
#endif

namespace kc {

class ScopedFlushDenormals {
public:
    ScopedFlushDenormals() {
#if defined(KC_DENORMALS_X86)
        saved_ = _mm_getcsr();
        _mm_setcsr(saved_ | 0x8040u);  // FTZ (bit 15) | DAZ (bit 6)
#elif defined(__aarch64__)
        unsigned long fpcr;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
        saved_ = fpcr;
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr | (1ul << 24)));  // FZ
#endif
    }
    ~ScopedFlushDenormals() {
#if defined(KC_DENORMALS_X86)
        _mm_setcsr((unsigned)saved_);
#elif defined(__aarch64__)
        __asm__ __volatile__("msr fpcr, %0" : : "r"(saved_));
#endif
    }
    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

private:
    unsigned long saved_ = 0;
};

}  // namespace kc
