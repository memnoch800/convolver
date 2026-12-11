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
#include "../image_io.h"
#include "imgui.h"
#include "layout.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace kcui {

Coverage coverage(const Params& p, float fs, float bpm) {
    Coverage c;
    if (p.mapping == 2) return c;
    c.spacing = p.spacing(fs, bpm);
    const int cells = p.cells_per_row() * p.cells_per_row();  // square grid of cells
    const int U = p.mapping == 3 ? std::clamp(p.son_stretch, 1, 8) : 1;
    const double span = (double)kc::raster_span(cells, c.spacing, U);
    const double pre = p.predelay_ms / 1000.0 * fs;
    const double cap = std::min((double)p.max_len_s * fs, (double)kMaxIr) - pre;
    c.covers_s = span / fs;
    c.cut_s = std::max(0.0, span - std::max(0.0, cap)) / fs;
    return c;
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

void IrWorker::post(const std::vector<float>& re, const std::vector<float>& im, const Params& p,
                    float fs) {
    {
        std::lock_guard<std::mutex> l(mu_);
        job_re_ = re;
        job_im_ = im;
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
    std::vector<float> re, im;
    Params p;
    float fs = 48000.0f, built_bpm = 0.0f;
    bool have_job = false;
    for (;;) {
        bool build = false;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait_for(l, std::chrono::milliseconds(100),
                         [this] { return pending_ || resend_ || quit_; });
            if (quit_) return;
            if (pending_) {
                re = job_re_;
                im = job_im_;
                p = job_p_;
                fs = job_fs_;
                have_job = true;
                build = true;
            } else if (!resend_) {
                // Woken by the timeout: follow the host tempo if synced.
                const float hb = host_bpm.load();
                const float now = hb > 0.0f ? hb : p.bpm;
                if (!have_job || !p.cell_sync || p.mapping == 2 || now == built_bpm) continue;
                build = true;
            }
            pending_ = false;
            resend_ = false;
        }
        std::vector<float> h;
        if (build) {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            g.re = re.data();
            g.im = im.data();
            kc::ShapeParams s;
            s.fs = fs;
            s.decay_s = p.decay_s;
            s.predelay_s = p.predelay_ms / 1000.0f;
            const float hb = host_bpm.load();
            built_bpm = hb > 0.0f ? hb : p.bpm;
            const float len_s =
                p.mapping == 2 ? p.spec_duration_s + p.predelay_ms / 1000.0f : p.max_len_s;
            const int max_len = std::clamp((int)(len_s * fs), 1, kMaxIr);
            h.assign((size_t)max_len, 0.0f);
            int len;
            if (p.mapping == 3) {
                kc::SonifyParams sp;
                sp.order = p.son_centric ? kc::LineOrder::Centric : kc::LineOrder::Linear;
                sp.gamma = p.son_gamma;
                sp.stretch = p.son_stretch;
                sp.carrier_hz = p.son_carrier;
                sp.samples_per_cell = p.spacing(fs, built_bpm);
                sp.cells_per_row = p.cells_per_row();
                len = kc::sonified_ir(g, sp, s, h.data(), max_len, son_scratch.data(), order.data());
            } else if (p.mapping == 2) {
                len = kc::additive_ir(g, p.additive(), s, h.data(), max_len);
            } else {
                kc::RasterParams rp;
                rp.order = p.mapping == 0 ? kc::LineOrder::Linear : kc::LineOrder::Centric;
                rp.samples_per_cell = p.spacing(fs, built_bpm);
                rp.cells_per_row = p.cells_per_row();
                len = kc::raster_ir(g, rp, s, h.data(), max_len, order.data());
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
// Composite magnitude in dB: teal for the background, amber where the
// paint layer dominates.
static void kspace_pixels(const Canvas& c, float b, float floor_db, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    for (int i = 0; i < NX * NY; ++i) {
        const float br = b * c.bg_re[i], bi = b * c.bg_im[i];
        const float m = std::hypot(br + c.pt_re[i], bi + c.pt_im[i]) / c.peak;
        const float db = m > 0.0f ? 20.0f * std::log10(m) : -1000.0f;
        const float v = std::clamp(1.0f + db / floor_db, 0.0f, 1.0f);
        const bool paint = std::hypot(c.pt_re[i], c.pt_im[i]) > std::hypot(br, bi);
        if (paint) {  // black -> amber -> white
            px[4 * i + 0] = (unsigned char)(255 * std::clamp(1.6f * v, 0.0f, 1.0f));
            px[4 * i + 1] = (unsigned char)(255 * std::clamp(1.3f * v - 0.1f, 0.0f, 1.0f));
            px[4 * i + 2] = (unsigned char)(255 * std::clamp(2.0f * v - 1.0f, 0.0f, 1.0f));
        } else {  // black -> teal -> white
            px[4 * i + 0] = (unsigned char)(255 * std::clamp(2.0f * v - 1.0f, 0.0f, 1.0f));
            px[4 * i + 1] = (unsigned char)(255 * std::clamp(1.6f * v, 0.0f, 1.0f));
            px[4 * i + 2] = (unsigned char)(255 * std::clamp(1.3f * v, 0.0f, 1.0f));
        }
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

static std::string note_name(double f) {
    static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int midi = (int)std::lround(69.0 + 12.0 * std::log2(f / 440.0));
    char buf[16];
    std::snprintf(buf, sizeof buf, "%s%d", names[((midi % 12) + 12) % 12], midi / 12 - 1);
    return buf;
}

static std::string hz_label(double f) {
    char buf[16];
    if (f >= 1000.0) std::snprintf(buf, sizeof buf, "%.1fk", f / 1000.0);
    else std::snprintf(buf, sizeof buf, "%.0f", f);
    return buf;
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
    m_.set_background(r, i);
    message = "loaded k-space as the background (" + std::to_string(info.coils) + " coil(s))";
    return true;
}

bool Painter::load_image(const std::string& path, int target) {
    GreyImage gi;
    std::string err;
    if (!load_image_grey(path, gi, err)) {
        message = err;
        return false;
    }
    std::vector<float> img;
    fit_square(gi, NX, img_crop_, img);
    std::vector<float> re(NX * NY, 0.0f), im(NX * NY, 0.0f);
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    g.re = re.data();
    g.im = im.data();
    const std::string size = std::to_string(gi.w) + " x " + std::to_string(gi.h);
    switch (target) {
        case 1:  // spectrogram: brightness is magnitude, no FFT
            m_.push_undo();
            m_.set_background(img, im);
            m_.prm.mapping = 2;
            message = "loaded " + size + " image as a spectrogram (x: time, y: pitch)";
            return true;
        case 2:
            if (stamp_kspace_) {
                // Its k-space magnitude in dB, 0..1 over the display floor.
                recon_.from_image(img.data(), g);
                float pk = 1e-30f;
                for (int i = 0; i < NX * NY; ++i) pk = std::max(pk, std::hypot(re[i], im[i]));
                for (int i = 0; i < NX * NY; ++i) {
                    const float m = std::hypot(re[i], im[i]) / pk;
                    const float db = m > 0.0f ? 20.0f * std::log10(m) : -1000.0f;
                    img[i] = std::clamp(1.0f + db / m_.brush.floor_db, 0.0f, 1.0f);
                }
                m_.set_stamp(img, NX, NY);
                message = "stamp brush: k-space of the " + size + " image";
            } else {
                // At most 256 pixels on the long side: the letterboxed fit
                // with its bars trimmed off.
                std::vector<float> box;
                GreyImage lb = gi;
                fit_square(lb, NX, false, box);
                const double sc = (double)NX / std::max(gi.w, gi.h);
                const int w = std::clamp((int)std::lround(gi.w * sc), 1, NX);
                const int h = std::clamp((int)std::lround(gi.h * sc), 1, NY);
                const int x0 = (NX - w) / 2, y0 = (NY - h) / 2;
                std::vector<float> t((size_t)w * h);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) t[(size_t)y * w + x] = box[(size_t)(y0 + y) * NX + x0 + x];
                m_.set_stamp(t, w, h);
                message = "stamp brush: " + size + " image";
            }
            m_.brush.tool = kToolStamp;
            return true;
        default:
            recon_.from_image(img.data(), g);
            if (target == 3) {
                if (!save_cfl(save_path_, NX, NY, re, im, err)) {
                    message = err;
                    return false;
                }
                message = std::string("saved the image's k-space as ") + save_path_ + ".cfl/.hdr";
                return true;
            }
            m_.push_undo();
            m_.set_background(re, im);
            message = "loaded " + size + " image: its 2-D FFT is the background";
            return true;
    }
}

void Painter::handle_drop(const std::string& p) {
    if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
        std::snprintf(cfl_path_, sizeof cfl_path_, "%s", p.c_str());
        load_cfl_path(p);
    } else if (is_image_path(p)) {
        std::snprintf(img_path_, sizeof img_path_, "%s", p.c_str());
        load_image(p, drop_target_);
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
    m_.host_bpm = worker_.host_bpm.load();
    const float b = m_.prm.background_gain();
    if ((view_version_ != m_.version() || b != posted_bg_) && gl_ready_) {
        kspace_pixels(m_.cv, b, m_.brush.floor_db, px_);
        upload(tex_k_, px_);
        m_.cv.composite(b, comp_re_, comp_im_);
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = comp_re_.data();
        g.im = comp_im_.data();
        recon_.reconstruct(g, mag_.data());
        image_pixels(mag_, px_);
        upload(tex_i_, px_);
        view_version_ = m_.version();
        posted_bg_ = b;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool changed = force_post_ || posted_version_ != m_.version() || m_.prm != posted_prm_;
    if (changed && (auto_apply_ || force_post_) && now - last_post_ > std::chrono::milliseconds(120))
        post_now(fs);
}

void Painter::post_now(float fs) {
    m_.cv.composite(m_.prm.background_gain(), comp_re_, comp_im_);
    worker_.post(comp_re_, comp_im_, m_.prm, fs);
    posted_prm_ = m_.prm;
    posted_version_ = m_.version();
    force_post_ = false;
    last_post_ = std::chrono::steady_clock::now();
}

void Painter::zoom_about(float u, float v, float nz) {
    nz = std::clamp(nz, 1.0f, 16.0f);
    // Keep (u, v) under the cursor: offset from the centre scales by z / nz.
    view_u_ = u + (view_u_ - u) * zoom_ / nz;
    view_v_ = v + (view_v_ - v) * zoom_ / nz;
    zoom_ = nz;
    const float h = 0.5f / zoom_;
    view_u_ = std::clamp(view_u_, h, 1.0f - h);
    view_v_ = std::clamp(view_v_, h, 1.0f - h);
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
    ImGui::BeginDisabled(zoom_ == 1.0f);
    if (ImGui::Button("Fit")) {
        zoom_ = 1.0f;
        view_u_ = view_v_ = 0.5f;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Text("%.1fx", zoom_);
    ImGui::SameLine();
    ImGui::TextDisabled("  left: paint  right: erase  wheel: zoom  middle / space+drag: pan");

    // ---- k-space canvas
    if (L.x_off > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + L.x_off);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(m_.prm.mapping == 2 ? "k-space  (x: time, y: pitch)" : "k-space");
    draw_canvas(fs, side);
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

void Painter::draw_canvas(float fs, float side) {
    ImGuiIO& io = ImGui::GetIO();
    const float h = 0.5f / zoom_;
    const float u0 = view_u_ - h, v0 = view_v_ - h;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image((ImTextureID)(intptr_t)tex_k_, ImVec2(side, side), ImVec2(u0, v0),
                 ImVec2(u0 + 2 * h, v0 + 2 * h));
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("canvas", ImVec2(side, side),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);  // the wheel zooms here, never scrolls
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const ImVec2 mp = io.MousePos;
    // Texture coordinates under the mouse, and canvas coordinates with
    // cell centres on integers.
    const float mu = u0 + (mp.x - p0.x) / side * 2 * h, mv = v0 + (mp.y - p0.y) / side * 2 * h;
    const float gx = mu * NX - 0.5f, gy = mv * NY - 0.5f;

    // ---- zoom and pan
    if (hovered && io.MouseWheel != 0.0f) zoom_about(mu, mv, zoom_ * std::pow(1.25f, io.MouseWheel));
    const bool space = ImGui::IsKeyDown(ImGuiKey_Space) && !io.WantTextInput;
    if (active && (ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                   (space && ImGui::IsMouseDown(ImGuiMouseButton_Left)) || panning_)) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            panning_ = true;
            view_u_ -= io.MouseDelta.x / side * 2 * h;
            view_v_ -= io.MouseDelta.y / side * 2 * h;
            view_u_ = std::clamp(view_u_, h, 1.0f - h);
            view_v_ = std::clamp(view_v_, h, 1.0f - h);
        }
    }
    if (!active) panning_ = false;

    // ---- painting
    const bool lmb = active && !panning_ && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool rmb = active && !panning_ && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool pencil = m_.brush.tool == kToolPencil && !rmb && brush_mode_ == 0;
    if (pencil) {
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !space) m_.pencil_click(gx, gy);
        if (m_.in_stroke()) m_.stroke_end();
    } else if ((lmb || rmb) && !m_.in_stroke()) {
        m_.stroke_begin(gx, gy, rmb || brush_mode_ == 1);
    } else if (lmb || rmb) {
        m_.stroke_to(gx, gy);
    } else if (m_.in_stroke()) {
        m_.stroke_end();
    }

    draw_overlay(p0.x, p0.y, side);

    // ---- brush outline and tooltip
    if (!hovered) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cell_px = side * zoom_ / NX;
    if (pencil) {
        const int b = m_.prm.mapping == 2 ? 1 : m_.cell_size();
        const float cx = std::floor((gx + 0.5f) / b) * b, cy = std::floor((gy + 0.5f) / b) * b;
        const ImVec2 a(p0.x + (cx / NX - u0) / (2 * h) * side, p0.y + (cy / NY - v0) / (2 * h) * side);
        dl->AddRect(a, ImVec2(a.x + b * cell_px, a.y + b * cell_px), IM_COL32(255, 255, 255, 200));
    } else {
        const Brush& B = m_.brush;
        const ImU32 white = IM_COL32(255, 255, 255, 160);
        auto to_sx = [&](float x) { return p0.x + ((x + 0.5f) / NX - u0) / (2 * h) * side; };
        auto to_sy = [&](float y) { return p0.y + ((y + 0.5f) / NY - v0) / (2 * h) * side; };
        if ((B.tool == kToolHarmonic || B.tool == kToolChord) && brush_mode_ == 0 && !rmb) {
            // Preview the rows a click here would paint.
            const float half = std::max(3.0f, B.radius * cell_px);
            for (int r : m_.brush_rows(gy)) {
                const float y = to_sy((float)r);
                dl->AddLine(ImVec2(mp.x - half, y), ImVec2(mp.x + half, y), IM_COL32(255, 200, 90, 220), 2.0f);
            }
        } else if (B.tool == kToolComb && brush_mode_ == 0 && !rmb) {
            const int b = m_.prm.mapping == 2 ? 1 : m_.cell_size();
            const int grid = NX / b;
            const int cx = (int)std::floor((gx + 0.5f) / b), cy = (int)std::floor((gy + 0.5f) / b);
            for (int t = 0; t < B.comb_count; ++t) {
                const int x = m_.prm.mapping == 2 ? cx : cx + t * B.comb_spacing;
                const int y = m_.prm.mapping == 2 ? cy - t * B.comb_spacing : cy;
                if (x < 0 || y < 0 || x >= grid || y >= grid) continue;
                const ImVec2 a(to_sx(x * b - 0.5f), to_sy(y * b - 0.5f));
                dl->AddRect(a, ImVec2(a.x + b * cell_px, a.y + b * cell_px), IM_COL32(255, 200, 90, 220));
            }
        } else if (B.tool == kToolFadeLine && brush_mode_ == 0 && !rmb) {
            const int b = m_.prm.mapping == 2 ? 1 : m_.cell_size();
            const float cx = std::floor((gx + 0.5f) / b) * b, cy = std::floor((gy + 0.5f) / b) * b;
            const ImVec2 a(to_sx(cx - 0.5f), to_sy(cy - 0.5f));
            dl->AddRect(a, ImVec2(a.x + b * cell_px, a.y + b * cell_px), white);
        } else if (B.tool == kToolStamp && brush_mode_ == 0 && !rmb) {
            const float half = std::max(1.0f, B.radius) * cell_px;
            dl->AddRect(ImVec2(mp.x - half, mp.y - half), ImVec2(mp.x + half, mp.y + half), white);
        } else {
            dl->AddCircle(mp, std::max(2.0f, B.radius * cell_px), white, 32, 1.5f);
        }
    }
    const int ix = (int)std::lround(gx), iy = (int)std::lround(gy);
    if (ix < 0 || iy < 0 || ix >= NX || iy >= NY) return;
    const Canvas& cv = m_.cv;
    const Params& prm = m_.prm;
    const float bg = prm.background_gain();
    const int i = iy * NX + ix;
    const float m = std::hypot(bg * cv.bg_re[i] + cv.pt_re[i], bg * cv.bg_im[i] + cv.pt_im[i]) / cv.peak;
    const float db = m > 0 ? 20 * std::log10(m) : -999.0f;
    if (prm.mapping != 2) {
        const int b = m_.cell_size();
        const double t = m_.cell_time_s(ix / b, iy / b, fs);
        ImGui::SetTooltip("kx %d  ky %d   %.1f dB\necho at %.2f ms (%.2f beats)", ix - NX / 2,
                          iy - NY / 2, db, 1000.0 * t, t * m_.bpm() / 60.0);
    } else {
        const double f = kc::additive_row_freq(prm.additive(), NY, iy);
        const double t = (double)ix / (NX - 1) * prm.spec_duration_s;
        ImGui::SetTooltip("%.1f Hz (%s) at %.3f s (beat %.2f)   %.1f dB", f, note_name(f).c_str(), t,
                          t * m_.bpm() / 60.0, db);
    }
}

// Grid lines from 4x zoom, the cell grid, and the spectrogram's pitch
// labels and beat lines.
void Painter::draw_overlay(float p0x, float p0y, float side) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(ImVec2(p0x, p0y), ImVec2(p0x + side, p0y + side), true);
    const float h = 0.5f / zoom_;
    const float u0 = view_u_ - h, v0 = view_v_ - h;
    const float cell_px = side * zoom_ / NX;
    auto sx = [&](float x) { return p0x + (x / NX - u0) * zoom_ * side; };  // canvas edge x -> screen
    auto sy = [&](float y) { return p0y + (y / NY - v0) * zoom_ * side; };
    const int x_lo = std::max(0, (int)(u0 * NX)), x_hi = std::min(NX, (int)std::ceil((u0 + 2 * h) * NX));
    const int y_lo = std::max(0, (int)(v0 * NY)), y_hi = std::min(NY, (int)std::ceil((v0 + 2 * h) * NY));
    if (zoom_ >= 4.0f) {
        const ImU32 c = IM_COL32(255, 255, 255, 28);
        for (int x = x_lo; x <= x_hi; ++x) dl->AddLine(ImVec2(sx((float)x), p0y), ImVec2(sx((float)x), p0y + side), c);
        for (int y = y_lo; y <= y_hi; ++y) dl->AddLine(ImVec2(p0x, sy((float)y)), ImVec2(p0x + side, sy((float)y)), c);
    }
    const Params& prm = m_.prm;
    if (prm.mapping != 2 && m_.cell_size() > 1 && m_.cell_size() * cell_px >= 6.0f) {
        const int b = m_.cell_size();
        const ImU32 c = IM_COL32(255, 210, 120, 60);
        for (int x = (x_lo / b) * b; x <= x_hi; x += b) dl->AddLine(ImVec2(sx((float)x), p0y), ImVec2(sx((float)x), p0y + side), c);
        for (int y = (y_lo / b) * b; y <= y_hi; y += b) dl->AddLine(ImVec2(p0x, sy((float)y)), ImVec2(p0x + side, sy((float)y)), c);
    }
    if (prm.mapping == 2) {
        // Beat lines (bars brighter); skip beats when they crowd.
        const float beat_px = (m_.beat_x(1.0) - m_.beat_x(0.0)) * cell_px;
        const int every = beat_px >= 5.0f ? 1 : (beat_px * 4 >= 5.0f ? 4 : 0);
        if (every > 0) {
            for (int b = 0;; b += every) {
                const float x = m_.beat_x(b);
                if (x > NX - 1) break;
                const float px = sx(x + 0.5f);
                const bool bar = b % 4 == 0;
                dl->AddLine(ImVec2(px, p0y), ImVec2(px, p0y + side),
                            bar ? IM_COL32(255, 210, 120, 110) : IM_COL32(255, 210, 120, 45));
            }
        }
        // Row labels: Hz, or note names when rows snap to semitones.
        const kc::AdditiveParams a = prm.additive();
        const int step = std::max(1, (int)std::ceil(18.0f / cell_px));
        for (int y = y_lo - y_lo % step; y < y_hi; y += step) {
            const double f = kc::additive_row_freq(a, NY, y);
            const std::string s = prm.spec_snap ? note_name(f) : hz_label(f);
            const float py = sy(y + 0.5f);
            dl->AddLine(ImVec2(p0x, py), ImVec2(p0x + 5, py), IM_COL32(255, 255, 255, 140));
            const ImVec2 ts = ImGui::CalcTextSize(s.c_str());
            dl->AddRectFilled(ImVec2(p0x + 6, py - ts.y * 0.5f), ImVec2(p0x + 8 + ts.x, py + ts.y * 0.5f),
                              IM_COL32(0, 0, 0, 140));
            dl->AddText(ImVec2(p0x + 7, py - ts.y * 0.5f), IM_COL32(255, 255, 255, 200), s.c_str());
        }
    }
    dl->PopClipRect();
}

void Painter::draw_echo_list(float fs) {
    const float bpm = m_.bpm();
    if (events_version_ != m_.version() || events_prm_ != m_.prm || events_fs_ != fs ||
        events_bpm_ != bpm) {
        events_ = m_.events(fs, 500);
        events_version_ = m_.version();
        events_prm_ = m_.prm;
        events_fs_ = fs;
        events_bpm_ = bpm;
    }
    const bool spec = m_.prm.mapping == 2;
    ImGui::Text("%d event(s)%s", (int)events_.size(),
                events_.size() >= 500 ? " (the 500 strongest)" : "");
    if (events_.empty()) {
        ImGui::TextDisabled("Paint to add events; Enter applies an edit.");
        return;
    }
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("events", spec ? 5 : 4, tf, ImVec2(0, 220))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("ms");
    ImGui::TableSetupColumn("beats");
    if (spec) ImGui::TableSetupColumn("Hz");
    ImGui::TableSetupColumn("dB");
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
    ImGui::TableHeadersRow();
    const ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
    ImGuiListClipper clip;
    clip.Begin((int)events_.size());
    bool edited = false;
    while (clip.Step() && !edited) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd && !edited; ++r) {
            const Event e = events_[r];
            ImGui::PushID(r);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            double ms = e.time_s * 1000.0;
            if (ImGui::InputDouble("##t", &ms, 0, 0, "%.2f", enter)) {
                m_.event_set_time(e, ms / 1000.0, fs);
                edited = true;
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            double beats = e.beats;
            if (ImGui::InputDouble("##b", &beats, 0, 0, "%.3f", enter)) {
                m_.event_set_time(e, beats * 60.0 / bpm, fs);
                edited = true;
            }
            if (spec) {
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                double f = e.freq;
                if (ImGui::InputDouble("##f", &f, 0, 0, "%.1f", enter)) {
                    m_.event_set_freq(e, f);
                    edited = true;
                }
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            float db = e.level_db;
            if (ImGui::InputFloat("##l", &db, 0, 0, "%.1f", enter)) {
                m_.event_set_level(e, std::min(db, 20.0f));
                edited = true;
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) {
                m_.event_delete(e);
                edited = true;
            }
            ImGui::SetItemTooltip("Erase this event");
            ImGui::PopID();
        }
    }
    clip.End();
    ImGui::EndTable();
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
            if (ImGui::Button("Match clip 5")) {
                prm.son_gamma = 0.35f;
                prm.son_stretch = 4;
                prm.son_carrier = 5600.0f;
                prm.son_centric = false;
                prm.max_len_s = 10.0f;
                prm.cell_sync = false;
                prm.cell_samples = 1.0f;
                prm.cell_grid = kNumCellGrids - 1;
            }
        } else if (prm.mapping < 2) {
            ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo.");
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
            if (m_.host_bpm > 0.0f) ImGui::Text("Beat grid: host tempo %.1f BPM", m_.host_bpm);
            else ImGui::InputFloat("Tempo (BPM)", &prm.bpm, 1.0f, 10.0f, "%.1f");
            ImGui::Checkbox("Snap strokes to beats", &br.snap_beats);
        }
        if (prm.mapping != 2) {
            // Cell spacing and grid.
            int g = prm.cell_grid;
            const char* grids[] = {"16", "32", "64", "128", "256"};
            if (ImGui::Combo("Cells per row", &g, grids, kNumCellGrids)) prm.cell_grid = g;
            ImGui::SetItemTooltip("A coarse grid with wide spacing reads as a step sequencer:\n"
                                  "each cell is one step, rows follow each other.");
            ImGui::Checkbox("Sync spacing to tempo", &prm.cell_sync);
            if (prm.cell_sync) {
                ImGui::Combo("Cell = note", &prm.cell_note, kCellNoteNames, kNumCellNotes);
                if (m_.host_bpm > 0.0f) ImGui::Text("Host tempo %.1f BPM", m_.host_bpm);
                else ImGui::InputFloat("Tempo (BPM)", &prm.bpm, 1.0f, 10.0f, "%.1f");
                prm.bpm = std::clamp(prm.bpm, 20.0f, 400.0f);
            } else {
                ImGui::SliderFloat("Cell spacing", &prm.cell_samples, 1.0f, std::max(2.0f, 0.1f * fs),
                                   "%.0f samples", ImGuiSliderFlags_Logarithmic);
                ImGui::SetItemTooltip("Samples between neighbouring cells (1 = the plain raster).");
            }
            const Coverage c = coverage(prm, fs, m_.bpm());
            const int U = prm.mapping == 3 ? prm.son_stretch : 1;
            ImGui::Text("One cell = %.3f ms, one row = %.1f ms", 1000.0 * c.spacing * U / fs,
                        1000.0 * c.spacing * U * prm.cells_per_row() / fs);
            if (c.cut_s > 0.0)
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "Canvas covers %.2f s, last %.2f s cut",
                                   c.covers_s, c.cut_s);
            else
                ImGui::Text("Canvas covers %.2f s", c.covers_s);
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, 10.0f, "%.2f");
        }
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) post_now(fs);
        }
    }
    if (ImGui::CollapsingHeader("Layers", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(prm.painted_only);
        ImGui::SliderFloat("Background level", &prm.bg_level, 0.0f, 1.0f, "%.2f");
        ImGui::EndDisabled();
        ImGui::Checkbox("Painted only", &prm.painted_only);
        ImGui::SetItemTooltip("Hear only the paint layer (background level 0).");
        ImGui::SameLine();
        ImGui::Checkbox("Erase background too", &br.erase_bg);
        if (ImGui::Button("Clear paint")) {
            m_.push_undo();
            m_.clear_paint();
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear all")) {
            m_.push_undo();
            m_.clear_all();
        }
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            m_.push_undo();
            m_.load_phantom();
        }
        ImGui::SetItemTooltip("Shepp-Logan phantom as the background.");
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Combo("Tool", &br.tool, kToolNames, kToolCount);
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        ImGui::SameLine();
        ImGui::TextDisabled("(right button erases)");
        const bool spec = prm.mapping == 2;
        switch (br.tool) {
            case kToolPencil:
                ImGui::TextWrapped("One cell of the cell grid at the exact paint level; click a "
                                   "painted cell to remove it.");
                break;
            case kToolSpatter:
                ImGui::SliderInt("Dots per step", &br.sp_density, 1, 64);
                ImGui::SliderFloat("Dot size (cells)", &br.sp_dot, 0.5f, 6.0f, "%.1f");
                ImGui::SliderFloat("Level jitter (dB)", &br.sp_jitter_db, 0.0f, 30.0f, "%.0f");
                ImGui::InputInt("Seed", &br.sp_seed);
                ImGui::TextDisabled(spec ? "Spectrogram: granular texture." : "Raster: sparse random echoes.");
                break;
            case kToolFadeLine:
                ImGui::SliderFloat("Fade per cell (dB)", &br.fade_db, 0.0f, 24.0f, "%.1f");
                ImGui::TextWrapped("Drag along a row: h(t) = sum g^n d(t - n D), g = %.3f per cell, "
                                   "a feedback-delay echo train.",
                                   std::pow(10.0, -br.fade_db / 20.0));
                break;
            case kToolHarmonic:
                ImGui::SliderFloat("Roll-off p (a_k = k^-p)", &br.harm_p, 0.0f, 3.0f, "%.2f");
                ImGui::Checkbox("Odd harmonics only", &br.harm_odd);
                ImGui::SliderInt("Most harmonics", &br.harm_max, 1, 64);
                if (!spec) ImGui::TextDisabled("Meant for the spectrogram mapping.");
                break;
            case kToolChord:
                ImGui::Combo("Chord / scale", &br.chord, kChordNames, kNumChords);
                if (br.chord == kNumChords - 1)
                    ImGui::InputText("Semitones", br.chord_custom, sizeof br.chord_custom);
                if (!spec) ImGui::TextDisabled("Meant for the spectrogram mapping.");
                break;
            case kToolComb:
                ImGui::SliderInt("Lines", &br.comb_count, 2, 32);
                ImGui::SliderInt("Spacing (cells)", &br.comb_spacing, 1, 64);
                ImGui::TextDisabled(spec ? "Spectrogram: evenly spaced pitch rows." : "Raster: a regular echo pattern.");
                break;
            case kToolStamp:
                if (!m_.has_stamp()) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "Load an image under Image to k-space.");
                ImGui::TextDisabled("The image's brightness sets the level, scaled to the brush size.");
                break;
            default:
                break;
        }
        if (br.tool != kToolPencil) {
            if (br.tool != kToolFadeLine && br.tool != kToolComb)
                ImGui::SliderFloat(br.tool == kToolStamp ? "Size (half, cells)" : "Radius (cells)", &br.radius,
                                   0.5f, 40.0f, "%.1f");
            ImGui::SliderFloat("Strength", &br.strength, 0.01f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("Applied once per stroke to each cell, however long you hold.");
        }
        ImGui::SliderFloat("Paint level (dB)", &br.level_db, -80.0f, 0.0f, "%.0f");
        ImGui::Checkbox("Hard edge", &br.hard);
        ImGui::SameLine();
        ImGui::Checkbox("Random phase", &br.random_phase);
        ImGui::Checkbox("Conjugate symmetry (real image)", &br.conj_sym);
        if (ImGui::SliderFloat("Display floor (dB)", &br.floor_db, 20.0f, 140.0f, "%.0f"))
            m_.touch();
    }
    if (ImGui::CollapsingHeader("Echo list (paint layer)")) draw_echo_list(fs);
    if (ImGui::CollapsingHeader("Image to k-space")) {
        ImGui::InputText("Image file", img_path_, sizeof img_path_);
        ImGui::SetItemTooltip("PNG, JPEG or BMP; or drop one on the window.");
        int crop = img_crop_ ? 1 : 0;
        ImGui::RadioButton("Letterbox", &crop, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Crop to square", &crop, 1);
        img_crop_ = crop == 1;
        if (ImGui::Button("As background")) load_image(img_path_, 0);
        ImGui::SetItemTooltip("Greyscale, fitted to 256 x 256, centred 2-D FFT (k = 0 at the centre).");
        ImGui::SameLine();
        if (ImGui::Button("As spectrogram")) load_image(img_path_, 1);
        ImGui::SetItemTooltip("Brightness as magnitude, no FFT: the picture becomes audible as a "
                              "spectrogram.");
        ImGui::SameLine();
        if (ImGui::Button("As stamp")) load_image(img_path_, 2);
        ImGui::Checkbox("Stamp its k-space instead of the picture", &stamp_kspace_);
        if (ImGui::Button("Save its k-space .cfl")) load_image(img_path_, 3);
        ImGui::SetItemTooltip("Written to the 'Save as' name under Files.");
        const char* targets[] = {"Background", "Spectrogram", "Stamp brush"};
        ImGui::Combo("Dropped images", &drop_target_, targets, 3);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("A photo has no phase, so its k-space is conjugate-symmetric, "
                           "S(-k) = S(k)*: each echo has a mirror twin.");
        ImGui::PopStyleColor();
    }
    if (ImGui::CollapsingHeader("Files", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        ImGui::InputInt("Coil", &cfl_coil_);
        if (ImGui::Button("Load .cfl as background")) load_cfl_path(cfl_path_);
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        if (ImGui::Button("Save canvas .cfl")) {
            std::string err;
            m_.cv.composite(prm.background_gain(), comp_re_, comp_im_);
            message = save_cfl(save_path_, NX, NY, comp_re_, comp_im_, err) ? "saved canvas" : err;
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
