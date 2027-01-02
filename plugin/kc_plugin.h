// kc_plugin.h - the VST3 effect: processor and controller in one object
// (SingleComponentEffect), so the editor, the painter and the convolver
// share state directly.
#pragma once
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../core/fx.h"
#include "../core/levels.h"
#include "../core/stereo_rack.h"
#include "../core/key_synth.h"
#include "../core/test_sound.h"
#include "../core/instant_live.h"
#include "../core/zl_dual.h"
#include "../core/live_ir.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/painter.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

namespace kcvst {

using namespace Steinberg;
using namespace Steinberg::Vst;

enum ParamIds : ParamID {
    kWet = 0,
    kDry = 1,
    kOut = 2,
    kBypass = 3,
    // The pedalboard: kc::kAuto... numbers (macros, scene, width, feedback and
    // on / mix / ten knobs for each of the eight places on the board).
    kRackBase = 100,
    kRackEnd = kRackBase + kc::kAutoCount,
    // Hidden parameters that receive MIDI CCs, aftertouch and pitch bend
    // through IMidiMapping (VST3 has no CC events): kMidiBase + 0..127 for
    // CCs, + 128 aftertouch, + 129 pitch bend.
    kMidiBase = 1000,
    kMidiEnd = kMidiBase + 130
};

// {Processor+controller class id}
static const FUID kPluginUID(0x6B437376, 0x2D4B5370, 0x61636531, 0x0000C0DE);

class KspacePlugin : public SingleComponentEffect, public IMidiMapping {
public:
    KspacePlugin();
    ~KspacePlugin() override;
    static FUnknown* create(void*) { return (IAudioProcessor*)new KspacePlugin(); }

    tresult PLUGIN_API initialize(FUnknown* context) SMTG_OVERRIDE;
    tresult PLUGIN_API terminate() SMTG_OVERRIDE;
    tresult PLUGIN_API setActive(TBool state) SMTG_OVERRIDE;
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) SMTG_OVERRIDE;
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                          SpeakerArrangement* outputs, int32 numOuts) SMTG_OVERRIDE;
    tresult PLUGIN_API canProcessSampleSize(int32 size) SMTG_OVERRIDE;
    tresult PLUGIN_API process(ProcessData& data) SMTG_OVERRIDE;
    // The convolver adds none; spectral stages in the effects rack do.
    uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return (uint32)reported_lat_.load(); }
    // Tail: the response loaded (a canvas response or a live snapshot).
    uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return (uint32)ir_len_.load(); }
    tresult PLUGIN_API setState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API getState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) SMTG_OVERRIDE;
    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, String128 string) SMTG_OVERRIDE;
    IPlugView* PLUGIN_API createView(FIDString name) SMTG_OVERRIDE;

    // IMidiMapping: CCs, aftertouch and pitch bend on any channel of the
    // MIDI input go to the hidden kMidiBase parameters.
    tresult PLUGIN_API getMidiControllerAssignment(int32 busIndex, int16 channel, CtrlNumber midiControllerNumber,
                                                   ParamID& id) SMTG_OVERRIDE;

    OBJ_METHODS(KspacePlugin, SingleComponentEffect)
    DEFINE_INTERFACES
        DEF_INTERFACE(IMidiMapping)
    END_DEFINE_INTERFACES(SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

    // Editor access.
    kcui::Painter& painter() { return *painter_; }
    bool rack_fast_frames() const { return rack_.fast_frames(); }
    float sample_rate() const { return fs_.load(); }
    kc::TestSound& test_sound() { return test_; }
    kc::KeySynth& key_synth() { return keys_; }
    float meter_in() const { return in_peak_.load(); }
    float meter_out() const { return out_peak_.load(); }
    float meter_side() const { return side_peak_.load(); }
    kcui::LiveRunner& live_runner() { return *runner_; }
    // The editor holds this while it updates and draws the painter; the
    // control thread and get/setState take it too.
    std::recursive_mutex& ui_mutex() { return ui_mu_; }
    void set_editor_open(bool open) {
        editor_open_ = open;
        if (!open) test_.play(kc::TestSound::kOff);
    }
    // Parameter edit from the editor (informs the host for automation).
    void edit_param(ParamID id, double plain, int phase);  // phase: 0 begin, 1 perform, 2 end
    double param_plain(ParamID id);

    // Convolver block: no latency either way (ZlConvolver); 32 spreads the
    // work evenly over small host buffers and makes instant live mode
    // follow within ~1 ms, at more CPU than 64.
    static constexpr int kBlock = 32;
    static constexpr int kChunk = 256;
    // Responses up to this long use the fast layout (a change is fully in
    // within ~40 ms), longer ones the cheap layout (see core/zl_dual.h).
    static constexpr float kSplitSeconds = 2.5f;

private:
    bool sink(const float* h, int n);
    // Right side on or off as the settings ask (UI or control thread, dsp_mu_ held).
    void manage_stereo();
    // Pedalboard knobs between host and model (painter lock held).
    void rack_from_host();
    void rack_to_host(bool ui_thread);
    void forget_rack_values();
    void live_tick(kcui::LiveRunner& r);
    void control_loop();
    void push_midi(ProcessData& data);
    void apply_param(ParamID id, double normalized);
    // Audio thread: the board's knobs for samples from..to-1. right: that side
    // runs now (otherwise another thread may be preparing it).
    void automate(ProcessData& data, int from, int to, bool right);
    kc::IrTarget* right_target() { return right_.on() ? &right_.conv : nullptr; }
    // The rack's writer side: settings and frames from the painter.
    void feed_rack(bool ui_thread);
    // Response path inside the rack (Response stage): convolver plus the
    // instant live crossfade. off: position in the chunk.
    static void rack_main(void* ctx, const float* in, float* out, int n, int off);

    std::unique_ptr<kcui::Painter> painter_;
    std::unique_ptr<kcui::LiveRunner> runner_;
    std::mutex dsp_mu_;
    std::recursive_mutex ui_mu_;
    std::atomic<bool> editor_open_{false}, quit_ctl_{false};
    std::thread ctl_;
    int prev_transport_ = 0;  // audio thread: last ProcessContext play/record bits
    std::atomic<bool> active_{false};
    std::atomic<float> fs_{48000.0f};
    std::atomic<int> ir_len_{0};

    // Real-time state (allocated in setActive).
    std::vector<unsigned char> mem_;
    kc::Arena arena_;
    kc::ZlDual sw_;
    kc::LiveIr live_;
    kc::InstantLive instant_;
    std::vector<float> xbuf_, ybuf_, ibuf_, sbuf_, dry_l_, dry_r_;
    // Instant live mode (audio thread): crossfade between the normal path
    // (sw_) and instant_ when the mode changes, 0 = normal, 1 = instant.
    float mode_g_ = 0.0f;
    bool inst_running_ = false;
    // Whoever polls the LiveIr holds this (the live thread in normal mode,
    // the audio thread in instant mode; the audio thread never waits).
    std::atomic<bool> live_lock_{false};
    // Instant mode: the audio thread copies the response here for the UI
    // (0 free, 1 full); the live thread passes it on.
    std::vector<float> disp_;
    std::atomic<int> disp_state_{0}, disp_len_{0};
    long disp_clock_ = 0;

    // Effects rack around the response.
    kc::FxRack rack_;
    kc::TestSound test_;
    kc::KeySynth keys_;
    kc::Levels lev_;
    std::vector<float> tbuf_;
    kcui::FxFeeder feeder_;
    // Stereo: the second side, and its own feeder.
    kc::StereoRight<kc::ZlDual> right_;
    kcui::FxFeeder feeder_r_;
    std::vector<float> xl_, xr_, yr_;
    std::atomic<bool> want_limit_{false};
    kc::Limiter lim_;
    float lim_keep_ = 1.0f;  // 1 = limiter out, 0 = in
    std::atomic<bool> mono_out_{false};
    std::uint32_t auto_count_ = 0;  // audio thread
    // Automation: the audio thread puts the newest value of each knob here (value,
    // then its number); the painter's thread copies it to the model.
    std::atomic<float> auto_v_[kc::kAutoCount] = {};
    std::atomic<std::uint32_t> auto_n_[kc::kAutoCount] = {};
    std::atomic<std::uint32_t> auto_last_{0}, blocks_{0};
    // Painter's thread: numbers and values already dealt with.
    std::uint32_t auto_done_[kc::kAutoCount] = {}, auto_seq_ = 0, blocks_seen_ = 0;
    int still_ = 0;  // ticks without audio
    float known_[kc::kAutoCount] = {};  // what the host has
    std::chrono::steady_clock::time_point touched_[kc::kAutoCount] = {};
    // Set by the host while no audio runs (see held_ below).
    std::atomic<float> rack_held_[kc::kAutoCount];
    bool sync_host_ = false;  // ask the host to read all values again
    int rack_max_frame_ = 0;
    std::atomic<bool> want_fast_{true};  // the model's fast_frames, for setActive()
    bool asked_fast_ = true;  // last value the host was asked to restart for (UI thread)
    std::atomic<int> reported_lat_{0};
    std::vector<float> rdl_, rdr_;  // dry delay lines (rack latency)
    int rd_w_ = 0;
    std::vector<float> self_;       // own output, for live source 2
    int self_w_ = 0;
    // Audio thread, for rack_main.
    bool run_inst_ = false, inst_now_ = false, polling_ = false;
    float mstep_ = 0.0f;
    bool side_live_ = false;

    std::atomic<float> wet_{0.7f}, dry_{1.0f}, out_{0.7f};
    std::atomic<bool> bypass_{false};
    // Values the host set (normalized) that process() has not been given yet,
    // e.g. while no audio runs; < 0: none. getState() saves these.
    std::atomic<float> held_[4] = {{-1.0f}, {-1.0f}, {-1.0f}, {-1.0f}};
    std::atomic<float> in_peak_{0.0f}, out_peak_{0.0f}, side_peak_{0.0f};
};

}  // namespace kcvst
