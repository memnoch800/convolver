// live_runner.h - runs live mode ("convolve with another sound") for a host.
//
// The host's audio path pushes the second signal (sidechain) into a
// kc::LiveIr. LiveRunner's thread wakes every millisecond while live mode
// is on (a grab is seen at once) and, every few milliseconds or on a grab,
// calls the host's tick, which takes the host's DSP lock and
// calls step() with its LiveIr and convolver (an IrTarget). step() sets the live
// crossfade (length and shape) and lets LiveIr load a new snapshot when one
// is due. Canvas responses use canvas_fade() before their own try_load.
//
// Instant mode (Params::live_instant, hosts that support it): the audio
// thread runs live mode itself (kc::InstantLive). step() then only
// publishes the settings for it (instant_params(), lock-free) and does not
// touch the LiveIr; the audio thread takes grabs with take_grab() and
// reports with report(); offer_snapshot() / set_snapshot() hand a copy of
// the response to the UI.
//
// While live mode is on, the host drops canvas responses (sink returns true
// without loading). When it is turned off, the runner calls off(), where the
// host asks the IR worker to resend the canvas response.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "../../core/ir_target.h"
#include "../../core/live_ir.h"
#include "canvas_model.h"

namespace kcui {

class LiveRunner {
public:
    using Tick = std::function<void(LiveRunner&)>;
    using Off = std::function<void()>;
    LiveRunner(Tick tick, Off off);
    ~LiveRunner();

    // Any thread: take the live settings from the parameters.
    void configure(const Params& p);
    bool enabled() const { return on_.load(std::memory_order_acquire); }
    bool instant() const { return instant_.load(std::memory_order_acquire); }
    // Params::live_source, for the audio path (lock-free).
    int source() const { return source_.load(std::memory_order_relaxed); }

    // Inside tick, with the host's DSP lock held. Returns a LiveIr result.
    int step(kc::LiveIr& live, kc::IrTarget& sw, float fs, int block);
    // Before a canvas response is loaded (DSP lock held).
    static void canvas_fade(kc::IrTarget& sw, float fs, int block, float fade_ms = 15.0f);

    // Performance controls (any thread, lock-free).
    // grab(): take a snapshot at the next tick, even while frozen.
    // grab_at(pos): the same, ending at LiveIr ring position pos (the
    // position when the MIDI message arrived), so the snapshot is the audio
    // up to that moment.
    // freeze: keep the current snapshot (no updates) until released.
    // rate: playback rate of later snapshots (see LiveIrParams::rate).
    void grab() {
        grab_has_pos_.store(false, std::memory_order_relaxed);
        grab_.store(true, std::memory_order_release);
    }
    void grab_at(unsigned pos) {
        grab_pos_.store(pos, std::memory_order_relaxed);
        grab_has_pos_.store(true, std::memory_order_relaxed);
        grab_.store(true, std::memory_order_release);
    }
    void set_freeze(bool on) { freeze_.store(on, std::memory_order_release); }
    bool frozen() const { return freeze_.load(std::memory_order_acquire); }
    void set_rate(float r) { rate_.store(r, std::memory_order_relaxed); }
    float rate() const { return rate_.load(std::memory_order_relaxed); }

    // Instant mode, audio thread (lock-free). instant_params: false until
    // step() has published them (or the mode is off).
    bool instant_params(kc::LiveIrParams& lp, int& every) const;
    bool take_grab(unsigned& pos, bool& has_pos) {
        if (!grab_.exchange(false, std::memory_order_acq_rel)) return false;
        has_pos = grab_has_pos_.load(std::memory_order_relaxed);
        pos = grab_pos_.load(std::memory_order_relaxed);
        return true;
    }
    void report(int result, float rms, int loads) {
        status_.store(result, std::memory_order_relaxed);
        rms_.store(rms, std::memory_order_relaxed);
        loads_.store(loads, std::memory_order_relaxed);
    }
    // Any thread but the audio one: the response to show.
    void set_snapshot(const float* h, int n, int fs);

    // Status for the UI.
    int status() const { return status_.load(); }   // last LiveIr result, -1 before the first
    int loads() const { return loads_.load(); }     // snapshots loaded so far
    float window_rms() const { return rms_.load(); }
    // Copy of the last snapshot loaded and its sample rate (empty if none).
    std::vector<float> snapshot(int* fs = nullptr);

private:
    void run();
    Tick tick_;
    Off off_;
    std::thread th_;
    std::mutex mu_, snap_mu_;
    std::condition_variable cv_;
    bool quit_ = false;
    Params prm_;
    std::atomic<bool> on_{false}, instant_{false};
    // Published for instant mode (step(), read by the audio thread).
    std::atomic<bool> ip_valid_{false}, ip_mute_{false}, ip_norm_{true};
    std::atomic<int> ip_window_{0}, ip_edge_{0}, ip_every_{2};
    std::atomic<float> ip_gate_{0.0f};
    std::atomic<int> source_{0};
    std::atomic<bool> grab_{false}, freeze_{false}, grab_has_pos_{false};
    std::atomic<unsigned> grab_pos_{0};
    std::atomic<float> rate_{1.0f};
    bool pending_grab_ = false;  // runner thread only
    std::atomic<int> status_{-1}, loads_{0};
    std::atomic<float> rms_{0.0f};
    std::vector<float> snap_;
    int snap_fs_ = 48000;
};

// Live-mode text for status lines.
const char* live_status_text(int status);

}  // namespace kcui
