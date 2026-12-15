// kc_plugin.h - the VST3 effect: processor and controller in one object
// (SingleComponentEffect), so the editor, the painter and the convolver
// share state directly.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../core/zl_convolver.h"
#include "../core/live_ir.h"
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
    uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE { return 0; }  // zero-latency convolver
    // Tail: the response loaded (a canvas response or a live snapshot).
    uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE { return (uint32)ir_len_.load(); }
    tresult PLUGIN_API setState(IBStream* state) SMTG_OVERRIDE;
    tresult PLUGIN_API getState(IBStream* state) SMTG_OVERRIDE;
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
    float sample_rate() const { return fs_.load(); }
    float meter_in() const { return in_peak_.load(); }
    float meter_out() const { return out_peak_.load(); }
    float meter_side() const { return side_peak_.load(); }
    kcui::LiveRunner& live_runner() { return *runner_; }
    // The editor holds this while it updates and draws the painter; the
    // control thread and get/setState take it too.
    std::recursive_mutex& ui_mutex() { return ui_mu_; }
    void set_editor_open(bool open) { editor_open_ = open; }
    // Parameter edit from the editor (informs the host for automation).
    void edit_param(ParamID id, double plain, int phase);  // phase: 0 begin, 1 perform, 2 end
    double param_plain(ParamID id);

    // Convolver block: CPU cost only (ZlConvolver adds no latency).
    static constexpr int kBlock = 64;
    static constexpr int kChunk = 256;
    // Largest FFT stage of the convolver. 512 (stages 512 and up stay at
    // 512) keeps a response change to ~40 ms (4096: ~250 ms), at more CPU
    // for very long responses (about 4% of a core at 5.5 s, 7% at 11 s).
    static constexpr int kMaxStage = 512;

private:
    bool sink(const float* h, int n);
    void live_tick(kcui::LiveRunner& r);
    void control_loop();
    void push_midi(ProcessData& data);
    void apply_param(ParamID id, double normalized);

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
    kc::ZlConvolver sw_;
    kc::LiveIr live_;
    std::vector<float> xbuf_, ybuf_, dry_l_, dry_r_;

    std::atomic<float> wet_{1.0f}, dry_{0.0f}, out_{0.7f};
    std::atomic<bool> bypass_{false};
    std::atomic<float> in_peak_{0.0f}, out_peak_{0.0f}, side_peak_{0.0f};
};

}  // namespace kcvst
