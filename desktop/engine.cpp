#include "engine.h"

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

    // Real-time memory: convolver with two banks plus scratch.
    const int maxP = (c.max_ir_samples + B_ - 1) / B_;
    const std::size_t K = (std::size_t)B_ + 1;
    const int maxWin = (int)std::ceil(c.max_live_window_s * dev_.sampleRate);
    std::size_t bytes = (std::size_t)maxP * K * 4 * 6 + (std::size_t)B_ * 4 * 64 +
                        (std::size_t)maxWin * 4 * 5 + (1 << 20);
    mem_.assign(bytes, 0);
    arena_.reset(mem_.data(), mem_.size());
    const int fade_blocks = (int)std::lround(0.05 * dev_.sampleRate / B_);
    if (!sw_.init(arena_, B_, maxP, fade_blocks < 1 ? 1 : fade_blocks)) {
        error_ = "out of memory for the convolver";
        stop();
        return false;
    }
    if (!live_.init(arena_, maxWin)) {
        error_ = "out of memory for live mode";
        stop();
        return false;
    }
    if (!initial_ir.empty()) {
        sw_.try_load(initial_ir.data(), (int)initial_ir.size());
        // Complete the first fade now (no audio is running yet).
        std::vector<float> z(B_, 0.0f), o(B_);
        while (sw_.busy()) sw_.process(z.data(), o.data());
        sw_.reset_state();
    }
    blk_in_.assign(B_, 0.0f);
    blk_out_.assign(B_, 0.0f);
    dry_fifo_.assign(B_, 0.0f);
    out_fifo_.assign(B_, 0.0f);
    dec_buf_.assign(8192, 0.0f);
    in_count_ = 0;
    out_read_ = (std::size_t)B_;  // nothing ready yet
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

bool Engine::try_load_ir(const float* h, int len) {
    if (!running_) return false;
    return sw_.try_load(h, len);
}

std::string Engine::status() const {
    if (!running_) return "stopped";
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s | %u Hz | block %d (%.1f ms) | %s",
                  cfg_.use_file ? "file input" : "interface input", dev_.sampleRate, B_,
                  1000.0 * B_ / dev_.sampleRate,
                  dev_.playback.shareMode == ma_share_mode_exclusive ? "exclusive"
                                                                              : "shared");
    return buf;
}

void Engine::callback(ma_device* d, void* out, const void* in, ma_uint32 frames) {
    static_cast<Engine*>(d->pUserData)->process((float*)out, (const float*)in, frames);
}

// Per frame: collect input into a block; when a block is full, convolve it
// and start emitting it. Latency is B - 1 samples whatever the callback size.
void Engine::process(float* out, const float* in, ma_uint32 frames) {
    const float ig = in_gain.load(std::memory_order_relaxed);
    const float wg = wet.load(std::memory_order_relaxed);
    const float dg = dry.load(std::memory_order_relaxed);
    const float og = out_gain.load(std::memory_order_relaxed);
    const bool byp = bypass.load(std::memory_order_relaxed);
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
    float spk = 0.0f;

    for (ma_uint32 f = 0; f < frames; ++f) {
        if (side_cap || side_file) {
            const float sx = side_file ? (f < dec_buf_.size() ? file[f] : 0.0f)
                                       : in[(std::size_t)f * cap_channels_ + cfg_.side_channel];
            spk = std::fmax(spk, std::fabs(sx));
            live_.push1(sx);
        }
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
        ipk = std::fmax(ipk, std::fabs(x));
        blk_in_[in_count_] = x;
        dry_fifo_[in_count_] = x;
        if (++in_count_ == (std::size_t)B_) {
            sw_.process(blk_in_.data(), blk_out_.data());
            for (int i = 0; i < B_; ++i) {
                const float y = byp ? dry_fifo_[i] : (wg * blk_out_[i] + dg * dry_fifo_[i]);
                out_fifo_[i] = og * y;
            }
            in_count_ = 0;
            out_read_ = 0;
        }
        float y = 0.0f;
        if (out_read_ < (std::size_t)B_) y = out_fifo_[out_read_++];
        if (y > 1.0f) y = 1.0f;
        if (y < -1.0f) y = -1.0f;
        opk = std::fmax(opk, std::fabs(y));
        for (int c = 0; c < play_channels_; ++c) out[(std::size_t)f * play_channels_ + c] = y;
    }
    // Meters: decay toward the new peak.
    in_peak.store(std::fmax(ipk, in_peak.load(std::memory_order_relaxed) * 0.9f),
                  std::memory_order_relaxed);
    out_peak.store(std::fmax(opk, out_peak.load(std::memory_order_relaxed) * 0.9f),
                   std::memory_order_relaxed);
    side_peak.store(std::fmax(spk, side_peak.load(std::memory_order_relaxed) * 0.9f),
                    std::memory_order_relaxed);
}
