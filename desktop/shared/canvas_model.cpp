#include "canvas_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <sstream>

namespace kcui {

static const float kPiF = 3.14159265358979f;

const char* const kCellNoteNames[kNumCellNotes] = {"1/4",   "1/8",   "1/16",   "1/32",
                                                   "1/4 T", "1/8 T", "1/16 T", "1/32 T"};
const double kCellNoteBeats[kNumCellNotes] = {1.0,       0.5,       0.25,       0.125,
                                              2.0 / 3.0, 1.0 / 3.0, 1.0 / 6.0, 1.0 / 12.0};
const int kCellGrids[kNumCellGrids] = {16, 32, 64, 128, 256};

const char* const kToolNames[kToolCount] = {"Round", "Pencil", "Spatter", "Fading line",
                                            "Harmonic", "Chord / scale", "Comb", "Image stamp"};

const char* const kChordNames[kNumChords] = {"Major", "Minor", "Sus2", "Sus4", "Dominant 7th",
                                             "Major 7th", "Minor 7th", "Power chord", "Octaves",
                                             "Custom"};

std::vector<int> chord_semitones(int c, const char* custom) {
    static const std::vector<int> sets[kNumChords - 1] = {
        {0, 4, 7}, {0, 3, 7}, {0, 2, 7}, {0, 5, 7}, {0, 4, 7, 10},
        {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 7, 12}, {0, 12, 24, 36}};
    if (c >= 0 && c < kNumChords - 1) return sets[c];
    std::vector<int> v;
    std::string t(custom ? custom : "");
    for (char& ch : t) if (ch == ',' || ch == ';') ch = ' ';
    std::istringstream ss(t);
    int x;
    while (ss >> x) if (x >= -48 && x <= 96 && v.size() < 24) v.push_back(x);
    if (v.empty()) v.push_back(0);
    return v;
}

// ---------------------------------------------------------------- Params
bool Params::operator!=(const Params& o) const {
    return mapping != o.mapping || max_len_s != o.max_len_s || decay_s != o.decay_s ||
           predelay_ms != o.predelay_ms || spec_duration_s != o.spec_duration_s ||
           spec_fmin != o.spec_fmin || spec_fmax != o.spec_fmax || spec_snap != o.spec_snap ||
           spec_threshold != o.spec_threshold || son_gamma != o.son_gamma ||
           son_stretch != o.son_stretch || son_carrier != o.son_carrier ||
           son_centric != o.son_centric || cell_samples != o.cell_samples ||
           cell_sync != o.cell_sync || cell_note != o.cell_note || bpm != o.bpm ||
           cell_grid != o.cell_grid || bg_level != o.bg_level || painted_only != o.painted_only;
}

double Params::spacing(float fs, float bpm_now) const {
    double d = cell_samples;
    if (cell_sync && bpm_now > 0.0f) d = fs * 60.0 / bpm_now * kCellNoteBeats[cell_note];
    return d >= 1.0 ? d : 1.0;  // NaN -> 1
}

kc::AdditiveParams Params::additive() const {
    kc::AdditiveParams a;
    a.duration_s = spec_duration_s;
    a.f_min = spec_fmin;
    a.f_max = spec_fmax;
    a.snap_semitones = spec_snap;
    a.threshold = spec_threshold;
    return a;
}

// ---------------------------------------------------------------- Canvas
Canvas::Canvas()
    : bg_re(NX * NY, 0.0f), bg_im(NX * NY, 0.0f), pt_re(NX * NY, 0.0f), pt_im(NX * NY, 0.0f) {}

void Canvas::set_peak() {
    peak = 0.0f;
    for (size_t i = 0; i < bg_re.size(); ++i) peak = std::max(peak, std::hypot(bg_re[i], bg_im[i]));
    if (peak <= 0.0f) peak = 1.0f;
}

void Canvas::composite(float b, std::vector<float>& re, std::vector<float>& im) const {
    re.resize(bg_re.size());
    im.resize(bg_im.size());
    for (size_t i = 0; i < re.size(); ++i) {
        re[i] = b * bg_re[i] + pt_re[i];
        im[i] = b * bg_im[i] + pt_im[i];
    }
}

bool Canvas::operator==(const Canvas& o) const {
    return peak == o.peak && bg_re == o.bg_re && bg_im == o.bg_im && pt_re == o.pt_re &&
           pt_im == o.pt_im;
}

// ---------------------------------------------------------------- model
CanvasModel::CanvasModel() : stroke_w_(NX * NY, 0.0f) { load_phantom(); }

void CanvasModel::load_phantom() {
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = cv.bg_re.data();
    g.im = cv.bg_im.data();
    kc::Arena none;
    kc::shepp_logan_kspace(g, none);
    cv.set_peak();
    touch();
}

void CanvasModel::set_background(const std::vector<float>& re, const std::vector<float>& im) {
    cv.bg_re = re;
    cv.bg_im = im;
    cv.bg_re.resize(NX * NY, 0.0f);
    cv.bg_im.resize(NX * NY, 0.0f);
    cv.set_peak();
    touch();
}

void CanvasModel::clear_paint() {
    std::fill(cv.pt_re.begin(), cv.pt_re.end(), 0.0f);
    std::fill(cv.pt_im.begin(), cv.pt_im.end(), 0.0f);
    touch();
}

void CanvasModel::clear_all() {
    std::fill(cv.bg_re.begin(), cv.bg_re.end(), 0.0f);
    std::fill(cv.bg_im.begin(), cv.bg_im.end(), 0.0f);
    clear_paint();
}

void CanvasModel::push_undo() {
    undo_.push_back(cv);
    if (undo_.size() > 30) undo_.erase(undo_.begin());
    redo_.clear();
}

bool CanvasModel::undo() {
    if (undo_.empty() || stroke_) return false;
    redo_.push_back(cv);
    cv = undo_.back();
    undo_.pop_back();
    touch();
    return true;
}

bool CanvasModel::redo() {
    if (redo_.empty() || stroke_) return false;
    undo_.push_back(cv);
    cv = redo_.back();
    redo_.pop_back();
    touch();
    return true;
}

void CanvasModel::clear_history() {
    undo_.clear();
    redo_.clear();
}

// ---------------------------------------------------------------- grid helpers
void CanvasModel::row_order(std::vector<int>& order) const {
    const int rows = NY / cell_size();
    order.resize(rows);
    kc::line_order(prm.centric() ? kc::LineOrder::Centric : kc::LineOrder::Linear, rows, order.data());
}

double CanvasModel::cell_time_s(int cx, int cy, float fs) const {
    std::vector<int> order;
    row_order(order);
    int row = 0;
    for (int k = 0; k < (int)order.size(); ++k) if (order[k] == cy) row = k;
    const long long n = (long long)row * prm.cells_per_row() + cx;
    const int U = prm.mapping == 3 ? prm.son_stretch : 1;
    const double pos = (double)std::llround(n * prm.spacing(fs, bpm())) * U;
    return pos / fs + prm.predelay_ms / 1000.0;
}

float CanvasModel::beat_x(double beat) const {
    const double t = beat * 60.0 / bpm();
    return (float)(t / prm.spec_duration_s * (NX - 1));
}

float CanvasModel::snap_x(float gx) const {
    const double beat_s = 60.0 / bpm();
    const double t = gx / (NX - 1) * prm.spec_duration_s;
    return beat_x(std::round(t / beat_s));
}

void CanvasModel::block_mean(int grid, int cx, int cy, float* re, float* im) const {
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = const_cast<float*>(cv.pt_re.data());
    g.im = const_cast<float*>(cv.pt_im.data());
    kc::cell_value(g, grid, cx, cy, re, im);
}

// Fills cell (cx, cy) of a grid with one value (paint layer).
void CanvasModel::set_block(int grid, int cx, int cy, float re, float im) {
    const int b = NX / grid;
    for (int y = cy * b; y < (cy + 1) * b; ++y)
        for (int x = cx * b; x < (cx + 1) * b; ++x) {
            if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
            const int i = y * NX + x;
            cv.pt_re[i] = re;
            cv.pt_im[i] = im;
            if (brush.conj_sym) {
                const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
                cv.pt_re[j] = re;
                cv.pt_im[j] = -im;
            }
        }
    touch();
}

// ---------------------------------------------------------------- strokes
// Phase for a cell that was empty at stroke start: a hash of the cell and
// the stroke, so recomputing the cell later in the same stroke keeps it.
float CanvasModel::stroke_phase(int i) const {
    if (!brush.random_phase) return 0.0f;
    std::uint32_t h = (std::uint32_t)i * 2654435761u ^ (stroke_seed_ * 2246822519u + 0x9E3779B9u);
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    h ^= h >> 16;
    return ((float)(h & 0xFFFFFF) / (float)0x1000000 * 2.0f - 1.0f) * kPiF;
}

void CanvasModel::stroke_begin(float gx, float gy, bool erase) {
    push_undo();
    base_ = cv;
    std::fill(stroke_w_.begin(), stroke_w_.end(), 0.0f);
    stroke_ = true;
    erase_ = erase;
    ++stroke_seed_;
    step_ = 0;
    const int t = brush.tool;
    zero_phase_ = t == kToolPencil || t == kToolFadeLine || t == kToolComb;
    fade_k_ = 0;
    fade_seen_.clear();
    const int row = std::clamp((int)std::lround(gy), 0, NY - 1);
    f0_ = kc::additive_row_freq(prm.additive(), NY, row);
    if (prm.mapping == 2 && brush.snap_beats) gx = snap_x(gx);
    last_gx_ = gx;
    last_gy_ = gy;
    stamp(gx, gy);
}

float CanvasModel::stroke_step() const {
    const float r = brush.radius;
    const int cs = prm.mapping == 2 ? 1 : cell_size();
    switch (brush.tool) {
        case kToolSpatter: return std::max(1.0f, r * 0.5f);
        case kToolFadeLine:
        case kToolComb: return 0.5f * cs;
        case kToolHarmonic:
        case kToolChord: return std::max(0.5f, r * 0.4f);
        case kToolStamp: return std::max(1.0f, 2.0f * r);
        default: return std::max(0.5f, r * 0.4f);
    }
}

// Stamps are placed every `step` cells along the path. Holding the mouse
// still places none, so time spent on a cell does not matter.
void CanvasModel::stroke_to(float gx, float gy) {
    if (!stroke_) return;
    const float step = stroke_step();
    const float dx = gx - last_gx_, dy = gy - last_gy_;
    const float d = std::sqrt(dx * dx + dy * dy);
    // Cell tools also paint the cell under the mouse, so a stroke ends on
    // the cell where the button is released.
    const bool cell_tool = brush.tool == kToolFadeLine || brush.tool == kToolComb;
    if (d < step) {
        if (cell_tool) stamp(prm.mapping == 2 && brush.snap_beats ? snap_x(gx) : gx, gy);
        return;
    }
    const int n = (int)(d / step);
    for (int k = 1; k <= n; ++k) {
        float x = last_gx_ + dx * (k * step / d), y = last_gy_ + dy * (k * step / d);
        if (prm.mapping == 2 && brush.snap_beats) x = snap_x(x);
        stamp(x, y);
    }
    last_gx_ += dx * (n * step / d);
    last_gy_ += dy * (n * step / d);
    if (cell_tool) stamp(prm.mapping == 2 && brush.snap_beats ? snap_x(gx) : gx, gy);
}

void CanvasModel::stroke_end() { stroke_ = false; }

void CanvasModel::stamp_round(float gx, float gy, float r, float w, float level_db, bool hard) {
    const int ri = (int)std::ceil(r);
    const float sigma = std::max(0.5f, r * 0.5f);
    const int cx = (int)std::lround(gx), cy = (int)std::lround(gy);
    for (int dy = -ri; dy <= ri; ++dy) {
        for (int dx = -ri; dx <= ri; ++dx) {
            const int x = cx + dx, y = cy + dy;
            const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
            if (d2 > r * r && !(dx == 0 && dy == 0)) continue;
            const float fall = hard ? 1.0f : std::exp(-d2 / (2 * sigma * sigma));
            apply_cell(x, y, w * fall, level_db);
        }
    }
}

// Horizontal segments one row high (harmonic and chord brushes): width
// 2 * radius around gx, falloff along x unless hard.
void CanvasModel::stamp_rows(float gx, const std::vector<int>& rows, const std::vector<float>& levels) {
    const float r = brush.radius;
    const int ri = (int)std::ceil(r);
    const float sigma = std::max(0.5f, r * 0.5f);
    const int cx = (int)std::lround(gx);
    for (size_t k = 0; k < rows.size(); ++k) {
        for (int dx = -ri; dx <= ri; ++dx) {
            const int x = cx + dx;
            const float d = std::fabs(x - gx);
            if (d > r && dx != 0) continue;
            const float fall = brush.hard ? 1.0f : std::exp(-d * d / (2 * sigma * sigma));
            apply_cell(x, rows[k], brush.strength * fall, levels[k]);
        }
    }
}

// Every canvas cell of cell (cx, cy) in a grid of `grid` cells per row.
void CanvasModel::fill_cell(int grid, int cx, int cy, float w, float level_db) {
    const int b = NX / grid;
    for (int y = cy * b; y < (cy + 1) * b; ++y)
        for (int x = cx * b; x < (cx + 1) * b; ++x) apply_cell(x, y, w, level_db);
}

void CanvasModel::stamp(float gx, float gy) {
    const Brush& B = brush;
    const int grid = prm.mapping == 2 ? NX : prm.cells_per_row();
    const int cs = NX / grid;
    const int cx = (int)std::floor((gx + 0.5f) / cs), cy = (int)std::floor((gy + 0.5f) / cs);
    switch (B.tool) {
        case kToolSpatter: {
            std::mt19937 rng((std::uint32_t)B.sp_seed * 1000003u + stroke_seed_ * 7919u + step_);
            std::uniform_real_distribution<float> u(0.0f, 1.0f);
            for (int k = 0; k < B.sp_density; ++k) {
                const float rr = B.radius * std::sqrt(u(rng)), th = 2.0f * kPiF * u(rng);
                const float lvl = B.level_db + B.sp_jitter_db * (2.0f * u(rng) - 1.0f);
                stamp_round(gx + rr * std::cos(th), gy + rr * std::sin(th), B.sp_dot, B.strength, lvl, B.hard);
            }
            break;
        }
        case kToolFadeLine: {
            // Each new cell is one step further down; cells already
            // painted in this stroke keep their level.
            if (cx < 0 || cy < 0 || cx >= grid || cy >= NY / cs) break;
            const int id = cy * grid + cx;
            if (std::find(fade_seen_.begin(), fade_seen_.end(), id) != fade_seen_.end()) break;
            fade_seen_.push_back(id);
            fill_cell(grid, cx, cy, B.strength, B.level_db - B.fade_db * (float)fade_k_);
            ++fade_k_;
            break;
        }
        case kToolHarmonic: {
            const kc::AdditiveParams a = prm.additive();
            std::vector<int> rows;
            std::vector<float> levels;
            for (int k = 1; k <= B.harm_max; ++k) {
                if (B.harm_odd && k % 2 == 0) continue;
                const double row = kc::additive_freq_row(a, NY, k * f0_);
                if (row < -0.5) break;  // above the top row
                rows.push_back(std::clamp((int)std::lround(row), 0, NY - 1));
                levels.push_back(B.level_db - 20.0f * B.harm_p * std::log10((float)k));
            }
            stamp_rows(gx, rows, levels);
            break;
        }
        case kToolChord: {
            const kc::AdditiveParams a = prm.additive();
            std::vector<int> rows;
            std::vector<float> levels;
            for (int st : chord_semitones(B.chord, B.chord_custom)) {
                const double row = kc::additive_freq_row(a, NY, f0_ * std::pow(2.0, st / 12.0));
                if (row < -0.5 || row > NY - 0.5) continue;
                rows.push_back((int)std::lround(row));
                levels.push_back(B.level_db);
            }
            stamp_rows(gx, rows, levels);
            break;
        }
        case kToolComb: {
            // Raster: teeth along x (regular echoes); spectrogram: along y,
            // upwards (evenly spaced pitch rows).
            const bool vertical = prm.mapping == 2;
            for (int t = 0; t < B.comb_count; ++t) {
                const int x = vertical ? cx : cx + t * B.comb_spacing;
                const int y = vertical ? cy - t * B.comb_spacing : cy;
                if (x < 0 || y < 0 || x >= grid || y >= NY / cs) continue;
                fill_cell(grid, x, y, B.strength, B.level_db);
            }
            break;
        }
        case kToolStamp: {
            if (stamp_w_ <= 0) break;
            // Fit the image into a square of 2 * radius cells, keep its
            // aspect, and average the source pixels under each cell.
            const float D = std::max(1.0f, 2.0f * B.radius);
            const float scale = D / (float)std::max(stamp_w_, stamp_h_);  // cells per pixel
            const float w = stamp_w_ * scale, h = stamp_h_ * scale;
            const int x0 = (int)std::lround(gx - w * 0.5f), y0 = (int)std::lround(gy - h * 0.5f);
            const int nw = std::max(1, (int)std::lround(w)), nh = std::max(1, (int)std::lround(h));
            for (int j = 0; j < nh; ++j) {
                for (int i = 0; i < nw; ++i) {
                    const int sx0 = (int)std::floor(i * (float)stamp_w_ / nw);
                    const int sx1 = std::max(sx0 + 1, (int)std::floor((i + 1) * (float)stamp_w_ / nw));
                    const int sy0 = (int)std::floor(j * (float)stamp_h_ / nh);
                    const int sy1 = std::max(sy0 + 1, (int)std::floor((j + 1) * (float)stamp_h_ / nh));
                    double acc = 0.0;
                    for (int sy = sy0; sy < sy1; ++sy)
                        for (int sx = sx0; sx < sx1; ++sx) acc += stamp_img_[(size_t)sy * stamp_w_ + sx];
                    const float br = (float)(acc / ((sx1 - sx0) * (sy1 - sy0)));
                    if (br <= 1.0f / 512.0f) continue;
                    apply_cell(x0 + i, y0 + j, B.strength, B.level_db + 20.0f * std::log10(std::min(br, 1.0f)));
                }
            }
            break;
        }
        default:
            stamp_round(gx, gy, B.radius, B.strength, B.level_db, B.hard);
            break;
    }
    ++step_;
    touch();
}

std::vector<int> CanvasModel::brush_rows(float gy) const {
    const kc::AdditiveParams a = prm.additive();
    const double f0 = kc::additive_row_freq(a, NY, std::clamp((int)std::lround(gy), 0, NY - 1));
    std::vector<int> rows;
    if (brush.tool == kToolHarmonic) {
        for (int k = 1; k <= brush.harm_max; ++k) {
            if (brush.harm_odd && k % 2 == 0) continue;
            const double row = kc::additive_freq_row(a, NY, k * f0);
            if (row < -0.5) break;
            rows.push_back(std::clamp((int)std::lround(row), 0, NY - 1));
        }
    } else if (brush.tool == kToolChord) {
        for (int st : chord_semitones(brush.chord, brush.chord_custom)) {
            const double row = kc::additive_freq_row(a, NY, f0 * std::pow(2.0, st / 12.0));
            if (row >= -0.5 && row <= NY - 0.5) rows.push_back((int)std::lround(row));
        }
    }
    return rows;
}

void CanvasModel::set_stamp(const std::vector<float>& img, int w, int h) {
    if (w <= 0 || h <= 0 || img.size() < (size_t)w * h) {
        stamp_img_.clear();
        stamp_w_ = stamp_h_ = 0;
        return;
    }
    stamp_img_.assign(img.begin(), img.begin() + (size_t)w * h);
    stamp_w_ = w;
    stamp_h_ = h;
}

// Sets cell (x, y) of the paint layer from its stroke-start value with
// weight w, if w is more than this stroke has given it so far.
void CanvasModel::apply_cell(int x, int y, float w, float level_db) {
    if (x < 0 || y < 0 || x >= NX || y >= NY) return;
    const int i = y * NX + x;
    w = std::min(w, 1.0f);
    if (w <= stroke_w_[i]) return;
    stroke_w_[i] = w;
    const int j = ((NY - y) % NY) * NX + (NX - x) % NX;  // conjugate position
    const float m0 = std::hypot(base_.pt_re[i], base_.pt_im[i]);
    float m, ph;
    if (erase_) {
        m = m0 * (1.0f - w);
        ph = std::atan2(base_.pt_im[i], base_.pt_re[i]);
        if (brush.erase_bg) {
            cv.bg_re[i] = base_.bg_re[i] * (1.0f - w);
            cv.bg_im[i] = base_.bg_im[i] * (1.0f - w);
            if (brush.conj_sym) {
                cv.bg_re[j] = cv.bg_re[i];
                cv.bg_im[j] = -cv.bg_im[i];
            }
        }
    } else {
        ph = m0 > 0.0f ? std::atan2(base_.pt_im[i], base_.pt_re[i]) : (zero_phase_ ? 0.0f : stroke_phase(i));
        float db = m0 > 0.0f ? 20.0f * std::log10(m0 / cv.peak) : -brush.floor_db;
        db = std::max(db, -brush.floor_db);
        db += w * (level_db - db);
        m = cv.peak * std::pow(10.0f, db / 20.0f);
    }
    cv.pt_re[i] = m * std::cos(ph);
    cv.pt_im[i] = m * std::sin(ph);
    if (brush.conj_sym) {
        // Hermitian symmetry about the centre keeps the image real.
        cv.pt_re[j] = cv.pt_re[i];
        cv.pt_im[j] = -cv.pt_im[i];
        stroke_w_[j] = std::max(stroke_w_[j], w);
    }
}

void CanvasModel::pencil_click(float gx, float gy) {
    const int grid = prm.mapping == 2 ? NX : prm.cells_per_row();
    const int b = NX / grid;
    const int cx = (int)std::floor((gx + 0.5f) / b), cy = (int)std::floor((gy + 0.5f) / b);
    if (cx < 0 || cy < 0 || cx >= grid || cy >= NY / b) return;
    push_undo();
    float re, im;
    block_mean(grid, cx, cy, &re, &im);
    const float thr = cv.peak * std::pow(10.0f, -brush.floor_db / 20.0f);
    if (std::hypot(re, im) > thr) set_block(grid, cx, cy, 0.0f, 0.0f);
    else set_block(grid, cx, cy, cv.peak * std::pow(10.0f, brush.level_db / 20.0f), 0.0f);
}

// ---------------------------------------------------------------- echo list
std::vector<Event> CanvasModel::events(float fs, int max) const {
    std::vector<Event> ev;
    const bool spec = prm.mapping == 2;
    const int grid = spec ? NX : prm.cells_per_row();
    const int rows = NY / (NX / grid);
    const float thr = cv.peak * std::pow(10.0f, -brush.floor_db / 20.0f);
    std::vector<int> order;
    row_order(order);
    std::vector<int> rank(rows, 0);
    if (!spec) for (int k = 0; k < rows; ++k) rank[order[k]] = k;
    const double D = prm.spacing(fs, bpm());
    const int U = prm.mapping == 3 ? prm.son_stretch : 1;
    const kc::AdditiveParams a = prm.additive();
    const double pre = prm.predelay_ms / 1000.0;
    for (int cy = 0; cy < rows; ++cy) {
        for (int cx = 0; cx < grid; ++cx) {
            float re, im;
            block_mean(grid, cx, cy, &re, &im);
            const float m = std::hypot(re, im);
            if (m <= thr) continue;
            Event e;
            e.cx = cx;
            e.cy = cy;
            e.grid = grid;
            e.level_db = 20.0f * std::log10(m / cv.peak);
            if (spec) {
                e.time_s = pre + (double)cx / (NX - 1) * prm.spec_duration_s;
                e.freq = kc::additive_row_freq(a, NY, cy);
            } else {
                const long long n = (long long)rank[cy] * grid + cx;
                e.time_s = pre + (double)std::llround(n * D) * U / fs;
            }
            e.beats = e.time_s * bpm() / 60.0;
            ev.push_back(e);
        }
    }
    if ((int)ev.size() > max) {
        std::nth_element(ev.begin(), ev.begin() + max, ev.end(),
                         [](const Event& x, const Event& y) { return x.level_db > y.level_db; });
        ev.resize(max);
    }
    std::sort(ev.begin(), ev.end(), [](const Event& x, const Event& y) {
        return x.time_s != y.time_s ? x.time_s < y.time_s : x.cy < y.cy;
    });
    return ev;
}

void CanvasModel::event_set_time(const Event& e, double time_s, float fs) {
    float re, im;
    block_mean(e.grid, e.cx, e.cy, &re, &im);
    int nx = e.cx, ny = e.cy;
    const double t = std::max(0.0, time_s - prm.predelay_ms / 1000.0);
    if (prm.mapping == 2) {
        nx = (int)std::lround(t / prm.spec_duration_s * (NX - 1));
        nx = std::clamp(nx, 0, NX - 1);
    } else {
        std::vector<int> order;
        row_order(order);
        const int rows = (int)order.size();
        const int U = prm.mapping == 3 ? prm.son_stretch : 1;
        long long n = std::llround(t * fs / U / prm.spacing(fs, bpm()));
        n = std::clamp(n, 0LL, (long long)e.grid * rows - 1);
        nx = (int)(n % e.grid);
        ny = order[n / e.grid];
    }
    if (nx == e.cx && ny == e.cy) return;
    push_undo();
    set_block(e.grid, e.cx, e.cy, 0.0f, 0.0f);
    set_block(e.grid, nx, ny, re, im);
}

void CanvasModel::event_set_freq(const Event& e, double hz) {
    if (prm.mapping != 2 || hz <= 0.0) return;
    const int row = std::clamp((int)std::lround(kc::additive_freq_row(prm.additive(), NY, hz)), 0, NY - 1);
    if (row == e.cy) return;
    float re, im;
    block_mean(e.grid, e.cx, e.cy, &re, &im);
    push_undo();
    set_block(e.grid, e.cx, e.cy, 0.0f, 0.0f);
    set_block(e.grid, e.cx, row, re, im);
}

void CanvasModel::event_set_level(const Event& e, float db) {
    float re, im;
    block_mean(e.grid, e.cx, e.cy, &re, &im);
    const float m = std::hypot(re, im);
    if (m <= 0.0f) return;
    const float k = cv.peak * std::pow(10.0f, db / 20.0f) / m;
    push_undo();
    const int b = NX / e.grid;
    for (int y = e.cy * b; y < (e.cy + 1) * b; ++y)
        for (int x = e.cx * b; x < (e.cx + 1) * b; ++x) {
            cv.pt_re[y * NX + x] *= k;
            cv.pt_im[y * NX + x] *= k;
        }
    touch();
}

void CanvasModel::event_delete(const Event& e) {
    push_undo();
    set_block(e.grid, e.cx, e.cy, 0.0f, 0.0f);
}

// ---------------------------------------------------------------- state
// "KCV1", u32 version.
// Version 1: Params fields (v1 set), u32 n, n floats re, n floats im, peak.
// Version 2: Params fields (v1 set, then the v2 set), u32 n, background
//            re, im (n floats each), peak, then the paint layer sparsely
//            (it is mostly empty): u32 count, count x (u32 index, re, im).
namespace {
struct Writer {
    std::vector<std::uint8_t>& o;
    template <typename T> void put(const T& v) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
        o.insert(o.end(), p, p + sizeof(T));
    }
    void put_floats(const std::vector<float>& v) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(v.data());
        o.insert(o.end(), p, p + v.size() * sizeof(float));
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
    bool get_floats(std::vector<float>& v, std::size_t count) {
        if (at + count * sizeof(float) > n) return false;
        v.resize(count);
        std::memcpy(v.data(), p + at, count * sizeof(float));
        at += count * sizeof(float);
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
    w.put(p.cell_samples); w.put(std::uint8_t(p.cell_sync)); w.put(p.cell_note); w.put(p.bpm);
    w.put(p.cell_grid); w.put(p.bg_level); w.put(std::uint8_t(p.painted_only));
    w.put(std::uint32_t(cv.bg_re.size()));
    w.put_floats(cv.bg_re);
    w.put_floats(cv.bg_im);
    w.put(cv.peak);
    std::uint32_t count = 0;
    for (size_t i = 0; i < cv.pt_re.size(); ++i) count += cv.pt_re[i] != 0.0f || cv.pt_im[i] != 0.0f;
    w.put(count);
    for (size_t i = 0; i < cv.pt_re.size(); ++i) {
        if (cv.pt_re[i] == 0.0f && cv.pt_im[i] == 0.0f) continue;
        w.put(std::uint32_t(i));
        w.put(cv.pt_re[i]);
        w.put(cv.pt_im[i]);
    }
}

bool CanvasModel::deserialize(const std::uint8_t* data, std::size_t size) {
    Reader r{data, size};
    std::uint32_t magic = 0, ver = 0, n = 0;
    if (!r.get(magic) || magic != 0x3156434B || !r.get(ver) || (ver != 1 && ver != 2)) return false;
    Params p;
    std::uint8_t b1 = 0, b2 = 0, b3 = 0, b4 = 0;
    bool ok = r.get(p.mapping) && r.get(p.max_len_s) && r.get(p.decay_s) && r.get(p.predelay_ms) &&
              r.get(p.spec_duration_s) && r.get(p.spec_fmin) && r.get(p.spec_fmax) && r.get(b1) &&
              r.get(p.spec_threshold) && r.get(p.son_gamma) && r.get(p.son_stretch) &&
              r.get(p.son_carrier) && r.get(b2);
    if (ok && ver >= 2)
        ok = r.get(p.cell_samples) && r.get(b3) && r.get(p.cell_note) && r.get(p.bpm) &&
             r.get(p.cell_grid) && r.get(p.bg_level) && r.get(b4);
    if (!ok || !r.get(n) || n != (std::uint32_t)(NX * NY)) return false;
    Canvas c;
    if (!r.get_floats(c.bg_re, n) || !r.get_floats(c.bg_im, n)) return false;
    if (!r.get(c.peak)) return false;
    if (ver >= 2) {
        std::uint32_t count = 0;
        if (!r.get(count) || count > n) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            std::uint32_t i = 0;
            float re = 0.0f, im = 0.0f;
            if (!r.get(i) || !r.get(re) || !r.get(im) || i >= n) return false;
            c.pt_re[i] = re;
            c.pt_im[i] = im;
        }
    }
    p.spec_snap = b1 != 0;
    p.son_centric = b2 != 0;
    p.cell_sync = b3 != 0;
    p.painted_only = b4 != 0;
    // Keep indices valid whatever the blob says.
    p.mapping = std::clamp(p.mapping, 0, 3);
    p.cell_note = std::clamp(p.cell_note, 0, kNumCellNotes - 1);
    p.cell_grid = std::clamp(p.cell_grid, 0, kNumCellGrids - 1);
    p.son_stretch = std::clamp(p.son_stretch, 1, 8);
    if (!(p.cell_samples >= 1.0f && p.cell_samples <= 1e6f)) p.cell_samples = 1.0f;  // also NaN
    if (!(p.bpm >= 20.0f && p.bpm <= 400.0f)) p.bpm = 120.0f;
    if (!(p.bg_level >= 0.0f && p.bg_level <= 1.0f)) p.bg_level = 1.0f;
    prm = p;
    cv = c;
    stroke_ = false;
    clear_history();
    touch();
    return true;
}

}  // namespace kcui
