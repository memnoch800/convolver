#include "convolver.h"

#include <cstring>

namespace kc {

bool PartitionedConvolver::init(Arena& a, int block_size, int max_partitions, int slices,
                                const PartitionedConvolver* input) {
    if (block_size < 2 || (block_size & (block_size - 1)) != 0 || max_partitions < 1)
        return false;
    B_ = block_size;
    N_ = 2 * block_size;
    K_ = block_size + 1;
    maxP_ = max_partitions;
    if (!mk_) mk_ = &mac_kernels();
    if (!fft_.init(a, N_)) return false;
    if (!fft_load_.init(a, N_)) return false;
    in_ = a.alloc<float>(N_);
    slices_ = slices > K_ ? K_ : (slices < 0 ? 0 : slices);
    if (input && (input->B_ != B_ || input->maxP_ != maxP_ || input->slices_ != slices_ || input->input_)) return false;
    input_ = input;
    const std::size_t PK = (std::size_t)maxP_ * K_;
    if (slices_ > 0) {
        if (!input_) xp_ = a.alloc<float>(2 * PK);
        for (auto& h : hp_) h = a.alloc<float>(2 * PK);
        load_spec_ = make_acc(a);
    } else {
        if (!input_) {
            fdl_re_ = a.alloc<float>(PK);
            fdl_im_ = a.alloc<float>(PK);
        }
        for (int b = 0; b < 2; ++b) {
            h_re_[b] = a.alloc<float>(PK);
            h_im_[b] = a.alloc<float>(PK);
        }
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

void PartitionedConvolver::pack_row(float* base, int row, const float* re, const float* im) const {
    for (int s = 0; s < slices_; ++s) {
        const int k0 = slice_lo(s), W = slice_lo(s + 1) - k0;
        float* d = base + (std::size_t)2 * k0 * maxP_ + (std::size_t)2 * W * row;
        std::memcpy(d, re + k0, sizeof(float) * (std::size_t)W);
        std::memcpy(d + W, im + k0, sizeof(float) * (std::size_t)W);
    }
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
        if (slices_ > 0) {
            fft_load_.forward(time_load_, load_spec_.re, load_spec_.im);
            pack_row(hp_[bank], p, load_spec_.re, load_spec_.im);
            continue;
        }
        fft_load_.forward(time_load_, h_re_[bank] + (std::size_t)p * K_, h_im_[bank] + (std::size_t)p * K_);
    }
    np_[bank] = P;
    return P;
}

void PartitionedConvolver::load_partition(int bank, int p, const float* x, int n) {
    if (slices_ > 0 || p < 0 || p >= maxP_) return;
    if (n > B_) n = B_;
    for (int i = 0; i < N_; ++i) time_load_[i] = 0.0f;
    for (int i = 0; i < n; ++i) time_load_[i] = x[i];
    fft_load_.forward(time_load_, h_re_[bank] + (std::size_t)p * K_, h_im_[bank] + (std::size_t)p * K_);
}

void PartitionedConvolver::copy_partitions(int dst_bank, int dst_p, int src_bank, int src_p, int count) {
    if (slices_ > 0 || count <= 0) return;
    const std::size_t n = (std::size_t)count * K_ * sizeof(float);
    std::memcpy(h_re_[dst_bank] + (std::size_t)dst_p * K_, h_re_[src_bank] + (std::size_t)src_p * K_, n);
    std::memcpy(h_im_[dst_bank] + (std::size_t)dst_p * K_, h_im_[src_bank] + (std::size_t)src_p * K_, n);
}

void PartitionedConvolver::push_input(const float* in) {
    if (input_) return;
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
    if (slices_ > 0) {
        head_ = head_ > 0 ? head_ - 1 : maxP_ - 1;
        if (any) {
            fft_.forward(in_, acc_.re, acc_.im);
            zslots_ = 0;
        } else {
            clear_acc(acc_);
            if (zslots_ < maxP_) ++zslots_;
        }
        pack_row(xp_, head_, acc_.re, acc_.im);
        return;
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
    if (p0 < in().zslots_) p0 = in().zslots_;  // zero input there
    if (p0 >= p1) return;
    mk_->mac1(ring(), p0, p1, 0, K_, h_re_[bank], h_im_[bank], acc.re, acc.im);
}

void PartitionedConvolver::accumulate_both(Spectrum acc0, Spectrum acc1) const {
    const int p0 = in().zslots_;
    const int common = np_[0] < np_[1] ? np_[0] : np_[1];
    if (p0 < common)
        mk_->mac2(ring(), p0, common, 0, K_, h_re_[0], h_im_[0], acc0.re, acc0.im, h_re_[1], h_im_[1], acc1.re,
                  acc1.im);
    // The longer bank's remaining partitions.
    const int lb = np_[0] > np_[1] ? 0 : 1;
    const int q0 = p0 > common ? p0 : common;
    if (q0 < np_[lb]) {
        const Spectrum a = lb == 0 ? acc0 : acc1;
        mk_->mac1(ring(), q0, np_[lb], 0, K_, h_re_[lb], h_im_[lb], a.re, a.im);
    }
}

void PartitionedConvolver::accumulate_slice(int bank, int s, Spectrum acc) const {
    const int k0 = slice_lo(s), W = slice_lo(s + 1) - k0;
    float *ar = acc.re + k0, *ai = acc.im + k0;
    for (int k = 0; k < W; ++k) ar[k] = ai[k] = 0.0f;
    const std::size_t row = (std::size_t)2 * W, base = (std::size_t)2 * k0 * maxP_;
    // Partitions [zslots, np), in two runs where the ring wraps.
    const PartitionedConvolver& src = in();
    int p = src.zslots_;
    const int end = np_[bank];
    while (p < end) {
        int slot = src.head_ + p;
        if (slot >= maxP_) slot -= maxP_;
        const int run = end - p < maxP_ - slot ? end - p : maxP_ - slot;
        mk_->macp(src.xp_ + base + row * slot, hp_[bank] + base + row * p, run, W, ar, ai);
        p += run;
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
    const std::size_t PK = input_ ? 0 : (std::size_t)maxP_ * K_;
    if (slices_ > 0) {
        for (std::size_t i = 0; i < 2 * PK; ++i) xp_[i] = 0.0f;
    } else {
        for (std::size_t i = 0; i < PK; ++i) fdl_re_[i] = fdl_im_[i] = 0.0f;
    }
    zslots_ = maxP_;
}

}  // namespace kc
