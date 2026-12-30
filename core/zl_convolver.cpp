#include "zl_convolver.h"

#include <climits>
#include <cmath>

namespace kc {

ZlConvolver::Plan ZlConvolver::plan(int block, int max_len, int max_stage_block) {
    Plan p;
    p.block = block;
    p.max_len = max_len < 1 ? 1 : max_len;
    p.head = p.max_len < block ? p.max_len : block;
    p.sync_end = block;
    if (p.max_len > block) {
        // max_stage_block below the first async stage (B * G): the sync
        // stage runs to the end, so a new response is fully in after one
        // block (at the cost of length / B multiply-adds per sample).
        const long e = max_stage_block < (long)block * kGrowth ? (long)p.max_len : 2L * block * kGrowth;
        p.sync_end = p.max_len < e ? p.max_len : (int)e;
    }
    p.sync_P = (p.sync_end - block + block - 1) / block;
    int off = p.sync_end;
    long L = (long)block * kGrowth;
    while (off < p.max_len && p.n_async < kMaxAsync) {
        const int k = p.n_async++;
        const bool last = L * kGrowth > max_stage_block || p.n_async == kMaxAsync;
        long end = last ? p.max_len : 2 * L * kGrowth;
        if (end > p.max_len) end = p.max_len;
        p.L[k] = (int)L;
        p.offset[k] = off;
        p.end[k] = (int)end;
        p.P[k] = (int)((end - off + L - 1) / L);
        off = (int)end;
        L *= kGrowth;
    }
    return p;
}

std::size_t ZlConvolver::bytes_needed(int block, int max_len, int max_stage_block, bool shared_input) {
    const Plan p = plan(block, max_len, max_stage_block);
    std::size_t n = PartitionedConvolver::bytes(block, p.sync_P < 1 ? 1 : p.sync_P, shared_input);
    for (int k = 0; k < p.n_async; ++k) {
        const std::size_t L = (std::size_t)p.L[k], K = L + 1;
        n += PartitionedConvolver::bytes(p.L[k], p.P[k], shared_input);
        n += 2 * L * 4 + 4 * K * 4 + 6 * L * 4 + 12 * 64;
    }
    n += (2 + 2 + 2 + 1 + 2 + 1) * (std::size_t)block * 4 + 4 * (std::size_t)(block + 1) * 4 + (kSineN + 1) * 4 +
         19 * 64;
    return n;
}

bool ZlConvolver::init_group(Arena& a, int block, int max_len, int fade_blocks, int max_stage_block, int index,
                             int count, const ZlConvolver* input) {
    if (count < 1 || index < 0 || index >= count || (input && index == 0)) return false;
    if (block < 16 || (block & (block - 1)) != 0) return false;
    plan_ = plan(block, max_len, max_stage_block);
    B_ = block;
    input_ = input;
    if (!sync_.init(a, B_, plan_.sync_P < 1 ? 1 : plan_.sync_P, 0, input ? &input->sync_ : nullptr)) return false;
    n_async_ = plan_.n_async;
    for (int k = 0; k < n_async_; ++k) {
        Async& s = as_[k];
        s.L = plan_.L[k];
        s.R = s.L / B_;
        s.U = s.R;          // forward FFT, R - 2 bin slices, inverse FFT
        s.C = s.R - 2;
        s.offset = plan_.offset[k];
        s.end = plan_.end[k];
        if (!s.conv.init(a, s.L, plan_.P[k], s.C, input ? &input->as_[k].conv : nullptr)) return false;
        // Use at most a quarter of the job's blocks for the offsets.
        const int places = count < s.R / 4 ? count : (s.R / 4 < 1 ? 1 : s.R / 4);
        // Nothing is due in a job's first blocks: a helper gets time to take
        // the forward FFT, which would otherwise be due the moment its input
        // is complete, for every convolver at once.
        const int lead = s.R / 8;
        s.spread = places - 1 + lead;
        s.phase = (int)((long)index * places / count) + lead;
        s.fill[0] = a.alloc<float>(s.L);
        s.fill[1] = a.alloc<float>(s.L);
        s.acc[0] = s.conv.make_acc(a);
        s.acc[1] = s.conv.make_acc(a);
        for (int j = 0; j < 3; ++j)
            for (int b = 0; b < 2; ++b) s.out[j][b] = a.alloc<float>(s.L);
    }
    hx_ = a.alloc<float>(2 * B_);
    blk_ = hx_ ? hx_ + B_ : nullptr;
    for (int b = 0; b < 2; ++b) {
        hrev_[b] = a.alloc<float>(B_);
        sync_out_[b] = a.alloc<float>(B_);
        tmp_[b] = a.alloc<float>(B_);
    }
    amix_ = a.alloc<float>(B_);
    wbuf_ = a.alloc<float>(B_);
    sacc_ = sync_.make_acc(a);
    sacc2_ = sync_.make_acc(a);
    sine_ = a.alloc<float>(kSineN + 1);
    if (a.failed()) return false;
    for (int i = 0; i <= kSineN; ++i) sine_[i] = (float)std::sin(1.5707963267948966 * i / kSineN);
    next_fade_blocks_ = fade_blocks < 1 ? 1 : fade_blocks;
    fade_len_ = next_fade_blocks_ * B_;
    shape_ = next_shape_ = FadeShape::Linear;
    active_ = 0;
    switching_ = 0;
    for (long& f : fstart_) f = -1;
    for (int b = 0; b < 2; ++b) {
        sgain_[b] = 1.0f;
        slide_[b] = Slide{};
    }
    state_.store(kIdle);
    reset_state();
    return true;
}

void ZlConvolver::reset_state() {
    for (int i = 0; i < 2 * B_; ++i) hx_[i] = 0.0f;
    for (int b = 0; b < 2; ++b)
        for (int i = 0; i < B_; ++i) sync_out_[b][i] = tmp_[b][i] = 0.0f;
    for (int i = 0; i < B_; ++i) amix_[i] = 0.0f;
    sync_.reset_state();
    for (int k = 0; k < n_async_; ++k) {
        Async& s = as_[k];
        s.conv.reset_state();
        for (int i = 0; i < s.L; ++i) s.fill[0][i] = s.fill[1][i] = 0.0f;
        for (int j = 0; j < 3; ++j)
            for (int b = 0; b < 2; ++b)
                for (int i = 0; i < s.L; ++i) s.out[j][b][i] = 0.0f;
        for (int& m : s.mask) m = 0;
        s.fill_n = 0;
        s.jobs = 0;
        s.last_use[0] = s.last_use[1] = -1;
        s.from[0] = s.from[1] = 0;
        s.next.store(0);
        s.limit.store(0);
        s.completed.store(0);
    }
    pos_ = 0;
    block_ = 0;
    clock_.store(0, std::memory_order_relaxed);
    zrun_ = 1 << 30;
}

void ZlConvolver::set_fade(int fade_blocks, FadeShape shape) {
    next_fade_blocks_ = fade_blocks < 1 ? 1 : fade_blocks;
    next_shape_ = shape;
}

bool ZlConvolver::try_load(const float* h, int length) {
    int expected = kIdle;
    if (!state_.compare_exchange_strong(expected, kLoading, std::memory_order_acq_rel)) return false;
    // Idle was published after the audio side last changed active_.
    const int t = 1 - active_;
    if (length > plan_.max_len) length = plan_.max_len;
    if (length < 0) length = 0;
    for (int j = 0; j < B_; ++j) {
        const int i = B_ - 1 - j;
        hrev_[t][j] = i < length ? h[i] : 0.0f;
    }
    auto part = [&](int from, int to) {
        int n = length - from;
        if (n < 0) n = 0;
        if (n > to - from) n = to - from;
        return n;
    };
    const int ns = part(B_, plan_.sync_end);
    sync_.load_ir(t, ns > 0 ? h + B_ : h, ns);
    for (int k = 0; k < n_async_; ++k) {
        Async& s = as_[k];
        const int n = part(s.offset, s.end);
        s.conv.load_ir(t, n > 0 ? h + s.offset : h, n);
    }
    sgain_[t] = 1.0f;
    slide_[t] = Slide{};
    fade_len_ = next_fade_blocks_ * B_;
    shape_ = next_shape_;
    state_.store(kSwitching, std::memory_order_release);
    return true;
}

// Sliding-window load (no async stages only). The sync stage of bank t
// holds the spectra of the shaped but unscaled window and plays with gain
// sgain_[t]; the head FIR gets the scaled taps. When the active bank holds
// the same-shaped window k whole partitions earlier in the stream, every
// partition that is interior (no edge fade) in both windows has the same
// samples, so its spectrum is copied instead of recomputed.
bool ZlConvolver::try_load_window(const WindowRef& w) {
    if (n_async_ != 0) return false;
    int expected = kIdle;
    if (!state_.compare_exchange_strong(expected, kLoading, std::memory_order_acq_rel)) return false;
    const int t = 1 - active_, a = active_;
    int len = w.length;
    if (len > plan_.max_len) len = plan_.max_len;
    if (len < 0) len = 0;
    WindowRef wr = w;
    wr.length = len;
    if (wr.edge > len / 2) wr.edge = len / 2;
    for (int j = 0; j < B_; ++j) {
        const int i = B_ - 1 - j;
        hrev_[t][j] = i < len ? wr.shaped(i) * wr.gain : 0.0f;
    }
    int ns = len - B_;
    if (ns < 0) ns = 0;
    if (ns > plan_.sync_end - B_) ns = plan_.sync_end - B_;
    const int P = (ns + B_ - 1) / B_;
    // Reuse offset: the active bank's window starts k partitions earlier.
    int k = -1;
    const Slide& o = slide_[a];
    if (o.valid && o.ring == wr.ring && o.length == len && o.edge == wr.edge) {
        const unsigned d = wr.start - o.start;
        if (d % (unsigned)B_ == 0 && d / (unsigned)B_ < (unsigned)P) k = (int)(d / (unsigned)B_);
    }
    // Sync partition p holds taps [B + pB, B + pB + B).
    auto interior = [&](int p) {
        const int t0 = B_ + p * B_;
        return t0 >= wr.edge && t0 + B_ <= len - wr.edge;
    };
    auto reusable = [&](int p) { return k >= 0 && p + k < P && interior(p) && interior(p + k); };
    int p = 0;
    while (p < P) {
        if (reusable(p)) {
            int q = p + 1;
            while (q < P && reusable(q)) ++q;
            sync_.copy_partitions(t, p, a, p + k, q - p);
            reused_ += q - p;
            p = q;
            continue;
        }
        const int t0 = B_ + p * B_;
        int n = len - t0;
        if (n > B_) n = B_;
        for (int i = 0; i < n; ++i) wbuf_[i] = wr.shaped(t0 + i);
        sync_.load_partition(t, p, wbuf_, n);
        ++transformed_;
        ++p;
    }
    sync_.set_partitions(t, P);
    sgain_[t] = wr.gain;
    slide_[t].valid = true;
    slide_[t].ring = wr.ring;
    slide_[t].start = wr.start;
    slide_[t].length = len;
    slide_[t].edge = wr.edge;
    fade_len_ = next_fade_blocks_ * B_;
    shape_ = next_shape_;
    state_.store(kSwitching, std::memory_order_release);
    return true;
}

// Fade gains of the old (ga) and new (gb) bank for sample i of block c.
float ZlConvolver::gain(int stage, long c, int i) const {
    if (fstart_[stage] < 0 || c < fstart_[stage]) return 0.0f;
    const float g = (float)((c - fstart_[stage]) * B_ + i + 1) / (float)fade_len_;
    return g > 1.0f ? 1.0f : g;
}

static inline void fade_pair(FadeShape shape, const float* sine, int n, float g, float& ga, float& gb) {
    if (shape == FadeShape::Linear) {
        ga = 1.0f - g;
        gb = g;
        return;
    }
    const float u = g * n;
    int i = (int)u;
    if (i >= n) i = n - 1;
    const float f = u - (float)i;
    gb = sine[i] + f * (sine[i + 1] - sine[i]);
    ga = sine[n - i] + f * (sine[n - i - 1] - sine[n - i]);
}

bool ZlConvolver::claim(Async& s, long below, long& g) {
    g = s.next.load(std::memory_order_relaxed);
    for (;;) {
        long lim = s.limit.load(std::memory_order_acquire);
        if (below < lim) lim = below;
        if (g >= lim) return false;
        if (s.next.compare_exchange_weak(g, g + 1, std::memory_order_acq_rel, std::memory_order_relaxed))
            return true;
    }
}

void ZlConvolver::run_unit(Async& s, long g) {
    const long j = g / s.U;
    const int u = (int)(g % s.U);
    // Forward FFT after the previous job; bin slices after the forward FFT;
    // inverse FFT after every slice.
    const long req = u == 0 ? j * s.U : (u <= s.C ? j * s.U + 1 : j * s.U + 1 + s.C);
    while (s.completed.load(std::memory_order_acquire) < req) {
    }
    if (input_) {  // the owner's transform of this job's input comes first
        const Async& o = input_->as_[&s - as_];
        while (o.completed.load(std::memory_order_acquire) < j * s.U + 1) {
        }
    }
    const int msk = s.mask[j % 4];
    if (u == 0) {
        s.conv.push_input(s.fill[j % 2]);
    } else if (u <= s.C) {
        for (int b = 0; b < 2; ++b)
            if ((msk >> b & 1) && s.conv.partitions(b) > 0 && !s.conv.silent(b))
                s.conv.accumulate_slice(b, u - 1, s.acc[b]);
    } else {
        for (int b = 0; b < 2; ++b) {
            if (!(msk >> b & 1)) continue;
            float* o = s.out[j % 3][b];
            if (s.conv.partitions(b) > 0 && !s.conv.silent(b)) {
                s.conv.finish(s.acc[b], o);
            } else {
                for (int i = 0; i < s.L; ++i) o[i] = 0.0f;
            }
        }
    }
    s.completed.fetch_add(1, std::memory_order_release);
}

void ZlConvolver::ensure(Async& s, long need) {
    while (s.completed.load(std::memory_order_acquire) < need) {
        long g;
        if (claim(s, need, g)) {
            run_unit(s, g);
            ++units_audio_;
        }
        // else a helper is finishing the rest: wait.
    }
}

int ZlConvolver::help(int max_units) {
    int n = 0;
    while (n < max_units) {
        bool ran = false;
        for (int k = n_async_ - 1; k >= 0 && !ran; --k) {
            long g = as_[k].next.load(std::memory_order_relaxed);
            if (g < as_[k].limit.load(std::memory_order_acquire) && ready(as_[k], g) && claim(as_[k], LONG_MAX, g)) {
                run_unit(as_[k], g);
                units_helped_.fetch_add(1, std::memory_order_relaxed);
                ran = true;
            }
        }
        if (!ran) break;
        ++n;
    }
    return n;
}

long ZlConvolver::slack(const Async& s, long g) const {
    // boundary() runs unit u of job m by block (m + 1) R - 1 + i, with
    // i = phase + floor(u (R - spread) / U).
    const long m = g / s.U, u = g % s.U;
    return (m + 1) * s.R - 1 + s.phase + u * (s.R - s.spread) / s.U - clock_.load(std::memory_order_relaxed);
}

bool ZlConvolver::ready(const Async& s, long g) const {
    const long j = g / s.U, u = g % s.U;
    const long req = u == 0 ? j * s.U : (u <= s.C ? j * s.U + 1 : j * s.U + 1 + s.C);
    if (s.completed.load(std::memory_order_acquire) < req) return false;
    return !input_ || input_->as_[&s - as_].completed.load(std::memory_order_acquire) >= j * s.U + 1;
}

bool ZlConvolver::help_most_urgent(ZlConvolver* const* cv, int count) {
    for (;;) {
        ZlConvolver* best = nullptr;
        int stage = 0;
        long least = LONG_MAX;
        for (int i = 0; i < count; ++i) {
            ZlConvolver* c = cv[i];
            if (!c) continue;
            for (int k = 0; k < c->n_async_; ++k) {
                Async& s = c->as_[k];
                const long g = s.next.load(std::memory_order_relaxed);
                if (g >= s.limit.load(std::memory_order_acquire) || !c->ready(s, g)) continue;
                const long d = c->slack(s, g);
                if (d < least) {
                    least = d;
                    best = c;
                    stage = k;
                }
            }
        }
        if (!best) return false;
        long g;
        if (!best->claim(best->as_[stage], LONG_MAX, g)) continue;  // another core took it
        best->run_unit(best->as_[stage], g);
        best->units_helped_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
}

void ZlConvolver::mix_async(long c) {
    for (int i = 0; i < B_; ++i) amix_[i] = 0.0f;
    const int a = active_, o = 1 - active_;
    for (int k = 0; k < n_async_; ++k) {
        const Async& s = as_[k];
        if (c < 2L * s.R) continue;  // no input this far back yet
        const long m = c / s.R - 2;
        const int msk = s.mask[m % 4];
        const int off = (int)(c % s.R) * B_;
        const float* ya = (msk >> a & 1) && m >= s.from[a] ? s.out[m % 3][a] + off : nullptr;
        const float* yb = (msk >> o & 1) && m >= s.from[o] ? s.out[m % 3][o] + off : nullptr;
        if (!switching_ || fstart_[1 + k] < 0) {
            if (ya)
                for (int i = 0; i < B_; ++i) amix_[i] += ya[i];
            continue;
        }
        for (int i = 0; i < B_; ++i) {
            float ga, gb;
            fade_pair(shape_, sine_, kSineN, gain(1 + k, c, i), ga, gb);
            amix_[i] += (ya ? ga * ya[i] : 0.0f) + (yb ? gb * yb[i] : 0.0f);
        }
    }
}

// Block block_ is complete: run the block work and prepare block block_ + 1.
void ZlConvolver::boundary() {
    const long b = block_, c = b + 1;
    // A switch ends when every stage has finished its fade.
    if (switching_) {
        bool done = true;
        for (int k = 0; k <= n_async_ && done; ++k)
            done = fstart_[k] >= 0 && (c - fstart_[k]) * B_ >= fade_len_;
        if (done) {
            active_ = 1 - active_;
            switching_ = 0;
            for (long& f : fstart_) f = -1;
            state_.store(kDraining, std::memory_order_release);
        }
    }
    const int st = state_.load(std::memory_order_acquire);
    if (!switching_ && st == kSwitching) {
        switching_ = 1;
        for (long& f : fstart_) f = -1;
        for (int k = 0; k < n_async_; ++k) as_[k].from[1 - active_] = as_[k].jobs;
    }
    const int a = active_, o = 1 - active_;
    const int mask = (1 << a) | (switching_ ? 1 << o : 0);

    // Inputs: sync stage now, async stages when their block of L is full.
    sync_.push_input(blk_);
    for (int k = 0; k < n_async_; ++k) {
        Async& s = as_[k];
        float* f = s.fill[s.jobs % 2] + s.fill_n;
        for (int i = 0; i < B_; ++i) f[i] = blk_[i];
        s.fill_n += B_;
        if (s.fill_n == s.L) {
            const long j = s.jobs;
            s.mask[j % 4] = mask;
            for (int bk = 0; bk < 2; ++bk)
                if (mask >> bk & 1) s.last_use[bk] = j;
            s.jobs = j + 1;
            s.fill_n = 0;
            s.limit.store(s.jobs * s.U, std::memory_order_release);
        }
    }
    // Async work due by now: one unit per block per stage (fewer if helped).
    for (int k = 0; k < n_async_; ++k) {
        Async& s = as_[k];
        if (s.jobs == 0) continue;
        const long m = s.jobs - 1;
        const long i = b - ((m + 1) * s.R - 1);
        // Units 1 .. due by the end of this block: evenly over the job's
        // R - spread blocks from its phase on.
        const long w = s.R - s.spread, t = i + 1 - s.phase;
        const long due = t <= 0 ? 0 : (t >= w ? s.U : (t * s.U + w - 1) / w);
        ensure(s, m * s.U + due);
    }
    // The current block becomes the head FIR's history.
    for (int i = 0; i < B_; ++i) hx_[i] = hx_[B_ + i];

    // Fades: head + sync at once, an async stage once its output for block
    // c has the new bank (or the new bank has nothing in that stage).
    if (switching_) {
        if (fstart_[0] < 0) fstart_[0] = c;
        for (int k = 0; k < n_async_; ++k) {
            if (fstart_[1 + k] >= 0) continue;
            const Async& s = as_[k];
            bool ready = s.conv.partitions(o) == 0 || c < 2L * s.R;
            if (!ready) ready = c / s.R - 2 >= s.from[o];
            if (ready) fstart_[1 + k] = c;
        }
    }
    // Sync stage output for block c. Both banks (a fade): one pass over
    // the input spectra for both.
    bool live[2];
    for (int bk = 0; bk < 2; ++bk)
        live[bk] = (mask >> bk & 1) && sync_.partitions(bk) > 0 && !sync_.silent(bk);
    if (live[0] && live[1]) {
        sync_.clear_acc(sacc_);
        sync_.clear_acc(sacc2_);
        sync_.accumulate_both(sacc_, sacc2_);
        sync_.finish(sacc_, sync_out_[0]);
        sync_.finish(sacc2_, sync_out_[1]);
    }
    for (int bk = 0; bk < 2; ++bk) {
        if (!(mask >> bk & 1)) continue;
        if (live[bk]) {
            if (!(live[0] && live[1])) {
                sync_.clear_acc(sacc_);
                sync_.accumulate(bk, 0, sync_.partitions(bk), sacc_);
                sync_.finish(sacc_, sync_out_[bk]);
            }
            const float g = sgain_[bk];
            if (g != 1.0f)
                for (int i = 0; i < B_; ++i) sync_out_[bk][i] *= g;
        } else {
            for (int i = 0; i < B_; ++i) sync_out_[bk][i] = 0.0f;
        }
    }
    mix_async(c);
    block_ = c;
    clock_.store(c, std::memory_order_relaxed);

    // After a switch: idle once no async job still reads the old bank.
    if (state_.load(std::memory_order_relaxed) == kDraining) {
        bool clear = true;
        for (int k = 0; k < n_async_ && clear; ++k) {
            const Async& s = as_[k];
            clear = s.completed.load(std::memory_order_acquire) >= (s.last_use[o] + 1) * s.U;
        }
        if (clear) state_.store(kIdle, std::memory_order_release);
    }
}

void ZlConvolver::process(const float* in, float* out, int n) {
    int i = 0;
    while (i < n) {
        int chunk = B_ - pos_;
        if (chunk > n - i) chunk = n - i;
        for (int j = 0; j < chunk; ++j) {
            const float v = in[i + j];
            blk_[pos_ + j] = v;
            zrun_ = v != 0.0f ? 0 : (zrun_ < (1 << 30) ? zrun_ + 1 : zrun_);
        }
        const int a = active_, o = 1 - active_;
        const int nb = switching_ ? 2 : 1;
        // Head FIR, as a sum of shifted copies (vectorises; no reduction).
        // Skipped when its whole input window is silent.
        const bool hsilent = zrun_ >= B_ + chunk - 1;
        for (int q = 0; q < nb; ++q) {
            if (hsilent) {
                float* y = tmp_[q == 0 ? a : o];
                for (int j = 0; j < chunk; ++j) y[j] = 0.0f;
                continue;
            }
            const int bk = q == 0 ? a : o;
            float* __restrict y = tmp_[bk];
            const float* __restrict hr = hrev_[bk];
            for (int j = 0; j < chunk; ++j) y[j] = 0.0f;
            const float* x = hx_ + pos_ + 1;
            for (int t = 0; t < B_; ++t) {
                const float w = hr[t];
                const float* __restrict xt = x + t;
                for (int j = 0; j < chunk; ++j) y[j] += w * xt[j];
            }
        }
        if (!switching_) {
            for (int j = 0; j < chunk; ++j) out[i + j] = tmp_[a][j] + sync_out_[a][pos_ + j] + amix_[pos_ + j];
        } else {
            for (int j = 0; j < chunk; ++j) {
                float ga, gb;
                fade_pair(shape_, sine_, kSineN, gain(0, block_, pos_ + j), ga, gb);
                out[i + j] = ga * (tmp_[a][j] + sync_out_[a][pos_ + j]) +
                             gb * (tmp_[o][j] + sync_out_[o][pos_ + j]) + amix_[pos_ + j];
            }
        }
        pos_ += chunk;
        i += chunk;
        if (pos_ == B_) {
            boundary();
            pos_ = 0;
        }
    }
}

}  // namespace kc
