// live_ir.h - a live signal as the impulse response ("convolve with another
// sound"), using the click-free crossfade of an IrTarget (IrSwitcher or
// ZlConvolver).
//
// The audio path pushes the second signal (sidechain) into a ring buffer.
// A writer (a worker thread on the desktop, a spare core on bare metal)
// calls poll() regularly: at most once per update period it copies the
// last `window` samples, shapes them (raised-cosine edges, unit energy) and
// loads them into the switcher, which crossfades from the previous snapshot.
// So the response is a stepped morph through recent snapshots of the second
// sound, refreshed every max(update, fade + load time).
//
// No allocation after init(), no locks: one std::atomic<unsigned> carries
// the write position from the audio path to the writer. The ring holds at
// least twice the longest window, so the writer can copy a window while the
// audio path keeps writing, as long as the copy takes less than one window.
#pragma once
#include <atomic>

#include "arena.h"
#include "ir_target.h"

namespace kc {

struct LiveIrParams {
    int window = 24000;       // samples of the second signal used as the response
    int update = 4800;        // minimum samples between snapshots
    int edge = 240;           // raised-cosine fade at both ends of the window (samples)
    float gate_rms = 1e-3f;   // window RMS below this counts as silence
    bool mute_on_silence = false;  // silence: load an empty response (else hold the last)
    bool normalize = true;    // scale each snapshot to unit energy
    // Playback rate of the snapshot (0.25..4): the last window * rate input
    // samples are resampled (linear interpolation) to the window length, so
    // 2 moves the response's spectrum up an octave. The window is shortened
    // when window * rate would exceed max_window.
    float rate = 1.0f;
};

class LiveIr {
public:
    // Results of poll().
    enum { kWaiting = 0, kLoaded = 1, kBusy = 2, kSilentHold = 3, kSilentMuted = 4 };

    bool init(Arena& a, int max_window);
    static std::size_t bytes_needed(int max_window);  // arena bytes init takes

    // Audio side: append n samples of the second signal.
    // owner: the caller also owns polling right now (no poll can run
    // concurrently); only then is a window-loaded snapshot that is about to
    // be overwritten copied out of the ring first. Without it a pending
    // window snapshot may be lost; the next load replaces it anyway.
    void push(const float* x, int n, bool owner = false);
    void push1(float x) { push(&x, 1); }

    // Writer side. Returns one of the results above.
    int poll(IrTarget& sw, const LiveIrParams& p);
    // Forget the history (e.g. after the stream restarts).
    void reset();
    // Writer side: take the next snapshot at the next poll, whatever the
    // update period.
    void force() {
        have_update_ = false;
        have_at_ = false;
    }
    // Writer side: the next snapshot ends at ring position pos (from
    // position(), plus an offset into the block about to be pushed), so a
    // grab takes exactly the audio up to the moment it was asked for, not
    // up to when the writer got to it. Falls back to the newest audio if pos
    // is too old (overwritten soon) or far ahead.
    void force_at(unsigned pos) {
        have_update_ = false;
        have_at_ = true;
        at_ = pos;
    }
    // Any thread: samples pushed so far (wraps).
    unsigned position() const { return write_.load(std::memory_order_acquire); }

    // Writer side: the last snapshot loaded, for display. After a window
    // load (see below) the copy is made on first use.
    const float* last_ir() const {
        if (!buf_valid_) materialize();
        return buf_;
    }
    // Writer side: the first n samples of the last snapshot into dst, in
    // one pass (no intermediate copy after a window load).
    void copy_last(float* dst, int n) const;
    // Window loads: when the target supports them (ZlConvolver without
    // async stages, i.e. live instant mode) and rate is 1, a snapshot is
    // passed by reference: no copy, O(1) normalisation from a running sum
    // of squares, and the target reuses the previous snapshot's spectra.
    // On by default; off forces the copy path (tests).
    void set_window_loads(bool on) { window_loads_ = on; }
    long window_loads() const { return n_window_loads_; }
    int last_len() const { return last_len_; }
    float last_rms() const { return last_rms_; }
    int max_window() const { return max_window_; }

private:
    void materialize() const;  // buf_ from the ring after a window load
    float* ring_ = nullptr;
    float* buf_ = nullptr;
    double* sq_ = nullptr;       // sq_[p & mask_] = sum of squares of samples [0, p)
    double sq_run_ = 0.0;
    float* edge_tab_ = nullptr;  // raised-cosine ramp for edge_n_ samples
    int edge_n_ = -1;
    bool window_loads_ = true;
    long n_window_loads_ = 0;
    // The last snapshot when it was a window load and buf_ is not filled yet.
    mutable bool buf_valid_ = true;
    unsigned snap_start_ = 0;
    int snap_edge_ = 0;
    float snap_gain_ = 1.0f;
    unsigned mask_ = 0;
    int max_window_ = 0;
    std::atomic<unsigned> write_{0};
    unsigned last_update_ = 0;
    unsigned at_ = 0;
    bool have_update_ = false, have_at_ = false, muted_ = false;
    int last_len_ = 0;
    float last_rms_ = 0.0f;
};

}  // namespace kc
