#include "front_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "presets.h"

namespace kcui {

void mix_to_levels(float mix, float& dry, float& wet) {
    mix = std::clamp(mix, 0.0f, 1.0f);
    dry = std::min(1.0f, 2.0f - 2.0f * mix);
    wet = std::min(1.0f, 2.0f * mix);
}

float levels_to_mix(float dry, float wet) {
    if (dry >= 1.0f) return std::clamp(wet * 0.5f, 0.0f, 0.5f);
    return std::clamp(1.0f - dry * 0.5f, 0.0f, 1.0f);
}

float front_length_s(const Params& p) {
    return p.decay_s <= 0.0f ? 0.0f : 6.907755279982f * p.decay_s;
}

void set_front_length(Params& p, float seconds) {
    if (seconds <= 0.0f) p.decay_s = 0.0f;
    else p.decay_s = std::max(0.05f, seconds) / 6.907755279982f;
}

float full_length_s(const Canvas& c, const Params& p, float fs, float host_bpm) {
    if (p.ir_source == 1) {
        const float pre = std::max(0.0f, p.predelay_ms) * 0.001f;
        float len = std::max(0.001f, p.file_len_s);
        if (c.clip && c.clip->fs > 0)
            len = std::min(len, std::max(0.0f, (float)c.clip->s.size() / c.clip->fs - p.file_start_s));
        return len + pre;
    }
    if (p.ir_source == 2)
        return std::min(1.15f * p.shape_at.v[kSkTime], std::min(p.max_len_s, (float)kMaxIrSamples / std::max(fs, 1.0f))) +
               std::max(0.0f, p.predelay_ms) * 0.001f;
    const IrSpan span = ir_span(p, fs, host_bpm);
    return (float)(span.kept / std::max(fs, 1.0f));
}

std::string sound_name(const CanvasModel& m) {
    if (m.prm.live_on) return "Live sidechain";
    if (m.prm.ir_source == 1) {
        if (!m.cv.clip) return "Audio file";
        std::string name = m.cv.clip->name;
        const std::size_t slash = name.find_last_of("\\/");
        if (slash != std::string::npos) name.erase(0, slash + 1);
        const std::size_t dot = name.find_last_of('.');
        if (dot != std::string::npos) name.erase(dot);
        return name.empty() ? "Audio file" : name;
    }
    if (m.prm.ir_source == 2) {
        const ShapeChoice& c = m.prm.shape;
        const float v = m.fx.s.shape[kSkMorph];
        std::string n = shape_name(v > 0.99f ? c.b : c.a);
        if (v > 0.01f && v < 0.99f && c.a != c.b) n += std::string(" + ") + shape_name(c.b);
        return n;
    }
    if (m.cv.bg_tag >= 100) {
        const int k = m.cv.bg_tag - 100;
        const auto& presets = factory_presets();
        if (k >= 0 && k < (int)presets.size()) return presets[k].name;
    }
    if (m.cv.bg_tag <= Canvas::kBgTagRandom) return "Random sound";
    if (m.cv.bg_tag == 1) return "MRI phantom";
    return "Own sound";
}

std::vector<PathWord> signal_path(const CanvasModel& m) {
    std::vector<PathWord> path;
    path.push_back({"Input", -1});
    for (int i = 0; i < m.fx.s.n && i < kc::kFxSlots; ++i) {
        const kc::FxSlot& slot = m.fx.s.slot[i];
        if (!slot.on) continue;
        std::string text;
        switch (slot.type) {
            case kc::kFxResponse: text = sound_name(m); break;
            case kc::kFxShaper: text = "Distortion"; break;
            case kc::kFxMotion: text = "Chorus"; break;
            case kc::kFxFilter: text = "Filter"; break;
            case kc::kFxEcho: text = "Echo"; break;
            case kc::kFxTalkbox: text = "Talkbox"; break;
            default: text = kc::fx_type_name(slot.type); break;
        }
        if (!text.empty()) path.push_back({text, i});
    }
    path.push_back({"Output", -1});
    return path;
}

void AbCompare::switch_to(int which, CanvasModel& m) {
    which = which == 1 ? 1 : 0;
    if (which == active_) return;
    if (!other_) {
        State* s = new State();
        s->cv = m.cv;
        s->prm = m.prm;
        s->midi = m.midi;
        s->fx = m.fx;
        other_.reset(s);
        active_ = which;
        return;
    }
    State present;
    present.cv = m.cv;
    present.prm = m.prm;
    present.midi = m.midi;
    present.fx = m.fx;
    m.cv = other_->cv;
    m.prm = other_->prm;
    m.midi = other_->midi;
    m.fx = other_->fx;
    *other_ = std::move(present);
    active_ = which;
    m.touch();
}

void AbCompare::copy_to_other(const CanvasModel& m) {
    if (!other_) other_.reset(new State());
    other_->cv = m.cv;
    other_->prm = m.prm;
    other_->midi = m.midi;
    other_->fx = m.fx;
}

bool stage_is_basic(int fx_type) {
    return fx_type == kc::kFxResponse || fx_type == kc::kFxShaper ||
           fx_type == kc::kFxMotion || fx_type == kc::kFxFilter ||
           fx_type == kc::kFxEcho;
}

}  // namespace kcui
