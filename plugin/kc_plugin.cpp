#include "kc_plugin.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "kc_editor.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/vstparameters.h"

namespace kcvst {

static double to_plain(ParamID id, double n) {
    switch (id) {
        case kWet: return n * 2.0;
        case kDry: return n;
        case kOut: return n * 2.0;
        default: return n >= 0.5 ? 1.0 : 0.0;
    }
}
static double to_norm(ParamID id, double p) {
    switch (id) {
        case kWet: return p / 2.0;
        case kDry: return p;
        case kOut: return p / 2.0;
        default: return p >= 0.5 ? 1.0 : 0.0;
    }
}

KspacePlugin::KspacePlugin() {}
KspacePlugin::~KspacePlugin() {}

tresult PLUGIN_API KspacePlugin::initialize(FUnknown* context) {
    tresult r = SingleComponentEffect::initialize(context);
    if (r != kResultOk) return r;
    addAudioInput(STR16("Input"), SpeakerArr::kStereo);
    // Second sound for live mode: an auxiliary (sidechain) bus, off by default.
    addAudioInput(STR16("Sidechain"), SpeakerArr::kStereo, kAux, 0);
    addAudioOutput(STR16("Output"), SpeakerArr::kStereo);

    parameters.addParameter(new RangeParameter(STR16("Wet"), kWet, STR16(""), 0.0, 2.0, 1.0));
    parameters.addParameter(new RangeParameter(STR16("Dry"), kDry, STR16(""), 0.0, 1.0, 0.0));
    parameters.addParameter(new RangeParameter(STR16("Output"), kOut, STR16(""), 0.0, 2.0, 0.7));
    parameters.addParameter(STR16("Bypass"), nullptr, 1, 0,
                            ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, kBypass);

    painter_ = std::make_unique<kcui::Painter>([this](const float* h, int n) { return sink(h, n); });
    runner_ = std::make_unique<kcui::LiveRunner>([this](kcui::LiveRunner& r) { live_tick(r); },
                                                 [this] { painter_->worker().resend(); });
    painter_->set_live(runner_.get(), {"Sidechain bus", "Right input (main uses left)"},
                       [this] { return side_peak_.load(); });
    painter_->post_now(fs_.load());
    return kResultOk;
}

tresult PLUGIN_API KspacePlugin::terminate() {
    {
        std::lock_guard<std::mutex> l(dsp_mu_);
        active_ = false;
    }
    painter_->set_live(nullptr, {}, nullptr);
    runner_.reset();   // joins the live thread
    painter_.reset();  // joins the worker thread
    return SingleComponentEffect::terminate();
}

// Called on the worker thread with a new impulse response.
bool KspacePlugin::sink(const float* h, int n) {
    std::lock_guard<std::mutex> l(dsp_mu_);
    if (!active_) return true;  // kept by the worker; loaded on activation
    if (runner_ && runner_->enabled()) return true;  // live mode: resent when it ends
    kcui::LiveRunner::canvas_fade(sw_, fs_.load(), kBlock);
    if (!sw_.try_load(h, n)) return false;
    ir_len_ = n;
    return true;
}

// Live thread, every few ms while live mode is on.
void KspacePlugin::live_tick(kcui::LiveRunner& r) {
    std::lock_guard<std::mutex> l(dsp_mu_);
    if (!active_) return;
    const int res = r.step(live_, sw_, fs_.load(), kBlock);
    if (res == kc::LiveIr::kLoaded || res == kc::LiveIr::kSilentMuted) ir_len_ = live_.last_len();
}

tresult PLUGIN_API KspacePlugin::setupProcessing(ProcessSetup& setup) {
    fs_ = (float)setup.sampleRate;
    return SingleComponentEffect::setupProcessing(setup);
}

tresult PLUGIN_API KspacePlugin::setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                                    SpeakerArrangement* outputs, int32 numOuts) {
    // Mono or stereo, same layout in and out; sidechain mono or stereo.
    auto ms = [](SpeakerArrangement a) { return a == SpeakerArr::kMono || a == SpeakerArr::kStereo; };
    if ((numIns == 1 || numIns == 2) && numOuts == 1 && inputs[0] == outputs[0] && ms(inputs[0]) &&
        (numIns == 1 || ms(inputs[1])))
        return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    return kResultFalse;
}

tresult PLUGIN_API KspacePlugin::canProcessSampleSize(int32 size) {
    return size == kSample32 ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API KspacePlugin::setActive(TBool state) {
    bool need_rebuild = false;
    {
        std::lock_guard<std::mutex> l(dsp_mu_);
        if (state) {
            const int maxIr = 1 << 19;
            const int maxP = (maxIr + kBlock - 1) / kBlock;
            const std::size_t K = kBlock + 1;
            const int maxWin = (int)std::ceil(kcui::kLiveMaxWindowS * fs_.load());
            mem_.assign((std::size_t)maxP * K * 4 * 6 + (std::size_t)maxWin * 4 * 5 + (1 << 20), 0);
            arena_.reset(mem_.data(), mem_.size());
            const int fade = kcui::canvas_fade_blocks(fs_.load(), kBlock);
            sw_.init(arena_, kBlock, maxP, fade);
            live_.init(arena_, maxWin);
            const std::vector<float> ir = painter_->worker().last_ir();
            if (!ir.empty() && painter_->worker().last_fs() == (int)fs_.load()) {
                sw_.try_load(ir.data(), (int)ir.size());
                std::vector<float> z(kBlock, 0.0f), o(kBlock);
                while (sw_.busy()) sw_.process(z.data(), o.data());
                sw_.reset_state();
                ir_len_ = (int)ir.size();
            } else {
                need_rebuild = true;
            }
            blk_in_.assign(kBlock, 0.0f);
            blk_out_.assign(kBlock, 0.0f);
            out_l_.assign(kBlock, 0.0f);
            out_r_.assign(kBlock, 0.0f);
            dry_l_.assign(kBlock, 0.0f);
            dry_r_.assign(kBlock, 0.0f);
            in_count_ = 0;
            out_read_ = kBlock;
            active_ = true;
        } else {
            active_ = false;
        }
    }
    if (need_rebuild) painter_->post_now(fs_.load());
    return SingleComponentEffect::setActive(state);
}

void KspacePlugin::apply_param(ParamID id, double n) {
    const double p = to_plain(id, n);
    switch (id) {
        case kWet: wet_ = (float)p; break;
        case kDry: dry_ = (float)p; break;
        case kOut: out_ = (float)p; break;
        case kBypass: bypass_ = p >= 0.5; break;
        default: break;
    }
}

tresult PLUGIN_API KspacePlugin::process(ProcessData& data) {
    if (data.inputParameterChanges) {
        const int32 n = data.inputParameterChanges->getParameterCount();
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
            if (!q || q->getPointCount() <= 0) continue;
            int32 off;
            ParamValue v;
            if (q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) apply_param(q->getParameterId(), v);
        }
    }
    // Host tempo for tempo-synced cell spacing (an atomic store; the worker
    // thread rebuilds the response when it changes).
    if (data.processContext && (data.processContext->state & ProcessContext::kTempoValid))
        painter_->worker().set_host_bpm((float)data.processContext->tempo);
    if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1 || !active_) return kResultOk;

    AudioBusBuffers& ib = data.inputs[0];
    AudioBusBuffers& ob = data.outputs[0];
    const int nin = ib.numChannels, nout = ob.numChannels;
    float** in = ib.channelBuffers32;
    // Live mode: the second sound comes from the sidechain bus (average of
    // its channels) or from the right input channel (the main sound is then
    // the left channel alone).
    const bool live = runner_->enabled();
    const int src = runner_->source();
    const bool right_side = live && src == 1 && nin > 1;
    int nside = 0;
    float** side = nullptr;
    if (live && src == 0 && data.numInputs > 1 && data.inputs[1].channelBuffers32) {
        nside = data.inputs[1].numChannels;
        side = data.inputs[1].channelBuffers32;
    }
    float spk = 0.0f;
    float** out = ob.channelBuffers32;
    const float wg = wet_.load(), dg = dry_.load(), og = out_.load();
    const bool byp = bypass_.load();
    float ipk = 0.0f, opk = 0.0f;

    for (int32 f = 0; f < data.numSamples; ++f) {
        const float l = nin > 0 ? in[0][f] : 0.0f;
        float r = nin > 1 ? in[1][f] : l;
        if (live) {
            float sx = 0.0f;
            if (right_side) {
                sx = r;
                r = l;
            } else if (nside > 0) {
                for (int c = 0; c < nside; ++c) sx += side[c][f];
                sx /= (float)nside;
            }
            spk = std::max(spk, std::fabs(sx));
            live_.push1(sx);
        }
        const float x = 0.5f * (l + r);
        ipk = std::max(ipk, std::fabs(x));
        blk_in_[in_count_] = x;
        dry_l_[in_count_] = l;
        dry_r_[in_count_] = r;
        if (++in_count_ == kBlock) {
            sw_.process(blk_in_.data(), blk_out_.data());
            for (int i = 0; i < kBlock; ++i) {
                out_l_[i] = og * (byp ? dry_l_[i] : wg * blk_out_[i] + dg * dry_l_[i]);
                out_r_[i] = og * (byp ? dry_r_[i] : wg * blk_out_[i] + dg * dry_r_[i]);
            }
            in_count_ = 0;
            out_read_ = 0;
        }
        float yl = 0.0f, yr = 0.0f;
        if (out_read_ < kBlock) {
            yl = out_l_[out_read_];
            yr = out_r_[out_read_];
            ++out_read_;
        }
        opk = std::max(opk, std::max(std::fabs(yl), std::fabs(yr)));
        if (nout > 0) out[0][f] = yl;
        if (nout > 1) out[1][f] = yr;
    }
    ob.silenceFlags = 0;
    in_peak_ = std::max(ipk, in_peak_.load() * 0.9f);
    out_peak_ = std::max(opk, out_peak_.load() * 0.9f);
    side_peak_ = std::max(spk, side_peak_.load() * 0.9f);
    return kResultOk;
}

// State: "KCVP", u32 version, 4 doubles (plain params), u32 n, n bytes painter blob.
tresult PLUGIN_API KspacePlugin::getState(IBStream* s) {
    if (!s) return kResultFalse;
    std::vector<std::uint8_t> blob;
    painter_->serialize(blob);
    const std::uint32_t magic = 0x5056434B, ver = 1, n = (std::uint32_t)blob.size();
    const double p[4] = {wet_.load(), dry_.load(), out_.load(), bypass_.load() ? 1.0 : 0.0};
    int32 w = 0;
    s->write((void*)&magic, 4, &w);
    s->write((void*)&ver, 4, &w);
    s->write((void*)p, sizeof p, &w);
    s->write((void*)&n, 4, &w);
    s->write(blob.data(), (int32)n, &w);
    return kResultOk;
}

tresult PLUGIN_API KspacePlugin::setState(IBStream* s) {
    if (!s) return kResultFalse;
    std::uint32_t magic = 0, ver = 0, n = 0;
    double p[4];
    int32 r = 0;
    if (s->read(&magic, 4, &r) != kResultOk || r != 4 || magic != 0x5056434B) return kResultFalse;
    if (s->read(&ver, 4, &r) != kResultOk || ver != 1) return kResultFalse;
    if (s->read(p, sizeof p, &r) != kResultOk || r != (int32)sizeof p) return kResultFalse;
    if (s->read(&n, 4, &r) != kResultOk || n > (64u << 20)) return kResultFalse;
    std::vector<std::uint8_t> blob(n);
    if (n && (s->read(blob.data(), (int32)n, &r) != kResultOk || r != (int32)n)) return kResultFalse;
    const ParamID ids[4] = {kWet, kDry, kOut, kBypass};
    for (int i = 0; i < 4; ++i) {
        const double norm = to_norm(ids[i], p[i]);
        apply_param(ids[i], norm);
        EditControllerEx1::setParamNormalized(ids[i], norm);
    }
    if (painter_->deserialize(blob.data(), blob.size())) painter_->post_now(fs_.load());
    return kResultOk;
}

double KspacePlugin::param_plain(ParamID id) {
    return to_plain(id, getParamNormalized(id));
}

void KspacePlugin::edit_param(ParamID id, double plain, int phase) {
    if (phase == 0) {
        beginEdit(id);
        return;
    }
    if (phase == 2) {
        endEdit(id);
        return;
    }
    const double norm = to_norm(id, plain);
    EditControllerEx1::setParamNormalized(id, norm);
    performEdit(id, norm);
    apply_param(id, norm);
}

IPlugView* PLUGIN_API KspacePlugin::createView(FIDString name) {
    if (name && std::strcmp(name, ViewType::kEditor) == 0) return new KspaceEditor(this);
    return nullptr;
}

}  // namespace kcvst
