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
           son_centric == o.son_centric;
}

void Canvas::set_peak() {
    peak = 0.0f;
    for (size_t i = 0; i < re.size(); ++i) peak = std::max(peak, std::hypot(re[i], im[i]));
    if (peak <= 0.0f) peak = 1.0f;
}

// ---------------------------------------------------------------- CanvasModel
CanvasModel::CanvasModel() {
    cv.re.assign(NX * NY, 0.0f);
    cv.im.assign(NX * NY, 0.0f);
    cov_.assign(NX * NY, 0.0f);
    phase_.assign(NX * NY, 0.0f);
    load_phantom();
}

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
    const float r = brush.radius;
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
            apply_cell(x, y, brush.strength * w, brush.level_db);
        }
    }
}

// Sets cell (x, y) to the stroke-start value moved toward the target by
// cov, if cov is more than the cell has had in this stroke.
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
    const float br = base_.re[i], bi = base_.im[i];
    float m = std::hypot(br, bi);
    float ph = m > 0.0f ? std::atan2(bi, br) : phase_[i];
    if (erase_) {
        m *= (1.0f - cov);
    } else {
        float db = m > 0.0f ? 20.0f * std::log10(m / cv.peak) : -brush.floor_db;
        db = std::max(db, -brush.floor_db);
        db += cov * (target_db - db);
        m = cv.peak * std::pow(10.0f, db / 20.0f);
    }
    cv.re[i] = m * std::cos(ph);
    cv.im[i] = m * std::sin(ph);
    if (brush.conj_sym) {
        // Hermitian symmetry about the centre keeps the image real.
        const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
        cv.re[j] = cv.re[i];
        cv.im[j] = -cv.im[i];
    }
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
    c.re.resize(n);
    c.im.resize(n);
    for (auto& v : c.re) if (!r.get(v)) return false;
    for (auto& v : c.im) if (!r.get(v)) return false;
    if (!r.get(c.peak)) return false;
    p.spec_snap = b1 != 0;
    p.son_centric = b2 != 0;
    end_stroke();
    prm = p;
    cv = c;
    undo_.clear();
    redo_.clear();
    touch();
    return true;
}

// ---------------------------------------------------------------- impulse response
int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& h) {
    std::vector<int> order(NY);
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = const_cast<float*>(c.re.data());
    g.im = const_cast<float*>(c.im.data());
    kc::ShapeParams s;
    s.fs = fs;
    s.decay_s = p.decay_s;
    s.predelay_s = p.predelay_ms / 1000.0f;
    const float len_s = p.mapping == 2 ? p.spec_duration_s + p.predelay_ms / 1000.0f : p.max_len_s;
    const int max_len = std::max(1, std::min(kMaxIrSamples, (int)(len_s * fs)));
    h.assign((size_t)max_len + (size_t)(fs * 0.5f) + 8 * NX * NY, 0.0f);
    int len;
    if (p.mapping == 3) {
        std::vector<float> scratch(2 * NX * NY);
        kc::SonifyParams sp;
        sp.order = p.son_centric ? kc::LineOrder::Centric : kc::LineOrder::Linear;
        sp.gamma = p.son_gamma;
        sp.stretch = p.son_stretch;
        sp.carrier_hz = p.son_carrier;
        len = kc::sonified_ir(g, sp, s, h.data(), max_len, scratch.data(), order.data());
    } else if (p.mapping == 2) {
        kc::AdditiveParams a;
        a.duration_s = p.spec_duration_s;
        a.f_min = p.spec_fmin;
        a.f_max = p.spec_fmax;
        a.snap_semitones = p.spec_snap;
        a.threshold = p.spec_threshold;
        len = kc::additive_ir(g, a, s, h.data(), max_len);
    } else {
        len = kc::raster_ir(g, p.mapping == 0 ? kc::LineOrder::Linear : kc::LineOrder::Centric, s,
                            h.data(), max_len, order.data());
    }
    h.resize(std::max(len, 1));
    return (int)h.size();
}

}  // namespace kcui
