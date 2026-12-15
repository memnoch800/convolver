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

    // Audio side: append n samples of the second signal.
    void push(const float* x, int n);
    void push1(float x) {
        const unsigned w = write_.load(std::memory_order_relaxed);
        ring_[w & mask_] = x;
        write_.store(w + 1, std::memory_order_release);
    }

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

    // Writer side: the last snapshot loaded, for display.
    const float* last_ir() const { return buf_; }
    int last_len() const { return last_len_; }
    float last_rms() const { return last_rms_; }
    int max_window() const { return max_window_; }

private:
    float* ring_ = nullptr;
    float* buf_ = nullptr;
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
