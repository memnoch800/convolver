// fx_scenes.cpp - snapshot storage, blending, knob mapping, and slot reordering
// for effects board scenes.
#include "fx_scenes.h"

#include <cmath>

namespace kc {
namespace {

float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

// Geometric interpolation when both values are positive; linear otherwise.
float glerp(float a, float b, float t) {
    if (a > 0.0f && b > 0.0f) {
        if (a == b) return a;
        const double la = std::log(static_cast<double>(a));
        const double lb = std::log(static_cast<double>(b));
        return static_cast<float>(std::exp(la + (lb - la) * static_cast<double>(t)));
    }
    return lerp(a, b, t);
}

void copy_slot_values(const FxSlot& src, FxSlot& dst, bool copy_mix) {
    dst.on = src.on;
    if (copy_mix) dst.mix = src.mix;
    for (int k = 0; k < kFxParams; ++k) dst.p[k] = src.p[k];
}

void blend_slot(const FxSlot& sa, const FxSlot& sb, float t, bool end_a, bool end_b, bool is_fb,
                FxSlot& dst) {
    if (end_a) {
        copy_slot_values(sa, dst, !is_fb);
        return;
    }
    if (end_b) {
        copy_slot_values(sb, dst, !is_fb);
        return;
    }

    if (is_fb) {
        dst.on = sa.on || sb.on;
    } else {
        dst.on = sa.on || sb.on;
        if (dst.on) {
            const float la = sa.on ? sa.mix : 0.0f;
            const float lb = sb.on ? sb.mix : 0.0f;
            dst.mix = lerp(la, lb, t);
        } else {
            dst.mix = lerp(sa.mix, sb.mix, t);
        }
    }

    const FxParamInfo* info = fx_params(dst.type);
    const int count = fx_param_count(dst.type);
    const bool fb_one_off = is_fb && (sa.on != sb.on);
    for (int k = 0; k < kFxParams; ++k) {
        const float pa = (fb_one_off && k == 0 && !sa.on) ? 0.0f : sa.p[k];
        const float pb = (fb_one_off && k == 0 && !sb.on) ? 0.0f : sb.p[k];
        const bool continuous = info != nullptr && k < count && (info[k].scale == 0 || info[k].scale == 1);
        dst.p[k] = continuous ? lerp(pa, pb, t) : (t < 0.5f ? pa : pb);
    }
}

void blend_mod(const FxMod& ma, const FxMod& mb, float t, bool end_a, bool end_b, FxMod& dst) {
    if (end_a) {
        dst = ma;
        return;
    }
    if (end_b) {
        dst = mb;
        return;
    }

    const bool ha = (ma.src != kModNone);
    const bool hb = (mb.src != kModNone);
    if (!ha && !hb) {
        dst = FxMod();
    } else if (ha && hb && ma.src == mb.src && ma.slot == mb.slot && ma.param == mb.param) {
        dst.src = ma.src;
        dst.slot = ma.slot;
        dst.param = ma.param;
        dst.amount = lerp(ma.amount, mb.amount, t);
        dst.offset = lerp(ma.offset, mb.offset, t);
        dst.smooth_ms = lerp(ma.smooth_ms, mb.smooth_ms, t);
    } else if (ha && !hb) {
        const float w = 1.0f - t;
        dst = ma;
        dst.amount = ma.amount * w;
        dst.offset = ma.offset * w;
    } else if (!ha && hb) {
        dst = mb;
        dst.amount = mb.amount * t;
        dst.offset = mb.offset * t;
    } else if (t < 0.5f) {
        const float w = 1.0f - 2.0f * t;
        dst = ma;
        dst.amount = ma.amount * w;
        dst.offset = ma.offset * w;
    } else {
        const float w = 2.0f * t - 1.0f;
        dst = mb;
        dst.amount = mb.amount * w;
        dst.offset = mb.offset * w;
    }
}

}  // namespace

void fx_scene_store(const FxSettings& s, FxScene& c) {
    c.used = true;
    c.n = s.n;
    for (int i = 0; i < kFxSlots; ++i) c.slot[i] = s.slot[i];
    c.slot[kFxSlots] = s.feedback;
    for (int i = 0; i < kFxLfos; ++i) c.lfo[i] = s.lfo[i];
    for (int i = 0; i < kFxEnvs; ++i) c.env[i] = s.env[i];
    c.steps = s.steps;
    for (int i = 0; i < kFxMacros; ++i) c.macro[i] = s.macro[i];
    for (int i = 0; i < kFxModSlots; ++i) c.mod[i] = s.mod[i];
}

void fx_scene_blend(const FxScene& a, const FxScene& b, float t, FxSettings& s) {
    const bool end_a = std::isnan(t) || t <= 0.0f;
    const bool end_b = !end_a && t >= 1.0f;

    const int n = s.n < kFxSlots ? s.n : kFxSlots;
    for (int i = 0; i < n; ++i) {
        FxSlot& dst = s.slot[i];
        const bool ka = i < a.n && a.slot[i].type == dst.type;
        const bool kb = i < b.n && b.slot[i].type == dst.type;
        if (ka && kb) {
            blend_slot(a.slot[i], b.slot[i], t, end_a, end_b, false, dst);
        } else if (ka) {
            copy_slot_values(a.slot[i], dst, true);
        } else if (kb) {
            copy_slot_values(b.slot[i], dst, true);
        }
    }

    // Feedback loop is always known in both scenes.
    blend_slot(a.slot[kFxSlots], b.slot[kFxSlots], t, end_a, end_b, true, s.feedback);

    for (int i = 0; i < kFxLfos; ++i) {
        if (end_a) {
            s.lfo[i] = a.lfo[i];
        } else if (end_b) {
            s.lfo[i] = b.lfo[i];
        } else {
            const FxLfo& la = a.lfo[i];
            const FxLfo& lb = b.lfo[i];
            FxLfo& dst = s.lfo[i];
            dst.shape = t < 0.5f ? la.shape : lb.shape;
            dst.rate_hz = glerp(la.rate_hz, lb.rate_hz, t);
            dst.sync = t < 0.5f ? la.sync : lb.sync;
            dst.beats = (la.sync || lb.sync) ? (t < 0.5f ? la.beats : lb.beats) : lerp(la.beats, lb.beats, t);
            dst.offset = lerp(la.offset, lb.offset, t);
            dst.retrig = t < 0.5f ? la.retrig : lb.retrig;
        }
    }

    for (int i = 0; i < kFxEnvs; ++i) {
        if (end_a) {
            s.env[i] = a.env[i];
        } else if (end_b) {
            s.env[i] = b.env[i];
        } else {
            const FxEnv& ea = a.env[i];
            const FxEnv& eb = b.env[i];
            FxEnv& dst = s.env[i];
            dst.source = t < 0.5f ? ea.source : eb.source;
            dst.attack_ms = glerp(ea.attack_ms, eb.attack_ms, t);
            dst.release_ms = glerp(ea.release_ms, eb.release_ms, t);
            dst.gain_db = lerp(ea.gain_db, eb.gain_db, t);
        }
    }

    if (end_a) {
        s.steps = a.steps;
    } else if (end_b) {
        s.steps = b.steps;
    } else {
        s.steps.n = t < 0.5f ? a.steps.n : b.steps.n;
        s.steps.beats = t < 0.5f ? a.steps.beats : b.steps.beats;
        s.steps.glide = lerp(a.steps.glide, b.steps.glide, t);
        for (int i = 0; i < kFxSteps; ++i) s.steps.v[i] = lerp(a.steps.v[i], b.steps.v[i], t);
    }

    for (int i = 0; i < kFxMacros; ++i) {
        if (end_a) {
            s.macro[i] = a.macro[i];
        } else if (end_b) {
            s.macro[i] = b.macro[i];
        } else {
            s.macro[i] = lerp(a.macro[i], b.macro[i], t);
        }
    }

    for (int j = 0; j < kFxModSlots; ++j) {
        blend_mod(a.mod[j], b.mod[j], t, end_a, end_b, s.mod[j]);
    }
}

bool fx_scene_apply(const FxScene* c, float pos, FxSettings& s) {
    if (!c) return false;
    int idx[kFxScenes];
    int count = 0;
    for (int k = 0; k < kFxScenes; ++k) {
        if (c[k].used) idx[count++] = k;
    }
    if (count == 0) return false;

    if (std::isnan(pos) || pos <= 0.0f) {
        pos = 0.0f;
    } else if (pos >= 1.0f) {
        pos = 1.0f;
    }

    if (count == 1) {
        fx_scene_blend(c[idx[0]], c[idx[0]], 0.0f, s);
        return true;
    }

    const float scaled = pos * static_cast<float>(count - 1);
    int seg = static_cast<int>(scaled);
    if (seg >= count - 1) seg = count - 2;
    const float t = scaled - static_cast<float>(seg);
    fx_scene_blend(c[idx[seg]], c[idx[seg + 1]], t, s);
    return true;
}

float fx_scene_position(const FxScene* c, int k) {
    if (!c || k < 0 || k >= kFxScenes || !c[k].used) return -1.0f;
    int count = 0;
    int rank = 0;
    for (int i = 0; i < kFxScenes; ++i) {
        if (!c[i].used) continue;
        if (i == k) rank = count;
        ++count;
    }
    if (count <= 1) return 0.0f;
    return static_cast<float>(rank) / static_cast<float>(count - 1);
}

void fx_scene_reorder(FxScene& c, const int* order, int n_new) {
    if (!c.used) return;
    if (n_new < 0) n_new = 0;
    if (n_new > kFxSlots) n_new = kFxSlots;

    const int old_n = c.n < kFxSlots ? c.n : kFxSlots;
    FxSlot next[kFxSlots];
    int remap[kFxSlots];
    for (int i = 0; i < kFxSlots; ++i) remap[i] = -1;

    for (int j = 0; j < n_new; ++j) {
        const int old_idx = order ? order[j] : -1;
        if (old_idx >= 0 && old_idx < old_n) {
            next[j] = c.slot[old_idx];
            remap[old_idx] = j;
        }
    }

    for (int i = 0; i < kFxSlots; ++i) c.slot[i] = next[i];
    c.n = n_new;

    for (int j = 0; j < kFxModSlots; ++j) {
        FxMod& m = c.mod[j];
        if (m.src == kModNone || m.slot == kFxSlots) continue;
        if (m.slot >= 0 && m.slot < kFxSlots && remap[m.slot] >= 0) {
            m.slot = remap[m.slot];
        } else {
            m = FxMod();
        }
    }
}

}  // namespace kc
