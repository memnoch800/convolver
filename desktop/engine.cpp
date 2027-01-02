#include "engine.h"

#include "../core/denormals.h"

#include <algorithm>

#include <cmath>
#include <cstring>

Engine::Engine() {}

Engine::~Engine() {
    stop();
    if (ctx_ok_) ma_context_uninit(&ctx_);
}

bool Engine::init_context() {
    if (ctx_ok_) return true;
    ctx_ok_ = ma_context_init(nullptr, 0, nullptr, &ctx_) == MA_SUCCESS;
    if (!ctx_ok_) error_ = "could not initialise the audio system";
    if (ctx_ok_) refresh_devices();
    return ctx_ok_;
}

void Engine::refresh_devices() {
    capture_.clear();
    playback_.clear();
    if (!ctx_ok_) return;
    ma_device_info *pinfo = nullptr, *cinfo = nullptr;
    ma_uint32 pn = 0, cn = 0;
    if (ma_context_get_devices(&ctx_, &pinfo, &pn, &cinfo, &cn) != MA_SUCCESS) return;
    for (ma_uint32 i = 0; i < pn; ++i) playback_.push_back({pinfo[i].name, pinfo[i].id});
    for (ma_uint32 i = 0; i < cn; ++i) capture_.push_back({cinfo[i].name, cinfo[i].id});
}

bool Engine::start(const Config& c, const std::vector<float>& initial_ir) {
    stop();
    error_.clear();
    cfg_ = c;
    if (!init_context()) return false;
    B_ = c.block_size;

    // Device first, so the sample rate is known.
    const bool cap = needs_capture(c), file = needs_file(c);
    ma_device_type type = cap ? ma_device_type_duplex : ma_device_type_playback;
    ma_device_config dc = ma_device_config_init(type);
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.capture.format = ma_format_f32;
    dc.capture.channels = 0;  // native
    dc.sampleRate = 0;        // native
    dc.periodSizeInFrames = (ma_uint32)B_;
    dc.performanceProfile = ma_performance_profile_low_latency;
    // WASAPI: low-latency shared mode (IAudioClient3) is refused while
    // Windows converts the sample rate, so let miniaudio do any conversion
    // (none at the native rate used here); and run the audio thread with
    // the MMCSS "Pro Audio" priority.
    dc.wasapi.noAutoConvertSRC = MA_TRUE;
    dc.wasapi.usage = ma_wasapi_usage_pro_audio;
    dc.dataCallback = &Engine::callback;
    dc.pUserData = this;
    if (c.playback_index >= 0 && c.playback_index < (int)playback_.size())
        dc.playback.pDeviceID = &playback_[c.playback_index].id;
    if (c.capture_index >= 0 && c.capture_index < (int)capture_.size())
        dc.capture.pDeviceID = &capture_[c.capture_index].id;
    if (c.exclusive) {
        dc.playback.shareMode = ma_share_mode_exclusive;
        dc.capture.shareMode = ma_share_mode_exclusive;
    }
    if (ma_device_init(&ctx_, &dc, &dev_) != MA_SUCCESS) {
        if (c.exclusive) {
            dc.playback.shareMode = ma_share_mode_shared;
            dc.capture.shareMode = ma_share_mode_shared;
            if (ma_device_init(&ctx_, &dc, &dev_) != MA_SUCCESS) {
                error_ = "could not open the audio device";
                return false;
            }
            error_ = "exclusive mode refused; using shared mode";
        } else {
            error_ = "could not open the audio device";
            return false;
        }
    }
    dev_ok_ = true;
    sample_rate_.store((float)dev_.sampleRate);
    cap_channels_ = cap ? (int)dev_.capture.channels : 0;
    play_channels_ = (int)dev_.playback.channels;

    if (file) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 1, dev_.sampleRate);
        if (ma_decoder_init_file(c.file_path.c_str(), &cfg, &dec_) != MA_SUCCESS) {
            error_ = "could not open the audio file";
            stop();
            return false;
        }
        dec_ok_ = true;
    }

    // Real-time memory: zero-latency convolver (two banks) plus live mode.
    // The convolver's block is fixed (64): it sets only CPU cost, never
    // latency; the device period alone sets the latency.
    const int maxWin = (int)std::ceil(c.max_live_window_s * dev_.sampleRate);
    kc::FxRack::Config rc;
    rc.fs = (float)dev_.sampleRate;
    rc.block = kConvBlock;
    rc.fast_frames = c.fast_frames;
    rc.max_frame = rack_max_frame_ = (int)std::ceil(2.0 * dev_.sampleRate);
    std::size_t bytes = 2 * kc::ZlConvolver::bytes_needed(kConvBlock, c.max_ir_samples, kMaxStage) + kc::FxRack::bytes_needed(rc) + kc::LiveIr::bytes_needed(maxWin) +
                        kc::FxRack::bytes_needed(rc) + kc::TestSound::bytes_needed(rc.fs) + kc::KeySynth::bytes_needed(rc.fs) + (1 << 20);
    mem_.assign(bytes, 0);
    arena_.reset(mem_.data(), mem_.size());
    const int fade_blocks = (int)std::lround(0.05 * dev_.sampleRate / kConvBlock);
    if (!sw_.init(arena_, kConvBlock, c.max_ir_samples, fade_blocks < 1 ? 1 : fade_blocks, kMaxStage)) {
        error_ = "out of memory for the convolver";
        stop();
        return false;
    }
    if (!live_.init(arena_, maxWin)) {
        error_ = "out of memory for live mode";
        stop();
        return false;
    }
    if (!rack_.init(arena_, rc, &Engine::rack_main, this)) {
        error_ = "out of memory for the effects rack";
        stop();
        return false;
    }
    if (!right_.conv.init(arena_, kConvBlock, c.max_ir_samples, fade_blocks < 1 ? 1 : fade_blocks, kMaxStage) ||
        !right_.init_rack(arena_, rc)) {
        error_ = "out of memory for stereo";
        stop();
        return false;
    }
    if (!test_.init(arena_, rc.fs) || !keys_.init(arena_, rc.fs)) {
        error_ = "out of memory for the test sound";
        stop();
        return false;
    }
    if (!initial_ir.empty()) {
        sw_.try_load(initial_ir.data(), (int)initial_ir.size());
        // Complete the first fade now (no audio is running yet).
        std::vector<float> z(kConvBlock, 0.0f), o(kConvBlock);
        while (sw_.busy()) sw_.process(z.data(), o.data(), kConvBlock);
        sw_.reset_state();
    }
    xbuf_.assign(kChunk, 0.0f);
    ybuf_.assign(kChunk, 0.0f);
    xr_.assign(kChunk, 0.0f);
    yr_.assign(kChunk, 0.0f);
    sbuf_.assign(kChunk, 0.0f);
    ddl_.assign(8192, 0.0f);
    self_.assign(1024, 0.0f);
    dd_w_ = self_w_ = 0;
    dec_buf_.assign(8192, 0.0f);
    xruns.store(0);

    if (ma_device_start(&dev_) != MA_SUCCESS) {
        error_ = "could not start the audio device";
        stop();
        return false;
    }
    running_ = true;
    return true;
}

void Engine::stop() {
    if (dev_ok_) {
        ma_device_uninit(&dev_);
        dev_ok_ = false;
    }
    if (dec_ok_) {
        ma_decoder_uninit(&dec_);
        dec_ok_ = false;
    }
    running_ = false;
}

bool Engine::try_load_ir(const float* h, int len, const float* hr) {
    if (!running_) return false;
    return both_sides(hr).try_load(h, len);
}

// One frame of the latency measurement: x = input, y = output (replaced).
// A one-sample click every 0.3 s; the first input sample above the
// threshold (3 x the input peak heard before the click, at least 0.01)
// within 0.5 s gives the round trip in samples.
bool Engine::measure_frame(float x, float& y) {
    const long fs = (long)sample_rate_.load(std::memory_order_relaxed);
    if (meas_reset_) {
        meas_reset_ = false;
        meas_clock_ = 0;
        meas_sent_ = -1;
        meas_next_ = fs / 4;
        meas_floor_ = 0.0f;
        meas_done_.store(0);
        meas_heard_.store(0);
    }
    y = 0.0f;
    const float ax = std::fabs(x);
    if (meas_sent_ < 0) {
        meas_floor_ = std::fmax(meas_floor_, ax);
        if (meas_clock_ >= meas_next_) {
            y = 0.5f;
            meas_sent_ = meas_clock_;
        }
    } else if (meas_clock_ > meas_sent_) {
        const float thr = std::fmax(0.01f, 3.0f * meas_floor_);
        const long age = meas_clock_ - meas_sent_;
        if (ax > thr || age > fs / 2) {
            const int k = meas_done_.load(std::memory_order_relaxed);
            if (ax > thr) {
                meas_got_[meas_heard_.load(std::memory_order_relaxed)] = (int)age;
                meas_heard_.fetch_add(1);
            }
            meas_done_.store(k + 1);
            meas_sent_ = -1;
            meas_floor_ = 0.0f;
            meas_next_ = meas_clock_ + fs * 3 / 10;
            if (k + 1 >= kMeasClicks) {
                const int h = meas_heard_.load();
                if (h > 0) {
                    std::sort(meas_got_, meas_got_ + h);
                    meas_samples_.store(meas_got_[h / 2]);
                    meas_ms_.store(1000.0f * (float)meas_got_[h / 2] / (float)fs);
                }
                meas_state_.store(2, std::memory_order_release);
            }
        }
    }
    ++meas_clock_;
    return true;
}

void Engine::start_measure() {
    meas_state_.store(0, std::memory_order_release);
    meas_reset_ = true;
    meas_state_.store(1, std::memory_order_release);
}

std::string Engine::measure_text() const {
    const int st = meas_state_.load(std::memory_order_acquire);
    if (st == 0) return "";
    char b[160];
    if (st == 1) {
        std::snprintf(b, sizeof b, "measuring... click %d of %d", meas_done_.load(), kMeasClicks);
    } else if (meas_heard_.load() == 0) {
        std::snprintf(b, sizeof b, "no click heard: connect an output to the input (cable), or put a mic by the "
                                   "speaker, and turn the level up");
    } else {
        std::snprintf(b, sizeof b, "round trip %.2f ms (%d samples), %d of %d clicks heard", meas_ms_.load(),
                      meas_samples_.load(), meas_heard_.load(), kMeasClicks);
    }
    return b;
}

std::string Engine::status() const {
    if (!running_) return "stopped";
    char buf[256];
    const double fs = dev_.sampleRate > 0 ? (double)dev_.sampleRate : 48000.0;
    const unsigned op = dev_.playback.internalPeriodSizeInFrames, on = dev_.playback.internalPeriods;
    const unsigned ip = cap_channels_ > 0 ? dev_.capture.internalPeriodSizeInFrames : 0;
    std::snprintf(buf, sizeof buf, "%s | %u Hz | asked %d, got out %u x %u (%.1f ms), in %u (%.1f ms) | %s",
                  cfg_.use_file ? "file input" : "interface input", dev_.sampleRate, B_, op, on,
                  1000.0 * op / fs, ip, 1000.0 * ip / fs,
                  dev_.playback.shareMode == ma_share_mode_exclusive ? "exclusive"
                                                                              : "shared");
    return buf;
}

void Engine::callback(ma_device* d, void* out, const void* in, ma_uint32 frames) {
    static_cast<Engine*>(d->pUserData)->process((float*)out, (const float*)in, frames);
}

// In chunks of up to kChunk frames: gather the mono input, convolve it with
// no added latency, mix and write the output.
void Engine::rack_main(void* ctx, const float* in, float* out, int n, int) {
    static_cast<Engine*>(ctx)->sw_.process(in, out, n);
}

void Engine::process(float* out, const float* in, ma_uint32 frames) {
    kc::ScopedFlushDenormals ftz;  // no denormal slowdowns in reverb tails
    const float ig = in_gain.load(std::memory_order_relaxed);
    const float wg = wet.load(std::memory_order_relaxed);
    const float dg = dry.load(std::memory_order_relaxed);
    const float og = out_gain.load(std::memory_order_relaxed);
    const bool byp = bypass.load(std::memory_order_relaxed);
    const float la = kc::Levels::speed(sample_rate_.load(std::memory_order_relaxed));
    float ipk = 0.0f, opk = 0.0f;

    // File input: read the whole callback's worth up front, looping.
    const float* file = nullptr;
    if (dec_ok_) {
        ma_uint32 need = frames < (ma_uint32)dec_buf_.size() ? frames : (ma_uint32)dec_buf_.size();
        ma_uint64 got = 0, total = 0;
        while (total < need) {
            ma_decoder_read_pcm_frames(&dec_, dec_buf_.data() + total, need - total, &got);
            if (got == 0) {
                ma_decoder_seek_to_pcm_frame(&dec_, 0);
                ma_decoder_read_pcm_frames(&dec_, dec_buf_.data() + total, need - total, &got);
                if (got == 0) break;
            }
            total += got;
        }
        for (ma_uint64 i = total; i < need; ++i) dec_buf_[i] = 0.0f;
        file = dec_buf_.data();
    }

    // Live mode's second sound: a capture channel or the file.
    const bool side_cap = cfg_.side_source == 0 && in && cfg_.side_channel >= 0 &&
                          cfg_.side_channel < cap_channels_;
    const bool side_file = cfg_.side_source == 1 && file;
    const bool side_self = cfg_.side_source == 2;
    float spk = 0.0f;
    const int smask = (int)self_.size() - 1, dmask = (int)ddl_.size() - 1;
    const bool two = right_.begin(play_channels_ > 1);
    const float fs_now = sample_rate_.load(std::memory_order_relaxed);
    const float gstep = 1.0f / (0.02f * fs_now), lim_a = kc::Limiter::speed(fs_now);
    const float keep_to = limiter.load(std::memory_order_relaxed) ? 0.0f : 1.0f;

    for (ma_uint32 f0 = 0; f0 < frames; f0 += kChunk) {
        const int n = (int)(frames - f0 < (ma_uint32)kChunk ? frames - f0 : (ma_uint32)kChunk);
        for (int j = 0; j < n; ++j) {
            const ma_uint32 f = f0 + (ma_uint32)j;
            float sx = 0.0f;
            if (side_cap || side_file || side_self) {
                sx = side_self   ? self_[(std::size_t)((self_w_ + j - kChunk) & smask)]
                     : side_file ? (f < dec_buf_.size() ? file[f] : 0.0f)
                                 : in[(std::size_t)f * cap_channels_ + cfg_.side_channel];
                if (!std::isfinite(sx)) sx = 0.0f;
                spk = std::fmax(spk, std::fabs(sx));
                live_.push1(sx);
            }
            sbuf_[j] = sx;
            float x = 0.0f;
            if (file && cfg_.use_file) {
                x = f < dec_buf_.size() ? file[f] : 0.0f;
            } else if (in && cap_channels_ > 0) {
                const float* fr = in + (std::size_t)f * cap_channels_;
                if (cfg_.input_channel >= 0 && cfg_.input_channel < cap_channels_) {
                    x = fr[cfg_.input_channel];
                } else {
                    for (int c = 0; c < cap_channels_; ++c) x += fr[c];
                    x /= (float)cap_channels_;
                }
            }
            x *= ig;
            if (!std::isfinite(x)) x = 0.0f;
            ipk = std::fmax(ipk, std::fabs(x));
            xbuf_[j] = x;
        }
        test_.add(xbuf_.data(), n);
        keys_.add(xbuf_.data(), n);
        const float* sd = (side_cap || side_file || side_self) ? sbuf_.data() : nullptr;
        if (two) {
            const float g = right_.level();
            rack_.set_side(-g);
            right_.rack.set_side(g);
            right_.rack.follow(rack_);
            for (int j = 0; j < n; ++j) xr_[j] = right_.step_in(gstep) * xbuf_[j];
            rack_.process(xbuf_.data(), sd, ybuf_.data(), n);
            right_.rack.process(xr_.data(), sd, yr_.data(), n);
            for (int j = 0; j < n; ++j) yr_[j] = ybuf_[j] + right_.step(gstep) * (yr_[j] - ybuf_[j]);
        } else {
            rack_.set_side(0.0f);
            rack_.process(xbuf_.data(), sd, ybuf_.data(), n);
            std::copy(ybuf_.begin(), ybuf_.begin() + n, yr_.begin());
        }
        const int lat = std::min(rack_.latency(), dmask);
        for (int j = 0; j < n; ++j) {
            self_[(std::size_t)((self_w_ + j) & smask)] = 0.5f * (ybuf_[j] + yr_[j]);
            ddl_[(std::size_t)((dd_w_ + j) & dmask)] = xbuf_[j];
        }
        const bool meas = meas_state_.load(std::memory_order_acquire) == 1 && in && cap_channels_ > 0 && !cfg_.use_file;
        for (int j = 0; j < n; ++j) {
            const float dry_x = ddl_[(std::size_t)((dd_w_ + j - lat) & dmask)];  // matches the rack's latency
            lev_.step(dg, wg, og, byp ? 1.0f : 0.0f, la);
            float y = lev_.mix(xbuf_[j], dry_x, ybuf_[j]), yr = lev_.mix(xbuf_[j], dry_x, yr_[j]);
            lim_keep_ += la * (keep_to - lim_keep_);
            if (std::fabs(keep_to - lim_keep_) < 1e-4f) lim_keep_ = keep_to;
            lim_.process(y, yr, std::fmax(lim_keep_, lev_.byp), lim_a);
            if (meas) {
                measure_frame(xbuf_[j], y);
                yr = y;
            }
            y = std::fmin(1.0f, std::fmax(-1.0f, y));
            yr = std::fmin(1.0f, std::fmax(-1.0f, yr));
            opk = std::fmax(opk, std::fmax(std::fabs(y), std::fabs(yr)));
            for (int c = 0; c < play_channels_; ++c) out[(std::size_t)(f0 + j) * play_channels_ + c] = c & 1 ? yr : y;
        }
        self_w_ = (self_w_ + n) & smask;
        dd_w_ = (dd_w_ + n) & dmask;
    }
    // Meters: decay toward the new peak.
    in_peak.store(std::fmax(ipk, in_peak.load(std::memory_order_relaxed) * 0.9f),
                  std::memory_order_relaxed);
    out_peak.store(std::fmax(opk, out_peak.load(std::memory_order_relaxed) * 0.9f),
                   std::memory_order_relaxed);
    side_peak.store(std::fmax(spk, side_peak.load(std::memory_order_relaxed) * 0.9f),
                    std::memory_order_relaxed);
}
