// convolver.h - uniformly partitioned overlap-save (UPOLS) convolution.
//
// Block size B, FFT size 2B, impulse response split into P partitions of B
// samples. One frequency-domain delay line (FDL) holds the spectra of the
// last P input blocks and is shared by two impulse-response banks, so an
// impulse response can be swapped with a crossfade without a second FDL.
//
// The per-block work is split into three calls so that partitions can be
// spread across cores on bare metal:
//
//   push_input(in)                      once per block, one core
//   accumulate(bank, p0, p1, acc)       any partition range, any core,
//                                       each core with its own accumulator
//   finish(acc, out)                    sum accumulators first, then one core
//
// accumulate_bins(bank, k0, k1, acc) is the other way to split: every
// partition, but only bins [k0, k1). Cores given disjoint bin ranges can
// share one accumulator (ZlConvolver uses this).
//
// process() does all three for the single-threaded case.
//
// Real-time rules: init() is the only call that takes memory. load_ir()
// does FFT work proportional to the impulse-response length and must only
// target a bank that the audio path is not reading (see IrSwitcher).
#pragma once
#include "arena.h"
#include "fft.h"
#include "spectral_mac.h"

namespace kc {

struct Spectrum {
    float* re = nullptr;
    float* im = nullptr;
};

class PartitionedConvolver {
public:
    bool init(Arena& a, int block_size, int max_partitions);

    // Impulse-response length is truncated to max_partitions * block_size.
    // Returns the number of partitions used.
    int load_ir(int bank, const float* h, int length);
    // Piecewise loading (sliding windows, see ZlConvolver::try_load_window):
    // partition p of bank from n <= B samples, zero-padded (the spectrum
    // load_ir() makes for the same samples); count partitions copied from
    // another bank; the bank's partition count. Same rules as load_ir().
    void load_partition(int bank, int p, const float* x, int n);
    void copy_partitions(int dst_bank, int dst_p, int src_bank, int src_p, int count);
    void set_partitions(int bank, int count) { np_[bank] = count < 0 ? 0 : (count > maxP_ ? maxP_ : count); }
    int partitions(int bank) const { return np_[bank]; }
    // True when every input block bank's partitions read is silent, so the
    // output of accumulate + finish would be exactly zero (skip them).
    bool silent(int bank) const { return zslots_ >= np_[bank]; }

    void push_input(const float* in);
    void clear_acc(Spectrum acc) const;
    void accumulate(int bank, int p0, int p1, Spectrum acc) const;
    // Both banks over all their partitions (acc0 for bank 0, acc1 for
    // bank 1), sharing the input spectra: cheaper than two accumulate()
    // calls during a crossfade. Accumulators are added to, as above.
    void accumulate_both(Spectrum acc0, Spectrum acc1) const;
    // Kernels: the fastest this CPU supports (default) or the portable ones.
    void use_portable_kernels(bool on) { mk_ = on ? &mac_kernels_portable() : &mac_kernels(); }
    // acc[k0..k1) = sum over all partitions (overwrites those bins).
    void accumulate_bins(int bank, int k0, int k1, Spectrum acc) const;
    void finish(Spectrum acc, float* out);  // writes block_size samples

    void process(int bank, const float* in, float* out);
    void reset_state();  // zero the input history (silence)

    // Scratch accumulator owned by the convolver (for process()).
    Spectrum make_acc(Arena& a) const;

    // Arena bytes init() takes (with alignment padding).
    static std::size_t bytes(int block_size, int max_partitions) {
        const std::size_t K = (std::size_t)block_size + 1, P = (std::size_t)max_partitions;
        return 2 * RealFft::bytes(2 * block_size) + 11 * 64 + 6 * P * K * 4 + 3 * (std::size_t)block_size * 2 * 4 +
               2 * K * 4;
    }
    int block_size() const { return B_; }
    int bins() const { return K_; }
    int max_partitions() const { return maxP_; }

private:
    int B_ = 0, N_ = 0, K_ = 0, maxP_ = 0;
    RealFft fft_;       // audio path
    RealFft fft_load_;  // load_ir() only: separate scratch, so loading can
                        // run on another thread/core while audio runs
    float* in_ = nullptr;     // 2B sliding input window
    float* fdl_re_ = nullptr;  // maxP * K
    float* fdl_im_ = nullptr;
    int head_ = 0;             // FDL slot of the newest block
    int zslots_ = 0;           // newest FDL slots that are all zero (silent input)
    float* h_re_[2] = {nullptr, nullptr};  // maxP * K per bank
    float* h_im_[2] = {nullptr, nullptr};
    int np_[2] = {0, 0};
    float* time_ = nullptr;    // 2B scratch (audio path)
    float* time_load_ = nullptr;  // 2B scratch (load_ir)
    Spectrum acc_;             // for process()
    const MacKernels* mk_ = nullptr;
    MacRing ring() const { return MacRing{fdl_re_, fdl_im_, head_, maxP_, K_}; }
};

}  // namespace kc
