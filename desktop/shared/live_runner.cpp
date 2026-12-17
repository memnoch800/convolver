#include "live_runner.h"

#include <algorithm>
#include <chrono>

namespace kcui {

LiveRunner::LiveRunner(Tick tick, Off off) : tick_(std::move(tick)), off_(std::move(off)) {
    th_ = std::thread([this] { run(); });
}

LiveRunner::~LiveRunner() {
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    th_.join();
}

void LiveRunner::configure(const Params& p) {
    bool wake = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        wake = p.live_on && !prm_.live_on;
        prm_ = p;
    }
    source_.store(p.live_source, std::memory_order_relaxed);
    instant_.store(p.live_instant, std::memory_order_release);
    on_.store(p.live_on, std::memory_order_release);
    if (wake) cv_.notify_all();
}

void LiveRunner::canvas_fade(kc::IrTarget& sw, float fs, int block, float fade_ms) {
    sw.set_fade(canvas_fade_blocks(fs, block, fade_ms), kc::FadeShape::Linear);
}

int LiveRunner::step(kc::LiveIr& live, kc::IrTarget& sw, float fs, int block) {
    Params p;
    {
        std::lock_guard<std::mutex> l(mu_);
        p = prm_;
    }
    if (!p.live_on) return kc::LiveIr::kWaiting;
    if (p.live_instant) {
        // The audio thread runs it: publish the settings, leave the LiveIr
        // and grabs alone.
        const kc::LiveIrParams lp = live_params(p, fs);
        ip_window_.store(lp.window, std::memory_order_relaxed);
        ip_edge_.store(lp.edge, std::memory_order_relaxed);
        ip_gate_.store(lp.gate_rms, std::memory_order_relaxed);
        ip_mute_.store(lp.mute_on_silence, std::memory_order_relaxed);
        ip_norm_.store(lp.normalize, std::memory_order_relaxed);
        ip_every_.store(std::max(2, p.live_instant_blocks), std::memory_order_relaxed);
        ip_valid_.store(true, std::memory_order_release);
        pending_grab_ = false;
        return kc::LiveIr::kWaiting;
    }
    ip_valid_.store(false, std::memory_order_release);
    if (grab_.exchange(false, std::memory_order_acq_rel)) {
        if (grab_has_pos_.load(std::memory_order_relaxed))
            live.force_at(grab_pos_.load(std::memory_order_relaxed));
        else
            live.force();
        pending_grab_ = true;
    }
    if (frozen() && !pending_grab_) return kc::LiveIr::kWaiting;
    sw.set_fade(live_fade_blocks(p, fs, block),
                p.live_equal_power ? kc::FadeShape::EqualPower : kc::FadeShape::Linear);
    kc::LiveIrParams lp = live_params(p, fs);
    lp.rate = rate();
    const int r = live.poll(sw, lp);
    if (r != kc::LiveIr::kWaiting && r != kc::LiveIr::kBusy) pending_grab_ = false;
    if (r != kc::LiveIr::kWaiting) {
        status_ = r;
        rms_ = live.last_rms();
    }
    if (r == kc::LiveIr::kLoaded || r == kc::LiveIr::kSilentMuted) {
        if (r == kc::LiveIr::kLoaded) ++loads_;
        std::lock_guard<std::mutex> l(snap_mu_);
        snap_.assign(live.last_ir(), live.last_ir() + live.last_len());
        snap_fs_ = (int)fs;
    }
    return r;
}

bool LiveRunner::instant_params(kc::LiveIrParams& lp, int& every) const {
    if (!instant() || !ip_valid_.load(std::memory_order_acquire)) return false;
    lp.window = ip_window_.load(std::memory_order_relaxed);
    lp.edge = ip_edge_.load(std::memory_order_relaxed);
    lp.gate_rms = ip_gate_.load(std::memory_order_relaxed);
    lp.mute_on_silence = ip_mute_.load(std::memory_order_relaxed);
    lp.normalize = ip_norm_.load(std::memory_order_relaxed);
    lp.rate = rate();
    every = ip_every_.load(std::memory_order_relaxed);
    return lp.window > 0;
}

void LiveRunner::set_snapshot(const float* h, int n, int fs) {
    std::lock_guard<std::mutex> l(snap_mu_);
    snap_.assign(h, h + n);
    snap_fs_ = fs;
}

std::vector<float> LiveRunner::snapshot(int* fs) {
    std::lock_guard<std::mutex> l(snap_mu_);
    if (fs) *fs = snap_fs_;
    return snap_;
}

void LiveRunner::run() {
    bool was_on = false;
    int idle = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mu_);
            // configure() wakes the thread early when live mode is turned on.
            // While on, look every 1 ms for a grab (grab() may come from an
            // audio thread, so it only sets a flag) and tick every 5 ms.
            if (!quit_) cv_.wait_for(l, std::chrono::milliseconds(was_on ? 1 : 50));
            if (quit_) return;
        }
        const bool on = enabled();
        if (on && (!was_on || ++idle >= 5 || grab_.load(std::memory_order_acquire))) {
            idle = 0;
            tick_(*this);
        }
        if (was_on && !on) {
            status_ = -1;
            if (off_) off_();
        }
        was_on = on;
    }
}

const char* live_status_text(int s) {
    switch (s) {
        case kc::LiveIr::kWaiting: return "waiting";
        case kc::LiveIr::kLoaded: return "following the sidechain";
        case kc::LiveIr::kBusy: return "crossfading";
        case kc::LiveIr::kSilentHold: return "sidechain silent: holding the last response";
        case kc::LiveIr::kSilentMuted: return "sidechain silent: muted";
        default: return "waiting for the first snapshot";
    }
}

}  // namespace kcui
