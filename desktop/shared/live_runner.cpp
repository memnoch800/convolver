#include "live_runner.h"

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
    on_.store(p.live_on, std::memory_order_release);
    if (wake) cv_.notify_all();
}

void LiveRunner::canvas_fade(kc::IrSwitcher& sw, float fs, int block) {
    sw.set_fade(canvas_fade_blocks(fs, block), kc::FadeShape::Linear);
}

int LiveRunner::step(kc::LiveIr& live, kc::IrSwitcher& sw, float fs, int block) {
    Params p;
    {
        std::lock_guard<std::mutex> l(mu_);
        p = prm_;
    }
    if (!p.live_on) return kc::LiveIr::kWaiting;
    if (grab_.exchange(false, std::memory_order_acq_rel)) {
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

std::vector<float> LiveRunner::snapshot(int* fs) {
    std::lock_guard<std::mutex> l(snap_mu_);
    if (fs) *fs = snap_fs_;
    return snap_;
}

void LiveRunner::run() {
    bool was_on = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mu_);
            // configure() wakes the thread early when live mode is turned on.
            if (!quit_) cv_.wait_for(l, std::chrono::milliseconds(was_on ? 5 : 50));
            if (quit_) return;
        }
        const bool on = enabled();
        if (on) tick_(*this);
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
