#include "canvas_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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
           painted_only == o.painted_only;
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

void composite(const Canvas& c, const Params& p, std::vector<float>& re, std::vector<float>& im) {
    re.resize((size_t)NX * NY);
    im.resize((size_t)NX * NY);
    const float b = p.painted_only ? 0.0f : std::clamp(p.bg_level, 0.0f, 1.0f);
    kc::mix_layers(c.bg.re.data(), c.bg.im.data(), c.paint.re.data(), c.paint.im.data(), b, NX * NY,
                   re.data(), im.data());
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
    touch();
}

void CanvasModel::set_background(const std::vector<float>& re, const std::vector<float>& im) {
    cv.bg.re = re;
    cv.bg.im = im;
    cv.bg.re.resize((size_t)NX * NY, 0.0f);
    cv.bg.im.resize((size_t)NX * NY, 0.0f);
    cv.set_peak();
    touch();
}

void CanvasModel::clear_paint() {
    cv.paint.zero();
    touch();
}

void CanvasModel::clear_background() {
    cv.bg.zero();  // the 0 dB reference stays where it was
    touch();
}

void CanvasModel::push_undo() {
    undo_.push_back(cv);
    if (undo_.size() > 30) undo_.erase(undo_.begin());
    redo_.clear();
}

bool CanvasModel::undo() {
    if (undo_.empty() || stroking_) return false;
    redo_.push_back(cv);
    cv = undo_.back();
    undo_.pop_back();
    touch();
    return true;
}

bool CanvasModel::redo() {
    if (redo_.empty() || stroking_) return false;
    undo_.push_back(cv);
    cv = redo_.back();
    redo_.pop_back();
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
    last_x_ = gx;
    last_y_ = gy;
    stamp(gx, gy);
}

void CanvasModel::stroke_to(float gx, float gy) {
    if (!stroking_) return;
    // Stamp at fixed distances along the path; holding still adds nothing.
    const float step = std::max(0.5f, brush.radius * 0.4f);
    const float dx = gx - last_x_, dy = gy - last_y_;
    const float d = std::sqrt(dx * dx + dy * dy);
    if (d < step) return;
    const int n = (int)(d / step);
    const float ux = dx / d, uy = dy / d;
    for (int k = 1; k <= n; ++k) stamp(last_x_ + ux * step * k, last_y_ + uy * step * k);
    last_x_ += ux * step * n;
    last_y_ += uy * step * n;
}

void CanvasModel::end_stroke() {
    if (!stroking_) return;
    stroking_ = false;
    base_ = Canvas();
}

void CanvasModel::stamp(float gx, float gy) {
    if (prm.mapping == 2 && brush.beat_snap) {
        // Fill the whole grid cell (in time) around the cursor, rows within the radius.
        int x0, x1;
        beat_columns(gx, &x0, &x1);
        const float r = brush.radius;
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
    stamp_disc(gx, gy, brush.radius, brush.strength, brush.level_db);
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
        phase_[i] = brush.random_phase ? uphase(rng_) : 0.0f;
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

void CanvasModel::serialize(std::vector<std::uint8_t>& out) const {
    out.clear();
    Writer w{out};
    w.put(std::uint32_t(0x3156434B));  // "KCV1"
    w.put(std::uint32_t(2));
    const Params& p = prm;
    w.put(p.mapping); w.put(p.max_len_s); w.put(p.decay_s); w.put(p.predelay_ms);
    w.put(p.spec_duration_s); w.put(p.spec_fmin); w.put(p.spec_fmax);
    w.put(std::uint8_t(p.spec_snap)); w.put(p.spec_threshold);
    w.put(p.son_gamma); w.put(p.son_stretch); w.put(p.son_carrier); w.put(std::uint8_t(p.son_centric));
    // version 2 fields
    w.put(p.cells_per_row); w.put(p.cell_samples); w.put(std::uint8_t(p.tempo_sync));
    w.put(p.note_div); w.put(std::uint8_t(p.triplet)); w.put(p.bpm); w.put(std::uint8_t(p.follow_host));
    w.put(p.bg_level); w.put(std::uint8_t(p.painted_only));
    w.put(std::uint32_t(cv.bg.re.size()));
    for (float v : cv.bg.re) w.put(v);
    for (float v : cv.bg.im) w.put(v);
    for (float v : cv.paint.re) w.put(v);
    for (float v : cv.paint.im) w.put(v);
    w.put(cv.peak);
}

// Version 1: "KCV1", 1, v1 Params fields, n, re[n], im[n], peak (one layer,
// read as the background). Version 2 adds the spacing/tempo/layer fields
// after the v1 fields and stores background then paint.
bool CanvasModel::deserialize(const std::uint8_t* data, std::size_t size) {
    Reader r{data, size};
    std::uint32_t magic = 0, ver = 0, n = 0;
    if (!r.get(magic) || magic != 0x3156434B || !r.get(ver) || (ver != 1 && ver != 2)) return false;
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
    end_stroke();
    prm = p;
    cv = c;
    undo_.clear();
    redo_.clear();
    touch();
    return true;
}

// ---------------------------------------------------------------- impulse response
int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& h, float host_bpm) {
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
    return (int)h.size();
}

}  // namespace kcui
