// engine.h - audio host: miniaudio device -> ZlConvolver (zero latency).
#pragma once
#include <atomic>
#include <string>
#include <vector>

#include "../core/fx.h"
#include "../core/levels.h"
#include "../core/stereo_rack.h"
#include "../core/key_synth.h"
#include "../core/test_sound.h"
#include "../core/zl_convolver.h"
#include "../core/live_ir.h"
#include "miniaudio.h"

struct DeviceEntry {
    std::string name;
    ma_device_id id;
};

class Engine {
public:
    // Convolver block: CPU cost only, the convolver adds no latency.
    static constexpr int kConvBlock = 64;
    Engine();
    ~Engine();

    bool init_context();
    void refresh_devices();
    const std::vector<DeviceEntry>& capture_devices() const { return capture_; }
    const std::vector<DeviceEntry>& playback_devices() const { return playback_; }

    struct Config {
        int capture_index = -1;   // -1 = system default
        int playback_index = -1;
        int block_size = 128;
        bool exclusive = false;
        bool fast_frames = true;  // see kc::FxRack::Config
        bool use_file = false;    // play a file instead of the capture device
        std::string file_path;
        int input_channel = -1;   // -1 = average all capture channels
        int max_ir_samples = 1 << 19;  // 10.9 s at 48 kHz
        // Live mode's second sound (also the rack's sidechain): 0 = a capture
        // channel, 1 = the audio file, 2 = the app's own output.
        bool live = false;
        int side_source = 0;
        int side_channel = 1;     // capture channel for side_source 0
        float max_live_window_s = 2.0f;
    };
    // Whether a configuration opens the capture device / the audio file.
    static bool needs_capture(const Config& c) { return !c.use_file || (c.live && c.side_source == 0); }
    static bool needs_file(const Config& c) { return c.use_file || (c.live && c.side_source == 1); }
    const Config& config() const { return cfg_; }

    // Stops any running device, reallocates, starts. Returns false and fills
    // last_error() on failure.
    bool start(const Config& c, const std::vector<float>& initial_ir);
    void stop();
    bool running() const { return running_; }
    const std::string& last_error() const { return error_; }
    std::string status() const;

    // Writer side (one thread only): returns false if a fade is in progress.
    bool try_load_ir(const float* h, int len, const float* hr = nullptr);

    int sample_rate() const { return (int)sample_rate_.load(); }
    int block_size() const { return B_; }
    // Live mode, writer side (one thread, with the same lock as try_load_ir).
    kc::ZlConvolver& switcher() { return sw_; }
    kc::LiveIr& live_ir() { return live_; }
    // Effects rack around the response (writer side: the UI thread, with
    // the same lock as try_load_ir).
    kc::FxRack& rack() { return rack_; }
    // Stereo: the right side. A new response goes to both (both_sides).
    kc::StereoRight<kc::ZlConvolver>& right() { return right_; }
    kc::PairTarget both_sides(const float* hr = nullptr) { return kc::PairTarget(sw_, right_.on() && can_stereo() ? &right_.conv : nullptr, hr); }
    bool can_stereo() const { return play_channels_ > 1; }
    std::atomic<bool> limiter{true};
    // The built-in guitar chord and drum hit, added to the input.
    kc::TestSound& test_sound() { return test_; }
    kc::KeySynth& key_synth() { return keys_; }
    int rack_max_frame() const { return rack_max_frame_; }

    std::atomic<float> wet{0.7f}, dry{1.0f}, out_gain{0.7f}, in_gain{1.0f};
    std::atomic<bool> bypass{false};
    std::atomic<float> in_peak{0.0f}, out_peak{0.0f}, side_peak{0.0f};
    std::atomic<int> xruns{0};

    // Round-trip latency measurement: clicks go to the output, and the
    // input (the selected channel, through a loopback cable or a mic) is
    // watched for them. Output is only the clicks while it runs.
    void start_measure();
    bool measuring() const { return meas_state_.load(std::memory_order_acquire) == 1; }
    std::string measure_text() const;

private:
    static void callback(ma_device* d, void* out, const void* in, ma_uint32 frames);
    void process(float* out, const float* in, ma_uint32 frames);

    ma_context ctx_{};
    bool ctx_ok_ = false;
    ma_device dev_{};
    ma_decoder dec_{};
    bool dev_ok_ = false, dec_ok_ = false, running_ = false;
    Config cfg_;
    std::string error_;
    std::vector<DeviceEntry> capture_, playback_;

    // Real-time state, allocated in start().
    std::vector<unsigned char> mem_;
    kc::Arena arena_;
    kc::ZlConvolver sw_;
    kc::LiveIr live_;
    kc::FxRack rack_;
    kc::TestSound test_;
    kc::KeySynth keys_;
    kc::Levels lev_;
    kc::StereoRight<kc::ZlConvolver> right_;
    kc::Limiter lim_;
    float lim_keep_ = 0.0f;
    std::vector<float> xr_, yr_;
    int rack_max_frame_ = 0;
    static void rack_main(void* ctx, const float* in, float* out, int n, int off);
    std::vector<float> sbuf_, ddl_, self_;  // sidechain chunk, dry delay, own output
    int dd_w_ = 0, self_w_ = 0;
    int B_ = 128;
    static constexpr int kChunk = 256;
    // Largest FFT stage of the convolver. 512 (stages 512 and up stay at
    // 512) keeps a response change to ~40 ms (4096: ~250 ms), at more CPU
    // for very long responses (about 4% of a core at 5.5 s, 7% at 11 s).
    static constexpr int kMaxStage = 512;
    std::vector<float> xbuf_, ybuf_, dec_buf_;
    int cap_channels_ = 0, play_channels_ = 2;
    std::atomic<float> sample_rate_{48000.0f};

    // Latency measurement (audio thread state, results as atomics).
    static constexpr int kMeasClicks = 8;
    bool measure_frame(float x, float& y);
    std::atomic<int> meas_state_{0};  // 0 off, 1 running, 2 done
    std::atomic<bool> meas_reset_{false};
    long meas_clock_ = 0, meas_sent_ = -1, meas_next_ = 0;
    float meas_floor_ = 0.0f;
    int meas_got_[kMeasClicks] = {};
    std::atomic<int> meas_done_{0}, meas_heard_{0}, meas_samples_{0};
    std::atomic<float> meas_ms_{0.0f};
};
