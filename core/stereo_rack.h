// stereo_rack.h - the right side of stereo processing: a second convolver and
// effects rack beside the host's own (left) ones, switched in and out without
// a click. While it is off it costs no CPU and the host runs in mono.
//
// Conv is the host's convolver type (ZlDual or ZlConvolver). Writer side: one
// thread at a time, with the lock the host holds to load responses.
#pragma once
#include <algorithm>
#include <atomic>

#include "fx.h"

namespace kc {

template <class Conv>
class StereoRight {
public:
    Conv conv;
    FxRack rack;

    bool init_rack(Arena& a, const FxRack::Config& c) {
        ready_ = false;
        busy_ = false;
        live_ = false;
        g_ = 0.0f;
        return rack.init(a, c, [](void* ctx, const float* in, float* out, int n, int) {
            static_cast<StereoRight*>(ctx)->conv.process(in, out, n);
        }, this);
    }

    // ---- writer side. ready_ and busy_ are a handshake: each side writes its
    // own flag, then reads the other's, which only works in one common order
    // (sequentially consistent, the default).
    bool on() const { return ready_.load(); }
    // Asks the audio thread to stop using this side; it fades out first.
    void stop() { ready_.store(false); }
    // True when the audio thread is not using this side: conv and rack may be
    // changed and run from the writer side. Then start() hands them over.
    bool idle() const { return !on() && !busy_.load(); }
    // at_once: without fading in (no audio runs now).
    void start(bool at_once = false) {
        g_ = in_ = at_once ? 1.0f : 0.0f;
        warm_ = at_once ? 0.0f : 20.0f;
        ready_.store(true);
    }

    // ---- audio side
    // Once per block: whether this side runs now. want: false = fade out
    // and stop for now (e.g. a mono output) although it is on.
    bool begin(bool want) {
        busy_.store(true);
        const bool go = want && ready_.load();
        if (go || live_) {  // else the writer may be at work: touch nothing
            to_ = go ? 1.0f : 0.0f;
            live_ = go || g_ > 0.0f;
        }
        if (!live_) busy_.store(false);
        return live_;
    }
    // Per sample: the share of stereo, 0 = both sides play the mono sound.
    float step(float d) {
        if (warm_ > 0.0f && to_ > 0.0f) warm_ -= d;
        else g_ = to_ > g_ ? std::min(to_, g_ + d) : std::max(to_, g_ - d);
        return g_;
    }
    // Per sample, before rack.process(): gain for this side's input. It eases in,
    // and the sides only blend (step) once this one's reverb has built up.
    float step_in(float d) { return in_ = std::min(1.0f, in_ + d); }
    float level() const { return g_; }

    // ---- both sides' writer: gives a rack that no audio thread runs its
    // settings and responses in one go, so that it starts complete.
    template <class Feed>
    static void fill(FxRack& r, Feed feed) {
        float x[256] = {}, y[256];
        for (int k = 0; k < 400; ++k) {
            const bool done = feed();
            std::fill(x, x + 256, 0.0f);
            r.process(x, nullptr, y, 256);
            if (done && k > 0) break;
        }
        r.reset_state();
    }

    // Writer side, while idle(): this side gets the response ir and the board
    // (feed: kcui::FxFeeder into rack), then starts. Takes some milliseconds.
    template <class Feed>
    void prepare(const float* ir, int n, bool at_once, Feed feed) {
        float x[256], y[256];
        auto settle = [&] {  // let a response change finish
            for (int k = 0; k < 20000 && conv.busy(); ++k) {
                std::fill(x, x + 256, 0.0f);
                conv.process(x, y, 256);
            }
        };
        settle();
        if (ir && n > 0) {
            conv.try_load(ir, n);
            settle();
        }
        fill(rack, feed);
        conv.reset_state();
        start(at_once);
    }

private:
    std::atomic<bool> ready_{false}, busy_{false};
    bool live_ = false;  // audio side: ran in the last block
    float g_ = 0.0f, to_ = 0.0f, in_ = 0.0f, warm_ = 0.0f;  // warm_: in lengths of the fade
};

// One IrTarget for both sides: they get their responses at the same time.
class PairTarget : public IrTarget {
public:
    // hr: the right side's own response, as long as the left one (null: the same).
    PairTarget(IrTarget& l, IrTarget* r, const float* hr = nullptr) : l_(l), r_(r), hr_(hr) {}
    void set_fade(int blocks, FadeShape shape) override {
        l_.set_fade(blocks, shape);
        if (r_) r_->set_fade(blocks, shape);
    }
    bool try_load(const float* h, int n) override {
        if (busy()) return false;
        const bool ok = l_.try_load(h, n);
        if (ok && r_) r_->try_load(hr_ ? hr_ : h, n);
        return ok;
    }
    bool busy() const override { return l_.busy() || (r_ && r_->busy()); }

private:
    IrTarget& l_;
    IrTarget* r_;
    const float* hr_;
};

}  // namespace kc
