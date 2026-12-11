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
#include "layout.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace kcui {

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
    img_mem_.assign(4 << 20, 0);
    img_arena_.reset(img_mem_.data(), img_mem_.size());
    recon_.init(img_arena_, NX, NY);
    mag_.assign(NX * NY, 0.0f);
    last_post_ = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    last_key_edit_ = last_post_;
}

Painter::~Painter() {}

void Painter::init_gl() {
    if (gl_ready_) return;
    tex_k_ = make_texture();
    tex_i_ = make_texture();
    gl_ready_ = true;
    view_version_ = 0;
}

void Painter::shutdown_gl() {
    if (!gl_ready_) return;
    GLuint t[2] = {tex_k_, tex_i_};
    glDeleteTextures(2, t);
    tex_k_ = tex_i_ = 0;
    gl_ready_ = false;
}

bool Painter::load_cfl_path(const std::string& path) {
    std::vector<float> r, i;
    CflInfo info;
    std::string err;
    if (!load_cfl(path, cfl_coil_, NX, NY, r, i, info, err)) {
        message = err;
        return false;
    }
    m_.push_undo();
    m_.cv.re = r;
    m_.cv.im = i;
    m_.cv.set_peak();
    m_.touch();
    message = "loaded k-space (" + std::to_string(info.coils) + " coil(s))";
    return true;
}

void Painter::handle_drop(const std::string& p) {
    if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
        std::snprintf(cfl_path_, sizeof cfl_path_, "%s", p.c_str());
        load_cfl_path(p);
    }
}

void Painter::undo() { m_.undo(); }
void Painter::redo() { m_.redo(); }

// The same key press can arrive twice: through the window (Dear ImGui) and
// through the host's IPlugView::onKeyDown. Act on the first only.
bool Painter::recent_key_edit() {
    const auto now = std::chrono::steady_clock::now();
    const bool recent = now - last_key_edit_ < std::chrono::milliseconds(150);
    last_key_edit_ = now;
    return recent;
}

bool Painter::key_undo() {
    if (recent_key_edit()) return true;
    undo();
    return true;
}

bool Painter::key_redo() {
    if (recent_key_edit()) return true;
    redo();
    return true;
}

void Painter::handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (!io.KeyCtrl || io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        if (io.KeyShift) key_redo();
        else key_undo();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        key_redo();
    }
}

bool Painter::deserialize(const std::uint8_t* data, std::size_t size) {
    if (!m_.deserialize(data, size)) return false;
    force_post_ = true;
    return true;
}

void Painter::update(float fs) {
    if (view_version_ != m_.version() && gl_ready_) {
        kspace_pixels(m_.cv, m_.brush.floor_db, px_);
        upload(tex_k_, px_);
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = m_.cv.re.data();
        g.im = m_.cv.im.data();
        recon_.reconstruct(g, mag_.data());
        image_pixels(mag_, px_);
        upload(tex_i_, px_);
        view_version_ = m_.version();
    }
    const auto now = std::chrono::steady_clock::now();
    const bool changed = force_post_ || posted_version_ != m_.version() || m_.prm != posted_prm_;
    if (changed && (auto_apply_ || force_post_) && now - last_post_ > std::chrono::milliseconds(120))
        post_now(fs);
}

void Painter::post_now(float fs) {
    worker_.post(m_.cv, m_.prm, fs);
    posted_prm_ = m_.prm;
    posted_version_ = m_.version();
    force_post_ = false;
    last_post_ = std::chrono::steady_clock::now();
}

void Painter::draw_views(float fs, float width, float height) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float row = ImGui::GetFrameHeightWithSpacing();
    const float text_row = ImGui::GetTextLineHeightWithSpacing();
    // toolbar + view captions + IR caption + item spacing below the views
    const float overhead = row + text_row + text_row + 2 * st.ItemSpacing.y;
    const ViewLayout L = view_layout(width, height, overhead, st.ItemSpacing.x);
    const float side = L.side;

    // ---- toolbar
    ImGui::BeginDisabled(!m_.can_undo());
    if (ImGui::Button("Undo")) undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_.can_redo());
    if (ImGui::Button("Redo")) redo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("left: paint   right: erase   Ctrl+Z / Ctrl+Y: undo / redo");

    // ---- k-space canvas
    if (L.x_off > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + L.x_off);
    ImGui::BeginGroup();
    ImGui::TextUnformatted("k-space");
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
    if ((lmb || rmb) && !m_.in_stroke()) m_.stroke_begin(gx, gy, rmb || brush_mode_ == 1);
    else if (lmb || rmb) m_.stroke_to(gx, gy);
    else if (m_.in_stroke()) m_.stroke_end();
    if (hovered) {
        ImGui::GetWindowDrawList()->AddCircle(mp, m_.brush.radius / NX * side,
                                              IM_COL32(255, 255, 255, 160), 32, 1.5f);
        const int ix = (int)gx, iy = (int)gy;
        if (ix >= 0 && iy >= 0 && ix < NX && iy < NY) {
            const Canvas& cv = m_.cv;
            const Params& prm = m_.prm;
            const float m = std::hypot(cv.re[iy * NX + ix], cv.im[iy * NX + ix]) / cv.peak;
            const float db = m > 0 ? 20 * std::log10(m) : -999.0f;
            if (prm.mapping != 2) {
                const bool centric = prm.mapping == 1 || (prm.mapping == 3 && prm.son_centric);
                std::vector<int> order(NY);
                kc::line_order(centric ? kc::LineOrder::Centric : kc::LineOrder::Linear, NY,
                               order.data());
                int row = 0;
                for (int k = 0; k < NY; ++k) if (order[k] == iy) row = k;
                const int U = prm.mapping == 3 ? prm.son_stretch : 1;
                ImGui::SetTooltip("kx %d  ky %d   %.1f dB\necho at %.2f ms", ix - NX / 2, iy - NY / 2,
                                  db, 1000.0f * ((row * NX + ix) * U / fs) + prm.predelay_ms);
            } else {
                const double t = (double)(NY - 1 - iy) / (NY - 1);
                const double f = prm.spec_fmin * std::pow(prm.spec_fmax / prm.spec_fmin, t);
                ImGui::SetTooltip("%.1f Hz at %.2f s   %.1f dB", f,
                                  (double)ix / (NX - 1) * prm.spec_duration_s, db);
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
                     ImVec2(ImGui::GetContentRegionAvail().x,
                            std::max(80.0f, ImGui::GetContentRegionAvail().y)));
}

void Painter::draw_panels(float fs) {
    Params& prm = m_.prm;
    Brush& br = m_.brush;
    if (ImGui::CollapsingHeader("K-space to impulse response", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* maps[] = {"Raster, linear order", "Raster, centric order",
                              "Spectrogram (additive)", "Sonified (clip 5)"};
        ImGui::Combo("Mapping", &prm.mapping, maps, 4);
        if (prm.mapping == 3) {
            ImGui::TextWrapped("Complex raster, magnitude companded, stretched, and moved onto a "
                               "carrier: y = Re{ s e^(j 2 pi fc t) }.");
            ImGui::SliderFloat("Compander exponent", &prm.son_gamma, 0.05f, 1.0f, "%.2f");
            ImGui::SliderInt("Stretch (x)", &prm.son_stretch, 1, 8);
            ImGui::SliderFloat("Carrier (Hz)", &prm.son_carrier, 0.0f, 16000.0f, "%.0f");
            ImGui::Checkbox("Centric line order", &prm.son_centric);
            ImGui::Text("Full length %.2f s, line rate %.1f Hz",
                        (float)NX * NY * prm.son_stretch / fs, fs / (float)(NX * prm.son_stretch));
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, 10.0f, "%.2f");
            if (ImGui::Button("Match clip 5")) {
                prm.son_gamma = 0.35f;
                prm.son_stretch = 4;
                prm.son_carrier = 5600.0f;
                prm.son_centric = false;
                prm.max_len_s = 10.0f;
            }
        } else if (prm.mapping < 2) {
            ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo; each row is "
                               "%.2f ms.", 1000.0 * NX / fs);
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, 10.0f, "%.2f");
        } else {
            ImGui::TextWrapped("x = time, y = pitch (log scale, low at the bottom). Horizontal "
                               "strokes ring as tones.");
            ImGui::SliderFloat("Duration (s)", &prm.spec_duration_s, 0.05f, 10.0f, "%.2f");
            ImGui::SliderFloat("Lowest (Hz)", &prm.spec_fmin, 20.0f, 1000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Highest (Hz)", &prm.spec_fmax, 200.0f, 16000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::Checkbox("Snap rows to semitones", &prm.spec_snap);
            ImGui::SliderFloat("Row threshold", &prm.spec_threshold, 0.0f, 0.5f, "%.3f");
        }
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) post_now(fs);
        }
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        ImGui::SliderFloat("Radius (cells)", &br.radius, 0.5f, 40.0f, "%.1f");
        ImGui::SliderFloat("Strength", &br.strength, 0.01f, 1.0f, "%.2f");
        ImGui::SetItemTooltip("Applied once per stroke to each cell, however long you hold.");
        ImGui::SliderFloat("Paint level (dB)", &br.level_db, -80.0f, 0.0f, "%.0f");
        ImGui::Checkbox("Hard edge", &br.hard);
        ImGui::SameLine();
        ImGui::Checkbox("Random phase", &br.random_phase);
        ImGui::Checkbox("Conjugate symmetry (real image)", &br.conj_sym);
        if (ImGui::SliderFloat("Display floor (dB)", &br.floor_db, 20.0f, 140.0f, "%.0f"))
            m_.touch();
    }
    if (ImGui::CollapsingHeader("Canvas", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::Button("Clear")) {
            m_.push_undo();
            m_.clear();
        }
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            m_.push_undo();
            m_.load_phantom();
        }
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        ImGui::InputInt("Coil", &cfl_coil_);
        if (ImGui::Button("Load .cfl")) load_cfl_path(cfl_path_);
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        if (ImGui::Button("Save canvas .cfl")) {
            std::string err;
            message = save_cfl(save_path_, NX, NY, m_.cv.re, m_.cv.im, err) ? "saved canvas" : err;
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

}  // namespace kcui
