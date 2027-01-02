#include "fx_model.h"

#include "../../core/fx_scenes.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <random>

#include "../../core/arena.h"
#include "../../core/fft.h"
#include "../../core/kspace_ir.h"

namespace kcui {
namespace {
constexpr float kPi = 3.14159265358979f;
constexpr double kPiD = 3.14159265358979323846;

int pow2_at_least(int n) {
    int s = 4;
    while (s < n) s <<= 1;
    return s;
}

// One RealFft with its own memory.
struct Fft {
    std::vector<std::uint8_t> mem;
    kc::RealFft f;
    bool init(int n) {
        mem.assign(kc::RealFft::bytes(n) + 256, 0);
        kc::Arena a(mem.data(), mem.size());
        return f.init(a, n);
    }
};
}  // namespace

// ---------------------------------------------------------------- shaper curves
namespace {
struct CurvePreset {
    const char* name;
    const char* info;
};
const CurvePreset kCurves[] = {
    {"Straight", "y = x. The shaper does nothing but drive, bias and output gain."},
    {"Soft (tanh)", "tanh: rounds the peaks off gradually. Mostly odd harmonics, falling fast."},
    {"Hard clip", "Flat at +-1 beyond half scale: a hard, buzzy clip with a long series of odd harmonics."},
    {"Fold", "A sine fold: loud parts fold back down instead of flattening. Metallic, moves with drive."},
    {"Rectify", "|x|: full-wave rectifier. Every cycle becomes two, so the pitch jumps an octave."},
    {"Half-wave", "Only the positive half passes. Even and odd harmonics, a hollow fuzz."},
    {"Steps", "Eight levels: a bit-crusher in amplitude (the anti-aliasing keeps it clean)."},
    {"Tube (asymmetric)", "Soft on one side, harder on the other: even harmonics, warm."},
    {"Chebyshev 3", "T3(x) = 4x^3 - 3x: a full-scale sine comes out as its 3rd harmonic alone."},
    {"Dead zone", "Quiet parts vanish, loud parts pass: crossover distortion, a gate on every cycle."},
    {"Cubic (expand)", "x^3: quiet sounds get quieter, loud ones keep their level. Thins and sharpens."},
};
}  // namespace

int fx_curve_preset_count() { return (int)(sizeof(kCurves) / sizeof(kCurves[0])); }
const char* fx_curve_preset_name(int k) { return (k >= 0 && k < fx_curve_preset_count()) ? kCurves[k].name : ""; }
const char* fx_curve_preset_info(int k) { return (k >= 0 && k < fx_curve_preset_count()) ? kCurves[k].info : ""; }

void fx_curve_preset(int k, float* c) {
    const int N = kc::kFxCurveN;
    for (int i = 0; i < N; ++i) {
        const float x = -1.0f + 2.0f * (float)i / (float)(N - 1);
        float y = x;
        switch (k) {
            case 1: y = std::tanh(2.5f * x) / std::tanh(2.5f); break;
            case 2: y = std::clamp(2.0f * x, -1.0f, 1.0f); break;
            case 3: y = std::sin(1.5f * kPi * x); break;
            case 4: y = std::fabs(x); break;
            case 5: y = std::max(x, 0.0f); break;
            case 6: y = std::round(x * 4.0f) / 4.0f; break;
            case 7: y = x >= 0.0f ? std::tanh(1.2f * x) / std::tanh(1.2f) : 0.7f * std::tanh(3.0f * x) / std::tanh(3.0f); break;
            case 8: y = (4.0f * x * x - 3.0f) * x; break;
            case 9: y = std::fabs(x) < 0.2f ? 0.0f : (x - std::copysign(0.2f, x)) / 0.8f; break;
            case 10: y = x * x * x; break;
            default: break;
        }
        c[i] = y;
    }
}

// ---------------------------------------------------------------- stage editing
void fx_set(kc::FxSlot& s, int param, float plain) {
    const kc::FxParamInfo* p = kc::fx_params(s.type);
    if (!p || param < 0 || param >= kc::fx_param_count(s.type)) return;
    s.p[param] = kc::fx_to_norm(p[param], plain);
}

float fx_get(const kc::FxSlot& s, int param) {
    const kc::FxParamInfo* p = kc::fx_params(s.type);
    if (!p || param < 0 || param >= kc::fx_param_count(s.type)) return 0.0f;
    return kc::fx_to_plain(p[param], s.p[param]);
}

int fx_latency(const kc::FxSettings& s) {
    int lat = 0, spectral = 0;
    for (int i = 0; i < s.n; ++i)
        if (s.slot[i].type == kc::kFxSpectral && spectral++ < kc::kFxMaxOfType[kc::kFxSpectral])
            lat += 256 << (int)fx_get(s.slot[i], 0);
    return lat;
}

int fx_free_of_type(const kc::FxSettings& s, int type) {
    if (type <= kc::kFxNone || type >= kc::kFxTypes) return 0;
    int used = 0;
    for (int i = 0; i < s.n; ++i)
        if (s.slot[i].type == type) ++used;
    return std::max(0, std::min(kc::kFxMaxOfType[type] - used, kc::kFxSlots - s.n));
}

// Tables (curves, maps) belong to the k-th stage of a type. When stages move,
// the tables move with them: order[j] = old index of the stage now at j
// (-1 for a new stage).
static void follow_tables(kc::FxSettings& s, const kc::FxSlot* old_slots, int old_n, const int* order) {
    auto ordinal = [](const kc::FxSlot* sl, int n, int idx) {
        int k = 0;
        for (int i = 0; i < idx && i < n; ++i)
            if (sl[i].type == sl[idx].type) ++k;
        return k;
    };
    float curve[3][kc::kFxCurveN];
    static float map[2][kc::kFxMapT * kc::kFxMapF];  // large: not on the stack
    std::memcpy(curve, s.curve, sizeof(curve));
    std::memcpy(map, s.map, sizeof(map));
    for (int j = 0; j < s.n; ++j) {
        const int t = s.slot[j].type;
        if (t != kc::kFxShaper && t != kc::kFxSpectral) continue;
        const int nk = ordinal(s.slot, s.n, j);
        const int o = order[j];
        if (t == kc::kFxShaper && nk < 3) {
            if (o >= 0 && o < old_n) {
                const int ok = ordinal(old_slots, old_n, o);
                if (ok < 3) std::memcpy(s.curve[nk], curve[ok], sizeof(curve[0]));
            } else {
                fx_curve_preset(1, s.curve[nk]);
            }
        } else if (t == kc::kFxSpectral && nk < 2) {
            if (o >= 0 && o < old_n) {
                const int ok = ordinal(old_slots, old_n, o);
                if (ok < 2) std::memcpy(s.map[nk], map[ok], sizeof(map[0]));
            } else {
                std::fill(s.map[nk], s.map[nk] + kc::kFxMapT * kc::kFxMapF, 0.0f);
            }
        }
    }
    (void)old_n;
}

int fx_add_stage(kc::FxSettings& s, int type) {
    if (fx_free_of_type(s, type) <= 0) return -1;
    kc::FxSlot old[kc::kFxSlots];
    std::copy(s.slot, s.slot + kc::kFxSlots, old);
    const int old_n = s.n;
    const int i = s.n++;
    kc::FxSettings::defaults(s.slot[i], type);
    int order[kc::kFxSlots];
    for (int j = 0; j < kc::kFxSlots; ++j) order[j] = j < old_n ? j : -1;
    follow_tables(s, old, old_n, order);
    for (auto& c : s.scene) kc::fx_scene_reorder(c, order, s.n);
    return i;
}

void fx_new_instance(FxState& f) {
    f.stereo = true;
    f.limiter = true;
    f.s.width = 0.5f;
}

bool FxSceneGlide::start(const FxState& f, int k) {
    if (k < 0 || k >= kc::kFxScenes || !f.s.scene[k].used) return false;
    kc::fx_scene_store(f.s, from_);
    to_ = k;
    t_ = 0.0f;
    return true;
}

bool FxSceneGlide::tick(FxState& f, float dt_s) {
    if (to_ < 0) return false;
    kc::FxSettings& s = f.s;
    bool same = from_.n == s.n;
    for (int i = 0; same && i < s.n && i < kc::kFxSlots; ++i) same = from_.slot[i].type == s.slot[i].type;
    if (!s.scene[to_].used || !same) {  // the board changed meanwhile
        to_ = -1;
        return false;
    }
    t_ = f.scene_glide_s > 1e-3f ? t_ + std::max(0.0f, dt_s) / f.scene_glide_s : 1.0f;
    kc::fx_scene_blend(from_, s.scene[to_], t_, s);
    if (t_ >= 1.0f) {
        s.scene_pos = kc::fx_scene_position(s.scene, to_);
        to_ = -1;
    }
    return true;
}

void fx_remove_stage(kc::FxSettings& s, int idx) {
    if (idx < 0 || idx >= s.n) return;
    kc::FxSlot old[kc::kFxSlots];
    std::copy(s.slot, s.slot + kc::kFxSlots, old);
    const int old_n = s.n;
    int order[kc::kFxSlots];
    for (int j = idx; j + 1 < s.n; ++j) s.slot[j] = s.slot[j + 1];
    --s.n;
    s.slot[s.n] = kc::FxSlot();
    for (int j = 0; j < kc::kFxSlots; ++j) order[j] = j < idx ? j : j + 1;
    follow_tables(s, old, old_n, order);
    for (auto& c : s.scene) kc::fx_scene_reorder(c, order, s.n);
    for (kc::FxMod& m : s.mod) {
        if (m.slot == kc::kFxSlots) continue;
        if (m.slot == idx) m = kc::FxMod();
        else if (m.slot > idx) --m.slot;
    }
}

void fx_move_stage(kc::FxSettings& s, int from, int to) {
    if (from < 0 || from >= s.n || to < 0 || to >= s.n || from == to) return;
    kc::FxSlot old[kc::kFxSlots];
    std::copy(s.slot, s.slot + kc::kFxSlots, old);
    int order[kc::kFxSlots];
    for (int j = 0; j < kc::kFxSlots; ++j) order[j] = j;
    // Remove `from`, insert at `to`.
    const int moved = order[from];
    if (from < to)
        for (int j = from; j < to; ++j) order[j] = order[j + 1];
    else
        for (int j = from; j > to; --j) order[j] = order[j - 1];
    order[to] = moved;
    for (int j = 0; j < s.n; ++j) s.slot[j] = old[order[j]];
    follow_tables(s, old, s.n, order);
    for (auto& c : s.scene) kc::fx_scene_reorder(c, order, s.n);
    int where[kc::kFxSlots];
    for (int j = 0; j < s.n; ++j) where[order[j]] = j;
    for (kc::FxMod& m : s.mod)
        if (m.slot < s.n) m.slot = where[m.slot];
}

// ---------------------------------------------------------------- modulation range
namespace {
// Lowest and highest value of a modulation source.
void source_range(const kc::FxSettings& s, int src, float& lo, float& hi) {
    lo = 0.0f;
    hi = 1.0f;
    if (src == kc::kModLfo1 || src == kc::kModLfo2) {
        const float o = s.lfo[src - kc::kModLfo1].offset;
        lo = o - 1.0f;
        hi = o + 1.0f;
    } else if (src == kc::kModSteps) {
        lo = -1.0f;
    }
}
float knob_norm(const kc::FxSettings& s, const kc::FxMod& m) {
    const kc::FxSlot& sl = m.slot >= kc::kFxSlots ? s.feedback : s.slot[std::max(m.slot, 0)];
    return m.param < 0 ? sl.mix : sl.p[std::min(m.param, kc::kFxParams - 1)];
}
}  // namespace

void fx_mod_range(const kc::FxSettings& s, const kc::FxMod& m, float& from, float& to) {
    float lo, hi;
    source_range(s, m.src, lo, hi);
    const float base = knob_norm(s, m) + m.offset;
    from = std::clamp(base + m.amount * lo, 0.0f, 1.0f);
    to = std::clamp(base + m.amount * hi, 0.0f, 1.0f);
}

void fx_mod_set_range(const kc::FxSettings& s, kc::FxMod& m, float from, float to) {
    float lo, hi;
    source_range(s, m.src, lo, hi);
    from = std::clamp(from, 0.0f, 1.0f);
    to = std::clamp(to, 0.0f, 1.0f);
    m.amount = (to - from) / (hi - lo);  // never beyond -1..1, nor is the offset
    m.offset = std::clamp(from - knob_norm(s, m) - m.amount * lo, -1.0f, 1.0f);
}

// ---------------------------------------------------------------- rack presets
namespace {
struct RackPreset {
    const char* name;
    const char* info;
};
const RackPreset kRacks[] = {
    {"Reverb only", "Just the reverb: no extra stages, no extra cost, and no latency."},
    {"Chorus", "The reverb, then a three-voice chorus, mixed half and half."},
    {"Flanger", "A single short delay (about 1 ms) swept slowly with feedback: the jet-plane comb."},
    {"Vibrato", "Only the modulated delay, fully wet: the pitch wobbles, nothing is added."},
    {"Fuzz into the canvas", "Soft clip with lots of drive before the reverb: the canvas acts like a speaker cabinet."},
    {"Canvas into the fuzz", "The reverb first, then hard clipping: the tail itself distorts and blooms."},
    {"Auto-wah", "Envelope 1 follows your playing and opens a resonant band-pass: harder notes, brighter wah."},
    {"Swept notch", "LFO 1 sweeps a notch filter after the reverb: a phaser-like hollow movement."},
    {"Freeze pad", "Turn up Macro 1 to hold the sound of the moment as an endless, blurred pad."},
    {"Shimmer loop", "Pitch shifting +12 semitones inside the feedback loop: every repeat an octave higher."},
    {"Feedback cathedral", "The reverb inside a long, damped feedback loop: the tail grows into a huge space."},
    {"Self-oscillating space", "Feedback above 1 with soft drive: the loop rings on its own and is held back by saturation."},
    {"Rhythmic band gate", "A painted map, one beat long: bands open and close in a pattern, in time with the host."},
    {"Morph sweep", "LFO 2 (synced, 4 beats) moves through the frame bank. Fill the frames first (Frames panel)."},
    {"Harmonic exciter", "Even and odd harmonics added to the dry sound. With captured frames: the captured device."},
    {"Grit", "A rough, growling edge after the reverb, shaped by a picture (Grit shape tab)."},
    {"Cross-synthesis", "The sidechain shapes the reverb output: a vocoder made of the canvas."},
    {"Scrambled tones", "Frequency bands swap places at random and smear: glassy, broken textures."},
    {"Reverb + slapback", "Reverb, then one quick echo at half volume: rockabilly and country lead."},
    {"Reverb + tempo echo", "Reverb, then dotted eighth-note echoes in time with the song."},
    {"Echo into reverb", "Quarter-note echoes that melt into the reverb: ambient and spacious."},
    {"Overdrive into reverb", "A warm drive before the reverb, like an overdrive pedal into a hall."},
    {"Chorus reverb", "A shimmering chorus before the reverb: wide, eighties clean tones."},
    {"Ducking reverb", "The reverb steps back while you play and blooms in the gaps. Sense of Envelope 1 sets how much."},
    {"Talkbox", "Your playing opens and closes the talkbox like a mouth: harder notes, more open vowels."},
    {"Talking steps", "The talkbox speaks a pattern of vowels in time with the song (the Steps card)."},
    {"Talk through a mic", "A voice on the sidechain shapes your guitar, as with a tube in the mouth. No delay."},
};

void reset_chain(kc::FxSettings& s) {
    kc::FxSettings d;  // defaults
    s.n = 0;
    for (auto& sl : s.slot) sl = kc::FxSlot();
    s.feedback = d.feedback;
    for (int k = 0; k < kc::kFxLfos; ++k) s.lfo[k] = d.lfo[k];
    for (int k = 0; k < kc::kFxEnvs; ++k) s.env[k] = d.env[k];
    for (auto& m : s.mod) m = kc::FxMod();
    for (float& m : s.macro) m = 0.0f;
    s.steps = kc::FxSteps();
    for (auto& c : s.scene) c = kc::FxScene();
    s.scene_pos = 0.0f;
}
void mod(kc::FxSettings& s, int k, int src, int slot, int param, float amount) {
    s.mod[k].src = src;
    s.mod[k].slot = slot;
    s.mod[k].param = param;
    s.mod[k].amount = amount;
}
}  // namespace

int fx_rack_preset_count() { return (int)(sizeof(kRacks) / sizeof(kRacks[0])); }
const char* fx_rack_preset_name(int k) { return (k >= 0 && k < fx_rack_preset_count()) ? kRacks[k].name : ""; }
const char* fx_rack_preset_info(int k) { return (k >= 0 && k < fx_rack_preset_count()) ? kRacks[k].info : ""; }

void fx_rack_preset(int k, FxState& f) {
    kc::FxSettings& s = f.s;
    reset_chain(s);
    using namespace kc;
    auto add = [&](int type) -> FxSlot& {
        int i = fx_add_stage(s, type);
        if (i < 0) i = 0;
        return s.slot[i];
    };
    switch (k) {
        default:
        case 0: add(kFxResponse); break;
        case 1: {
            add(kFxResponse);
            FxSlot& m = add(kFxMotion);
            fx_set(m, 0, 0.8f); fx_set(m, 1, 3.0f); fx_set(m, 2, 12.0f); fx_set(m, 3, 3); fx_set(m, 5, 0.8f);
            m.mix = 0.5f;
            break;
        }
        case 2: {
            add(kFxResponse);
            FxSlot& m = add(kFxMotion);
            fx_set(m, 0, 0.15f); fx_set(m, 1, 1.2f); fx_set(m, 2, 1.0f); fx_set(m, 3, 1); fx_set(m, 4, 0.7f);
            fx_set(m, 5, 0.3f);
            m.mix = 0.5f;
            break;
        }
        case 3: {
            add(kFxResponse);
            FxSlot& m = add(kFxMotion);
            fx_set(m, 0, 5.0f); fx_set(m, 1, 1.5f); fx_set(m, 2, 3.0f); fx_set(m, 3, 1); fx_set(m, 5, 0.0f);
            m.mix = 1.0f;
            break;
        }
        case 4: {
            FxSlot& sh = add(kFxShaper);
            fx_set(sh, 0, 24.0f); fx_set(sh, 2, -12.0f);
            fx_curve_preset(1, s.curve[0]);
            add(kFxResponse);
            break;
        }
        case 5: {
            add(kFxResponse);
            FxSlot& sh = add(kFxShaper);
            fx_set(sh, 0, 18.0f); fx_set(sh, 2, -9.0f);
            fx_curve_preset(2, s.curve[0]);
            break;
        }
        case 6: {
            add(kFxResponse);
            FxSlot& fl = add(kFxFilter);
            fx_set(fl, 0, 1); fx_set(fl, 1, 300.0f); fx_set(fl, 2, 0.75f);
            s.env[0].source = kEnvInput; s.env[0].attack_ms = 3.0f; s.env[0].release_ms = 120.0f; s.env[0].gain_db = 12.0f;
            mod(s, 0, kModEnv1, 1, 1, 0.6f);
            break;
        }
        case 7: {
            add(kFxResponse);
            FxSlot& fl = add(kFxFilter);
            fx_set(fl, 0, 3); fx_set(fl, 1, 800.0f); fx_set(fl, 2, 0.6f);
            s.lfo[0].shape = kLfoSine; s.lfo[0].rate_hz = 0.25f;
            mod(s, 0, kModLfo1, 1, 1, 0.35f);
            break;
        }
        case 8: {
            add(kFxResponse);
            FxSlot& sp = add(kFxSpectral);
            fx_set(sp, 0, 3); fx_set(sp, 1, 0); fx_set(sp, 5, 0.85f);
            sp.mix = 0.8f;
            mod(s, 0, kModMacro1, 1, 4, 1.0f);
            break;
        }
        case 9: {
            add(kFxResponse);
            FxSlot& sp = add(kFxSpectral);
            fx_set(sp, 0, 2); fx_set(sp, 1, 0); fx_set(sp, 7, 12.0f); fx_set(sp, 5, 0.5f);
            sp.mix = 0.5f;
            s.feedback.on = true;
            fx_set(s.feedback, 0, 0.6f); fx_set(s.feedback, 1, 180.0f); fx_set(s.feedback, 2, 9000.0f);
            fx_set(s.feedback, 3, 0.2f); fx_set(s.feedback, 4, 120.0f);
            break;
        }
        case 10: {
            add(kFxResponse);
            s.feedback.on = true;
            fx_set(s.feedback, 0, 0.85f); fx_set(s.feedback, 1, 420.0f); fx_set(s.feedback, 2, 3000.0f);
            fx_set(s.feedback, 3, 0.3f); fx_set(s.feedback, 4, 60.0f);
            break;
        }
        case 11: {
            add(kFxResponse);
            s.feedback.on = true;
            fx_set(s.feedback, 0, 1.03f); fx_set(s.feedback, 1, 90.0f); fx_set(s.feedback, 2, 5000.0f);
            fx_set(s.feedback, 3, 0.6f); fx_set(s.feedback, 4, 80.0f);
            break;
        }
        case 12: {
            add(kFxResponse);
            FxSlot& sp = add(kFxSpectral);
            fx_set(sp, 0, 1); fx_set(sp, 1, 1.0f); fx_set(sp, 3, 1.0f);
            float* m = s.map[0];
            for (int t = 0; t < kFxMapT; ++t)
                for (int b = 0; b < kFxMapF; ++b) {
                    // Sixteenth steps: low bands on the beat, highs off the beat, a rising line.
                    const int step = t / 2;
                    const bool on = (b < 16) ? (step % 4 == 0) : (b < 32) ? (step % 2 == 1) : (b - 32 == step);
                    m[t * kFxMapF + b] = on ? 0.0f : -60.0f;
                }
            break;
        }
        case 13: {
            add(kFxResponse);
            FxSlot& mo = add(kFxMorph);
            fx_set(mo, 2, 40.0f);
            s.lfo[1].shape = kLfoTriangle; s.lfo[1].sync = true; s.lfo[1].beats = 4.0f;
            mod(s, 0, kModLfo2, 1, 0, 1.0f);
            mo.p[0] = 0.0f;
            break;
        }
        case 14: {
            add(kFxResponse);
            FxSlot& h = add(kFxHarmonic);
            fx_set(h, 0, 0.0f); fx_set(h, 1, 1.0f); fx_set(h, 2, 0.4f); fx_set(h, 3, 0.25f); fx_set(h, 4, 0.12f);
            h.mix = 1.0f;
            break;
        }
        case 15: {
            add(kFxResponse);
            FxSlot& kn = add(kFxKernel);
            fx_set(kn, 0, 6.0f); fx_set(kn, 1, 4); fx_set(kn, 2, 6); fx_set(kn, 3, 0.0f);
            kn.mix = 0.5f;
            if (s.kernel_n == 0) fx_kernel_shape(1, 16, 1, f);
            break;
        }
        case 16: {
            add(kFxResponse);
            FxSlot& sp = add(kFxSpectral);
            fx_set(sp, 0, 2); fx_set(sp, 1, 0); fx_set(sp, 8, 1.0f);
            break;
        }
        case 17: {
            add(kFxResponse);
            FxSlot& sp = add(kFxSpectral);
            fx_set(sp, 0, 2); fx_set(sp, 1, 0); fx_set(sp, 6, 0.7f); fx_set(sp, 5, 0.5f);
            sp.mix = 0.7f;
            break;
        }
        case 18: {
            add(kFxResponse);
            FxSlot& ec = add(kFxEcho);
            fx_set(ec, 0, 110.0f); fx_set(ec, 1, 0.0f); fx_set(ec, 2, 0.5f);
            break;
        }
        case 19: {
            add(kFxResponse);
            FxSlot& ec = add(kFxEcho);
            fx_set(ec, 5, 1.0f);
            fx_set(ec, 6, 3);
            fx_set(ec, 1, 0.35f);
            break;
        }
        case 20: {
            FxSlot& ec = add(kFxEcho);
            fx_set(ec, 5, 1.0f);
            fx_set(ec, 6, 4);
            add(kFxResponse);
            break;
        }
        case 21: {
            FxSlot& sh = add(kFxShaper);
            fx_set(sh, 0, 12.0f); fx_set(sh, 1, 0.0f); fx_set(sh, 2, -6.0f);
            fx_curve_preset(1, s.curve[0]);
            add(kFxResponse);
            break;
        }
        case 22: {
            FxSlot& mo = add(kFxMotion);
            fx_set(mo, 0, 0.8f); fx_set(mo, 1, 3.0f); fx_set(mo, 2, 12.0f);
            fx_set(mo, 3, 2); fx_set(mo, 5, 0.8f);
            mo.mix = 0.5f;
            add(kFxResponse);
            break;
        }
        case 23: {
            FxSlot& r = add(kFxResponse);
            r.mix = 1.0f;
            s.env[0].source = kEnvInput; s.env[0].attack_ms = 8.0f; s.env[0].release_ms = 350.0f; s.env[0].gain_db = 14.0f;
            mod(s, 0, kModEnv1, 0, 0, -0.35f);
            break;
        }
        case 24: {
            FxSlot& t = add(kFxTalkbox);
            fx_set(t, 0, 20.0f); fx_set(t, 1, 1.0f); fx_set(t, 2, 0.6f);
            s.env[0].source = kEnvInput; s.env[0].attack_ms = 15.0f; s.env[0].release_ms = 250.0f; s.env[0].gain_db = 12.0f;
            mod(s, 0, kModEnv1, 0, 1, -1.0f);
            s.mod[0].smooth_ms = 30.0f;
            add(kFxResponse).mix = 0.3f;
            break;
        }
        case 25: {
            FxSlot& t = add(kFxTalkbox);
            fx_set(t, 0, 20.0f); fx_set(t, 1, 0.5f); fx_set(t, 2, 0.65f);
            s.steps.n = 8; s.steps.beats = 0.5f; s.steps.glide = 0.4f;
            {
                const float v[8] = {-1.0f, 0.0f, 0.5f, 0.0f, -1.0f, -0.5f, 0.0f, 1.0f};
                std::copy(v, v + 8, s.steps.v);
            }
            mod(s, 0, kModSteps, 0, 1, 0.5f);
            add(kFxResponse).mix = 0.3f;
            break;
        }
        case 26: {
            FxSlot& t = add(kFxTalkbox);
            fx_set(t, 0, 24.0f); fx_set(t, 4, 1.0f);
            add(kFxResponse).mix = 0.25f;
            break;
        }
    }
}

// ---------------------------------------------------------------- frames
std::shared_ptr<const FxFrame> fx_make_frame(const float* h, int n, int fs, const std::string& name) {
    auto f = std::make_shared<FxFrame>();
    f->fs = std::max(fs, 1000);
    n = std::clamp(n, 0, (int)(kFxFrameMaxS * f->fs));
    float pk = 0.0f;
    for (int i = 0; i < n; ++i) pk = std::max(pk, std::fabs(h[i]));
    // Trailing samples below -100 dB of the peak carry nothing.
    while (n > 1 && std::fabs(h[n - 1]) <= pk * 1e-5f) --n;
    f->h.assign(h, h + std::max(n, 0));
    if (f->h.empty()) f->h.assign(1, 0.0f);
    // Short fade at a hard cut.
    const int fo = std::min((int)f->h.size() / 4, (int)(0.005f * f->fs));
    for (int i = 0; i < fo; ++i) f->h[f->h.size() - 1 - i] *= (float)i / (float)fo;
    f->name = name;
    return f;
}

std::shared_ptr<const FxFrame> fx_frame_from_response(const Canvas& c, const Params& p, float fs, float host_bpm) {
    std::vector<float> h;
    const int n = build_ir(c, p, fs, h, host_bpm);
    return fx_make_frame(h.data(), n, (int)std::lround(fs), p.ir_source == 2 ? shape_name(p.shape.a) : p.ir_source == 1 && c.clip ? c.clip->name : "canvas");
}

const char* fx_strip_mode_name(int mode) {
    switch (mode) {
        case 0: return "Growing circle";
        case 1: return "Row bands";
        case 2: return "Column bands";
        case 3: return "Background level";
        case 4: return "Phase rotation";
        default: return "";
    }
}

void fx_frames_from_canvas(const Canvas& c, const Params& p0, float fs, float host_bpm, int mode, FxState& f) {
    Params p = p0;
    p.ir_source = 0;
    p.live_on = false;
    std::vector<float> re, im, h;
    composite(c, p, re, im);
    Params pf = p;  // builds from a prepared grid in the background layer
    pf.bg_level = 1.0f;
    pf.painted_only = false;
    pf.art_motion = pf.art_ghost = pf.art_partial = pf.art_gibbs = pf.art_offres = pf.art_spike = 0.0f;
    pf.art_under = 1;
    for (int k = 0; k < kc::kFxFrames; ++k) {
        Canvas g = c;
        g.paint.zero();
        g.bg.re = re;
        g.bg.im = im;
        const Params* use = &pf;
        Params pl;
        const int cx = NX / 2, cy = NY / 2;
        switch (mode) {
            case 0: {
                const float r = (float)(k + 1) / kc::kFxFrames * (NX / 2) * 1.4143f;
                for (int y = 0; y < NY; ++y)
                    for (int x = 0; x < NX; ++x)
                        if (std::hypot((float)(x - cx), (float)(y - cy)) > r) g.bg.re[y * NX + x] = g.bg.im[y * NX + x] = 0.0f;
                break;
            }
            case 1:
            case 2: {
                const int w = (mode == 1 ? NY : NX) / kc::kFxFrames;
                for (int y = 0; y < NY; ++y)
                    for (int x = 0; x < NX; ++x) {
                        const int v = mode == 1 ? y : x;
                        if (v / w != k) g.bg.re[y * NX + x] = g.bg.im[y * NX + x] = 0.0f;
                    }
                break;
            }
            case 3:
                pl = p;
                pl.painted_only = false;
                pl.bg_level = (float)k / (kc::kFxFrames - 1);
                g = c;
                use = &pl;
                break;
            case 4: {
                const float a = kPi * 2.0f * (float)k / kc::kFxFrames, cs = std::cos(a), sn = std::sin(a);
                for (int i = 0; i < NX * NY; ++i) {
                    const float r0 = g.bg.re[i], i0 = g.bg.im[i];
                    g.bg.re[i] = r0 * cs - i0 * sn;
                    g.bg.im[i] = r0 * sn + i0 * cs;
                }
                break;
            }
            default: break;
        }
        const int n = build_ir(g, *use, fs, h, host_bpm);
        char name[48];
        std::snprintf(name, sizeof name, "%s %d", fx_strip_mode_name(mode), k + 1);
        f.frame[k] = fx_make_frame(h.data(), n, (int)std::lround(fs), name);
    }
}

// ---------------------------------------------------------------- kernel
void fx_kernel_from_canvas(const Canvas& c, const Params& p, int n, bool zero_mean, FxState& f) {
    n = std::clamp(n, 2, kc::kFxKernelN);
    std::vector<float> re, im, mag((size_t)NX * NY);
    composite(c, p, re, im);
    std::vector<std::uint8_t> mem(4u << 20);
    kc::Arena a(mem.data(), mem.size());
    kc::KspaceImage img;
    if (!img.init(a, NX, NY)) return;
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = re.data();
    g.im = im.data();
    img.reconstruct(g, mag.data());
    std::vector<float> K((size_t)n * n, 0.0f);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            const int y0 = i * NY / n, y1 = (i + 1) * NY / n, x0 = j * NX / n, x1 = (j + 1) * NX / n;
            double sum = 0.0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) sum += mag[(size_t)y * NX + x];
            K[(size_t)i * n + j] = (float)(sum / std::max(1, (y1 - y0) * (x1 - x0)));
        }
    if (zero_mean) {
        double m = 0.0;
        for (float v : K) m += v;
        m /= (double)K.size();
        for (float& v : K) v -= (float)m;
    }
    std::vector<float> scratch(2 * (size_t)n * n);
    kc::fx_kernel_from_matrix(K.data(), n, kc::kFxKernelRank, f.s, scratch.data());
    f.kernel_size = n;
    f.kernel_zero_mean = zero_mean;
}

const char* fx_kernel_shape_name(int k) {
    switch (k) {
        case 0: return "Diagonal";
        case 1: return "Smooth bump";
        case 2: return "Checker";
        case 3: return "Random";
        default: return "";
    }
}

void fx_kernel_shape(int k, int n, unsigned seed, FxState& f) {
    n = std::clamp(n, 2, kc::kFxKernelN);
    std::vector<float> K((size_t)n * n, 0.0f);
    std::mt19937 rng(seed * 2654435761u + 1);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    const float c = 0.5f * (n - 1), sg = std::max(1.0f, n / 5.0f);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            float v = 0.0f;
            switch (k) {
                case 0: v = i == j ? 1.0f : 0.0f; break;
                case 1: v = std::exp(-((i - c) * (i - c) + (j - c) * (j - c)) / (2.0f * sg * sg)); break;
                case 2: v = ((i + j) & 1) ? -1.0f : 1.0f; break;
                default: v = nd(rng); break;
            }
            K[(size_t)i * n + j] = v;
        }
    std::vector<float> scratch(2 * (size_t)n * n);
    kc::fx_kernel_from_matrix(K.data(), n, kc::kFxKernelRank, f.s, scratch.data());
    f.kernel_size = n;
}

void fx_kernel_matrix(const kc::FxSettings& s, std::vector<float>& K) {
    const int n = s.kernel_n;
    K.assign((size_t)n * n, 0.0f);
    for (int r = 0; r < s.kernel_rank; ++r)
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) K[(size_t)i * n + j] += s.kernel_lambda[r] * s.kernel_v[r][i] * s.kernel_v[r][j];
}

// ---------------------------------------------------------------- capture
namespace {
struct SweepShape {
    double L = 1.0, T = 1.0;
    int lead = 0, len = 0, tail = 0;
};
SweepShape sweep_shape(const SweepSpec& sp, int fs) {
    SweepShape s;
    const double f1 = std::max(1.0f, sp.f1);
    const double f2 = std::clamp((double)sp.f2, f1 * 2.0, 0.49 * fs);
    // L = round(f1 T / ln(f2/f1)) / f1: f1 L is a whole number, which keeps
    // every harmonic of the sweep in phase with the sweep itself.
    s.L = std::max(1.0, std::round(f1 * sp.seconds / std::log(f2 / f1))) / f1;
    s.T = s.L * std::log(f2 / f1);
    s.lead = std::max(0, (int)std::lround(sp.lead_s * fs));
    s.len = std::max(16, (int)std::lround(s.T * fs));
    s.tail = std::max(0, (int)std::lround(sp.tail_s * fs));
    return s;
}
void make_sweep(const SweepSpec& sp, int fs, const SweepShape& s, float* out) {
    const double f1 = std::max(1.0f, sp.f1);
    const int fo = std::min(s.len / 8, (int)(0.01 * fs));  // fade the top end out
    for (int i = 0; i < s.len; ++i) {
        const double t = (double)i / fs;
        double v = std::sin(2.0 * kPiD * f1 * s.L * (std::exp(t / s.L) - 1.0));
        if (i >= s.len - fo) v *= 0.5 * (1.0 + std::cos(kPiD * (double)(i - (s.len - fo)) / fo));
        out[i] = (float)(sp.amplitude * v);
    }
}
}  // namespace

int fx_sweep(const SweepSpec& sp, int fs, std::vector<float>& out) {
    const SweepShape s = sweep_shape(sp, fs);
    out.assign((size_t)s.lead + s.len + s.tail, 0.0f);
    make_sweep(sp, fs, s, out.data() + s.lead);
    return (int)out.size();
}

bool fx_save_wav(const std::string& path, const float* x, int n, int fs, std::string& error) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        error = "cannot write " + path;
        return false;
    }
    auto u32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, f); };
    const std::uint32_t data = (std::uint32_t)n * 4u;
    std::fwrite("RIFF", 1, 4, f);
    u32(36 + data);
    std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16);
    u16(3);  // IEEE float
    u16(1);
    u32((std::uint32_t)fs);
    u32((std::uint32_t)fs * 4u);
    u16(4);
    u16(32);
    std::fwrite("data", 1, 4, f);
    u32(data);
    const bool ok = std::fwrite(x, 4, (size_t)n, f) == (size_t)n;
    std::fclose(f);
    if (!ok) error = "write failed: " + path;
    return ok;
}

CaptureResult fx_capture_analyze(const SweepSpec& sp, const float* rec, int n, int fs, bool align, float max_s) {
    CaptureResult r;
    r.fs = fs;
    const SweepShape s = sweep_shape(sp, fs);
    if (n < s.lead + s.len / 2) {
        r.message = "The recording is shorter than the sweep. Record the whole file, from its first sample.";
        return r;
    }
    const double f1 = std::max(1.0f, sp.f1);
    const double f2 = std::clamp((double)sp.f2, f1 * 2.0, 0.49 * fs);
    // Deconvolve: H = Y X* / (|X|^2 + eps), only inside [f1, f2] (tapered).
    const int N = pow2_at_least(n + s.len + 16);
    Fft fft;
    if (!fft.init(N)) {
        r.message = "out of memory";
        return r;
    }
    const int B = N / 2 + 1;
    std::vector<float> buf((size_t)N, 0.0f), xr(B), xi(B), yr(B), yi(B);
    make_sweep(sp, fs, s, buf.data());
    fft.f.forward(buf.data(), xr.data(), xi.data());
    std::fill(buf.begin(), buf.end(), 0.0f);
    std::copy(rec, rec + n, buf.begin());
    fft.f.forward(buf.data(), yr.data(), yi.data());
    double xmax = 0.0;
    for (int k = 0; k < B; ++k) xmax = std::max(xmax, (double)xr[k] * xr[k] + (double)xi[k] * xi[k]);
    const double eps = 1e-7 * xmax;
    // The band window W, raised-cosine edges over linear frequency. Low
    // edge: 0 to 2 f1, zero phase: an edge that wide has a short, gentle
    // impulse response, so cutting the response off at t = 0 loses almost
    // nothing. High edge: f2 to fs / 2 (at most 60 dB down), minimum phase
    // (folded real cepstrum): a zero-phase edge up there would ring before
    // t = 0 and cutting that off would smear the whole response.
    const double ftop = 0.5 * fs, flo = 2.0 * f1;
    std::vector<float> wr(B), wi(B, 0.0f);
    for (int k = 0; k < B; ++k) {
        const double f = (double)k * fs / N;
        double hi = 1.0;
        if (f > f2) hi = std::max(0.0, (ftop - f) / (ftop - f2));
        wr[k] = (float)std::log(std::max(0.5 - 0.5 * std::cos(kPiD * hi), 1e-3));
    }
    {
        std::vector<float> c((size_t)N);
        fft.f.inverse(wr.data(), wi.data(), c.data());  // real cepstrum
        for (int i = 1; i < N / 2; ++i) c[(size_t)i] *= 2.0f;
        for (int i = N / 2 + 1; i < N; ++i) c[(size_t)i] = 0.0f;
        fft.f.forward(c.data(), wr.data(), wi.data());
    }
    for (int k = 0; k < B; ++k) {
        const double f = (double)k * fs / N;
        const double lo = 0.5 - 0.5 * std::cos(kPiD * std::min(1.0, f / flo));
        const std::complex<double> W = lo * std::exp(std::complex<double>(wr[k], wi[k]));
        const std::complex<double> X(xr[k], xi[k]), Y(yr[k], yi[k]);
        const std::complex<double> H = W * Y * std::conj(X) / (std::norm(X) + eps);
        yr[k] = (float)H.real();
        yi[k] = (float)H.imag();
    }
    std::vector<float> h((size_t)N);
    fft.f.inverse(yr.data(), yi.data(), h.data());
    // Where the linear response starts.
    int t0 = s.lead;
    if (align) {
        int best = 0;
        float bv = -1.0f;
        for (int i = 0; i < n; ++i)
            if (std::fabs(h[(size_t)i]) > bv) {
                bv = std::fabs(h[(size_t)i]);
                best = i;
            }
        t0 = std::max(0, best - (int)(0.001 * fs));
    }
    r.offset = t0 - s.lead;
    // Windows: harmonic m at t0 - L ln m, up to the next one.
    const int maxn = std::max(16, (int)(std::min(max_s, kFxFrameMaxS) * fs));
    double e1 = 0.0;
    for (int m = 1; m <= kc::kFxHarmonics; ++m) {
        const double start = t0 - s.L * std::log((double)m) * fs;
        const double room = m == 1 ? (double)(n - t0) : s.L * std::log((double)m / (m - 1)) * fs;
        const int len = std::clamp((int)(room * 0.9), 16, maxn);
        // A little before the start too: the harmonic's raw response is not
        // causal until its phase is turned back below.
        const int pre = m == 1 ? 0 : std::min((int)(0.01 * fs), (int)(room * 0.1));
        const int i0 = (int)std::floor(start) - pre;
        const double frac = start - std::floor(start);  // the response starts frac samples late
        // Frequency domain: undo the sub-sample offset and turn the phase of
        // the m-th harmonic back to the Chebyshev branch (times j^(m-1)),
        // and scale by the sweep amplitude.
        const int M = pow2_at_least(2 * (len + pre));
        Fft w;
        if (!w.init(M)) continue;
        std::vector<float> seg((size_t)M, 0.0f), sr(M / 2 + 1), si(M / 2 + 1);
        const int fo = std::max(1, len / 10), fi = std::max(1, pre / 2);
        for (int i = 0; i < len + pre; ++i) {
            float v = h[(size_t)(((long long)i0 + i) % N + N) % N];
            if (i < fi && pre > 0) v *= 0.5f * (1.0f - std::cos(kPi * (float)i / fi));
            if (i >= len + pre - fo) v *= 0.5f * (1.0f + std::cos(kPi * (float)(i - (len + pre - fo)) / fo));
            seg[(size_t)i] = v;
        }
        w.f.forward(seg.data(), sr.data(), si.data());
        const std::complex<double> jm = std::pow(std::complex<double>(0.0, 1.0), m - 1);
        double eb = 0.0;  // energy in the band, for the level
        for (int k = 0; k <= M / 2; ++k) {
            const double ph = 2.0 * kPiD * k / M * (frac + pre);  // advance by pre + frac
            std::complex<double> v(sr[k], si[k]);
            v *= std::polar(1.0, ph) * jm * (double)sp.amplitude;
            // Below m f1 the m-th harmonic was never excited: only leftovers
            // (a DC shift from even orders, say) live there.
            const double f = (double)k * fs / M;
            if (m > 1) v *= 0.5 - 0.5 * std::cos(kPiD * std::min(1.0, f / (2.0 * m * f1)));
            if (k == 0 || k == M / 2) v = std::complex<double>(v.real(), 0.0);
            if (f >= std::max(100.0, 2.0 * m * f1) && f <= f2) eb += std::norm(v);
            sr[k] = (float)v.real();
            si[k] = (float)v.imag();
        }
        w.f.inverse(sr.data(), si.data(), seg.data());
        r.h[m - 1].assign(seg.begin(), seg.begin() + len);
        const double e = eb;
        if (m == 1) e1 = std::max(e, 1e-30);
        r.level_db[m - 1] = (float)(10.0 * std::log10(std::max(e, 1e-30) / e1));
    }
    r.drive_db = (float)(-20.0 * std::log10(std::max(1e-6f, sp.amplitude)));
    r.ok = e1 > 1e-20;
    char msg[200];
    std::snprintf(msg, sizeof msg, "Captured. Harmonics 2-4: %.1f, %.1f, %.1f dB below the linear part%s.",
                  -r.level_db[1], -r.level_db[2], -r.level_db[3], align ? " (aligned to the peak)" : "");
    r.message = r.ok ? msg : "Nothing came back: the recording is silent where the sweep should be.";
    return r;
}

void fx_capture_apply(const CaptureResult& r, int first_frame, FxState& f, const std::string& name) {
    if (!r.ok) return;
    first_frame = std::clamp(first_frame, 1, kc::kFxFrames - kc::kFxHarmonics + 1);
    for (int m = 0; m < kc::kFxHarmonics; ++m) {
        char nm[300];
        std::snprintf(nm, sizeof nm, "%s h%d", name.c_str(), m + 1);
        f.frame[first_frame - 1 + m] = fx_make_frame(r.h[m].data(), (int)r.h[m].size(), r.fs, nm);
    }
    int idx = -1;
    for (int i = 0; i < f.s.n; ++i)
        if (f.s.slot[i].type == kc::kFxHarmonic) idx = i;
    if (idx < 0) idx = fx_add_stage(f.s, kc::kFxHarmonic);
    if (idx < 0) return;
    kc::FxSlot& h = f.s.slot[idx];
    fx_set(h, 0, r.drive_db);
    for (int m = 0; m < kc::kFxHarmonics; ++m) fx_set(h, 1 + m, 1.0f);
    fx_set(h, 5, (float)first_frame);
    fx_set(h, 6, 0.0f);
    h.mix = 1.0f;
    h.on = true;
}

// ---------------------------------------------------------------- feeder
void fx_resample(const std::vector<float>& h, int fs_in, float fs_out, int max_n, std::vector<float>& out) {
    const int n_src = (int)h.size();
    if (n_src == 0) {
        out.clear();
        return;
    }
    if (std::fabs((float)fs_in - fs_out) < 0.5f) {
        out.assign(h.begin(), h.begin() + std::min(n_src, max_n));
        return;
    }
    const double step = (double)fs_in / fs_out;
    const int n = std::clamp((int)((n_src - 1) / step) + 1, 1, max_n);
    out.resize((size_t)n);
    auto at = [&](int i) { return (i < 0 || i >= n_src) ? 0.0f : h[(size_t)i]; };
    for (int k = 0; k < n; ++k) {
        const double x = k * step;
        const int i = (int)x;
        const float t = (float)(x - i);
        const float y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
        out[(size_t)k] = y1 + 0.5f * t * (y2 - y0 + t * (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3 + t * (3.0f * (y1 - y2) + y3 - y0)));
    }
    // An impulse response sampled at a new rate keeps its frequency response
    // if scaled by fs_in / fs_out.
    const float g = (float)(fs_in / fs_out);
    for (float& v : out) v *= g;
}

void FxFeeder::invalidate() {
    last_.clear();
    last_bpm_ = -1.0f;
    for (auto& m : morph_set_) m = false;
    for (auto& m : harm_set_) m = false;
    for (auto& m : morph_) m.reset();
    for (auto& m : harm_) m.reset();
}

bool FxFeeder::feed(const FxState& f, float bpm, kc::FxRack& rack, float fs, int max_frame,
                    std::uint32_t seq) {
    if (fs != fs_) {
        invalidate();
        fs_ = fs;
    }
    scratch_.clear();
    serialize_fx(f, scratch_, false);
    for (int v : {(int)f.s.watched, (int)f.s.listen, (int)std::lround(100.0f * f.s.strike)}) scratch_.push_back((decltype(scratch_)::value_type)v);  // what is not saved
    if (scratch_ != last_ || bpm != last_bpm_ || seq != last_seq_) {
        pub_ = f.s;
        pub_.bpm = bpm > 0.0f ? bpm : 120.0f;
        pub_.auto_seq = last_seq_ = seq;
        rack.mailbox().publish(pub_);
        last_.swap(scratch_);
        last_bpm_ = bpm;
    }
    bool done = true;
    auto load = [&](kc::FxConvBank& bank, int k, const std::shared_ptr<const FxFrame>& want,
                    std::shared_ptr<const FxFrame>& have, bool& set) {
        if (set && have.get() == want.get()) return;
        bool ok;
        if (want && !want->h.empty()) {
            fx_resample(want->h, want->fs, fs, max_frame, tmp_);
            ok = bank.try_load(k, tmp_.data(), (int)tmp_.size());
        } else {
            ok = bank.try_load(k, nullptr, 0);
        }
        if (ok) {
            have = want;
            set = true;
        } else {
            done = false;
        }
    };
    for (int k = 0; k < kc::kFxFrames; ++k) load(rack.morph_bank(), k, f.frame[k], morph_[k], morph_set_[k]);
    int first = 1;
    for (int i = 0; i < f.s.n; ++i)
        if (f.s.slot[i].type == kc::kFxHarmonic) {
            first = (int)fx_get(f.s.slot[i], 5);
            break;
        }
    static const std::shared_ptr<const FxFrame> none;
    for (int o = 0; o < kc::kFxHarmonics; ++o) {
        const int k = first - 1 + o;
        load(rack.harmonic_bank(), o, (k >= 0 && k < kc::kFxFrames) ? f.frame[k] : none, harm_[o], harm_set_[o]);
    }
    return done;
}

}  // namespace kcui
