#include "canvas_model.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <cstdio>

namespace kcui {

// ---------------------------------------------------------------- Params / Canvas
bool Params::operator==(const Params& o) const {
    return mapping == o.mapping && max_len_s == o.max_len_s && decay_s == o.decay_s &&
           predelay_ms == o.predelay_ms && spec_duration_s == o.spec_duration_s &&
           spec_fmin == o.spec_fmin && spec_fmax == o.spec_fmax && spec_snap == o.spec_snap &&
           spec_threshold == o.spec_threshold && son_gamma == o.son_gamma &&
           son_stretch == o.son_stretch && son_carrier == o.son_carrier &&
           son_centric == o.son_centric && cells_per_row == o.cells_per_row &&
           cell_samples == o.cell_samples && tempo_sync == o.tempo_sync &&
           note_div == o.note_div && triplet == o.triplet && bpm == o.bpm &&
           follow_host == o.follow_host && bg_level == o.bg_level &&
           painted_only == o.painted_only && live_on == o.live_on && live_source == o.live_source &&
           live_window_ms == o.live_window_ms && live_update_ms == o.live_update_ms &&
           live_fade_ms == o.live_fade_ms && live_equal_power == o.live_equal_power &&
           live_edge_ms == o.live_edge_ms && live_gate_db == o.live_gate_db && live_mute == o.live_mute &&
           live_instant == o.live_instant && live_instant_blocks == o.live_instant_blocks &&
           midi_on == o.midi_on && ir_source == o.ir_source && file_start_s == o.file_start_s &&
           file_len_s == o.file_len_s && file_reverse == o.file_reverse && canvas_fade_ms == o.canvas_fade_ms &&
           art_motion == o.art_motion && art_ghost == o.art_ghost && art_under == o.art_under &&
           art_partial == o.art_partial && art_gibbs == o.art_gibbs && art_offres == o.art_offres &&
           art_spike == o.art_spike && art_seed == o.art_seed && tone == o.tone && shape == o.shape;
}

bool Params::artefacts_on() const {
    return art_motion > 0.0f || art_ghost != 0.0f || art_under > 1 || art_partial > 0.0f || art_gibbs > 0.0f ||
           art_offres != 0.0f || art_spike > 0.0f;
}

void Layer::zero() {
    re.assign((size_t)NX * NY, 0.0f);
    im.assign((size_t)NX * NY, 0.0f);
}

void Canvas::set_peak() {
    peak = 0.0f;
    for (size_t i = 0; i < bg.re.size(); ++i) peak = std::max(peak, std::hypot(bg.re[i], bg.im[i]));
    if (peak <= 0.0f) peak = 1.0f;
}

// MRI artefacts on a centred grid (k = 0 at (NX/2, NY/2)); rows are the
// phase-encode lines, columns the readout. Each one is what a scanner does
// wrong, done on purpose:
//   motion   - the object moved between lines: every row gets a random
//              phase and a small random shift (a linear phase along x),
//              which smears copies of the picture along y;
//   ghost    - odd and even lines disagree by a fixed phase (EPI): half the
//              picture's energy moves to a copy shifted by half the field;
//   under    - only every R-th line measured: R overlapping copies;
//   partial  - the first lines (one side of k-space) missing: blur along y
//              and phase errors, like partial Fourier without the fix;
//   gibbs    - the outer k-space cut by a circle: ringing near edges;
//   offres   - a quadratic phase across k-space (an unshimmed magnet):
//              blur that grows away from the centre of the picture;
//   spike    - one corrupt sample: stripes over the whole picture.
// In the response these become echoes, gaps, ringing and dispersion.
static void apply_artefacts(const Params& p, float peak, float* re, float* im) {
    const int cx = NX / 2, cy = NY / 2;
    std::mt19937 rng(0x9E3779B9u ^ (unsigned)(p.art_seed * 7919 + 17));
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float pi = 3.14159265358979f;
    auto rot = [&](int i, float a) {
        const float c = std::cos(a), s = std::sin(a);
        const float r = re[i], m = im[i];
        re[i] = r * c - m * s;
        im[i] = r * s + m * c;
    };
    const int R = std::clamp(p.art_under, 1, 8);
    const int miss = (int)(std::clamp(p.art_partial, 0.0f, 0.5f) * NY);
    const float rmax = (1.0f - 0.97f * std::clamp(p.art_gibbs, 0.0f, 1.0f)) * (NX / 2) * 1.4143f;
    const float motion = std::clamp(p.art_motion, 0.0f, 1.0f);
    const float ghost = std::clamp(p.art_ghost, -1.0f, 1.0f) * pi;
    const float offres = std::clamp(p.art_offres, -1.0f, 1.0f) * 6.0f * pi / float(cx * cx);
    for (int y = 0; y < NY; ++y) {
        const int ky = y - cy;
        float* rr = re + (size_t)y * NX;
        float* ri = im + (size_t)y * NX;
        const float m_ph = motion * pi * u(rng), m_shift = motion * 6.0f * u(rng);  // drawn for every row
        if (y < miss || (ky % R) != 0) {
            std::fill(rr, rr + NX, 0.0f);
            std::fill(ri, ri + NX, 0.0f);
            continue;
        }
        const bool odd = (ky & 1) != 0;
        for (int x = 0; x < NX; ++x) {
            const int kx = x - cx;
            const int i = y * NX + x;
            if (p.art_gibbs > 0.0f && std::sqrt(float(kx * kx + ky * ky)) > rmax) {
                re[i] = im[i] = 0.0f;
                continue;
            }
            float a = 0.0f;
            if (motion > 0.0f) a += m_ph + 2.0f * pi * m_shift * kx / NX;
            if (odd) a += ghost;
            if (offres != 0.0f) a += offres * float(kx * kx + ky * ky);
            if (a != 0.0f) rot(i, a);
        }
    }
    if (p.art_spike > 0.0f) {
        // Away from the centre, so it shows as fine stripes, not a level change.
        const float ang = pi * u(rng), rad = (0.15f + 0.3f * (u(rng) + 1.0f)) * cx;
        const int x = std::clamp(cx + (int)(rad * std::cos(ang)), 0, NX - 1);
        const int y = std::clamp(cy + (int)(rad * std::sin(ang)), 0, NY - 1);
        const float a = p.art_spike * peak;
        re[y * NX + x] += a;
    }
}

void composite(const Canvas& c, const Params& p, std::vector<float>& re, std::vector<float>& im) {
    re.resize((size_t)NX * NY);
    im.resize((size_t)NX * NY);
    const float b = p.painted_only ? 0.0f : std::clamp(p.bg_level, 0.0f, 1.0f);
    kc::mix_layers(c.bg.re.data(), c.bg.im.data(), c.paint.re.data(), c.paint.im.data(), b, NX * NY,
                   re.data(), im.data());
    if (p.artefacts_on()) apply_artefacts(p, c.peak, re.data(), im.data());
}

kc::LiveIrParams live_params(const Params& p, float fs) {
    kc::LiveIrParams lp;
    const float w = std::clamp(p.live_window_ms, 5.0f, 1000.0f * kLiveMaxWindowS);
    lp.window = std::max(1, (int)std::lround(w / 1000.0f * fs));
    lp.update = std::max(1, (int)std::lround(std::max(p.live_update_ms, 1.0f) / 1000.0f * fs));
    lp.edge = std::max(0, (int)std::lround(std::max(p.live_edge_ms, 0.0f) / 1000.0f * fs));
    lp.gate_rms = std::pow(10.0f, std::clamp(p.live_gate_db, -120.0f, 0.0f) / 20.0f);
    lp.mute_on_silence = p.live_mute;
    lp.normalize = true;
    return lp;
}

int live_fade_blocks(const Params& p, float fs, int block) {
    return std::max(1, (int)std::lround(std::max(p.live_fade_ms, 0.0f) / 1000.0f * fs / block));
}

int canvas_fade_blocks(float fs, int block, float fade_ms) {
    const float ms = std::clamp(fade_ms, kCanvasFadeMinMs, kCanvasFadeMaxMs);
    return std::max(1, (int)std::lround(0.001 * ms * fs / block));
}

float effective_bpm(const Params& p, float host_bpm) {
    const float b = (p.follow_host && host_bpm > 0.0f) ? host_bpm : p.bpm;
    return std::clamp(b, 20.0f, 400.0f);
}

float cell_spacing(const Params& p, float fs, float host_bpm) {
    if (p.tempo_sync)
        return std::max(1.0f, kc::note_samples(fs, effective_bpm(p, host_bpm), p.note_div, p.triplet));
    return std::clamp(p.cell_samples, 1.0f, std::max(1.0f, 0.1f * fs));
}

kc::CellLayout cell_layout(const Params& p, float fs, float host_bpm) {
    kc::CellLayout lay;
    lay.cells_per_row = p.cells_per_row >= NX ? 0 : p.cells_per_row;
    lay.samples_per_cell = cell_spacing(p, fs, host_bpm);
    return lay;
}

kc::LineOrder raster_order(const Params& p) {
    const bool centric = p.mapping == 1 || (p.mapping == 3 && p.son_centric);
    return centric ? kc::LineOrder::Centric : kc::LineOrder::Linear;
}

static kc::SonifyParams sonify_params(const Params& p) {
    kc::SonifyParams sp;
    sp.order = p.son_centric ? kc::LineOrder::Centric : kc::LineOrder::Linear;
    sp.gamma = p.son_gamma;
    sp.stretch = p.son_stretch;
    sp.carrier_hz = p.son_carrier;
    return sp;
}

float cell_period(const Params& p, float fs, float host_bpm) {
    const kc::CellLayout lay = cell_layout(p, fs, host_bpm);
    return p.mapping == 3 ? kc::sonified_period(sonify_params(p), lay) : lay.samples_per_cell;
}

static int max_ir_len(const Params& p, float fs) {
    const float len_s = p.mapping == 2 ? p.spec_duration_s + p.predelay_ms / 1000.0f : p.max_len_s;
    return std::max(1, std::min(kMaxIrSamples, (int)(len_s * fs)));
}

IrSpan ir_span(const Params& p, float fs, float host_bpm) {
    IrSpan s;
    const double pre = p.predelay_ms / 1000.0 * fs;
    if (p.mapping == 2) {
        s.full = p.spec_duration_s * fs + pre;
    } else {
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        const kc::CellLayout lay = cell_layout(p, fs, host_bpm);
        const int count = kc::layout_count(g, lay);
        const double per = cell_period(p, fs, host_bpm);
        s.full = (count - 1) * per + 1 + pre + (p.mapping == 3 ? 16.0 * p.son_stretch : 0.0);
    }
    s.kept = std::min(s.full, (double)max_ir_len(p, fs));
    return s;
}

// ---------------------------------------------------------------- brushes
const char* brush_name(int t) {
    static const char* n[kBrushTypes] = {"Round", "Spatter", "Fading line", "Harmonic",
                                         "Chord / scale", "Comb", "Image stamp"};
    return t >= 0 && t < kBrushTypes ? n[t] : "?";
}

namespace {
struct ChordDef {
    const char* name;
    int n;
    int s[6];
};
const ChordDef kChords[kChordPresets - 1] = {
    {"Major", 3, {0, 4, 7}},          {"Minor", 3, {0, 3, 7}},
    {"Sus2", 3, {0, 2, 7}},           {"Sus4", 3, {0, 5, 7}},
    {"Dominant 7th", 4, {0, 4, 7, 10}}, {"Major 7th", 4, {0, 4, 7, 11}},
    {"Minor 7th", 4, {0, 3, 7, 10}},  {"Power chord", 3, {0, 7, 12}},
    {"Octaves", 4, {0, 12, 24, 36}}};
}  // namespace

const char* chord_name(int i) {
    if (i >= 0 && i < kChordPresets - 1) return kChords[i].name;
    return "Custom";
}

int chord_intervals(int idx, const char* custom, int* out) {
    if (idx >= 0 && idx < kChordPresets - 1) {
        for (int k = 0; k < kChords[idx].n; ++k) out[k] = kChords[idx].s[k];
        return kChords[idx].n;
    }
    int n = 0;
    const char* p = custom ? custom : "";
    while (*p && n < 16) {
        while (*p && !(*p >= '0' && *p <= '9') && *p != '-') ++p;
        if (!*p) break;
        char* end = nullptr;
        const long v = std::strtol(p, &end, 10);
        if (end == p) { ++p; continue; }
        p = end;
        if (v >= 0 && v <= 48) out[n++] = (int)v;
    }
    return n;
}

// ---------------------------------------------------------------- CanvasModel
CanvasModel::CanvasModel() {
    cv.bg.zero();
    cv.paint.zero();
    cov_.assign(NX * NY, 0.0f);
    phase_.assign(NX * NY, 0.0f);
    load_phantom();
}

void CanvasModel::load_phantom() {
    cv.bg.zero();
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = cv.bg.re.data();
    g.im = cv.bg.im.data();
    kc::Arena none;
    kc::shepp_logan_kspace(g, none);
    cv.set_peak();
    cv.bg_tag = 1;
    touch();
}

void CanvasModel::load_random_phantom(unsigned seed) {
    seed &= 0x3fffffffu;
    cv.bg.zero();
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = cv.bg.re.data();
    g.im = cv.bg.im.data();
    kc::random_phantom_kspace(g, seed);
    cv.set_peak();
    cv.bg_tag = Canvas::kBgTagRandom - (int)seed;
    touch();
}

void CanvasModel::set_background(const std::vector<float>& re, const std::vector<float>& im) {
    cv.bg.re = re;
    cv.bg.im = im;
    cv.bg.re.resize((size_t)NX * NY, 0.0f);
    cv.bg.im.resize((size_t)NX * NY, 0.0f);
    cv.set_peak();
    cv.bg_tag = -1;
    touch();
}

void CanvasModel::clear_paint() {
    cv.paint.zero();
    touch();
}

void CanvasModel::clear_background() {
    cv.bg.zero();  // the 0 dB reference stays where it was
    cv.bg_tag = 0;
    touch();
}

void CanvasModel::push_undo() {
    UndoEntry e;
    e.cv = cv;
    undo_.push_back(std::move(e));
    if (undo_.size() > 30) undo_.erase(undo_.begin());
    redo_.clear();
}

void CanvasModel::push_undo_all() {
    UndoEntry e;
    e.cv = cv;
    e.all = true;
    e.prm = prm;
    e.midi = midi;
    e.fx = fx;
    undo_.push_back(std::move(e));
    if (undo_.size() > 30) undo_.erase(undo_.begin());
    redo_.clear();
}

bool CanvasModel::undo() {
    if (undo_.empty() || stroking_) return false;
    UndoEntry prev = std::move(undo_.back());
    undo_.pop_back();
    UndoEntry cur;
    cur.cv = std::move(cv);
    cur.all = prev.all;
    if (prev.all) {
        cur.prm = prm;
        cur.midi = midi;
        cur.fx = fx;
    }
    redo_.push_back(std::move(cur));
    cv = std::move(prev.cv);
    if (prev.all) {
        prm = std::move(prev.prm);
        midi = std::move(prev.midi);
        fx = std::move(prev.fx);
    }
    touch();
    return true;
}

bool CanvasModel::redo() {
    if (redo_.empty() || stroking_) return false;
    UndoEntry next = std::move(redo_.back());
    redo_.pop_back();
    UndoEntry cur;
    cur.cv = std::move(cv);
    cur.all = next.all;
    if (next.all) {
        cur.prm = prm;
        cur.midi = midi;
        cur.fx = fx;
    }
    undo_.push_back(std::move(cur));
    cv = std::move(next.cv);
    if (next.all) {
        prm = std::move(next.prm);
        midi = std::move(next.midi);
        fx = std::move(next.fx);
    }
    touch();
    return true;
}

bool CanvasModel::coarse_raster() const { return prm.mapping != 2 && prm.cells_per_row < NX; }

void CanvasModel::cell_rect(int gx, int gy, int* x0, int* y0, int* w, int* h) const {
    gx = std::clamp(gx, 0, NX - 1);
    gy = std::clamp(gy, 0, NY - 1);
    if (coarse_raster()) {
        const int bx = NX / std::max(1, prm.cells_per_row), by = NY / std::max(1, prm.cells_per_row);
        *x0 = gx / bx * bx;
        *y0 = gy / by * by;
        *w = bx;
        *h = by;
    } else {
        *x0 = gx;
        *y0 = gy;
        *w = *h = 1;
    }
}

void CanvasModel::set_paint(int i, float re, float im) {
    cv.paint.re[i] = re;
    cv.paint.im[i] = im;
    if (brush.conj_sym) {
        // Hermitian symmetry about the centre keeps the image real.
        const int x = i % NX, y = i / NX;
        const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
        cv.paint.re[j] = re;
        cv.paint.im[j] = -im;
    }
}

// ---------------------------------------------------------------- strokes
void CanvasModel::begin_stroke(float gx, float gy, bool erase) {
    if (stroking_) end_stroke();
    push_undo();
    base_ = cv;
    erase_ = erase;
    stroking_ = true;
    for (int i : touched_) cov_[i] = 0.0f;
    touched_.clear();
    spatter_rng_.seed((unsigned)brush.spatter_seed);
    last_x_ = gx;
    last_y_ = gy;
    dist_ = 0.0f;
    stamp(gx, gy, 0.0f, 1.0f, 0.0f, false);
}

void CanvasModel::stroke_to(float gx, float gy) {
    if (!stroking_) return;
    // Stamp at fixed distances along the path; holding still adds nothing.
    float step = std::max(0.5f, brush.radius * 0.4f);
    if (brush.type == kFadeLine) step = 0.5f;  // every cell gets its own level
    const float dx = gx - last_x_, dy = gy - last_y_;
    const float d = std::sqrt(dx * dx + dy * dy);
    if (d < step) return;
    const int n = (int)(d / step);
    const float ux = dx / d, uy = dy / d;
    for (int k = 1; k <= n; ++k)
        stamp(last_x_ + ux * step * k, last_y_ + uy * step * k, dist_ + step * k, ux, uy, true);
    last_x_ += ux * step * n;
    last_y_ += uy * step * n;
    dist_ += step * n;
}

void CanvasModel::end_stroke() {
    if (!stroking_) return;
    stroking_ = false;
    base_ = Canvas();
}

void CanvasModel::set_stamp(const std::vector<float>& img, int w, int h) {
    if (w <= 0 || h <= 0 || (int)img.size() < w * h) {
        stamp_img_.clear();
        stamp_w_ = stamp_h_ = 0;
        return;
    }
    stamp_img_.assign(img.begin(), img.begin() + (size_t)w * h);
    stamp_w_ = w;
    stamp_h_ = h;
}

void CanvasModel::pitch_rows(float gy, std::vector<int>& rows, std::vector<float>& lv) const {
    rows.clear();
    lv.clear();
    if (prm.mapping != 2) return;
    const kc::AdditiveParams a = additive_params();
    const int cy = std::clamp((int)std::lround(gy), 0, NY - 1);
    const double f0 = kc::additive_row_freq(a, NY, cy);
    const double top = kc::additive_row_freq(a, NY, 0);
    const double half_row = 0.5 * std::log((double)a.f_max / a.f_min) / (NY - 1);
    if (brush.type == kHarmonic) {
        for (int k = 1; k < 4096; ++k) {
            const double f = k * f0;
            if (std::log(f / top) > half_row) break;  // above the top row
            if (brush.harm_odd && k % 2 == 0) continue;
            rows.push_back(k == 1 ? cy : kc::additive_freq_row(a, NY, f));
            lv.push_back(brush.level_db - 20.0f * brush.harm_rolloff * std::log10((float)k));
        }
    } else if (brush.type == kChord) {
        int iv[16];
        const int n = chord_intervals(brush.chord, brush.chord_custom, iv);
        for (int k = 0; k < n; ++k) {
            const double f = f0 * std::pow(2.0, iv[k] / 12.0);
            if (std::log(f / top) > half_row) continue;
            rows.push_back(iv[k] == 0 ? cy : kc::additive_freq_row(a, NY, f));
            lv.push_back(brush.level_db);
        }
    }
}

// Horizontal segments on the given rows: the beat cell when snapping, else
// the brush width around gx.
void CanvasModel::stamp_rows(float gx, const std::vector<int>& rows, const std::vector<float>& lv) {
    int x0, x1;
    if (brush.beat_snap) {
        beat_columns(gx, &x0, &x1);
    } else {
        const int ri = (int)std::floor(brush.radius);
        x0 = std::max(0, (int)std::lround(gx) - ri);
        x1 = std::min(NX - 1, (int)std::lround(gx) + ri);
    }
    const float sigma = std::max(0.5f, brush.radius * 0.5f);
    for (size_t k = 0; k < rows.size(); ++k)
        for (int x = x0; x <= x1; ++x) {
            const float d = brush.beat_snap ? 0.0f : (x - gx);
            const float w = brush.hard ? 1.0f : std::exp(-d * d / (2 * sigma * sigma));
            apply_cell(x, rows[k], brush.strength * w, lv[k]);
        }
}

void CanvasModel::stamp(float gx, float gy, float dist, float ux, float uy, bool has_dir) {
    const float r = brush.radius;
    int type = brush.type;
    if ((type == kHarmonic || type == kChord) && prm.mapping != 2) type = kRound;
    if (type == kStamp && !has_stamp()) type = kRound;
    if (erase_ && type != kComb && type != kSpatter) type = kRound;
    switch (type) {
        case kSpatter: {
            std::uniform_real_distribution<float> u(0.0f, 1.0f);
            for (int k = 0; k < brush.spatter_density; ++k) {
                const float rr = r * std::sqrt(u(spatter_rng_)), th = 6.2831853f * u(spatter_rng_);
                const float lv = brush.level_db + brush.spatter_jitter_db * (2.0f * u(spatter_rng_) - 1.0f);
                stamp_disc(gx + rr * std::cos(th), gy + rr * std::sin(th), brush.spatter_dot,
                           brush.strength, std::min(lv, 0.0f));
            }
            return;
        }
        case kFadeLine: {
            // Level of each cell from its own distance along the stroke:
            // g^n per cell, so a row of cells is h(t) = sum g^n delta(t - n Delta).
            const int ri = (int)std::ceil(r);
            const float sigma = std::max(0.5f, r * 0.5f);
            const int cx = (int)std::lround(gx), cy = (int)std::lround(gy);
            for (int dy = -ri; dy <= ri; ++dy)
                for (int dx = -ri; dx <= ri; ++dx) {
                    const int x = cx + dx, y = cy + dy;
                    if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
                    const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
                    if (d2 > r * r && !(dx == 0 && dy == 0)) continue;
                    const float along = has_dir ? dist + (x - gx) * ux + (y - gy) * uy : 0.0f;
                    const float w = brush.hard ? 1.0f : std::exp(-d2 / (2 * sigma * sigma));
                    apply_cell(x, y, brush.strength * w, brush.level_db - brush.fade_db * std::max(0.0f, along));
                }
            return;
        }
        case kHarmonic:
        case kChord: {
            std::vector<int> rows;
            std::vector<float> lv;
            pitch_rows(gy, rows, lv);
            stamp_rows(gx, rows, lv);
            return;
        }
        case kComb: {
            for (int k = 0; k < std::max(1, brush.comb_count); ++k) {
                const float o = k * brush.comb_spacing;
                const float px = brush.comb_columns ? gx + o : gx, py = brush.comb_columns ? gy : gy + o;
                if (prm.mapping == 2 && brush.beat_snap) {
                    stamp_rows(px, std::vector<int>{std::clamp((int)std::lround(py), 0, NY - 1)},
                               std::vector<float>{brush.level_db});
                } else {
                    stamp_disc(px, py, r, brush.strength, brush.level_db);
                }
            }
            return;
        }
        case kStamp: {
            // The image scaled to the brush square; brightness sets the level.
            const int ri = (int)std::ceil(r);
            const float sigma = std::max(0.5f, r * 0.5f);
            const int cx = (int)std::lround(gx), cy = (int)std::lround(gy);
            const float side = std::max(1.0f, 2.0f * r);
            for (int dy = -ri; dy <= ri; ++dy)
                for (int dx = -ri; dx <= ri; ++dx) {
                    const int x = cx + dx, y = cy + dy;
                    if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
                    const float u = (x - (gx - r)) / side, v = (y - (gy - r)) / side;
                    if (u < 0.0f || v < 0.0f || u >= 1.0f || v >= 1.0f) continue;
                    const int ix = std::min(stamp_w_ - 1, (int)(u * stamp_w_));
                    const int iy = std::min(stamp_h_ - 1, (int)(v * stamp_h_));
                    const float b = stamp_img_[(size_t)iy * stamp_w_ + ix];
                    if (b < 1.0f / 255.0f) continue;
                    const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
                    const float w = brush.hard ? 1.0f : std::exp(-d2 / (2 * sigma * sigma));
                    apply_cell(x, y, brush.strength * w, brush.level_db + 20.0f * std::log10(b));
                }
            return;
        }
        default:
            break;
    }
    if (prm.mapping == 2 && brush.beat_snap) {
        // Fill the whole grid cell (in time) around the cursor, rows within the radius.
        int x0, x1;
        beat_columns(gx, &x0, &x1);
        const int ri = (int)std::ceil(r), cy = (int)std::lround(gy);
        const float sigma = std::max(0.5f, r * 0.5f);
        for (int y = cy - ri; y <= cy + ri; ++y) {
            if (y < 0 || y >= NY) continue;
            const float d = std::fabs(y - gy);
            if (d > r && y != cy) continue;
            const float w = brush.hard ? 1.0f : std::exp(-d * d / (2 * sigma * sigma));
            for (int x = x0; x <= x1; ++x) apply_cell(x, y, brush.strength * w, brush.level_db);
        }
        return;
    }
    stamp_disc(gx, gy, r, brush.strength, brush.level_db);
}

void CanvasModel::stamp_disc(float gx, float gy, float r, float cov, float level_db) {
    const int ri = (int)std::ceil(r);
    const float sigma = std::max(0.5f, r * 0.5f);
    const int cx = (int)std::lround(gx), cy = (int)std::lround(gy);
    for (int dy = -ri; dy <= ri; ++dy) {
        for (int dx = -ri; dx <= ri; ++dx) {
            const int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
            const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
            // The nearest cell is always inside, so tiny brushes never miss.
            if (d2 > r * r && !(dx == 0 && dy == 0)) continue;
            const float w = brush.hard ? 1.0f : std::exp(-d2 / (2 * sigma * sigma));
            apply_cell(x, y, cov * w, level_db);
        }
    }
}

// Sets paint cell (x, y) to its stroke-start value moved toward the target
// by cov, if cov is more than the cell has had in this stroke.
void CanvasModel::apply_cell(int x, int y, float cov, float target_db) {
    const int i = y * NX + x;
    cov = std::min(cov, 1.0f);
    if (cov <= cov_[i]) return;
    if (cov_[i] == 0.0f) {
        touched_.push_back(i);
        std::uniform_real_distribution<float> uphase(-3.14159265f, 3.14159265f);
        // The fading line uses phase 0 so its echoes keep their exact levels
        // in the raster mappings (which take the real part).
        phase_[i] = brush.random_phase && brush.type != kFadeLine ? uphase(rng_) : 0.0f;
    }
    cov_[i] = cov;
    const float br = base_.paint.re[i], bi = base_.paint.im[i];
    float m = std::hypot(br, bi);
    const float ph = m > 0.0f ? std::atan2(bi, br) : phase_[i];
    if (erase_) {
        m *= (1.0f - cov);
        if (brush.erase_bg) {
            cv.bg.re[i] = base_.bg.re[i] * (1.0f - cov);
            cv.bg.im[i] = base_.bg.im[i] * (1.0f - cov);
            if (brush.conj_sym) {
                const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
                cv.bg.re[j] = base_.bg.re[j] * (1.0f - cov);
                cv.bg.im[j] = base_.bg.im[j] * (1.0f - cov);
            }
        }
    } else {
        float db = m > 0.0f ? 20.0f * std::log10(m / cv.peak) : -brush.floor_db;
        db = std::max(db, -brush.floor_db);
        db += cov * (target_db - db);
        m = cv.peak * std::pow(10.0f, db / 20.0f);
    }
    set_paint(i, m * std::cos(ph), m * std::sin(ph));
    touch();
}

// ---------------------------------------------------------------- pencil
void CanvasModel::pencil_down(float gx, float gy) {
    int x0, y0, w, h;
    cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
    bool painted = false;
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
            if (cv.paint.re[y * NX + x] != 0.0f || cv.paint.im[y * NX + x] != 0.0f) painted = true;
    push_undo();
    pencil_ = painted ? -1 : 1;
    pencil_drag(gx, gy);
}

bool CanvasModel::cell_painted(float gx, float gy) const {
    int x0, y0, w, h;
    cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
            if (cv.paint.re[y * NX + x] != 0.0f || cv.paint.im[y * NX + x] != 0.0f) return true;
    return false;
}

void CanvasModel::place_cell(float gx, float gy, bool erase, float level_db, bool undo_step) {
    if (gx < 0 || gy < 0 || gx >= NX || gy >= NY) return;
    int x0, y0, w, h;
    cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
    if (undo_step) push_undo();
    const float m = erase ? 0.0f : cv.peak * std::pow(10.0f, level_db / 20.0f);
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) set_paint(y * NX + x, m, 0.0f);
    touch();
}

void CanvasModel::pencil_drag(float gx, float gy) {
    if (pencil_ == 0 || gx < 0 || gy < 0 || gx >= NX || gy >= NY) return;
    int x0, y0, w, h;
    cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
    // Phase 0: in the raster mappings (real part) the echo has exactly this level.
    const float m = pencil_ > 0 ? cv.peak * std::pow(10.0f, brush.level_db / 20.0f) : 0.0f;
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) set_paint(y * NX + x, m, 0.0f);
    touch();
}

// ---------------------------------------------------------------- spectrogram helpers
kc::AdditiveParams CanvasModel::additive_params() const {
    kc::AdditiveParams a;
    a.duration_s = prm.spec_duration_s;
    a.f_min = prm.spec_fmin;
    a.f_max = prm.spec_fmax;
    a.snap_semitones = prm.spec_snap;
    a.threshold = prm.spec_threshold;
    return a;
}

double CanvasModel::grid_step_s() const {
    double t = 60.0 / effective_bpm(prm, host_bpm) * 4.0 / std::max(1, prm.note_div);
    if (prm.triplet) t *= 2.0 / 3.0;
    return t;
}

void CanvasModel::beat_columns(float x, int* x0, int* x1) const {
    const double dur = std::max(1e-3f, prm.spec_duration_s), T = grid_step_s();
    const double cols_per_s = (NX - 1) / dur;
    const double t = std::clamp((double)x, 0.0, (double)NX - 1) / cols_per_s;
    const double k = std::floor(t / T + 1e-9);
    *x0 = (int)std::ceil(k * T * cols_per_s - 1e-6);
    *x1 = (int)std::ceil((k + 1) * T * cols_per_s - 1e-6) - 1;
    *x0 = std::clamp(*x0, 0, NX - 1);
    *x1 = std::clamp(*x1, *x0, NX - 1);
}

// ---------------------------------------------------------------- echo list
std::vector<Event> CanvasModel::events(int max_events) const {
    std::vector<Event> ev;
    const double pre = prm.predelay_ms / 1000.0;
    const float floor_mag = cv.peak * std::pow(10.0f, -brush.floor_db / 20.0f);
    if (prm.mapping == 2) {
        const kc::AdditiveParams a = additive_params();
        for (int y = 0; y < NY; ++y)
            for (int x = 0; x < NX; ++x) {
                const int i = y * NX + x;
                const float m = std::hypot(cv.paint.re[i], cv.paint.im[i]);
                if (m <= floor_mag) continue;
                Event e;
                e.x = x;
                e.y = y;
                e.time_s = pre + (double)x / (NX - 1) * prm.spec_duration_s;
                e.freq_hz = kc::additive_row_freq(a, NY, y);
                e.level_db = 20.0f * std::log10(m / cv.peak);
                ev.push_back(e);
            }
    } else {
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = const_cast<float*>(cv.paint.re.data());
        g.im = const_cast<float*>(cv.paint.im.data());
        const kc::CellLayout lay = cell_layout(prm, fs, host_bpm);
        const kc::LineOrder o = raster_order(prm);
        std::vector<float> sr(NX * NY), si(NX * NY);
        std::vector<int> order(NY);
        const int count = kc::raster_sequence(g, o, lay, sr.data(), si.data(), order.data());
        const double per = cell_period(prm, fs, host_bpm);
        for (int n = 0; n < count; ++n) {
            const float m = std::hypot(sr[n], si[n]);
            if (m <= floor_mag) continue;
            Event e;
            e.n = n;
            kc::cell_coords(g, o, lay, n, &e.x, &e.y, order.data());
            e.time_s = pre + (double)kc::cell_sample(n, (float)per) / fs;
            e.level_db = 20.0f * std::log10(m / cv.peak);
            ev.push_back(e);
        }
    }
    std::sort(ev.begin(), ev.end(), [](const Event& a, const Event& b) {
        return a.level_db != b.level_db ? a.level_db > b.level_db : a.time_s < b.time_s;
    });
    if ((int)ev.size() > max_events) ev.resize(max_events);
    return ev;
}

void CanvasModel::event_set_level(const Event& e, float db) {
    int x0, y0, w, h;
    cell_rect(e.x, e.y, &x0, &y0, &w, &h);
    push_undo();
    const float g = std::pow(10.0f, (db - e.level_db) / 20.0f);
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) {
            const int i = y * NX + x;
            set_paint(i, cv.paint.re[i] * g, cv.paint.im[i] * g);
        }
    touch();
}

void CanvasModel::move_cell_block(const Event& e, int x1, int y1) {
    int x0, y0, w, h;
    cell_rect(e.x, e.y, &x0, &y0, &w, &h);
    int dx0, dy0, dw, dh;
    cell_rect(x1, y1, &dx0, &dy0, &dw, &dh);
    if (dx0 == x0 && dy0 == y0) return;
    push_undo();
    std::vector<float> br((size_t)w * h), bi((size_t)w * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int i = (y0 + y) * NX + x0 + x;
            br[y * w + x] = cv.paint.re[i];
            bi[y * w + x] = cv.paint.im[i];
            set_paint(i, 0.0f, 0.0f);
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) set_paint((dy0 + y) * NX + dx0 + x, br[y * w + x], bi[y * w + x]);
    touch();
}

void CanvasModel::event_move_time(const Event& e, double t) {
    const double pre = prm.predelay_ms / 1000.0;
    if (prm.mapping == 2) {
        const int x1 = (int)std::lround((t - pre) / std::max(1e-3f, prm.spec_duration_s) * (NX - 1));
        move_cell_block(e, std::clamp(x1, 0, NX - 1), e.y);
        return;
    }
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    const kc::CellLayout lay = cell_layout(prm, fs, host_bpm);
    const int count = kc::layout_count(g, lay);
    const double per = cell_period(prm, fs, host_bpm);
    const int n = std::clamp((int)std::lround((t - pre) * fs / per), 0, count - 1);
    std::vector<int> order(NY);
    int x1, y1;
    kc::cell_coords(g, raster_order(prm), lay, n, &x1, &y1, order.data());
    move_cell_block(e, x1, y1);
}

void CanvasModel::event_move_freq(const Event& e, double f) {
    if (prm.mapping != 2) return;
    move_cell_block(e, e.x, kc::additive_freq_row(additive_params(), NY, f));
}

void CanvasModel::event_delete(const Event& e) {
    int x0, y0, w, h;
    cell_rect(e.x, e.y, &x0, &y0, &w, &h);
    push_undo();
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) set_paint(y * NX + x, 0.0f, 0.0f);
    touch();
}

// ---------------------------------------------------------------- state
// Layout: "KCV1", u32 version, Params fields, u32 n, n floats re, n floats im, peak.
namespace {
struct Writer {
    std::vector<std::uint8_t>& o;
    template <typename T> void put(const T& v) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
        o.insert(o.end(), p, p + sizeof(T));
    }
};
struct Reader {
    const std::uint8_t* p;
    std::size_t n, at = 0;
    template <typename T> bool get(T& v) {
        if (at + sizeof(T) > n) return false;
        std::memcpy(&v, p + at, sizeof(T));
        at += sizeof(T);
        return true;
    }
};
}  // namespace

bool MidiBinding::operator==(const MidiBinding& o) const {
    return on == o.on && src == o.src && num == o.num && num2 == o.num2 && chan == o.chan && action == o.action &&
           lo == o.lo && hi == o.hi && invert == o.invert;
}

// MIDI map: name (u32 length + bytes, at most 63), u32 count (at most 256),
// then per binding u8 on, i32 src, num, num2, chan, action, f32 lo, hi, u8 invert.
void serialize_midi_map(const MidiMap& m, std::vector<std::uint8_t>& out) {
    Writer w{out};
    const std::string name = m.name.substr(0, 63);
    w.put(std::uint32_t(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    const std::uint32_t n = (std::uint32_t)std::min<std::size_t>(m.b.size(), 256);
    w.put(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        const MidiBinding& b = m.b[i];
        w.put(std::uint8_t(b.on));
        w.put(std::int32_t(b.src)); w.put(std::int32_t(b.num)); w.put(std::int32_t(b.num2));
        w.put(std::int32_t(b.chan)); w.put(std::int32_t(b.action));
        w.put(b.lo); w.put(b.hi);
        w.put(std::uint8_t(b.invert));
    }
}

bool deserialize_midi_map(const std::uint8_t* data, std::size_t size, std::size_t* used, MidiMap& m) {
    Reader r{data, size};
    std::uint32_t len = 0, n = 0;
    if (!r.get(len) || len > 63 || r.at + len > size) return false;
    MidiMap out;
    out.name.assign((const char*)data + r.at, len);
    r.at += len;
    if (!r.get(n) || n > 256) return false;
    for (std::uint32_t i = 0; i < n; ++i) {
        MidiBinding b;
        std::uint8_t on = 0, inv = 0;
        std::int32_t v[5];
        if (!(r.get(on) && r.get(v[0]) && r.get(v[1]) && r.get(v[2]) && r.get(v[3]) && r.get(v[4]) && r.get(b.lo) &&
              r.get(b.hi) && r.get(inv)))
            return false;
        b.on = on != 0;
        b.src = v[0]; b.num = v[1]; b.num2 = v[2]; b.chan = v[3]; b.action = v[4];
        b.invert = inv != 0;
        out.b.push_back(b);
    }
    if (used) *used = r.at;
    m = out;
    return true;
}

// Effects rack: "FX01", u32 version 1, i32 n, 8 slots + feedback (i32 type,
// u8 on, f32 mix, 10 f32 p), LFOs (i32 shape, f32 rate, u8 sync, f32 beats),
// envelopes (i32 source, f32 attack, release, gain), 4 f32 macros, 8 mods
// (i32 src, slot, param, f32 amount), curves, maps, i32 kernel n, rank,
// lambda[16], v[16][64], f32 bpm, i32 kernel size, u8 zero mean, then 8
// frames (u32 length, 0 = empty; i32 fs, u32 name length + bytes, f32 peak,
// 16-bit samples), then optionally "FXO1", u8 fast frame changes, and, if any
// is set, "FXO2", 2 f32 LFO offsets, 8 f32 mod offsets (older versions ignore
// what follows the frames), and "FXO3" (see put_fx3).
static void put_slot(Writer& w, const kc::FxSlot& s) {
    w.put(std::int32_t(s.type)); w.put(std::uint8_t(s.on)); w.put(s.mix);
    for (float v : s.p) w.put(v);
}
static void fix_env(kc::FxEnv& e) {
    e.attack_ms = std::isfinite(e.attack_ms) ? std::clamp(e.attack_ms, 0.0f, 60000.0f) : 5.0f;
    e.release_ms = std::isfinite(e.release_ms) ? std::clamp(e.release_ms, 0.0f, 60000.0f) : 150.0f;
    e.gain_db = std::isfinite(e.gain_db) ? std::clamp(e.gain_db, -96.0f, 96.0f) : 0.0f;
}
static bool get_slot(Reader& r, kc::FxSlot& s, bool feedback) {
    std::int32_t t = 0;
    std::uint8_t on = 0;
    if (!r.get(t) || !r.get(on) || !r.get(s.mix)) return false;
    for (float& v : s.p) {
        if (!r.get(v)) return false;
        if (!(v >= 0.0f && v <= 1.0f)) v = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
    }
    if (feedback) t = kc::kFxFeedback;
    else if (t < kc::kFxNone || t >= kc::kFxTypes) t = kc::kFxNone;
    s.type = t;
    s.on = on != 0;
    if (!(s.mix >= 0.0f && s.mix <= 1.0f)) s.mix = 1.0f;
    return true;
}

// "FXO3", u32 size, then u8 version 1, u8 stereo, limiter, f32 width, scene
// glide, LFO restarts (u8 each), cable smoothing (f32 each), steps, f32 scene
// position, and per scene u8 used and, if so, its contents. Only written when
// something differs from what an older project has.
static void put_steps(Writer& w, const kc::FxSteps& q) {
    w.put(std::int32_t(q.n)); w.put(q.beats); w.put(q.glide);
    for (float v : q.v) w.put(v);
}
static float clean(float v, float lo, float hi, float def) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; }
static bool get_steps(Reader& r, kc::FxSteps& q) {
    std::int32_t n = 0;
    if (!r.get(n) || !r.get(q.beats) || !r.get(q.glide)) return false;
    q.n = std::clamp((int)n, 1, kc::kFxSteps);
    q.beats = clean(q.beats, 1.0f / 64.0f, 64.0f, 0.25f);
    q.glide = clean(q.glide, 0.0f, 1.0f, 0.0f);
    for (float& v : q.v) {
        if (!r.get(v)) return false;
        v = clean(v, -1.0f, 1.0f, 0.0f);
    }
    return true;
}
static void put_fx3(Writer& w, const FxState& f) {
    const kc::FxSettings& s = f.s;
    const kc::FxSteps st;
    bool any = f.stereo || f.limiter || s.width != 0.0f || s.scene_pos != 0.0f || f.scene_glide_s != 0.5f;
    for (const auto& l : s.lfo) any |= l.retrig;
    for (const auto& m : s.mod) any |= m.smooth_ms != 0.0f;
    for (const auto& c : s.scene) any |= c.used;
    any |= s.steps.n != st.n || s.steps.beats != st.beats || s.steps.glide != st.glide;
    for (float v : s.steps.v) any |= v != 0.0f;
    if (!any) return;
    std::vector<std::uint8_t> b;
    Writer o{b};
    o.put(std::uint8_t(1)); o.put(std::uint8_t(f.stereo)); o.put(std::uint8_t(f.limiter));
    o.put(s.width); o.put(f.scene_glide_s);
    for (const auto& l : s.lfo) o.put(std::uint8_t(l.retrig));
    for (const auto& m : s.mod) o.put(m.smooth_ms);
    put_steps(o, s.steps);
    o.put(s.scene_pos);
    for (const auto& c : s.scene) {
        o.put(std::uint8_t(c.used));
        if (!c.used) continue;
        o.put(std::int32_t(c.n));
        for (const auto& sl : c.slot) put_slot(o, sl);
        for (const auto& l : c.lfo) {
            o.put(std::int32_t(l.shape)); o.put(l.rate_hz); o.put(std::uint8_t(l.sync)); o.put(l.beats);
            o.put(l.offset); o.put(std::uint8_t(l.retrig));
        }
        for (const auto& e : c.env) {
            o.put(std::int32_t(e.source)); o.put(e.attack_ms); o.put(e.release_ms); o.put(e.gain_db);
        }
        put_steps(o, c.steps);
        for (float m : c.macro) o.put(m);
        for (const auto& m : c.mod) {
            o.put(std::int32_t(m.src)); o.put(std::int32_t(m.slot)); o.put(std::int32_t(m.param));
            o.put(m.amount); o.put(m.offset); o.put(m.smooth_ms);
        }
    }
    w.put(std::uint32_t(0x334F5846));  // "FXO3"
    w.put(std::uint32_t(b.size()));
    w.o.insert(w.o.end(), b.begin(), b.end());
}
static bool get_scene(Reader& r, kc::FxScene& c) {
    std::int32_t a = 0, b = 0, d = 0;
    std::uint8_t u = 0, v = 0;
    if (!r.get(a)) return false;
    c.n = std::clamp((int)a, 0, kc::kFxSlots);
    for (int i = 0; i <= kc::kFxSlots; ++i)
        if (!get_slot(r, c.slot[i], i == kc::kFxSlots)) return false;
    for (auto& l : c.lfo) {
        if (!r.get(a) || !r.get(l.rate_hz) || !r.get(u) || !r.get(l.beats) || !r.get(l.offset) || !r.get(v)) return false;
        l.shape = std::clamp((int)a, 0, kc::kLfoShapes - 1);
        l.rate_hz = clean(l.rate_hz, 0.001f, 50.0f, 1.0f);
        l.sync = u != 0;
        l.beats = clean(l.beats, 1.0f / 16.0f, 256.0f, 4.0f);
        l.offset = clean(l.offset, -1.0f, 1.0f, 0.0f);
        l.retrig = v != 0;
    }
    for (auto& e : c.env) {
        if (!r.get(a) || !r.get(e.attack_ms) || !r.get(e.release_ms) || !r.get(e.gain_db)) return false;
        e.source = std::clamp((int)a, 0, 2);
        fix_env(e);
    }
    if (!get_steps(r, c.steps)) return false;
    for (float& m : c.macro) {
        if (!r.get(m)) return false;
        m = clean(m, 0.0f, 1.0f, 0.0f);
    }
    for (auto& m : c.mod) {
        if (!r.get(a) || !r.get(b) || !r.get(d) || !r.get(m.amount) || !r.get(m.offset) || !r.get(m.smooth_ms)) return false;
        m.src = a >= 0 && a < kc::kModSources ? (int)a : (int)kc::kModNone;
        m.slot = std::clamp((int)b, 0, kc::kFxSlots);
        m.param = std::clamp((int)d, -1, kc::kFxParams - 1);
        m.amount = clean(m.amount, -1.0f, 1.0f, 0.0f);
        m.offset = clean(m.offset, -1.0f, 1.0f, 0.0f);
        m.smooth_ms = clean(m.smooth_ms, 0.0f, 5000.0f, 0.0f);
    }
    c.used = true;
    return true;
}
// Leaves f at its defaults for what is missing or damaged.
static void get_fx3(Reader& r, FxState& f) {
    const std::size_t at = r.at;
    std::uint32_t tag = 0, size = 0;
    if (!r.get(tag) || tag != 0x334F5846 || !r.get(size) || size > r.n - r.at) {
        r.at = at;
        return;
    }
    Reader q{r.p + r.at, size};
    r.at += size;
    kc::FxSettings& s = f.s;
    std::uint8_t ver = 0, st = 0, li = 0, u = 0;
    if (!q.get(ver) || ver < 1 || !q.get(st) || !q.get(li)) return;
    f.stereo = st != 0;
    f.limiter = li != 0;
    if (!q.get(s.width) || !q.get(f.scene_glide_s)) return;
    s.width = clean(s.width, 0.0f, 1.0f, 0.0f);
    f.scene_glide_s = clean(f.scene_glide_s, 0.0f, 30.0f, 0.5f);
    for (auto& l : s.lfo) {
        if (!q.get(u)) return;
        l.retrig = u != 0;
    }
    for (auto& m : s.mod) {
        if (!q.get(m.smooth_ms)) return;
        m.smooth_ms = clean(m.smooth_ms, 0.0f, 5000.0f, 0.0f);
    }
    if (!get_steps(q, s.steps)) {
        s.steps = kc::FxSteps();
        return;
    }
    float pos = 0.0f;
    if (!q.get(pos)) return;
    s.scene_pos = clean(pos, 0.0f, 1.0f, 0.0f);
    for (auto& c : s.scene) {
        if (!q.get(u)) return;
        if (u && !get_scene(q, c)) {
            c = kc::FxScene();
            return;
        }
    }
}

void serialize_fx(const FxState& f, std::vector<std::uint8_t>& out, bool with_frames) {
    Writer w{out};
    const kc::FxSettings& s = f.s;
    w.put(std::uint32_t(0x31305846));  // "FX01"
    w.put(std::uint32_t(1));
    w.put(std::int32_t(s.n));
    for (const auto& sl : s.slot) put_slot(w, sl);
    put_slot(w, s.feedback);
    for (const auto& l : s.lfo) {
        w.put(std::int32_t(l.shape)); w.put(l.rate_hz); w.put(std::uint8_t(l.sync)); w.put(l.beats);
    }
    for (const auto& e : s.env) {
        w.put(std::int32_t(e.source)); w.put(e.attack_ms); w.put(e.release_ms); w.put(e.gain_db);
    }
    for (float m : s.macro) w.put(m);
    for (const auto& m : s.mod) {
        w.put(std::int32_t(m.src)); w.put(std::int32_t(m.slot)); w.put(std::int32_t(m.param)); w.put(m.amount);
    }
    for (const auto& c : s.curve) for (float v : c) w.put(v);
    for (const auto& m : s.map) for (float v : m) w.put(v);
    w.put(std::int32_t(s.kernel_n)); w.put(std::int32_t(s.kernel_rank));
    for (float v : s.kernel_lambda) w.put(v);
    for (const auto& r : s.kernel_v) for (float v : r) w.put(v);
    w.put(s.bpm);
    w.put(std::int32_t(f.kernel_size)); w.put(std::uint8_t(f.kernel_zero_mean));
    for (const auto& fr : f.frame) {
        const std::uint32_t n = (with_frames && fr) ? (std::uint32_t)fr->h.size() : 0u;
        w.put(n);
        if (!n) continue;
        w.put(std::int32_t(fr->fs));
        const std::string name = fr->name.substr(0, 255);
        w.put(std::uint32_t(name.size()));
        out.insert(out.end(), name.begin(), name.end());
        float pk = 0.0f;
        for (float v : fr->h) pk = std::max(pk, std::fabs(v));
        if (pk <= 0.0f) pk = 1.0f;
        w.put(pk);
        for (float v : fr->h) w.put(std::int16_t(std::lround(std::clamp(v / pk, -1.0f, 1.0f) * 32767.0f)));
    }
    w.put(std::uint32_t(0x314F5846));  // "FXO1"
    w.put(std::uint8_t(f.fast_frames));
    bool offsets = false;
    for (const auto& l : s.lfo) offsets |= l.offset != 0.0f;
    for (const auto& m : s.mod) offsets |= m.offset != 0.0f;
    if (offsets) {
        w.put(std::uint32_t(0x324F5846));  // "FXO2"
        for (const auto& l : s.lfo) w.put(l.offset);
        for (const auto& m : s.mod) w.put(m.offset);
    }
    put_fx3(w, f);
}

bool deserialize_fx(const std::uint8_t* data, std::size_t size, std::size_t* used, FxState& out) {
    Reader r{data, size};
    std::uint32_t magic = 0, ver = 0;
    if (!r.get(magic) || magic != 0x31305846 || !r.get(ver) || ver != 1) return false;
    FxState f;
    kc::FxSettings& s = f.s;
    std::int32_t n = 0;
    if (!r.get(n)) return false;
    s.n = std::clamp((int)n, 0, kc::kFxSlots);
    for (auto& sl : s.slot) if (!get_slot(r, sl, false)) return false;
    if (!get_slot(r, s.feedback, true)) return false;
    for (auto& l : s.lfo) {
        std::int32_t sh = 0;
        std::uint8_t sy = 0;
        if (!r.get(sh) || !r.get(l.rate_hz) || !r.get(sy) || !r.get(l.beats)) return false;
        l.shape = std::clamp((int)sh, 0, kc::kLfoShapes - 1);
        l.sync = sy != 0;
        l.rate_hz = std::clamp(std::isfinite(l.rate_hz) ? l.rate_hz : 1.0f, 0.001f, 50.0f);
        l.beats = std::clamp(std::isfinite(l.beats) ? l.beats : 4.0f, 1.0f / 16.0f, 256.0f);
    }
    for (auto& e : s.env) {
        std::int32_t src = 0;
        if (!r.get(src) || !r.get(e.attack_ms) || !r.get(e.release_ms) || !r.get(e.gain_db)) return false;
        e.source = std::clamp((int)src, 0, 2);
        fix_env(e);
    }
    for (float& m : s.macro) {
        if (!r.get(m)) return false;
        m = std::isfinite(m) ? std::clamp(m, 0.0f, 1.0f) : 0.0f;
    }
    for (auto& m : s.mod) {
        std::int32_t src = 0, sl = 0, pa = 0;
        if (!r.get(src) || !r.get(sl) || !r.get(pa) || !r.get(m.amount)) return false;
        m.src = (src >= 0 && src < kc::kModSources) ? (int)src : kc::kModNone;
        m.slot = std::clamp((int)sl, 0, kc::kFxSlots);
        m.param = std::clamp((int)pa, -1, kc::kFxParams - 1);
        m.amount = std::isfinite(m.amount) ? std::clamp(m.amount, -1.0f, 1.0f) : 0.0f;
    }
    for (auto& c : s.curve)
        for (float& v : c) {
            if (!r.get(v)) return false;
            if (!std::isfinite(v)) v = 0.0f;
        }
    for (auto& m : s.map)
        for (float& v : m) {
            if (!r.get(v)) return false;
            v = std::isfinite(v) ? std::clamp(v, -96.0f, 24.0f) : 0.0f;
        }
    std::int32_t kn = 0, kr = 0;
    if (!r.get(kn) || !r.get(kr)) return false;
    s.kernel_n = std::clamp((int)kn, 0, kc::kFxKernelN);
    s.kernel_rank = std::clamp((int)kr, 0, kc::kFxKernelRank);
    auto number = [&](float& v, float most) {
        if (!r.get(v)) return false;
        if (!(std::fabs(v) <= most)) v = 0.0f;
        return true;
    };
    for (float& v : s.kernel_lambda) if (!number(v, 1e3f)) return false;
    for (auto& row : s.kernel_v) for (float& v : row) if (!number(v, 1e3f)) return false;
    if (!r.get(s.bpm)) return false;
    if (!(s.bpm >= 1.0f && s.bpm <= 1000.0f)) s.bpm = 120.0f;
    std::int32_t ks = 16;
    std::uint8_t zm = 1;
    if (!r.get(ks) || !r.get(zm)) return false;
    f.kernel_size = std::clamp((int)ks, 2, kc::kFxKernelN);
    f.kernel_zero_mean = zm != 0;
    for (auto& fr : f.frame) {
        std::uint32_t len = 0;
        if (!r.get(len)) return false;
        if (!len) continue;
        std::int32_t fs = 0;
        std::uint32_t nl = 0;
        float pk = 1.0f;
        if (!r.get(fs) || fs < 1000 || fs > 768000 || !r.get(nl) || nl > 255 || r.n - r.at < nl) return false;
        if (len > (std::uint32_t)(kFxFrameMaxS * fs) + 1) return false;
        auto a = std::make_shared<FxFrame>();
        a->fs = fs;
        a->name.assign((const char*)r.p + r.at, nl);
        r.at += nl;
        if (!r.get(pk)) return false;
        if (!(pk >= 0.0f && pk <= 1e6f)) pk = 1.0f;
        if (r.n - r.at < len * sizeof(std::int16_t)) return false;
        a->h.resize(len);
        for (float& v : a->h) {
            std::int16_t q = 0;
            if (!r.get(q)) return false;
            v = q * (pk / 32767.0f);
        }
        fr = std::move(a);
    }
    // Optional trailer (older states end here).
    if (r.n - r.at >= 5) {
        const std::size_t at = r.at;
        std::uint32_t tag = 0;
        std::uint8_t fast = 0;
        if (r.get(tag) && tag == 0x314F5846 && r.get(fast)) f.fast_frames = fast != 0;
        else r.at = at;
    }
    if (r.n - r.at >= 4 + sizeof(float) * (kc::kFxLfos + kc::kFxModSlots)) {
        const std::size_t at = r.at;
        std::uint32_t tag = 0;
        if (r.get(tag) && tag == 0x324F5846) {
            auto get = [&](float& v) {
                r.get(v);
                v = std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
            };
            for (auto& l : s.lfo) get(l.offset);
            for (auto& m : s.mod) get(m.offset);
        } else {
            r.at = at;
        }
    }
    get_fx3(r, f);
    if (used) *used = r.at;
    out = std::move(f);
    return true;
}

// "SHP1", length, contents: the shape source. Left out when it was never used;
// versions before 0.16 skip it and play the canvas.
static void put_shape(Writer& w, const CanvasModel& m) {
    const ShapeChoice& c = m.prm.shape;
    const kc::FxSettings def;
    if (m.prm.ir_source != 2 && c == ShapeChoice() && !m.cv.mesh && !m.cv.film &&
        std::equal(m.fx.s.shape, m.fx.s.shape + kc::kShapeKnobs, def.shape))
        return;
    std::vector<std::uint8_t> b;
    Writer s{b};
    s.put(std::uint8_t(m.prm.ir_source == 2));
    s.put(std::int32_t(c.a)); s.put(std::int32_t(c.b));
    s.put(std::uint8_t(c.sync)); s.put(c.beats); s.put(std::uint8_t(c.keys));
    s.put(std::uint32_t(kc::kShapeKnobs));
    for (int k = 0; k < kc::kShapeKnobs; ++k) {
        s.put(m.fx.s.shape[k]); s.put(std::int32_t(c.src[k])); s.put(c.amt[k]);
    }
    auto name = [&](const std::string& n) {
        const std::uint32_t l = (std::uint32_t)std::min<std::size_t>(n.size(), 255);
        s.put(l);
        b.insert(b.end(), n.begin(), n.begin() + l);
    };
    const ShapeMesh* q = m.cv.mesh.get();
    s.put(std::uint32_t(q ? q->p.size() / 3 : 0));
    if (q) {
        s.put(std::uint32_t(q->t.size() / 3));
        name(q->name);
        for (std::size_t i = 0; i < q->p.size() / 3 * 3; ++i) s.put(q->p[i]);
        for (std::size_t i = 0; i < q->t.size() / 3 * 3; ++i) s.put(q->t[i]);
    }
    const ShapeFilm* f = m.cv.film.get();
    s.put(std::uint32_t(f ? f->frames : 0));
    if (f) {
        name(f->name);
        b.insert(b.end(), f->px.begin(), f->px.end());
    }
    s.put(std::int32_t(c.scale)); s.put(std::int32_t(c.key));
    w.put(std::uint32_t(0x31504853));
    w.put(std::uint32_t(b.size()));
    w.o.insert(w.o.end(), b.begin(), b.end());
}
static bool get_shape(Reader& r, Params& p, FxState& f, Canvas& c) {
    std::uint32_t tag = 0, len = 0;
    if (!r.get(tag) || tag != 0x31504853) return true;  // something newer: leave it
    if (!r.get(len) || len > r.n - r.at) return false;
    Reader s{r.p + r.at, len};
    r.at += len;
    const ShapeChoice d;
    ShapeChoice& q = p.shape;
    std::uint8_t use = 0, sync = 0, keys = 0;
    std::int32_t a = 0, b = 0;
    std::uint32_t nk = 0, np = 0, nt = 0, nf = 0;
    if (!(s.get(use) && s.get(a) && s.get(b) && s.get(sync) && s.get(q.beats) && s.get(keys) && s.get(nk)) || nk > 1000) return false;
    if (use) p.ir_source = 2;
    q.a = a >= 0 && a < kShapeKinds ? a : d.a;
    q.b = b >= 0 && b < kShapeKinds ? b : d.b;
    q.sync = sync != 0;
    q.keys = keys != 0;
    q.beats = clean(q.beats, 0.0625f, 256.0f, d.beats);
    for (std::uint32_t k = 0; k < nk; ++k) {
        float v = 0.0f, amt = 0.0f;
        std::int32_t src = 0;
        if (!(s.get(v) && s.get(src) && s.get(amt))) return false;
        if (k >= (std::uint32_t)kc::kShapeKnobs) continue;  // of a newer version
        f.s.shape[k] = clean(v, 0.0f, 1.0f, f.s.shape[k]);
        q.src[k] = src >= 0 && src < kc::kModSources ? src : 0;
        q.amt[k] = clean(amt, -1.0f, 1.0f, 0.0f);
    }
    if (nk <= (std::uint32_t)kSkHarmony) f.s.shape[kSkHarmony] = f.s.shape[kSkBloom] = 0.0f;  // as it was
    if (nk <= (std::uint32_t)kSkHit) f.s.shape[kSkHit] = 0.0f;
    auto name = [&](std::string& n) {
        std::uint32_t l = 0;
        if (!s.get(l) || l > 255 || l > s.n - s.at) return false;
        n.assign((const char*)s.p + s.at, l);
        s.at += l;
        return true;
    };
    if (!s.get(np)) return false;
    if (np) {
        auto m = std::make_shared<ShapeMesh>();
        if (np > (std::uint32_t)kMeshMaxVerts || !s.get(nt) || nt > 20000 || !name(m->name) || s.n - s.at < 12u * np + 6u * nt) return false;
        m->p.resize(3 * np);
        m->t.resize(3 * nt);
        for (float& v : m->p) { s.get(v); v = clean(v, -2.0f, 2.0f, 0.0f); }
        for (std::uint16_t& v : m->t) { s.get(v); if (v >= np) v = 0; }
        c.mesh = std::move(m);
    }
    if (!s.get(nf)) return false;
    if (nf) {
        auto m = std::make_shared<ShapeFilm>();
        if (nf > (std::uint32_t)kFilmMax || !name(m->name) || s.n - s.at < (std::size_t)nf * kFilmW * kFilmH) return false;
        m->frames = (int)nf;
        m->px.assign(s.p + s.at, s.p + s.at + (std::size_t)nf * kFilmW * kFilmH);
        c.film = std::move(m);
    }
    std::int32_t scale = 0, key = 0;  // (not in the first files)
    if (s.get(scale) && s.get(key)) {
        q.scale = scale >= 0 && scale < kShapeScales ? scale : d.scale;
        q.key = key >= 0 && key < 12 ? key : d.key;
    }
    return true;
}

void CanvasModel::serialize(std::vector<std::uint8_t>& out) const {
    out.clear();
    Writer w{out};
    w.put(std::uint32_t(0x3156434B));  // "KCV1"
    w.put(std::uint32_t(9));
    const Params& p = prm;
    w.put(p.mapping); w.put(p.max_len_s); w.put(p.decay_s); w.put(p.predelay_ms);
    w.put(p.spec_duration_s); w.put(p.spec_fmin); w.put(p.spec_fmax);
    w.put(std::uint8_t(p.spec_snap)); w.put(p.spec_threshold);
    w.put(p.son_gamma); w.put(p.son_stretch); w.put(p.son_carrier); w.put(std::uint8_t(p.son_centric));
    // version 2 fields
    w.put(p.cells_per_row); w.put(p.cell_samples); w.put(std::uint8_t(p.tempo_sync));
    w.put(p.note_div); w.put(std::uint8_t(p.triplet)); w.put(p.bpm); w.put(std::uint8_t(p.follow_host));
    w.put(p.bg_level); w.put(std::uint8_t(p.painted_only));
    // version 3 fields
    w.put(std::uint8_t(p.live_on)); w.put(p.live_source); w.put(p.live_window_ms);
    w.put(p.live_update_ms); w.put(p.live_fade_ms); w.put(std::uint8_t(p.live_equal_power));
    w.put(p.live_edge_ms); w.put(p.live_gate_db); w.put(std::uint8_t(p.live_mute));
    // version 5 fields (version 4 had KeyStep fields here instead)
    w.put(std::uint8_t(p.midi_on));
    {
        std::vector<std::uint8_t> mm;
        serialize_midi_map(midi, mm);
        w.o.insert(w.o.end(), mm.begin(), mm.end());
    }
    w.put(std::uint32_t(cv.bg.re.size()));
    for (float v : cv.bg.re) w.put(v);
    for (float v : cv.bg.im) w.put(v);
    for (float v : cv.paint.re) w.put(v);
    for (float v : cv.paint.im) w.put(v);
    w.put(cv.peak);
    // version 6 fields (after the canvas)
    w.put(std::uint8_t(p.live_instant)); w.put(p.live_instant_blocks);
    // version 7: audio-file response settings and the clip itself (16-bit,
    // scaled by its peak).
    w.put(p.ir_source == 2 ? 0 : p.ir_source);  // (2: in the shape trailer)
    w.put(p.file_start_s); w.put(p.file_len_s); w.put(std::uint8_t(p.file_reverse));
    const AudioClip* a = cv.clip.get();
    const std::uint32_t na = a ? (std::uint32_t)a->s.size() : 0u;
    w.put(na);
    if (na) {
        w.put(std::int32_t(a->fs));
        w.put(std::uint32_t(a->name.size()));
        w.o.insert(w.o.end(), a->name.begin(), a->name.end());
        float pk = 0.0f;
        for (float v : a->s) pk = std::max(pk, std::fabs(v));
        if (pk <= 0.0f) pk = 1.0f;
        w.put(pk);
        for (float v : a->s) w.put(std::int16_t(std::lround(std::clamp(v / pk, -1.0f, 1.0f) * 32767.0f)));
    }
    // version 8
    w.put(p.canvas_fade_ms);
    // version 9: MRI artefacts, then the effects rack (u32 length + blob).
    w.put(p.art_motion); w.put(p.art_ghost); w.put(p.art_under); w.put(p.art_partial);
    w.put(p.art_gibbs); w.put(p.art_offres); w.put(p.art_spike); w.put(p.art_seed);
    std::vector<std::uint8_t> fb;
    serialize_fx(fx, fb);
    w.put(std::uint32_t(fb.size()));
    w.o.insert(w.o.end(), fb.begin(), fb.end());
    // Optional trailer: background origin tag (older versions ignore it).
    w.put(std::uint32_t(0x31544742));  // "BGT1"
    w.put(std::int32_t(cv.bg_tag));
    w.put(std::uint32_t(0x314E4F54));  // "TON1"
    w.put(p.tone);
    put_shape(w, *this);
}

// Version 1: "KCV1", 1, v1 Params fields, n, re[n], im[n], peak (one layer,
// read as the background). Version 2 adds the spacing/tempo/layer fields
// after the v1 fields and stores background then paint. Version 3 adds the
// live (sidechain) fields after the v2 ones; version 4 the KeyStep fields;
// version 5 replaces those with MIDI on/off and the MIDI mapping; version 6
// adds the instant live mode fields at the end; version 7 the audio-file
// response settings and clip after those; version 8 the change smoothing;
// version 9 the MRI artefacts and the effects rack.
// A damaged project must still play: numbers that make no sense become ones
// that do. The limits are wider than the window's knobs, so nothing valid changes.
static void sanitize(Params& p) {
    const Params d;
    auto fix = [](float& v, float lo, float hi, float def) { v = clean(v, lo, hi, def); };
    p.mapping = std::clamp(p.mapping, 0, 3);
    fix(p.max_len_s, 0.001f, 60.0f, d.max_len_s);
    fix(p.decay_s, 0.0f, 1000.0f, d.decay_s);
    fix(p.predelay_ms, 0.0f, 10000.0f, d.predelay_ms);
    fix(p.spec_duration_s, 0.001f, 60.0f, d.spec_duration_s);
    fix(p.spec_fmin, 1.0f, 100000.0f, d.spec_fmin);
    fix(p.spec_fmax, 1.0f, 100000.0f, d.spec_fmax);
    fix(p.spec_threshold, 0.0f, 1.0f, d.spec_threshold);
    fix(p.son_gamma, 0.001f, 10.0f, d.son_gamma);
    p.son_stretch = std::clamp(p.son_stretch, 1, 256);
    fix(p.son_carrier, 0.0f, 100000.0f, d.son_carrier);
    p.cells_per_row = std::clamp(p.cells_per_row, 1, NX);
    fix(p.cell_samples, 1.0f, 1e6f, d.cell_samples);
    p.note_div = std::clamp(p.note_div, 1, 128);
    fix(p.bpm, 1.0f, 1000.0f, d.bpm);
    fix(p.bg_level, 0.0f, 1.0f, d.bg_level);
    fix(p.live_window_ms, 1.0f, 60000.0f, d.live_window_ms);
    fix(p.live_update_ms, 1.0f, 60000.0f, d.live_update_ms);
    fix(p.live_fade_ms, 0.0f, 60000.0f, d.live_fade_ms);
    fix(p.live_edge_ms, 0.0f, 60000.0f, d.live_edge_ms);
    fix(p.live_gate_db, -200.0f, 0.0f, d.live_gate_db);
    p.live_instant_blocks = std::clamp(p.live_instant_blocks, 2, 1 << 20);
    p.ir_source = std::clamp(p.ir_source, 0, 2);
    fix(p.file_start_s, 0.0f, 1e5f, d.file_start_s);
    fix(p.file_len_s, 0.0f, 1e5f, d.file_len_s);
    fix(p.canvas_fade_ms, kCanvasFadeMinMs, kCanvasFadeMaxMs, d.canvas_fade_ms);
    fix(p.art_motion, 0.0f, 1.0f, 0.0f);
    fix(p.art_ghost, -1.0f, 1.0f, 0.0f);
    fix(p.art_partial, 0.0f, 0.5f, 0.0f);
    fix(p.art_gibbs, 0.0f, 1.0f, 0.0f);
    fix(p.art_offres, -1.0f, 1.0f, 0.0f);
    fix(p.art_spike, 0.0f, 1.0f, 0.0f);
}
static void sanitize(Canvas& c) {
    for (std::vector<float>* l : {&c.bg.re, &c.bg.im, &c.paint.re, &c.paint.im})
        for (float& v : *l) v = clean(v, -1e6f, 1e6f, 0.0f);
    c.peak = clean(c.peak, 1e-9f, 1e9f, 1.0f);
}

bool CanvasModel::deserialize(const std::uint8_t* data, std::size_t size) {
    Reader r{data, size};
    std::uint32_t magic = 0, ver = 0, n = 0;
    if (!r.get(magic) || magic != 0x3156434B || !r.get(ver) || ver < 1 || ver > 9) return false;
    Params p;
    std::uint8_t b1 = 0, b2 = 0;
    bool ok = r.get(p.mapping) && r.get(p.max_len_s) && r.get(p.decay_s) && r.get(p.predelay_ms) &&
              r.get(p.spec_duration_s) && r.get(p.spec_fmin) && r.get(p.spec_fmax) && r.get(b1) &&
              r.get(p.spec_threshold) && r.get(p.son_gamma) && r.get(p.son_stretch) &&
              r.get(p.son_carrier) && r.get(b2);
    if (!ok) return false;
    p.spec_snap = b1 != 0;
    p.son_centric = b2 != 0;
    if (ver >= 2) {
        std::uint8_t ts = 0, tr = 0, fh = 0, po = 0;
        ok = r.get(p.cells_per_row) && r.get(p.cell_samples) && r.get(ts) && r.get(p.note_div) &&
             r.get(tr) && r.get(p.bpm) && r.get(fh) && r.get(p.bg_level) && r.get(po);
        if (!ok) return false;
        p.tempo_sync = ts != 0;
        p.triplet = tr != 0;
        p.follow_host = fh != 0;
        p.painted_only = po != 0;
    }
    if (ver >= 3) {
        std::uint8_t on = 0, ep = 0, mu = 0;
        ok = r.get(on) && r.get(p.live_source) && r.get(p.live_window_ms) && r.get(p.live_update_ms) &&
             r.get(p.live_fade_ms) && r.get(ep) && r.get(p.live_edge_ms) && r.get(p.live_gate_db) &&
             r.get(mu);
        if (!ok) return false;
        p.live_on = on != 0;
        p.live_equal_power = ep != 0;
        p.live_mute = mu != 0;
    }
    MidiMap mm = default_midi_map();
    if (ver == 4) {
        // v0.5 KeyStep 37 mode: on/off, mode, four knob CCs -> a mapping.
        std::uint8_t on = 0;
        std::int32_t mode = 0, cc[4] = {74, 71, 76, 77};
        ok = r.get(on) && r.get(mode) && r.get(cc[0]) && r.get(cc[1]) && r.get(cc[2]) && r.get(cc[3]);
        if (!ok) return false;
        p.midi_on = on != 0;
        const int c4[4] = {cc[0], cc[1], cc[2], cc[3]};
        mm = keystep_mapping(mode, c4);
    } else if (ver >= 5) {
        std::uint8_t on = 0;
        if (!r.get(on)) return false;
        p.midi_on = on != 0;
        std::size_t used = 0;
        if (!deserialize_midi_map(r.p + r.at, r.n - r.at, &used, mm)) return false;
        r.at += used;
    }
    if (!r.get(n) || n != (std::uint32_t)(NX * NY)) return false;
    Canvas c;
    c.bg.zero();
    c.paint.zero();
    for (auto& v : c.bg.re) if (!r.get(v)) return false;
    for (auto& v : c.bg.im) if (!r.get(v)) return false;
    if (ver >= 2) {
        for (auto& v : c.paint.re) if (!r.get(v)) return false;
        for (auto& v : c.paint.im) if (!r.get(v)) return false;
    }
    if (!r.get(c.peak)) return false;
    if (ver >= 6) {
        std::uint8_t in = 0;
        if (!r.get(in) || !r.get(p.live_instant_blocks)) return false;
        p.live_instant = in != 0;
        if (p.live_instant_blocks < 2) p.live_instant_blocks = 2;
    }
    if (ver >= 7) {
        std::uint8_t rv = 0;
        std::uint32_t na = 0;
        if (!r.get(p.ir_source) || !r.get(p.file_start_s) || !r.get(p.file_len_s) || !r.get(rv) || !r.get(na))
            return false;
        p.file_reverse = rv != 0;
        if (na) {
            std::int32_t afs = 0;
            std::uint32_t nl = 0;
            float pk = 1.0f;
            if (!r.get(afs) || afs < 1000 || afs > 768000 || !r.get(nl) || nl > 4096 || r.n - r.at < nl)
                return false;
            if (na > (std::uint32_t)(kClipMaxS * afs) + 1) return false;
            auto a = std::make_shared<AudioClip>();
            a->fs = afs;
            a->name.assign((const char*)r.p + r.at, nl);
            r.at += nl;
            if (!r.get(pk)) return false;
            a->s.resize(na);
            for (auto& v : a->s) {
                std::int16_t q = 0;
                if (!r.get(q)) return false;
                v = q * (pk / 32767.0f);
            }
            c.clip = std::move(a);
        }
    }
    if (ver >= 8) {
        if (!r.get(p.canvas_fade_ms)) return false;
        p.canvas_fade_ms = std::clamp(p.canvas_fade_ms, kCanvasFadeMinMs, kCanvasFadeMaxMs);
    }
    FxState f;
    if (ver >= 9) {
        std::uint32_t fl = 0;
        if (!(r.get(p.art_motion) && r.get(p.art_ghost) && r.get(p.art_under) && r.get(p.art_partial) &&
              r.get(p.art_gibbs) && r.get(p.art_offres) && r.get(p.art_spike) && r.get(p.art_seed) && r.get(fl)))
            return false;
        p.art_under = std::clamp(p.art_under, 1, 8);
        if (fl > r.n - r.at) return false;
        std::size_t used = 0;
        if (!deserialize_fx(r.p + r.at, fl, &used, f)) return false;
        r.at += fl;
    }
    c.bg_tag = -1;
    p.tone = 0.0f;
    if (ver >= 9 && r.n > r.at && r.n - r.at < 8) return false;  // cut short
    if (ver >= 9 && r.n - r.at >= 8) {
        const std::size_t at = r.at;
        std::uint32_t tag_magic = 0;
        std::int32_t tag = -1;
        if (r.get(tag_magic) && tag_magic == 0x31544742 && r.get(tag)) c.bg_tag = tag;
        else r.at = at;
    }
    if (ver >= 9 && r.n > r.at) {
        if (r.n - r.at < 8) return false;
        const std::size_t at = r.at;
        std::uint32_t tone_magic = 0;
        float tone = 0.0f;
        if (r.get(tone_magic) && tone_magic == 0x314E4F54 && r.get(tone)) {
            if (std::isfinite(tone)) p.tone = std::clamp(tone, -1.0f, 1.0f);
        } else {
            r.at = at;
            return false;
        }
    }
    if (ver >= 9 && r.n - r.at >= 8 && !get_shape(r, p, f, c)) return false;
    p.shape_at = shape_now(p.shape, f.s.shape, nullptr, 0.0, -1);
    sanitize(p);
    sanitize(c);
    end_stroke();
    prm = p;
    midi = mm;
    fx = f;
    cv = c;
    undo_.clear();
    redo_.clear();
    touch();
    return true;
}

// ---------------------------------------------------------------- impulse response
// Audio-file response: the chosen part of the clip, resampled to fs
// (Catmull-Rom), optionally reversed, with short edge fades, then the usual
// decay, pre-delay and unit-energy scaling. No clip: a single impulse
// (the effect passes the sound through unchanged).
static void apply_tone(std::vector<float>& h, float tone, float fs, float predelay_ms);
static int build_file_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& h) {
    if (!c.clip || c.clip->s.size() < 2) {
        h.assign(1, 1.0f);
        return 1;
    }
    const AudioClip& a = *c.clip;
    const int n_src = (int)a.s.size();
    const double step = (double)a.fs / fs;  // source samples per output sample
    const double src0 = std::clamp((double)p.file_start_s * a.fs, 0.0, (double)(n_src - 2));
    const int pre = std::clamp((int)(p.predelay_ms * 0.001f * fs + 0.5f), 0, kMaxIrSamples / 2);
    const int avail = std::max(1, (int)((n_src - 1 - src0) / step));
    const int len = std::clamp((int)std::lround(std::max(0.001f, p.file_len_s) * fs), 1,
                               std::min(avail, kMaxIrSamples - pre));
    h.assign((size_t)len + pre, 0.0f);
    auto at = [&](int i) { return a.s[(size_t)std::clamp(i, 0, n_src - 1)]; };
    for (int n = 0; n < len; ++n) {
        const double x = src0 + (p.file_reverse ? (len - 1 - n) : n) * step;
        const int i = (int)x;
        const float t = (float)(x - i);
        const float y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
        h[n] = y1 + 0.5f * t * (y2 - y0 + t * (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3 + t * (3.0f * (y1 - y2) + y3 - y0)));
    }
    // Edge fades so the cut points do not click: 2 ms in, 10 ms out.
    const int fi = std::min(len / 4, (int)(0.002f * fs)), fo = std::min(len / 4, (int)(0.010f * fs));
    for (int n = 0; n < fi; ++n) h[n] *= (float)n / fi;
    for (int n = 0; n < fo; ++n) h[len - 1 - n] *= (float)n / fo;
    kc::ShapeParams s;
    s.fs = fs;
    s.decay_s = p.decay_s;
    s.predelay_s = p.predelay_ms / 1000.0f;
    const int total = kc::shape_ir(h.data(), len, len + pre, s);
    h.resize(std::max(total, 1));
    apply_tone(h, p.tone, fs, p.predelay_ms);
    return (int)h.size();
}

// Brightness: a first-order tilt around 900 Hz, H(s) = (K s + w0) / (s + K w0)
// with K = 9 dB * tone: gain 1 / K far below, 1 at w0, K far above.
static void apply_tone(std::vector<float>& h, float tone, float fs, float predelay_ms) {
    tone = std::clamp(tone, -1.0f, 1.0f);
    const int pre = std::clamp((int)std::lround(predelay_ms * 0.001f * fs), 0, (int)h.size());
    double before = 0.0, after = 0.0;
    for (float v : h) before += (double)v * v;
    if (tone == 0.0f || !(before > 0.0)) return;
    // Room for the filter to ring out after the last echo.
    h.resize(std::min(h.size() + (size_t)(0.005f * fs), std::max(h.size(), (size_t)kMaxIrSamples)), 0.0f);
    const double K = std::pow(10.0, 9.0 * tone / 20.0), w0 = std::tan(3.14159265358979 * 900.0 / fs);
    const double a = 1.0 + K * w0, b0 = (K + w0) / a, b1 = (w0 - K) / a, a1 = (K * w0 - 1.0) / a;
    double x1 = 0.0, y1 = 0.0;
    for (size_t i = (size_t)pre; i < h.size(); ++i) {
        const double x = h[i], y = b0 * x + b1 * x1 - a1 * y1;
        x1 = x;
        y1 = y;
        h[i] = (float)y;
        after += y * y;
    }
    if (after > 0.0 && std::fabs(before - 1.0) < 1e-3) {
        const float g = (float)(1.0 / std::sqrt(after));
        for (float& v : h) v *= g;
    }
}

// A shape, then the same Length, Pre-delay and Tone as everywhere. Its loudness is kept,
// not raised to unit energy: shape_response holds single long notes back.
static int build_shape_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& h, int ear) {
    const int pre = std::clamp((int)(p.predelay_ms * 0.001f * fs + 0.5f), 0, kMaxIrSamples / 2);
    shape_response(p.shape, p.shape_at, c.mesh.get(), c.film.get(), fs, std::min(max_ir_len(p, fs), kMaxIrSamples - pre), h, ear);
    if (p.decay_s > 0.0f && h.size() > 1) {
        double a = 0.0, b = 0.0;
        for (float v : h) a += (double)v * v;
        const double k = std::exp(-1.0 / (p.decay_s * fs));
        double g = 1.0;
        std::size_t n = h.size();
        for (std::size_t i = 0; i < h.size(); ++i, g *= k) {
            h[i] = (float)(h[i] * g);
            b += (double)h[i] * h[i];
            if (g < 1e-4) { n = i + 1; break; }
        }
        h.resize(n);
        const float up = b > 0.0 ? (float)std::sqrt(a / b) : 1.0f;
        for (float& v : h) v *= up;
    }
    if (pre) h.insert(h.begin(), (std::size_t)pre, 0.0f);
    apply_tone(h, p.tone, fs, p.predelay_ms);
    for (float& v : h)
        if (!std::isfinite(v)) v = 0.0f;
    return (int)h.size();
}

int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& h, float host_bpm, int ear) {
    if (p.ir_source == 1) return build_file_ir(c, p, fs, h);
    if (p.ir_source == 2) return build_shape_ir(c, p, fs, h, ear);
    std::vector<int> order(NY);
    std::vector<float> re, im;
    composite(c, p, re, im);
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = re.data();
    g.im = im.data();
    kc::ShapeParams s;
    s.fs = fs;
    s.decay_s = p.decay_s;
    s.predelay_s = p.predelay_ms / 1000.0f;
    const int max_len = max_ir_len(p, fs);
    h.assign((size_t)max_len + 16, 0.0f);
    int len;
    if (p.mapping == 2) {
        kc::AdditiveParams a;
        a.duration_s = p.spec_duration_s;
        a.f_min = p.spec_fmin;
        a.f_max = p.spec_fmax;
        a.snap_semitones = p.spec_snap;
        a.threshold = p.spec_threshold;
        len = kc::additive_ir(g, a, s, h.data(), max_len);
    } else {
        std::vector<float> scratch(2 * NX * NY);
        const kc::CellLayout lay = cell_layout(p, fs, host_bpm);
        if (p.mapping == 3)
            len = kc::sonified_ir_spaced(g, sonify_params(p), lay, s, h.data(), max_len,
                                         scratch.data(), order.data());
        else
            len = kc::raster_ir_spaced(g, raster_order(p), lay, s, h.data(), max_len,
                                       scratch.data(), order.data());
        // Wide spacings leave long silences at the end; they cost CPU and add nothing.
        while (len > 1 && h[len - 1] == 0.0f) --len;
    }
    h.resize(std::max(len, 1));
    apply_tone(h, p.tone, fs, p.predelay_ms);
    for (float& v : h)
        if (!std::isfinite(v)) v = 0.0f;
    return (int)h.size();
}

}  // namespace kcui
