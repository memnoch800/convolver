#include "painter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <GL/gl.h>

#include "../cfl_io.h"
#include "imgui.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace kcui {

// ---------------------------------------------------------------- Params / Canvas
bool Params::operator!=(const Params& o) const {
    return mapping != o.mapping || max_len_s != o.max_len_s || decay_s != o.decay_s ||
           predelay_ms != o.predelay_ms || spec_duration_s != o.spec_duration_s ||
           spec_fmin != o.spec_fmin || spec_fmax != o.spec_fmax || spec_snap != o.spec_snap ||
           spec_threshold != o.spec_threshold || son_gamma != o.son_gamma ||
           son_stretch != o.son_stretch || son_carrier != o.son_carrier ||
           son_centric != o.son_centric;
}

void Canvas::set_peak() {
    peak = 0.0f;
    for (size_t i = 0; i < re.size(); ++i) peak = std::max(peak, std::hypot(re[i], im[i]));
    if (peak <= 0.0f) peak = 1.0f;
}

// ---------------------------------------------------------------- IrWorker
IrWorker::IrWorker(Sink sink) : sink_(std::move(sink)) {
    th_ = std::thread([this] { run(); });
}

IrWorker::~IrWorker() {
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    th_.join();
}

void IrWorker::post(const Canvas& c, const Params& p, float fs) {
    {
        std::lock_guard<std::mutex> l(mu_);
        job_c_ = c;
        job_p_ = p;
        job_fs_ = fs;
        pending_ = true;
    }
    cv_.notify_all();
}

void IrWorker::resend() {
    {
        std::lock_guard<std::mutex> l(mu_);
        resend_ = true;
    }
    cv_.notify_all();
}

std::vector<float> IrWorker::last_ir() {
    std::lock_guard<std::mutex> l(res_mu_);
    return ir_;
}

int IrWorker::last_fs() {
    std::lock_guard<std::mutex> l(res_mu_);
    return ir_fs_;
}

void IrWorker::run() {
    std::vector<int> order(NY);
    std::vector<float> son_scratch(2 * NX * NY);
    for (;;) {
        Canvas c;
        Params p;
        float fs;
        bool build;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return pending_ || resend_ || quit_; });
            if (quit_) return;
            build = pending_;
            if (build) {
                c = job_c_;
                p = job_p_;
                fs = job_fs_;
            }
            pending_ = false;
            resend_ = false;
        }
        std::vector<float> h;
        if (build) {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            g.re = c.re.data();
            g.im = c.im.data();
            kc::ShapeParams s;
            s.fs = fs;
            s.decay_s = p.decay_s;
            s.predelay_s = p.predelay_ms / 1000.0f;
            const float len_s =
                p.mapping == 2 ? p.spec_duration_s + p.predelay_ms / 1000.0f : p.max_len_s;
            const int max_len = std::max(1, (int)(len_s * fs));
            h.assign((size_t)max_len + (size_t)(fs * 0.5f) + 8 * NX * NY, 0.0f);
            int len;
            if (p.mapping == 3) {
                kc::SonifyParams sp;
                sp.order = p.son_centric ? kc::LineOrder::Centric : kc::LineOrder::Linear;
                sp.gamma = p.son_gamma;
                sp.stretch = p.son_stretch;
                sp.carrier_hz = p.son_carrier;
                len = kc::sonified_ir(g, sp, s, h.data(), max_len, son_scratch.data(), order.data());
            } else if (p.mapping == 2) {
                kc::AdditiveParams a;
                a.duration_s = p.spec_duration_s;
                a.f_min = p.spec_fmin;
                a.f_max = p.spec_fmax;
                a.snap_semitones = p.spec_snap;
                a.threshold = p.spec_threshold;
                len = kc::additive_ir(g, a, s, h.data(), max_len);
            } else {
                len = kc::raster_ir(g, p.mapping == 0 ? kc::LineOrder::Linear : kc::LineOrder::Centric,
                                    s, h.data(), max_len, order.data());
            }
            h.resize(std::max(len, 1));
            std::lock_guard<std::mutex> l(res_mu_);
            ir_ = h;
            ir_fs_ = (int)fs;
        } else {
            h = last_ir();
            if (h.empty()) continue;
        }
        // Hand over; retry while a crossfade is running, unless newer work arrives.
        for (;;) {
            if (sink_(h.data(), (int)h.size())) break;
            {
                std::lock_guard<std::mutex> l(mu_);
                if (pending_ || quit_) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

// ---------------------------------------------------------------- helpers
static void kspace_pixels(const Canvas& c, float floor_db, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    for (int i = 0; i < NX * NY; ++i) {
        const float m = std::hypot(c.re[i], c.im[i]) / c.peak;
        const float db = m > 0.0f ? 20.0f * std::log10(m) : -1000.0f;
        const float v = std::clamp(1.0f + db / floor_db, 0.0f, 1.0f);
        // black -> teal -> white
        px[4 * i + 0] = (unsigned char)(255 * std::clamp(2.0f * v - 1.0f, 0.0f, 1.0f));
        px[4 * i + 1] = (unsigned char)(255 * std::clamp(1.6f * v, 0.0f, 1.0f));
        px[4 * i + 2] = (unsigned char)(255 * std::clamp(1.3f * v, 0.0f, 1.0f));
        px[4 * i + 3] = 255;
    }
}

static void image_pixels(const std::vector<float>& mag, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    std::vector<float> s(mag);
    const size_t k = (size_t)(0.995 * (s.size() - 1));
    std::nth_element(s.begin(), s.begin() + k, s.end());
    const float ref = s[k] > 0.0f ? s[k] : 1.0f;
    for (int i = 0; i < NX * NY; ++i) {
        const unsigned char v = (unsigned char)(255.0f * std::clamp(mag[i] / ref, 0.0f, 1.0f));
        px[4 * i + 0] = px[4 * i + 1] = px[4 * i + 2] = v;
        px[4 * i + 3] = 255;
    }
}

static unsigned make_texture() {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void upload(unsigned tex, const std::vector<unsigned char>& rgba) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, NX, NY, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

static bool ends_with(std::string s, const char* e) {
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    const std::string t(e);
    return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

// ---------------------------------------------------------------- Painter
Painter::Painter(IrWorker::Sink sink) : worker_(std::move(sink)) {
    cv_.re.assign(NX * NY, 0.0f);
    cv_.im.assign(NX * NY, 0.0f);
    load_phantom();
    img_mem_.assign(4 << 20, 0);
    img_arena_.reset(img_mem_.data(), img_mem_.size());
    recon_.init(img_arena_, NX, NY);
    mag_.assign(NX * NY, 0.0f);
    last_post_ = std::chrono::steady_clock::now() - std::chrono::seconds(1);
}

Painter::~Painter() {}

void Painter::init_gl() {
    if (gl_ready_) return;
    tex_k_ = make_texture();
    tex_i_ = make_texture();
    gl_ready_ = true;
    view_dirty_ = true;
}

void Painter::shutdown_gl() {
    if (!gl_ready_) return;
    GLuint t[2] = {tex_k_, tex_i_};
    glDeleteTextures(2, t);
    tex_k_ = tex_i_ = 0;
    gl_ready_ = false;
}

void Painter::load_phantom() {
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = cv_.re.data();
    g.im = cv_.im.data();
    kc::Arena none;
    kc::shepp_logan_kspace(g, none);
    cv_.set_peak();
}

void Painter::push_undo() {
    undo_.push_back(cv_);
    if (undo_.size() > 30) undo_.erase(undo_.begin());
}

bool Painter::load_cfl_path(const std::string& path) {
    std::vector<float> r, i;
    CflInfo info;
    std::string err;
    if (!load_cfl(path, cfl_coil_, NX, NY, r, i, info, err)) {
        message = err;
        return false;
    }
    push_undo();
    cv_.re = r;
    cv_.im = i;
    cv_.set_peak();
    view_dirty_ = canvas_dirty_ = true;
    message = "loaded k-space (" + std::to_string(info.coils) + " coil(s))";
    return true;
}

void Painter::handle_drop(const std::string& p) {
    if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
        std::snprintf(cfl_path_, sizeof cfl_path_, "%s", p.c_str());
        load_cfl_path(p);
    }
}

void Painter::handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Z) && !undo_.empty()) {
        cv_ = undo_.back();
        undo_.pop_back();
        view_dirty_ = canvas_dirty_ = true;
    }
}

void Painter::paint_at(float gx, float gy, bool erase) {
    std::uniform_real_distribution<float> uphase(-3.14159265f, 3.14159265f);
    const int r = (int)std::ceil(brush_r_);
    const float sigma = std::max(0.5f, brush_r_ * 0.5f);
    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            const int x = (int)std::lround(gx) + dx, y = (int)std::lround(gy) + dy;
            if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
            const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
            if (d2 > brush_r_ * brush_r_) continue;
            const float w = brush_strength_ * std::exp(-d2 / (2 * sigma * sigma));
            const int i = y * NX + x;
            float m = std::hypot(cv_.re[i], cv_.im[i]);
            float ph = std::atan2(cv_.im[i], cv_.re[i]);
            if (erase) {
                m *= (1.0f - w);
            } else {
                if (m <= 0.0f) ph = random_phase_ ? uphase(rng_) : 0.0f;
                float db = m > 0.0f ? 20.0f * std::log10(m / cv_.peak) : -floor_db_;
                db = std::max(db, -floor_db_);
                db += w * (brush_target_db_ - db);
                m = cv_.peak * std::pow(10.0f, db / 20.0f);
            }
            cv_.re[i] = m * std::cos(ph);
            cv_.im[i] = m * std::sin(ph);
            if (conj_sym_) {
                // Hermitian symmetry about the centre keeps the image real.
                const int j = ((NY - y) % NY) * NX + (NX - x) % NX;
                cv_.re[j] = cv_.re[i];
                cv_.im[j] = -cv_.im[i];
            }
        }
    }
    view_dirty_ = canvas_dirty_ = true;
}

void Painter::update(float fs) {
    if (view_dirty_ && gl_ready_) {
        kspace_pixels(cv_, floor_db_, px_);
        upload(tex_k_, px_);
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = cv_.re.data();
        g.im = cv_.im.data();
        recon_.reconstruct(g, mag_.data());
        image_pixels(mag_, px_);
        upload(tex_i_, px_);
        view_dirty_ = false;
    }
    const auto now = std::chrono::steady_clock::now();
    if ((canvas_dirty_ || prm_ != posted_prm_) && auto_apply_ &&
        now - last_post_ > std::chrono::milliseconds(120)) {
        worker_.post(cv_, prm_, fs);
        posted_prm_ = prm_;
        canvas_dirty_ = false;
        last_post_ = now;
    }
}

void Painter::post_now(float fs) {
    worker_.post(cv_, prm_, fs);
    posted_prm_ = prm_;
    canvas_dirty_ = false;
    last_post_ = std::chrono::steady_clock::now();
}

void Painter::draw_views(float fs, float width, float height) {
    const float side = std::max(140.0f, std::min((width - 12) / 2, height - 200));
    // ---- k-space canvas
    ImGui::BeginGroup();
    ImGui::TextUnformatted("k-space  (left: paint, right: erase, Ctrl+Z: undo)");
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image((ImTextureID)(intptr_t)tex_k_, ImVec2(side, side));
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("canvas", ImVec2(side, side),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const float gx = (mp.x - p0.x) / side * NX, gy = (mp.y - p0.y) / side * NY;
    const bool lmb = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool rmb = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    if ((lmb || rmb) && !stroke_) {
        push_undo();
        last_gx_ = gx;
        last_gy_ = gy;
    }
    if (lmb || rmb) {
        const float dx = gx - last_gx_, dy = gy - last_gy_;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const int steps = std::max(1, (int)(dist / std::max(1.0f, brush_r_ * 0.4f)));
        for (int s = 1; s <= steps; ++s)
            paint_at(last_gx_ + dx * s / steps, last_gy_ + dy * s / steps, rmb || brush_mode_ == 1);
        last_gx_ = gx;
        last_gy_ = gy;
    }
    stroke_ = lmb || rmb;
    if (hovered) {
        ImGui::GetWindowDrawList()->AddCircle(mp, brush_r_ / NX * side, IM_COL32(255, 255, 255, 160),
                                              32, 1.5f);
        const int ix = (int)gx, iy = (int)gy;
        if (ix >= 0 && iy >= 0 && ix < NX && iy < NY) {
            const float m = std::hypot(cv_.re[iy * NX + ix], cv_.im[iy * NX + ix]) / cv_.peak;
            const float db = m > 0 ? 20 * std::log10(m) : -999.0f;
            if (prm_.mapping != 2) {
                const bool centric = prm_.mapping == 1 || (prm_.mapping == 3 && prm_.son_centric);
                std::vector<int> order(NY);
                kc::line_order(centric ? kc::LineOrder::Centric : kc::LineOrder::Linear, NY,
                               order.data());
                int row = 0;
                for (int k = 0; k < NY; ++k) if (order[k] == iy) row = k;
                const int U = prm_.mapping == 3 ? prm_.son_stretch : 1;
                ImGui::SetTooltip("kx %d  ky %d   %.1f dB\necho at %.2f ms", ix - NX / 2, iy - NY / 2,
                                  db, 1000.0f * ((row * NX + ix) * U / fs) + prm_.predelay_ms);
            } else {
                const double t = (double)(NY - 1 - iy) / (NY - 1);
                const double f = prm_.spec_fmin * std::pow(prm_.spec_fmax / prm_.spec_fmin, t);
                ImGui::SetTooltip("%.1f Hz at %.2f s   %.1f dB", f,
                                  (double)ix / (NX - 1) * prm_.spec_duration_s, db);
            }
        }
    }
    ImGui::EndGroup();
    ImGui::SameLine();
    // ---- reconstructed image
    ImGui::BeginGroup();
    ImGui::TextUnformatted("image  (inverse 2-D FFT of the canvas)");
    ImGui::Image((ImTextureID)(intptr_t)tex_i_, ImVec2(side, side));
    ImGui::EndGroup();
    // ---- impulse response
    const std::vector<float> ir = worker_.last_ir();
    const int irfs = worker_.last_fs();
    ImGui::Text("impulse response: %d samples, %.3f s at %d Hz", (int)ir.size(),
                ir.size() / (double)std::max(1, irfs), irfs);
    const int W = 1200;
    std::vector<float> env(W, 0.0f);
    for (size_t n = 0; n < ir.size(); ++n) {
        int b = (int)(n * W / std::max<size_t>(1, ir.size()));
        if (b >= W) b = W - 1;
        env[b] = std::max(env[b], std::fabs(ir[n]));
    }
    float emax = 1e-9f;
    for (float v : env) emax = std::max(emax, v);
    ImGui::PlotLines("##ir", env.data(), W, 0, nullptr, 0.0f, emax,
                     ImVec2(ImGui::GetContentRegionAvail().x, std::max(60.0f, height - side - 60)));
}

void Painter::draw_panels(float fs) {
    if (ImGui::CollapsingHeader("K-space to impulse response", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* maps[] = {"Raster, linear order", "Raster, centric order",
                              "Spectrogram (additive)", "Sonified (clip 5)"};
        ImGui::Combo("Mapping", &prm_.mapping, maps, 4);
        if (prm_.mapping == 3) {
            ImGui::TextWrapped("Complex raster, magnitude companded, stretched, and moved onto a "
                               "carrier: y = Re{ s e^(j 2 pi fc t) }.");
            ImGui::SliderFloat("Compander exponent", &prm_.son_gamma, 0.05f, 1.0f, "%.2f");
            ImGui::SliderInt("Stretch (x)", &prm_.son_stretch, 1, 8);
            ImGui::SliderFloat("Carrier (Hz)", &prm_.son_carrier, 0.0f, 16000.0f, "%.0f");
            ImGui::Checkbox("Centric line order", &prm_.son_centric);
            ImGui::Text("Full length %.2f s, line rate %.1f Hz",
                        (float)NX * NY * prm_.son_stretch / fs, fs / (float)(NX * prm_.son_stretch));
            ImGui::SliderFloat("Max length (s)", &prm_.max_len_s, 0.05f, 10.0f, "%.2f");
            if (ImGui::Button("Match clip 5")) {
                prm_.son_gamma = 0.35f;
                prm_.son_stretch = 4;
                prm_.son_carrier = 5600.0f;
                prm_.son_centric = false;
                prm_.max_len_s = 10.0f;
            }
        } else if (prm_.mapping < 2) {
            ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo; each row is "
                               "%.2f ms.", 1000.0 * NX / fs);
            ImGui::SliderFloat("Max length (s)", &prm_.max_len_s, 0.05f, 10.0f, "%.2f");
        } else {
            ImGui::TextWrapped("x = time, y = pitch (log scale, low at the bottom). Horizontal "
                               "strokes ring as tones.");
            ImGui::SliderFloat("Duration (s)", &prm_.spec_duration_s, 0.05f, 10.0f, "%.2f");
            ImGui::SliderFloat("Lowest (Hz)", &prm_.spec_fmin, 20.0f, 1000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Highest (Hz)", &prm_.spec_fmax, 200.0f, 16000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::Checkbox("Snap rows to semitones", &prm_.spec_snap);
            ImGui::SliderFloat("Row threshold", &prm_.spec_threshold, 0.0f, 0.5f, "%.3f");
        }
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm_.decay_s, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Pre-delay (ms)", &prm_.predelay_ms, 0.0f, 250.0f, "%.0f");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) {
                worker_.post(cv_, prm_, fs);
                posted_prm_ = prm_;
                canvas_dirty_ = false;
            }
        }
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        ImGui::SliderFloat("Radius (cells)", &brush_r_, 0.5f, 40.0f, "%.1f");
        ImGui::SliderFloat("Strength", &brush_strength_, 0.01f, 1.0f, "%.2f");
        ImGui::SliderFloat("Paint level (dB)", &brush_target_db_, -80.0f, 0.0f, "%.0f");
        ImGui::Checkbox("Conjugate symmetry (real image)", &conj_sym_);
        ImGui::Checkbox("Random phase for new cells", &random_phase_);
        if (ImGui::SliderFloat("Display floor (dB)", &floor_db_, 20.0f, 140.0f, "%.0f"))
            view_dirty_ = true;
    }
    if (ImGui::CollapsingHeader("Canvas", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::Button("Undo") && !undo_.empty()) {
            cv_ = undo_.back();
            undo_.pop_back();
            view_dirty_ = canvas_dirty_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            push_undo();
            std::fill(cv_.re.begin(), cv_.re.end(), 0.0f);
            std::fill(cv_.im.begin(), cv_.im.end(), 0.0f);
            view_dirty_ = canvas_dirty_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            push_undo();
            load_phantom();
            view_dirty_ = canvas_dirty_ = true;
        }
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        ImGui::InputInt("Coil", &cfl_coil_);
        if (ImGui::Button("Load .cfl")) load_cfl_path(cfl_path_);
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        if (ImGui::Button("Save canvas .cfl")) {
            std::string err;
            message = save_cfl(save_path_, NX, NY, cv_.re, cv_.im, err) ? "saved canvas" : err;
        }
        ImGui::InputText("IR file", wav_path_, sizeof wav_path_);
        if (ImGui::Button("Export impulse response .wav")) {
            const std::vector<float> ir = worker_.last_ir();
            std::string err;
            message = save_wav_mono(wav_path_, ir.data(), (int)ir.size(), worker_.last_fs(), err)
                          ? "exported impulse response" : err;
        }
    }
    if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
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

void Painter::serialize(std::vector<std::uint8_t>& out) const {
    out.clear();
    Writer w{out};
    w.put(std::uint32_t(0x3156434B));  // "KCV1"
    w.put(std::uint32_t(1));
    const Params& p = prm_;
    w.put(p.mapping); w.put(p.max_len_s); w.put(p.decay_s); w.put(p.predelay_ms);
    w.put(p.spec_duration_s); w.put(p.spec_fmin); w.put(p.spec_fmax);
    w.put(std::uint8_t(p.spec_snap)); w.put(p.spec_threshold);
    w.put(p.son_gamma); w.put(p.son_stretch); w.put(p.son_carrier); w.put(std::uint8_t(p.son_centric));
    w.put(std::uint32_t(cv_.re.size()));
    for (float v : cv_.re) w.put(v);
    for (float v : cv_.im) w.put(v);
    w.put(cv_.peak);
}

bool Painter::deserialize(const std::uint8_t* data, std::size_t size) {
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
    prm_ = p;
    cv_ = c;
    undo_.clear();
    view_dirty_ = canvas_dirty_ = true;
    return true;
}

}  // namespace kcui
