// zl_convolver.h - zero-latency convolution with non-uniform partitions,
// click-free impulse-response changes and work that other cores can share.
//
// The impulse response h is cut into stages (B = block size, G = 8):
//
//   head    taps [0, B)              direct-form FIR, sample by sample
//   sync    taps [B, 2BG)            uniform partitions of B, every block
//   async 1 taps [2BG, 2BG^2)        partitions of L = BG
//   async 2 taps [2BG^2, ...)        partitions of L = BG^2, and so on up to
//                                    max_stage_block; the last stage runs
//                                    to the end of the response
//
// With max_stage_block < BG there are no async stages: the sync stage runs
// to the end, and a load is fully heard one block later (live "instant"
// mode, which reloads every few blocks).
//
// The FFT stages are one partition late by construction, and each starts
// where that lateness is hidden: the sync stage (one block late) at tap B,
// an async stage of block L at tap 2L. So the output has no latency at all,
// and an async stage has a whole L samples of slack: its work for one block
// of L input samples is cut into R = L / B units (forward FFT, R-2 slices of
// frequency bins, inverse FFT) and spread over the next R audio blocks, one
// unit per block. Per-sample cost falls from about (length / B) complex
// multiply-adds (uniform partitions) to about B + 2G + (length / L_last).
//
// Threads / cores (none are created here): process() runs the head, the
// sync stage and whatever async units are due. Any other core or thread
// may call help() to run async units ahead of time, so the audio core
// rarely has to. Units are claimed with atomics; when the audio core needs
// a unit that a helper is still running it spins until it is done, which
// is safe on bare metal (cores are never descheduled) but on a desktop OS a
// pre-empted helper can stall the audio thread, so the desktop builds do
// not use helpers.
//
// Impulse-response changes work like IrSwitcher: a writer loads the bank
// the audio path is not reading and the output crossfades. Each stage
// crossfades as soon as its output for the new bank exists: the head and
// sync stage at the next block, an async stage within 2R blocks (its jobs
// started after the load compute both banks). So the start of a new
// response is heard at once and its late tail follows within 2 * L_last
// samples.
//
// Real-time rules: init() is the only call that takes memory; no locks;
// only std::atomic (lock-free on x86-64 and AArch64).
#pragma once
#include <atomic>
#include <cstddef>

#include "convolver.h"
#include "ir_target.h"

namespace kc {

class ZlConvolver : public IrTarget {
public:
    static constexpr int kGrowth = 8;
    static constexpr int kMaxAsync = 6;

    struct Plan {
        int block = 0, max_len = 0;
        int head = 0;       // taps done sample by sample
        int sync_end = 0;   // sync stage: taps [block, sync_end)
        int sync_P = 0;
        int n_async = 0;
        int L[kMaxAsync] = {}, offset[kMaxAsync] = {}, end[kMaxAsync] = {}, P[kMaxAsync] = {};
    };
    static Plan plan(int block, int max_len, int max_stage_block = 8192);
    // Arena bytes init() takes.
    static std::size_t bytes_needed(int block, int max_len, int max_stage_block = 8192, bool shared_input = false);

    // block: power of two >= 16; max_len: longest response; fade_blocks:
    // crossfade length in blocks.
    bool init(Arena& a, int block, int max_len, int fade_blocks, int max_stage_block = 8192) {
        return init_group(a, block, max_len, fade_blocks, max_stage_block, 0, 1, nullptr);
    }
    // Member `index` of `count` convolvers that one core runs one after
    // another on the same blocks. Their expensive units (FFTs) are moved to
    // different blocks, so they do not all fall into one.
    // input: the group's member 0 when every member gets the same signal
    // (nullptr for member 0 and for different signals). Member 0 then
    // transforms the input for all. All members must then process() the same
    // samples in turn, member 0 first, at most one block (n <= block) per
    // call, or member 0 would run ahead; and reset_state() together.
    bool init_group(Arena& a, int block, int max_len, int fade_blocks, int max_stage_block, int index, int count,
                    const ZlConvolver* input);

    // Writer side (IrTarget).
    void set_fade(int fade_blocks, FadeShape shape) override;
    bool try_load(const float* h, int length) override;
    bool busy() const override { return state_.load(std::memory_order_acquire) != kIdle; }
    // Stream windows by reference (live instant mode): only for layouts
    // without async stages. A window that slid by whole blocks along the
    // stream reuses the previous window's spectra (see try_load_window()).
    bool supports_window() const override { return n_async_ == 0; }
    bool try_load_window(const WindowRef& w) override;

    // Audio side: any number of samples; out[i] depends on in[0..i] only.
    // in and out may be the same buffer.
    void process(const float* in, float* out, int n);
    // Audio side, stopped: forget the input history. Not while helpers run.
    void reset_state();

    // Helper side (another core or thread): run up to max_units async units
    // that are ready. Returns how many ran (0 = nothing to do now).
    int help(int max_units);
    // Several convolvers sharing helpers: run the one unit among them that
    // the audio side needs soonest. Taking them one convolver at a time
    // would leave the audio core with everything due in the others.
    // Entries may be nullptr. False = nothing to do now.
    static bool help_most_urgent(ZlConvolver* const* cv, int count);

    const Plan& layout() const { return plan_; }
    int block_size() const { return B_; }
    int max_length() const { return plan_.max_len; }
    int active_bank() const { return active_; }
    // Units the audio path ran itself / that helpers ran (statistics).
    long units_audio() const { return units_audio_; }
    long units_helped() const { return units_helped_.load(std::memory_order_relaxed); }
    // Window loads: partitions copied from the previous window / transformed.
    // Spectral kernels: portable instead of this CPU's fastest (tests).
    // Call between init() and processing.
    void use_portable_kernels(bool on) {
        sync_.use_portable_kernels(on);
        for (int k = 0; k < n_async_; ++k) as_[k].conv.use_portable_kernels(on);
    }
    long partitions_reused() const { return reused_; }
    long partitions_transformed() const { return transformed_; }

private:
    enum { kIdle = 0, kLoading = 1, kSwitching = 2, kDraining = 3 };

    struct Async {
        PartitionedConvolver conv;
        int L = 0, R = 0, U = 0, C = 0, offset = 0, end = 0;
        float* fill[2] = {nullptr, nullptr};  // input blocks of L (job j uses fill[j % 2])
        int fill_n = 0;
        Spectrum acc[2];
        float* out[3][2] = {};  // result of job j: out[j % 3][bank], L samples
        int mask[4] = {};       // banks job j computes: mask[j % 4]
        long jobs = 0;          // started (audio side)
        int phase = 0, spread = 0;  // units run in blocks [phase, R - spread + phase) of a job
        long last_use[2] = {-1, -1};
        long from[2] = {0, 0};  // first job that saw the bank's present response; older results are stale
        std::atomic<long> next{0}, limit{0}, completed{0};
    };

    void boundary();
    bool claim(Async& s, long below, long& g);
    // Blocks until unit g of stage s is due on the audio side (<= 0: now).
    long slack(const Async& s, long g) const;
    // Everything unit g reads is there, so running it does not wait.
    bool ready(const Async& s, long g) const;
    void run_unit(Async& s, long g);
    void ensure(Async& s, long need);
    float gain(int stage, long block, int i) const;
    void mix_async(long c);

    Plan plan_;
    int B_ = 0;
    const ZlConvolver* input_ = nullptr;  // owner of the input spectra (init_group)
    PartitionedConvolver sync_;
    Async as_[kMaxAsync];
    int n_async_ = 0;

    // Head FIR: hx_ holds 2B input samples, [previous block | current block].
    float* hx_ = nullptr;
    float* hrev_[2] = {nullptr, nullptr};  // h[0..B) per bank
    int head_len_[2] = {0, 0};
    float* blk_ = nullptr;      // current block's input (= hx_ + B)
    float* sync_out_[2] = {nullptr, nullptr};  // sync stage, current block
    float* amix_ = nullptr;     // async stages mixed (with their fades), current block
    float* wbuf_ = nullptr;     // B samples: one partition of a window load
    float* tmp_[2] = {nullptr, nullptr};       // head output scratch
    Spectrum sacc_, sacc2_;  // sync accumulators (the second for fades)
    int pos_ = 0;               // sample index inside the current block
    long block_ = 0;            // index of the current block
    int zrun_ = 0;              // consecutive silent input samples (head FIR skip)

    // Crossfade: stage 0 = head + sync, 1 + k = async stage k.
    float* sine_ = nullptr;
    static constexpr int kSineN = 1024;
    long fstart_[kMaxAsync + 1] = {};  // block the stage's fade began, -1 = not yet
    int fade_len_ = 1;          // samples (latched by try_load)
    FadeShape shape_ = FadeShape::Linear;
    int next_fade_blocks_ = 1;
    FadeShape next_shape_ = FadeShape::Linear;
    int active_ = 0;            // audio side
    int switching_ = 0;         // audio side: a switch is running (both banks)
    std::atomic<int> state_{kIdle};
    std::atomic<int> target_{1};  // bank being loaded (writer -> audio)
    // Window loads: sync-stage output gain per bank (1 for try_load) and
    // the window each bank holds (valid only after try_load_window).
    struct Slide {
        bool valid = false;
        const float* ring = nullptr;
        unsigned start = 0;
        int length = 0, edge = 0;
    };
    float sgain_[2] = {1.0f, 1.0f};
    Slide slide_[2];
    long reused_ = 0, transformed_ = 0;
    long units_audio_ = 0;
    std::atomic<long> units_helped_{0};
    std::atomic<long> clock_{0};  // block_, for helpers
};

}  // namespace kc
