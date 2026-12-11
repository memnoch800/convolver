#include "canvas_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../../core/kspace_ir.h"

namespace kcui {

static const float kPiF = 3.14159265358979f;

bool Params::operator!=(const Params& o) const {
    return mapping != o.mapping || max_len_s != o.max_len_s || decay_s != o.decay_s ||
           predelay_ms != o.predelay_ms || spec_duration_s != o.spec_duration_s ||
           spec_fmin != o.spec_fmin || spec_fmax != o.spec_fmax || spec_snap != o.spec_snap ||
           spec_threshold != o.spec_threshold || son_gamma != o.son_gamma ||
           son_stretch != o.son_stretch || son_carrier != o.son_carrier ||
           son_centric != o.son_centric;
}

Canvas::Canvas() : re(NX * NY, 0.0f), im(NX * NY, 0.0f) {}

void Canvas::set_peak() {
    peak = 0.0f;
    for (size_t i = 0; i < re.size(); ++i) peak = std::max(peak, std::hypot(re[i], im[i]));
    if (peak <= 0.0f) peak = 1.0f;
}

// ---------------------------------------------------------------- model
CanvasModel::CanvasModel() : stroke_w_(NX * NY, 0.0f) { load_phantom(); }

void CanvasModel::load_phantom() {
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = cv.re.data();
    g.im = cv.im.data();
    kc::Arena none;
    kc::shepp_logan_kspace(g, none);
    cv.set_peak();
    touch();
}

void CanvasModel::clear() {
    std::fill(cv.re.begin(), cv.re.end(), 0.0f);
    std::fill(cv.im.begin(), cv.im.end(), 0.0f);
    touch();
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
    last_gx_ = gx;
    last_gy_ = gy;
    stamp(gx, gy);
}

// Stamps are placed every `step` cells along the path. Holding the mouse
// still places none, so time spent on a cell does not matter.
void CanvasModel::stroke_to(float gx, float gy) {
    if (!stroke_) return;
    const float step = std::max(0.5f, brush.radius * 0.4f);
    const float dx = gx - last_gx_, dy = gy - last_gy_;
    const float d = std::sqrt(dx * dx + dy * dy);
    if (d < step) return;
    const int n = (int)(d / step);
    for (int k = 1; k <= n; ++k) stamp(last_gx_ + dx * (k * step / d), last_gy_ + dy * (k * step / d));
    last_gx_ += dx * (n * step / d);
    last_gy_ += dy * (n * step / d);
}

void CanvasModel::stroke_end() { stroke_ = false; }

void CanvasModel::stamp(float gx, float gy) {
    const float r = brush.radius;
    const int ri = (int)std::ceil(r);
    const float sigma = std::max(0.5f, r * 0.5f);
    const int cx = (int)std::lround(gx), cy = (int)std::lround(gy);
    for (int dy = -ri; dy <= ri; ++dy) {
        for (int dx = -ri; dx <= ri; ++dx) {
            const int x = cx + dx, y = cy + dy;
            const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
            if (d2 > r * r && !(dx == 0 && dy == 0)) continue;
            const float fall = brush.hard ? 1.0f : std::exp(-d2 / (2 * sigma * sigma));
            apply_cell(x, y, brush.strength * fall, brush.level_db);
        }
    }
    touch();
}

// Sets cell (x, y) from its stroke-start value with weight w, if w is more
// than this stroke has given it so far.
void CanvasModel::apply_cell(int x, int y, float w, float level_db) {
    if (x < 0 || y < 0 || x >= NX || y >= NY) return;
    const int i = y * NX + x;
    w = std::min(w, 1.0f);
    if (w <= stroke_w_[i]) return;
    stroke_w_[i] = w;
    const float m0 = std::hypot(base_.re[i], base_.im[i]);
    float m, ph;
    if (erase_) {
        m = m0 * (1.0f - w);
        ph = std::atan2(base_.im[i], base_.re[i]);
    } else {
        ph = m0 > 0.0f ? std::atan2(base_.im[i], base_.re[i]) : stroke_phase(i);
        float db = m0 > 0.0f ? 20.0f * std::log10(m0 / cv.peak) : -brush.floor_db;
        db = std::max(db, -brush.floor_db);
        db += w * (level_db - db);
        m = cv.peak * std::pow(10.0f, db / 20.0f);
    }
    cv.re[i] = m * std::cos(ph);
    cv.im[i] = m * std::sin(ph);
    if (brush.conj_sym) {
        // Hermitian symmetry about the centre keeps the image real.
        const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
        cv.re[j] = cv.re[i];
        cv.im[j] = -cv.im[i];
        stroke_w_[j] = std::max(stroke_w_[j], w);
    }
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
    w.put(std::uint32_t(1));
    const Params& p = prm;
    w.put(p.mapping); w.put(p.max_len_s); w.put(p.decay_s); w.put(p.predelay_ms);
    w.put(p.spec_duration_s); w.put(p.spec_fmin); w.put(p.spec_fmax);
    w.put(std::uint8_t(p.spec_snap)); w.put(p.spec_threshold);
    w.put(p.son_gamma); w.put(p.son_stretch); w.put(p.son_carrier); w.put(std::uint8_t(p.son_centric));
    w.put(std::uint32_t(cv.re.size()));
    for (float v : cv.re) w.put(v);
    for (float v : cv.im) w.put(v);
    w.put(cv.peak);
}

bool CanvasModel::deserialize(const std::uint8_t* data, std::size_t size) {
    Reader r{data, size};
    std::uint32_t magic = 0, ver = 0, n = 0;
    if (!r.get(magic) || magic != 0x3156434B || !r.get(ver) || ver != 1) return false;
    Params p;
    std::uint8_t b1 = 0, b2 = 0;
    bool ok = r.get(p.mapping) && r.get(p.max_len_s) && r.get(p.decay_s) && r.get(p.predelay_ms) &&
              r.get(p.spec_duration_s) && r.get(p.spec_fmin) && r.get(p.spec_fmax) && r.get(b1) &&
              r.get(p.spec_threshold) && r.get(p.son_gamma) && r.get(p.son_stretch) &&
              r.get(p.son_carrier) && r.get(b2) && r.get(n);
    if (!ok || n != (std::uint32_t)(NX * NY)) return false;
    Canvas c;
    for (auto& v : c.re) if (!r.get(v)) return false;
    for (auto& v : c.im) if (!r.get(v)) return false;
    if (!r.get(c.peak)) return false;
    p.spec_snap = b1 != 0;
    p.son_centric = b2 != 0;
    prm = p;
    cv = c;
    stroke_ = false;
    clear_history();
    touch();
    return true;
}

}  // namespace kcui
