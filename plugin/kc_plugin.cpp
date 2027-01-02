#include "kc_plugin.h"

#include "../core/denormals.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../core/fx_scenes.h"
#include "kc_editor.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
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

KspacePlugin::KspacePlugin() {
    for (auto& h : rack_held_) h = -1.0f;
}

// Title of a pedalboard knob. The same in every project, so it cannot name the pedal.
static void rack_title(int id, char* t, size_t n) {
    static const char* const fb[5] = {"amount", "delay", "damping", "drive", "low cut"};
    if (id < kc::kAutoScene) std::snprintf(t, n, "Macro %d", id + 1);
    else if (id == kc::kAutoScene) std::snprintf(t, n, "Scene");
    else if (id == kc::kAutoWidth) std::snprintf(t, n, "Stereo width");
    else if (id == kc::kAutoFbOn) std::snprintf(t, n, "Feedback on");
    else if (id < kc::kAutoPedal) std::snprintf(t, n, "Feedback %s", fb[id - kc::kAutoFb]);
    else if (id >= kc::kAutoShape) std::snprintf(t, n, "Shape %s", kcui::shape_knob(id - kc::kAutoShape).name);
    else {
        const int i = (id - kc::kAutoPedal) / kc::kAutoPerPedal + 1, k = (id - kc::kAutoPedal) % kc::kAutoPerPedal;
        if (k == 0) std::snprintf(t, n, "Pedal %d on", i);
        else if (k == 1) std::snprintf(t, n, "Pedal %d mix", i);
        else std::snprintf(t, n, "Pedal %d knob %d", i, k - 1);
    }
}
static bool rack_switch(int id) {
    return id == kc::kAutoFbOn || (id >= kc::kAutoPedal && id < kc::kAutoShape && (id - kc::kAutoPedal) % kc::kAutoPerPedal == 0);
}
KspacePlugin::~KspacePlugin() {}

tresult PLUGIN_API KspacePlugin::initialize(FUnknown* context) {
    tresult r = SingleComponentEffect::initialize(context);
    if (r != kResultOk) return r;
    addAudioInput(STR16("Input"), SpeakerArr::kStereo);
    // Second sound for live mode: an auxiliary (sidechain) bus, off by default.
    addAudioInput(STR16("Sidechain"), SpeakerArr::kStereo, kAux, 0);
    // MIDI input (MIDI control: any instrument, see midi_map.h).
    addEventInput(STR16("MIDI in"), 16);
    addAudioOutput(STR16("Output"), SpeakerArr::kStereo);

    parameters.addParameter(new RangeParameter(STR16("Wet"), kWet, STR16(""), 0.0, 2.0, 0.7));
    parameters.addParameter(new RangeParameter(STR16("Dry"), kDry, STR16(""), 0.0, 1.0, 1.0));
    parameters.addParameter(new RangeParameter(STR16("Output"), kOut, STR16(""), 0.0, 2.0, 0.7));
    parameters.addParameter(STR16("Bypass"), nullptr, 1, 0,
                            ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, kBypass);

    painter_ = std::make_unique<kcui::Painter>([this](const float* h, int n) { return sink(h, n); });
    kcui::fx_new_instance(painter_->model().fx);
    for (int i = 0; i < kc::kAutoCount; ++i) {
        char name[32];
        rack_title(i, name, sizeof name);
        String128 n16;
        Steinberg::UString(n16, 128).fromAscii(name);
        known_[i] = kc::fx_auto_get(painter_->model().fx.s, i);
        parameters.addParameter(n16, nullptr, rack_switch(i) ? 1 : 0, known_[i], ParameterInfo::kCanAutomate,
                                (ParamID)(kRackBase + i));
    }
    // Last: nobody looks for these in the host's list.
    for (int i = 0; i < kMidiEnd - kMidiBase; ++i) {
        char name[32];
        if (i < 128) std::snprintf(name, sizeof name, "MIDI CC %d", i);
        else std::snprintf(name, sizeof name, i == 128 ? "MIDI aftertouch" : "MIDI pitch bend");
        String128 n16;
        Steinberg::UString(n16, 128).fromAscii(name);
        parameters.addParameter(n16, nullptr, 0, i == 129 ? 0.5 : 0.0,
                                ParameterInfo::kCanAutomate | ParameterInfo::kIsHidden, (ParamID)(kMidiBase + i));
    }
    runner_ = std::make_unique<kcui::LiveRunner>([this](kcui::LiveRunner& r) { live_tick(r); },
                                                 [this] { painter_->worker().resend(); });
    painter_->set_live(runner_.get(),
                       {"Sidechain bus", "Right input (main uses left)", "Own output (self-convolution)"},
                       [this] { return side_peak_.load(); });
    painter_->set_instant_block(kBlock);  // offer instant live mode
    // MIDI control sets wet / dry: as host edits while the editor is open
    // (UI thread), quietly while it is closed (control thread).
    painter_->set_mix_handler([this](int which, float v) {
        const ParamID id = which == 0 ? kWet : kDry;
        if (editor_open_) {
            edit_param(id, v, 0);
            edit_param(id, v, 1);
            edit_param(id, v, 2);
        } else {
            const double norm = to_norm(id, v);
            apply_param(id, norm);
            EditControllerEx1::setParamNormalized(id, norm);
        }
    });
    painter_->set_rack(&rack_, [this](bool ui) { feed_rack(ui); });
    {
        kcui::Painter::HomeHost h;
        h.get_levels = [this](float& d, float& w) {
            d = dry_.load();
            w = wet_.load();
        };
        h.set_levels = [this](float d, float w) {  // two host parameters, one gesture
            for (int phase = 0; phase < 3; ++phase) {
                edit_param(kDry, d, phase);
                edit_param(kWet, w, phase);
            }
        };
        h.get_test = [this] { return test_.playing(); };
        h.set_test = [this](int k) { test_.play(k); };
        h.keyboard.plugin = true;
        h.synth = [this] { return &keys_; };
        painter_->set_home(std::move(h));
    }
    painter_->post_now(fs_.load());
    quit_ctl_ = false;
    ctl_ = std::thread([this] { control_loop(); });
    return kResultOk;
}

tresult PLUGIN_API KspacePlugin::terminate() {
    {
        std::lock_guard<std::mutex> l(dsp_mu_);
        active_ = false;
    }
    quit_ctl_ = true;
    if (ctl_.joinable()) ctl_.join();
    painter_->set_live(nullptr, {}, nullptr);
    painter_->set_rack(nullptr, nullptr);
    runner_.reset();   // joins the live thread
    painter_.reset();  // joins the worker thread
    return SingleComponentEffect::terminate();
}

// Called on the worker thread with a new impulse response.
bool KspacePlugin::sink(const float* h, int n) {
    std::lock_guard<std::mutex> l(dsp_mu_);
    if (!active_) return true;  // kept by the worker; loaded on activation
    if (runner_ && runner_->enabled()) return true;  // live mode: resent when it ends
    kc::PairTarget both(sw_, right_target(), painter_->worker().right_ir());
    kcui::LiveRunner::canvas_fade(both, fs_.load(), kBlock, painter_->worker().fade_ms());
    if (!both.try_load(h, n)) return false;
    ir_len_ = n;
    return true;
}

// While the editor is closed, MIDI is applied here (the editor's
// timer does it while it is open).
void KspacePlugin::control_loop() {
    while (!quit_ctl_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (editor_open_) continue;
        std::lock_guard<std::recursive_mutex> l(ui_mu_);
        painter_->service(fs_.load());
    }
}

// Painter lock held (editor frame or control thread).
void KspacePlugin::feed_rack(bool ui_thread) {
    bool restart = false;
    rack_from_host();
    rack_to_host(ui_thread);
    want_fast_ = painter_->model().fx.fast_frames;
    {
        std::lock_guard<std::mutex> l(dsp_mu_);
        if (!active_) return;
        const kcui::CanvasModel& m = painter_->model();
        manage_stereo();
        const float bpm = kcui::effective_bpm(m.prm, painter_->worker().host_bpm());
        feeder_.feed(m.fx, bpm, rack_, fs_.load(), rack_max_frame_, auto_seq_);
        if (right_.on()) feeder_r_.feed(m.fx, bpm, right_.rack, fs_.load(), rack_max_frame_, auto_seq_);
        want_limit_ = m.fx.limiter;
        // A changed frame setting needs a new rack, which setActive() makes.
        // The host is asked once per change, from the UI thread.
        if (ui_thread) {
            const bool fast = m.fx.fast_frames;
            restart = fast != rack_.fast_frames() && fast != asked_fast_;
            asked_fast_ = fast;
        }
    }
    if (restart && componentHandler) componentHandler->restartComponent(kLatencyChanged);
    // Hosts want latency changes from the UI thread.
    const int lat = rack_.latency();
    if (ui_thread && lat != reported_lat_.load()) {
        reported_lat_ = lat;
        if (componentHandler) componentHandler->restartComponent(kLatencyChanged);
    }
}

void KspacePlugin::manage_stereo() {
    const kcui::CanvasModel& m = painter_->model();
    // Instant live mode takes its snapshots inside the left side's audio: mono.
    const bool want = m.fx.stereo && !mono_out_.load() && !(runner_ && runner_->enabled() && runner_->instant());
    if (!want) {
        if (right_.on()) right_.stop();
        return;
    }
    if (right_.on() || !right_.idle()) return;
    int ir_fs = 0;
    std::vector<float> ir;
    if (runner_ && runner_->enabled()) ir = runner_->snapshot(&ir_fs);
    if (ir.empty()) {
        ir = painter_->worker().last_ir(true);
        ir_fs = painter_->worker().last_fs();
    }
    if (ir_fs != (int)fs_.load()) ir.clear();
    feeder_r_.invalidate();
    const float bpm = kcui::effective_bpm(m.prm, painter_->worker().host_bpm());
    right_.prepare(ir.data(), (int)ir.size(), !active_, [&] {
        return feeder_r_.feed(m.fx, bpm, right_.rack, fs_.load(), rack_max_frame_, auto_seq_);
    });
}

// The host's values (automation and its own knobs) into the model.
void KspacePlugin::rack_from_host() {
    kc::FxSettings& s = painter_->model().fx.s;
    const auto now = std::chrono::steady_clock::now();
    // A knob the user holds in the window ignores the host's echo of it.
    auto held_by_user = [&](int id) { return now - touched_[id] < std::chrono::milliseconds(250); };
    auto set = [&](int id, float v) {
        if (held_by_user(id)) return;  // known_ stays too, or rack_to_host() would answer the echo
        known_[id] = v;
        kc::fx_auto_set(s, id, v);
    };
    const std::uint32_t last = auto_last_.load(std::memory_order_acquire);
    // In the order they came: the scene knob moves the others.
    int ids[kc::kAutoCount], n = 0;
    for (int id = 0; id < kc::kAutoCount; ++id) {
        const std::uint32_t k = auto_n_[id].load(std::memory_order_acquire);
        if (k == auto_done_[id]) continue;
        auto_done_[id] = k;
        ids[n++] = id;
    }
    std::sort(ids, ids + n, [this](int a, int b) { return (std::int32_t)(auto_done_[a] - auto_done_[b]) < 0; });
    for (int k = 0; k < n; ++k) set(ids[k], auto_v_[ids[k]].load(std::memory_order_relaxed));
    auto_seq_ = last;
    // Values set while no audio runs: nothing else would ever deliver them.
    const std::uint32_t b = blocks_.load(std::memory_order_relaxed);
    still_ = b == blocks_seen_ ? std::min(still_ + 1, 1000) : 0;
    blocks_seen_ = b;
    if (still_ < 20 && active_) return;
    auto held = [&](int id) {
        if (held_by_user(id)) return;
        const float v = rack_held_[id].exchange(-1.0f);
        if (v >= 0.0f) set(id, v);
    };
    held(kc::kAutoScene);
    for (int id = 0; id < kc::kAutoCount; ++id) held(id);
}

// What changed in the model (window, MIDI, scenes, presets) to the host.
void KspacePlugin::rack_to_host(bool ui_thread) {
    const kc::FxSettings& s = painter_->model().fx.s;
    int ids[kc::kAutoCount], n = 0;
    for (int id = 0; id < kc::kAutoCount; ++id)
        if (kc::fx_auto_get(s, id) != known_[id]) ids[n++] = id;
    const bool moving = painter_->scene_moving();
    // One knob (or the few that one click changes): an edit the host can record.
    // A whole board: the host just reads all values again.
    const bool edit = ui_thread && !moving && n <= 3;
    const auto now = std::chrono::steady_clock::now();
    for (int k = 0; k < n; ++k) {
        const int id = ids[k];
        const float v = kc::fx_auto_get(s, id);
        known_[id] = v;
        rack_held_[id] = -1.0f;
        const ParamID pid = (ParamID)(kRackBase + id);
        EditControllerEx1::setParamNormalized(pid, v);
        if (edit) {
            touched_[id] = now;
            beginEdit(pid);
            performEdit(pid, v);
            endEdit(pid);
        } else {
            sync_host_ = true;
        }
    }
    if (sync_host_ && ui_thread && !moving && n == 0) {  // once it has come to rest
        sync_host_ = false;
        if (componentHandler) componentHandler->restartComponent(kParamValuesChanged);
    }
}

// The model was replaced: it holds, and what the host sent before is over.
void KspacePlugin::forget_rack_values() {
    const kc::FxSettings& s = painter_->model().fx.s;
    auto_seq_ = auto_last_.load(std::memory_order_acquire);
    for (int id = 0; id < kc::kAutoCount; ++id) {
        const std::uint32_t k = auto_n_[id].load(std::memory_order_acquire);
        if ((std::int32_t)(k - auto_seq_) <= 0) auto_done_[id] = k;  // what came since is news
        rack_held_[id] = -1.0f;
        known_[id] = kc::fx_auto_get(s, id);
        EditControllerEx1::setParamNormalized((ParamID)(kRackBase + id), known_[id]);
    }
}

// Linear between the host's points, as VST 3 defines them; one value per chunk,
// the knobs glide in between.
void KspacePlugin::automate(ProcessData& data, int from, int to) {
    IParameterChanges* pc = data.inputParameterChanges;
    if (!pc) return;
    const int32 n = pc->getParameterCount();
    for (int pass = 0; pass < 2; ++pass)  // the scene first: it moves the others
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue* q = pc->getParameterData(i);
            if (!q) continue;
            const ParamID pid = q->getParameterId();
            if (pid < kRackBase || pid >= kRackEnd) continue;
            const int id = (int)(pid - kRackBase);
            if ((id == kc::kAutoScene) != (pass == 0)) continue;
            const int32 pts = q->getPointCount();
            int32 o0 = -1, o1 = -1;
            ParamValue v0 = 0.0, v1 = 0.0;
            bool has0 = false, has1 = false;
            for (int32 k = 0; k < pts && !has1; ++k) {
                int32 o;
                ParamValue v;
                if (q->getPoint(k, o, v) != kResultTrue) continue;
                if (o < to) o0 = o, v0 = v, has0 = true;
                else o1 = o, v1 = v, has1 = true;
            }
            if (!has0 || (o0 < from && !has1)) continue;  // not yet, or already there
            double v = v0;
            if (has1 && o1 > o0) v += (v1 - v0) * (double)(to - 1 - o0) / (double)(o1 - o0);
            const float f = (float)std::clamp(v, 0.0, 1.0);
            const std::uint32_t seq = ++auto_count_;
            rack_.automate(id, f, seq);
            auto_v_[id].store(f, std::memory_order_relaxed);
            auto_n_[id].store(seq, std::memory_order_release);
            auto_last_.store(seq, std::memory_order_release);
            rack_held_[id].store(-1.0f, std::memory_order_relaxed);
        }
}

tresult PLUGIN_API KspacePlugin::getParamStringByValue(ParamID id, ParamValue value, String128 string) {
    if (id < kRackBase || id >= kRackEnd) return SingleComponentEffect::getParamStringByValue(id, value, string);
    const int a = (int)(id - kRackBase);
    char t[64];
    if (a >= kc::kAutoShape) {
        const kc::FxParamInfo& p = kcui::shape_knob(a - kc::kAutoShape);
        std::snprintf(t, sizeof t, "%.2f %s", kc::fx_to_plain(p, (float)value), p.unit);
        Steinberg::UString(string, 128).fromAscii(t);
        return kResultOk;
    }
    if (rack_switch(a)) std::snprintf(t, sizeof t, "%s", value >= 0.5 ? "On" : "Off");
    else std::snprintf(t, sizeof t, "%.0f %%", 100.0 * value);
    // A pedal's knob: its name and value on the board as it is now.
    const int k = a >= kc::kAutoPedal ? (a - kc::kAutoPedal) % kc::kAutoPerPedal - 2 : a >= kc::kAutoFb ? a - kc::kAutoFb : -1;
    std::unique_lock<std::recursive_mutex> l(ui_mu_, std::try_to_lock);
    if (l.owns_lock() && painter_ && k >= 0) {
        const kc::FxSettings& s = painter_->model().fx.s;
        const int i = a >= kc::kAutoPedal ? (a - kc::kAutoPedal) / kc::kAutoPerPedal : -1;
        const int type = i < 0 ? (int)kc::kFxFeedback : i < s.n ? s.slot[i].type : (int)kc::kFxNone;
        if (k >= kc::fx_param_count(type)) {
            std::snprintf(t, sizeof t, "-");
        } else {
            const kc::FxParamInfo& p = kc::fx_params(type)[k];
            const float v = kc::fx_to_plain(p, (float)value);
            if (p.scale == 3) std::snprintf(t, sizeof t, "%s: %s", p.name, v >= 0.5f ? "On" : "Off");
            else std::snprintf(t, sizeof t, p.scale == 2 || p.scale == 4 ? "%s: %.0f %s" : "%s: %.2f %s", p.name, v, p.unit);
        }
    }
    Steinberg::UString(string, 128).fromAscii(t);
    return kResultOk;
}

void KspacePlugin::rack_main(void* ctx, const float* in, float* out, int n, int off) {
    auto* self = static_cast<KspacePlugin*>(ctx);
    self->sw_.process(in, out, n);
    // Instant mode: the audio thread pushes the sidechain block by block
    // and takes the snapshots itself. While fading out of it, the instant
    // convolver plays on without new snapshots.
    if (self->run_inst_) {
        float* ib = self->ibuf_.data();
        self->instant_.process(self->live_, in, self->inst_now_ ? self->sbuf_.data() + off : nullptr, ib, n,
                               self->inst_now_ && self->polling_);
        for (int j = 0; j < n; ++j) {
            self->mode_g_ = self->inst_now_ ? std::min(1.0f, self->mode_g_ + self->mstep_)
                                            : std::max(0.0f, self->mode_g_ - self->mstep_);
            out[j] += self->mode_g_ * (ib[j] - out[j]);
        }
    }
}

tresult PLUGIN_API KspacePlugin::getMidiControllerAssignment(int32 busIndex, int16, CtrlNumber cc, ParamID& id) {
    if (busIndex != 0 || cc < 0 || cc >= kMidiEnd - kMidiBase) return kResultFalse;
    id = (ParamID)(kMidiBase + cc);
    return kResultTrue;
}

// Audio thread: every MIDI message into the painter's lock-free queue.
void KspacePlugin::push_midi(ProcessData& data) {
    kcui::MidiQueue& q = painter_->midi_queue();
    if (data.inputEvents) {
        const int32 n = data.inputEvents->getEventCount();
        for (int32 i = 0; i < n; ++i) {
            Event e;
            if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
            kcui::MidiMsg m;
            if (e.type == Event::kNoteOnEvent && std::lround(e.noteOn.velocity * 127.0f) < 1) {
                m.status = (std::uint8_t)(0x80 | (e.noteOn.channel & 15));  // as in MIDI: a note off
                m.d1 = (std::uint8_t)(e.noteOn.pitch & 127);
            } else if (e.type == Event::kNoteOnEvent) {
                rack_.note_on();
                m.status = (std::uint8_t)(0x90 | (e.noteOn.channel & 15));
                m.d1 = (std::uint8_t)(e.noteOn.pitch & 127);
                m.d2 = (std::uint8_t)std::clamp((int)std::lround(e.noteOn.velocity * 127.0f), 1, 127);
            } else if (e.type == Event::kNoteOffEvent) {
                m.status = (std::uint8_t)(0x80 | (e.noteOff.channel & 15));
                m.d1 = (std::uint8_t)(e.noteOff.pitch & 127);
            } else if (e.type == Event::kPolyPressureEvent) {
                m.status = (std::uint8_t)(0xA0 | (e.polyPressure.channel & 15));
                m.d1 = (std::uint8_t)(e.polyPressure.pitch & 127);
                m.d2 = (std::uint8_t)std::clamp((int)std::lround(e.polyPressure.pressure * 127.0f), 0, 127);
            } else {
                continue;
            }
            // The sidechain for this block is pushed after this, so the
            // event's sample is at the ring position now plus its offset.
            m.stamped = true;
            m.live_pos = live_.position() + (unsigned)std::max(0, (int)e.sampleOffset);
            q.push(m);
            painter_->play_midi(m, keys_, 0);
        }
    }
    if (data.inputParameterChanges) {
        const int32 n = data.inputParameterChanges->getParameterCount();
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue* pq = data.inputParameterChanges->getParameterData(i);
            if (!pq) continue;
            const ParamID id = pq->getParameterId();
            if (id < kMidiBase || id >= kMidiEnd) continue;
            const int idx = (int)(id - kMidiBase);
            const int32 pts = pq->getPointCount();
            for (int32 k = std::max(0, pts - 8); k < pts; ++k) {
                int32 off;
                ParamValue v;
                if (pq->getPoint(k, off, v) != kResultTrue) continue;
                kcui::MidiMsg m;
                if (idx < 128) {
                    m.status = 0xB0;
                    m.d1 = (std::uint8_t)idx;
                    m.d2 = (std::uint8_t)std::clamp((int)std::lround(v * 127.0), 0, 127);
                } else if (idx == 128) {
                    m.status = 0xD0;
                    m.d1 = (std::uint8_t)std::clamp((int)std::lround(v * 127.0), 0, 127);
                } else {
                    const int b = std::clamp((int)std::lround(v * 16383.0), 0, 16383);
                    m.status = 0xE0;
                    m.d1 = (std::uint8_t)(b & 127);
                    m.d2 = (std::uint8_t)(b >> 7);
                }
                q.push(m);
                painter_->play_midi(m, keys_, 0);
            }
        }
    }
    // Transport: the host's play / stop / record (an instrument's transport
    // buttons usually drive the host).
    if (data.processContext) {
        const int st = (int)(data.processContext->state & (ProcessContext::kPlaying | ProcessContext::kRecording));
        kcui::MidiMsg m;
        if ((st & ProcessContext::kPlaying) && !(prev_transport_ & ProcessContext::kPlaying)) {
            m.status = kcui::kMidiStart;
            q.push(m);
            painter_->play_midi(m, keys_, 0);
        }
        if (!(st & ProcessContext::kPlaying) && (prev_transport_ & ProcessContext::kPlaying)) {
            m.status = kcui::kMidiStop;
            q.push(m);
            painter_->play_midi(m, keys_, 0);
        }
        if ((st & ProcessContext::kRecording) && !(prev_transport_ & ProcessContext::kRecording)) {
            m.status = kcui::kMidiRecord;
            q.push(m);
            painter_->play_midi(m, keys_, 0);
        }
        prev_transport_ = st;
    }
}

// Live thread, every few ms while live mode is on.
void KspacePlugin::live_tick(kcui::LiveRunner& r) {
    std::lock_guard<std::mutex> l(dsp_mu_);
    if (!active_) return;
    if (r.instant()) {
        r.step(live_, sw_, fs_.load(), kBlock);  // publishes the settings only
        if (disp_state_.load(std::memory_order_acquire) == 1) {
            r.set_snapshot(disp_.data(), disp_len_.load(std::memory_order_relaxed), (int)fs_.load());
            disp_state_.store(0, std::memory_order_release);
        }
        return;
    }
    if (live_lock_.exchange(true, std::memory_order_acquire)) return;  // audio thread polling
    kc::PairTarget both(sw_, right_target());
    const int res = r.step(live_, both, fs_.load(), kBlock);
    live_lock_.store(false, std::memory_order_release);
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
        std::lock_guard<std::recursive_mutex> ul(ui_mu_);  // the model is read below
        std::lock_guard<std::mutex> l(dsp_mu_);
        if (state) {
            const int maxIr = 1 << 19;
            const int maxWin = (int)std::ceil(kcui::kLiveMaxWindowS * fs_.load());
            // Live snapshots (up to maxWin) always fit the fast layout.
            const int split = std::min(maxIr, std::max(maxWin, (int)std::ceil(kSplitSeconds * fs_.load())));
            kc::FxRack::Config rc;
            rc.fs = fs_.load();
            rc.block = kBlock;
            rc.fast_frames = want_fast_.load();
            rc.max_frame = rack_max_frame_ = (int)std::ceil(kcui::kFxFrameMaxS * fs_.load());
            mem_.assign(2 * kc::ZlDual::bytes_needed(kBlock, maxIr, split, kChunk) + kc::FxRack::bytes_needed(rc) +
                            kc::InstantLive::bytes_needed(kBlock, maxWin) + kc::LiveIr::bytes_needed(maxWin) +
                            kc::FxRack::bytes_needed(rc) + kc::TestSound::bytes_needed(rc.fs) +
                            kc::KeySynth::bytes_needed(rc.fs) + (1 << 20),
                        0);
            arena_.reset(mem_.data(), mem_.size());
            const int fade = kcui::canvas_fade_blocks(fs_.load(), kBlock, painter_->worker().fade_ms());
            sw_.init(arena_, kBlock, maxIr, split, fade, kChunk);
            live_.init(arena_, maxWin);
            instant_.init(arena_, kBlock, maxWin);
            rack_.init(arena_, rc, &KspacePlugin::rack_main, this);
            right_.conv.init(arena_, kBlock, maxIr, split, fade, kChunk);
            right_.init_rack(arena_, rc);
            lim_ = kc::Limiter();
            test_.init(arena_, rc.fs);
            keys_.init(arena_, rc.fs);
            tbuf_.assign(kChunk, 0.0f);
            feeder_.invalidate();
            xl_.assign(kChunk, 0.0f);
            xr_.assign(kChunk, 0.0f);
            yr_.assign(kChunk, 0.0f);
            rdl_.assign(8192, 0.0f);
            rdr_.assign(8192, 0.0f);
            rd_w_ = 0;
            self_.assign(1024, 0.0f);
            self_w_ = 0;
            inst_running_ = false;
            mode_g_ = 0.0f;
            disp_.assign((std::size_t)maxWin, 0.0f);
            disp_state_ = 0;
            const std::vector<float> ir = painter_->worker().last_ir();
            if (!ir.empty() && painter_->worker().last_fs() == (int)fs_.load()) {
                sw_.try_load(ir.data(), (int)ir.size());
                std::vector<float> z(kBlock, 0.0f), o(kBlock);
                while (sw_.busy()) sw_.process(z.data(), o.data(), kBlock);
                sw_.reset_state();
                ir_len_ = (int)ir.size();
            } else {
                need_rebuild = true;
            }
            xbuf_.assign(kChunk, 0.0f);
            ybuf_.assign(kChunk, 0.0f);
            ibuf_.assign(kChunk, 0.0f);
            sbuf_.assign(kChunk, 0.0f);
            dry_l_.assign(kChunk, 0.0f);
            dry_r_.assign(kChunk, 0.0f);
            // The board and the right side complete before the first block, so
            // that a bounce starts like live playing.
            {
                const kcui::CanvasModel& m = painter_->model();
                const float bpm = kcui::effective_bpm(m.prm, painter_->worker().host_bpm());
                run_inst_ = false;
                mono_out_ = false;  // the buses may have changed; process() knows
                right_.fill(rack_, [&] { return feeder_.feed(m.fx, bpm, rack_, rc.fs, rack_max_frame_, auto_seq_); });
                sw_.reset_state();
                want_limit_ = m.fx.limiter;
                lim_keep_ = m.fx.limiter ? 0.0f : 1.0f;
                manage_stereo();
                reported_lat_ = rack_.latency();  // hosts ask after activating
            }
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
    if (id <= kBypass) held_[id] = -1.0f;
    switch (id) {
        case kWet: wet_ = (float)p; break;
        case kDry: dry_ = (float)p; break;
        case kOut: out_ = (float)p; break;
        case kBypass: bypass_ = p >= 0.5; break;
        default: break;
    }
}

// The host moved a knob. The audio gets the value through process(), in time
// with its automation, so it is not applied here, only kept for getState().
tresult PLUGIN_API KspacePlugin::setParamNormalized(ParamID id, ParamValue value) {
    const tresult r = SingleComponentEffect::setParamNormalized(id, value);
    if (r == kResultOk && id <= kBypass) held_[id] = (float)std::clamp(value, 0.0, 1.0);
    if (r == kResultOk && id >= kRackBase && id < kRackEnd) rack_held_[id - kRackBase] = (float)std::clamp(value, 0.0, 1.0);
    return r;
}

tresult PLUGIN_API KspacePlugin::process(ProcessData& data) {
    kc::ScopedFlushDenormals ftz;  // no denormal slowdowns in reverb tails
    if (data.inputParameterChanges) {
        const int32 n = data.inputParameterChanges->getParameterCount();
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue* q = data.inputParameterChanges->getParameterData(i);
            if (!q || q->getPointCount() <= 0) continue;
            int32 off;
            ParamValue v;
            if (q->getParameterId() > kBypass) continue;  // the board: automate(); MIDI: push_midi()
            if (q->getPoint(q->getPointCount() - 1, off, v) == kResultTrue) apply_param(q->getParameterId(), v);
        }
    }
    // Host tempo for tempo-synced cell spacing (an atomic store; the worker
    // thread rebuilds the response when it changes).
    if (data.processContext && (data.processContext->state & ProcessContext::kTempoValid))
        painter_->worker().set_host_bpm((float)data.processContext->tempo);
    {
        const ProcessContext* c = data.processContext;
        const std::uint32_t need = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
        const bool song = c && (c->state & need) == need && c->tempo > 0.0;
        painter_->set_song(song ? c->projectTimeMusic : 0.0, song);
        rack_.set_song(song ? c->projectTimeMusic : 0.0, song ? (float)c->tempo : 120.0f, song);
    }
    push_midi(data);
    blocks_.fetch_add(1, std::memory_order_relaxed);
    if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1 || !active_) {
        if (active_) automate(data, 0, 1 << 30);  // values without sound (the host flushes them)
        return kResultOk;
    }

    AudioBusBuffers& ib = data.inputs[0];
    AudioBusBuffers& ob = data.outputs[0];
    const int nin = ib.numChannels, nout = ob.numChannels;
    float** in = ib.channelBuffers32;
    // The second sound (live mode, the rack's sidechain envelope and cross
    // synthesis) comes from the sidechain bus (average of its channels),
    // from the right input channel (live mode; the main sound is then the
    // left channel alone) or from the plugin's own output (live mode,
    // self-convolution: the output of a chunk ago).
    const bool live = runner_->enabled();
    const int src = runner_->source();
    const bool right_side = live && src == 1 && nin > 1;
    const bool own_side = live && src == 2;
    int nside = 0;
    float** side = nullptr;
    // Hosts may hand over an inactive sidechain bus (channel count set,
    // buffers null): only a bus whose channels all have buffers is read.
    if (!right_side && !own_side && data.numInputs > 1 && data.inputs[1].channelBuffers32) {
        const int nc = std::min<int>(data.inputs[1].numChannels, 64);
        bool ok = nc > 0;
        for (int c = 0; c < nc && ok; ++c) ok = data.inputs[1].channelBuffers32[c] != nullptr;
        if (ok) {
            nside = nc;
            side = data.inputs[1].channelBuffers32;
        }
    }
    const bool have_side = right_side || own_side || nside > 0;
    // Channels the host marks silent are read as zeros (their buffers need
    // not be cleared).
    const std::uint64_t isil = ib.silenceFlags;
    const std::uint64_t ssil = nside > 0 ? data.inputs[1].silenceFlags : 0;
    float spk = 0.0f;
    float** out = ob.channelBuffers32;
    const float wg = wet_.load(), dg = dry_.load(), og = out_.load();
    const bool byp = bypass_.load();
    const float la = kc::Levels::speed(fs_.load());
    float ipk = 0.0f, opk = 0.0f;
    bool nz_l = false, nz_r = false;
    // Instant live mode: settings from the live thread (lock-free).
    kc::LiveIrParams ilp;
    int every = 2;
    const bool inst = live && runner_->instant_params(ilp, every);
    bool polling = false;
    if (inst) {
        if (!inst_running_) {
            instant_.reset_state();
            inst_running_ = true;
        }
        instant_.configure(ilp, every);
        instant_.set_freeze(runner_->frozen());
        unsigned gpos = 0;
        bool gat = false;
        if (runner_->take_grab(gpos, gat)) {
            if (gat) instant_.grab_at(gpos);
            else instant_.grab();
        }
        polling = !live_lock_.exchange(true, std::memory_order_acquire);
    }
    mstep_ = 1.0f / std::max(1.0f, 0.01f * fs_.load());  // 10 ms between modes
    inst_now_ = inst;
    polling_ = polling;
    run_inst_ = inst || (inst_running_ && mode_g_ > 0.0f);
    const int smask = (int)self_.size() - 1, dmask = (int)rdl_.size() - 1;
    mono_out_.store(nout < 2, std::memory_order_relaxed);
    const bool two = right_.begin(nout > 1 && !run_inst_);
    const float gstep = 1.0f / (0.02f * fs_.load());
    const float lim_a = kc::Limiter::speed(fs_.load());
    const float keep_to = want_limit_.load(std::memory_order_relaxed) ? 0.0f : 1.0f;

    // In chunks: gather, run the rack (the convolver adds no latency;
    // spectral stages may), mix with the dry sound delayed to match.
    for (int32 f0 = 0; f0 < data.numSamples; f0 += kChunk) {
        const int n = std::min<int>(kChunk, data.numSamples - f0);
        automate(data, f0, f0 + n);
        for (int j = 0; j < n; ++j) {
            const int32 f = f0 + j;
            float l = nin > 0 && !(isil & 1) ? in[0][f] : 0.0f;
            if (!std::isfinite(l)) l = 0.0f;
            float r = nin > 1 ? ((isil & 2) ? 0.0f : in[1][f]) : l;
            if (!std::isfinite(r)) r = 0.0f;
            float sx = 0.0f;
            if (right_side) {
                sx = r;
                r = l;
            } else if (own_side) {
                sx = self_[(std::size_t)((self_w_ + j - kChunk) & smask)];
            } else if (nside > 0) {
                for (int c = 0; c < nside; ++c)
                    if (!(ssil >> c & 1)) sx += side[c][f];
                sx /= (float)nside;
            }
            if (!std::isfinite(sx)) sx = 0.0f;
            spk = std::max(spk, std::fabs(sx));
            sbuf_[j] = sx;
            const float x = 0.5f * (l + r);
            ipk = std::max(ipk, std::fabs(x));
            xbuf_[j] = x;
            dry_l_[j] = l;
            dry_r_[j] = r;
        }
        // The test sound (front page) plays on top of the input, wet and dry.
        std::fill(tbuf_.begin(), tbuf_.begin() + n, 0.0f);
        test_.add(tbuf_.data(), n);
        keys_.add(tbuf_.data(), n);
        for (int j = 0; j < n; ++j) {
            xbuf_[j] += tbuf_[j];
            dry_l_[j] += tbuf_[j];
            dry_r_[j] += tbuf_[j];
        }
        if (live && !inst) {  // normal live mode: the live thread polls
            const bool own = !live_lock_.exchange(true, std::memory_order_acquire);
            live_.push(sbuf_.data(), n, own);
            if (own) live_lock_.store(false, std::memory_order_release);
        }
        const float* sd = have_side ? sbuf_.data() : nullptr;
        if (two) {
            // Each side its own sound; both follow the same LFOs, envelopes and steps.
            const float g = right_.level();
            for (int j = 0; j < n; ++j) {
                xl_[j] = xbuf_[j] + g * (dry_l_[j] - xbuf_[j]);
                xr_[j] = right_.step_in(gstep) * (xbuf_[j] + g * (dry_r_[j] - xbuf_[j]));
            }
            rack_.set_side(-g);
            right_.rack.set_side(g);
            right_.rack.follow(rack_);
            rack_.process(xl_.data(), sd, ybuf_.data(), n, xbuf_.data());
            right_.rack.process(xr_.data(), sd, yr_.data(), n, xbuf_.data());
        } else {
            rack_.set_side(0.0f);
            rack_.process(xbuf_.data(), sd, ybuf_.data(), n);
        }
        const int lat = std::min(rack_.latency(), dmask);
        for (int j = 0; j < n; ++j) {
            const float wet = ybuf_[j];
            const float wet_r = two ? wet + right_.step(gstep) * (yr_[j] - wet) : wet;
            self_[(std::size_t)((self_w_ + j) & smask)] = 0.5f * (wet + wet_r);
            // Dry delayed by the rack's latency (zero unless spectral stages).
            rdl_[(std::size_t)((rd_w_ + j) & dmask)] = dry_l_[j];
            rdr_[(std::size_t)((rd_w_ + j) & dmask)] = dry_r_[j];
            const float dl = rdl_[(std::size_t)((rd_w_ + j - lat) & dmask)];
            const float dr = rdr_[(std::size_t)((rd_w_ + j - lat) & dmask)];
            lev_.step(dg, wg, og, byp ? 1.0f : 0.0f, la);
            float yl = lev_.mix(dry_l_[j], dl, wet);
            float yr = lev_.mix(dry_r_[j], dr, wet_r);
            lim_keep_ += la * (keep_to - lim_keep_);
            if (std::fabs(keep_to - lim_keep_) < 1e-4f) lim_keep_ = keep_to;
            lim_.process(yl, yr, std::max(lim_keep_, lev_.byp), lim_a);
            opk = std::max(opk, std::max(std::fabs(yl), std::fabs(yr)));
            nz_l = nz_l || yl != 0.0f;
            nz_r = nz_r || yr != 0.0f;
            if (nout > 0) out[0][f0 + j] = yl;
            if (nout > 1) out[1][f0 + j] = yr;
        }
        self_w_ = (self_w_ + n) & smask;
        rd_w_ = (rd_w_ + n) & dmask;
    }
    if (!inst && mode_g_ <= 0.0f) inst_running_ = false;
    if (inst && polling) {  // live_ is ours
        runner_->report(instant_.last_result(), live_.last_rms(), (int)instant_.loads());
        if (live_.last_len() > 0) ir_len_ = live_.last_len();
        // Now and then, a copy of the response for the UI.
        disp_clock_ += data.numSamples;
        if (disp_clock_ >= (long)(0.1f * fs_.load()) && disp_state_.load(std::memory_order_acquire) == 0) {
            const int len = std::min((int)disp_.size(), live_.last_len());
            live_.copy_last(disp_.data(), len);
            disp_len_.store(len, std::memory_order_relaxed);
            disp_state_.store(1, std::memory_order_release);
            disp_clock_ = 0;
        }
    }
    if (polling) live_lock_.store(false, std::memory_order_release);
    // Tell the host which output channels are exactly silent (input silent
    // and the reverb tail over; the convolver costs almost nothing then).
    ob.silenceFlags = (nout > 0 && !nz_l ? 1u : 0u) | (nout > 1 && !nz_r ? 2u : 0u);
    in_peak_ = std::max(ipk, in_peak_.load() * 0.9f);
    out_peak_ = std::max(opk, out_peak_.load() * 0.9f);
    side_peak_ = std::max(spk, side_peak_.load() * 0.9f);
    return kResultOk;
}

// State: "KCVP", u32 version, 4 doubles (plain params), u32 n, n bytes painter blob.
tresult PLUGIN_API KspacePlugin::getState(IBStream* s) {
    if (!s) return kResultFalse;
    std::lock_guard<std::recursive_mutex> ul(ui_mu_);
    std::vector<std::uint8_t> blob;
    // The host's newest values belong in the project, also those no audio has carried yet.
    rack_from_host();
    for (int pass = 0; pass < 2; ++pass)
        for (int id = 0; id < kc::kAutoCount; ++id) {
            if ((id == kc::kAutoScene) != (pass == 0)) continue;
            const float v = rack_held_[id].exchange(-1.0f);
            if (v < 0.0f) continue;
            known_[id] = v;
            kc::fx_auto_set(painter_->model().fx.s, id, v);
        }
    painter_->serialize(blob);
    const std::uint32_t magic = 0x5056434B, ver = 1, n = (std::uint32_t)blob.size();
    double p[4] = {wet_.load(), dry_.load(), out_.load(), bypass_.load() ? 1.0 : 0.0};
    for (int i = 0; i < 4; ++i) {  // ids 0..3 are wet, dry, out, bypass
        const float h = held_[i].load();
        if (h >= 0.0f) p[i] = to_plain((ParamID)i, h);
    }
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
    std::lock_guard<std::recursive_mutex> ul(ui_mu_);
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
    want_fast_ = painter_->model().fx.fast_frames;
    forget_rack_values();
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
