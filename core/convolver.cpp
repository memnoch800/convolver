#include "convolver.h"

#include <cstring>

namespace kc {

bool PartitionedConvolver::init(Arena& a, int block_size, int max_partitions) {
    if (block_size < 2 || (block_size & (block_size - 1)) != 0 || max_partitions < 1)
        return false;
    B_ = block_size;
    N_ = 2 * block_size;
    K_ = block_size + 1;
    maxP_ = max_partitions;
    if (!fft_.init(a, N_)) return false;
    if (!fft_load_.init(a, N_)) return false;
    in_ = a.alloc<float>(N_);
    fdl_re_ = a.alloc<float>((std::size_t)maxP_ * K_);
    fdl_im_ = a.alloc<float>((std::size_t)maxP_ * K_);
    for (int b = 0; b < 2; ++b) {
        h_re_[b] = a.alloc<float>((std::size_t)maxP_ * K_);
        h_im_[b] = a.alloc<float>((std::size_t)maxP_ * K_);
    }
    time_ = a.alloc<float>(N_);
    time_load_ = a.alloc<float>(N_);
    acc_ = make_acc(a);
    head_ = 0;
    zslots_ = 0;
    np_[0] = np_[1] = 0;
    return !a.failed();
}

Spectrum PartitionedConvolver::make_acc(Arena& a) const {
    Spectrum s;
    s.re = a.alloc<float>(K_);
    s.im = a.alloc<float>(K_);
    return s;
}

int PartitionedConvolver::load_ir(int bank, const float* h, int length) {
    int maxLen = maxP_ * B_;
    if (length > maxLen) length = maxLen;
    if (length < 0) length = 0;
    int P = (length + B_ - 1) / B_;
    for (int p = 0; p < P; ++p) {
        // Partition p: h[pB .. pB+B), zero-padded to 2B.
        for (int i = 0; i < N_; ++i) time_load_[i] = 0.0f;
        int start = p * B_;
        int n = length - start;
        if (n > B_) n = B_;
        for (int i = 0; i < n; ++i) time_load_[i] = h[start + i];
        fft_load_.forward(time_load_, h_re_[bank] + (std::size_t)p * K_, h_im_[bank] + (std::size_t)p * K_);
    }
    np_[bank] = P;
    return P;
}

void PartitionedConvolver::load_partition(int bank, int p, const float* x, int n) {
    if (p < 0 || p >= maxP_) return;
    if (n > B_) n = B_;
    for (int i = 0; i < N_; ++i) time_load_[i] = 0.0f;
    for (int i = 0; i < n; ++i) time_load_[i] = x[i];
    fft_load_.forward(time_load_, h_re_[bank] + (std::size_t)p * K_, h_im_[bank] + (std::size_t)p * K_);
}

void PartitionedConvolver::copy_partitions(int dst_bank, int dst_p, int src_bank, int src_p, int count) {
    if (count <= 0) return;
    const std::size_t n = (std::size_t)count * K_ * sizeof(float);
    std::memcpy(h_re_[dst_bank] + (std::size_t)dst_p * K_, h_re_[src_bank] + (std::size_t)src_p * K_, n);
    std::memcpy(h_im_[dst_bank] + (std::size_t)dst_p * K_, h_im_[src_bank] + (std::size_t)src_p * K_, n);
}

void PartitionedConvolver::push_input(const float* in) {
    // Slide: [old | new] where old is the previous block.
    // A silent window (both halves zero) has a zero spectrum: no FFT, and
    // accumulate() skips the newest zslots_ slots.
    bool any = false;
    for (int i = 0; i < B_; ++i) {
        const float v = in_[B_ + i];
        in_[i] = v;
        any = any || v != 0.0f;
    }
    for (int i = 0; i < B_; ++i) {
        in_[B_ + i] = in[i];
        any = any || in[i] != 0.0f;
    }
    head_ = (head_ + 1) % maxP_;
    float* xr = fdl_re_ + (std::size_t)head_ * K_;
    float* xi = fdl_im_ + (std::size_t)head_ * K_;
    if (any) {
        fft_.forward(in_, xr, xi);
        zslots_ = 0;
    } else {
        for (int k = 0; k < K_; ++k) xr[k] = xi[k] = 0.0f;
        if (zslots_ < maxP_) ++zslots_;
    }
}

void PartitionedConvolver::clear_acc(Spectrum acc) const {
    for (int k = 0; k < K_; ++k) {
        acc.re[k] = 0.0f;
        acc.im[k] = 0.0f;
    }
}

// acc += sum_{p in [p0, p1)} X_{t-p} * H_p
void PartitionedConvolver::accumulate(int bank, int p0, int p1, Spectrum acc) const {
    if (p1 > np_[bank]) p1 = np_[bank];
    if (p0 < zslots_) p0 = zslots_;  // zero input there
    for (int p = p0; p < p1; ++p) {
        int slot = head_ - p;
        if (slot < 0) slot += maxP_;
        // restrict: no aliasing, so the loop vectorises (SSE / NEON)
        // without runtime overlap checks.
        const float* __restrict xr = fdl_re_ + (std::size_t)slot * K_;
        const float* __restrict xi = fdl_im_ + (std::size_t)slot * K_;
        const float* __restrict hr = h_re_[bank] + (std::size_t)p * K_;
        const float* __restrict hi = h_im_[bank] + (std::size_t)p * K_;
        float* __restrict ar = acc.re;
        float* __restrict ai = acc.im;
        for (int k = 0; k < K_; ++k) {
            ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
            ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
        }
    }
}

void PartitionedConvolver::accumulate_bins(int bank, int k0, int k1, Spectrum acc) const {
    float* __restrict ar = acc.re;
    float* __restrict ai = acc.im;
    for (int k = k0; k < k1; ++k) {
        ar[k] = 0.0f;
        ai[k] = 0.0f;
    }
    const int P = np_[bank];
    for (int p = zslots_; p < P; ++p) {
        int slot = head_ - p;
        if (slot < 0) slot += maxP_;
        const float* __restrict xr = fdl_re_ + (std::size_t)slot * K_;
        const float* __restrict xi = fdl_im_ + (std::size_t)slot * K_;
        const float* __restrict hr = h_re_[bank] + (std::size_t)p * K_;
        const float* __restrict hi = h_im_[bank] + (std::size_t)p * K_;
        for (int k = k0; k < k1; ++k) {
            ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
            ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
        }
    }
}

// Overlap-save: the last B samples of the 2B circular result are valid.
void PartitionedConvolver::finish(Spectrum acc, float* out) {
    fft_.inverse(acc.re, acc.im, time_);
    for (int i = 0; i < B_; ++i) out[i] = time_[B_ + i];
}

void PartitionedConvolver::process(int bank, const float* in, float* out) {
    push_input(in);
    if (silent(bank)) {
        for (int i = 0; i < B_; ++i) out[i] = 0.0f;
        return;
    }
    clear_acc(acc_);
    accumulate(bank, 0, np_[bank], acc_);
    finish(acc_, out);
}

void PartitionedConvolver::reset_state() {
    for (int i = 0; i < N_; ++i) in_[i] = 0.0f;
    for (std::size_t i = 0; i < (std::size_t)maxP_ * K_; ++i) {
        fdl_re_[i] = 0.0f;
        fdl_im_[i] = 0.0f;
    }
    zslots_ = maxP_;
}

}  // namespace kc
