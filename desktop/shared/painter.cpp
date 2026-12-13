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
#include "image_io.h"
#include "presets.h"
#include "imgui.h"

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
    Canvas last_c;
    Params last_p;
    float last_fs = 48000.0f, built_bpm = 0.0f;
    bool have_last = false;
    for (;;) {
        Canvas c;
        Params p;
        float fs = 48000.0f;
        bool build = false;
        {
            std::unique_lock<std::mutex> l(mu_);
            // Wake periodically to follow host tempo changes.
            cv_.wait_for(l, std::chrono::milliseconds(100), [this] { return pending_ || resend_ || quit_; });
            if (quit_) return;
            if (pending_) {
                build = true;
                c = job_c_;
                p = job_p_;
                fs = job_fs_;
            } else if (!resend_) {
                const float hb = host_bpm();
                if (!have_last || !last_p.tempo_sync || !last_p.follow_host || hb <= 0.0f ||
                    std::fabs(effective_bpm(last_p, hb) - built_bpm) < 0.01f)
                    continue;
                build = true;  // host tempo moved: rebuild the last job
                c = last_c;
                p = last_p;
                fs = last_fs;
            }
            pending_ = false;
            resend_ = false;
        }
        std::vector<float> h;
        if (build) {
            const float hb = host_bpm();
            build_ir(c, p, fs, h, hb);
            built_bpm = effective_bpm(p, hb);
            last_c = std::move(c);
            last_p = p;
            last_fs = fs;
            have_last = true;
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
static void kspace_pixels(const std::vector<float>& re, const std::vector<float>& im, float peak,
                          float floor_db, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    for (int i = 0; i < NX * NY; ++i) {
        const float m = std::hypot(re[i], im[i]) / peak;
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

float panel_width(float w) { return std::clamp(0.28f * w, 300.0f, 420.0f); }

// ---------------------------------------------------------------- Painter
Painter::Painter(IrWorker::Sink sink) : worker_(std::move(sink)) {
    img_mem_.assign(4 << 20, 0);
    img_arena_.reset(img_mem_.data(), img_mem_.size());
    recon_.init(img_arena_, NX, NY);
    mag_.assign(NX * NY, 0.0f);
    last_post_ = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    last_key_ = last_post_;
    last_midi_ = last_post_;
    for (auto& t : ks_touch_time_) t = last_post_;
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
    message = "loaded k-space into the background (" + std::to_string(info.coils) + " coil(s))";
    return true;
}

bool Painter::load_image_as(const std::string& path, int what) {
    std::vector<float> px, fit;
    int w = 0, h = 0;
    std::string err;
    if (!load_image_grey(path, px, w, h, err)) {
        message = err;
        return false;
    }
    fit_image(px, w, h, NX, image_crop_, fit);
    char info[96];
    std::snprintf(info, sizeof info, " (%d x %d, %s)", w, h, image_crop_ ? "cropped" : "letterboxed");
    if (what == 2) {
        m_.set_stamp(fit, NX, NY);
        m_.brush.type = kStamp;
        message = std::string("image loaded as the stamp brush") + info;
        return true;
    }
    if (what == 1) {
        // Brightness as magnitude, no FFT: the picture is the spectrogram.
        m_.push_undo();
        m_.set_background(fit, std::vector<float>((size_t)NX * NY, 0.0f));
        m_.prm.mapping = 2;
        message = std::string("image loaded as a spectrogram") + info;
        return true;
    }
    std::vector<float> re, im;
    image_to_kspace(fit, NX, re, im);
    if (what == 3) {
        const bool ok = save_cfl(save_path_, NX, NY, re, im, err);
        message = ok ? std::string("saved the image's k-space as ") + save_path_ + ".cfl" : err;
        return ok;
    }
    m_.push_undo();
    m_.set_background(re, im);
    message = std::string("image k-space loaded as the background") + info +
              ". A photo has no phase, so its k-space is conjugate-symmetric.";
    return true;
}

void Painter::handle_drop(const std::string& p) {
    if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
        std::snprintf(cfl_path_, sizeof cfl_path_, "%s", p.c_str());
        load_cfl_path(p);
    } else if (is_image_file(p)) {
        std::snprintf(image_path_, sizeof image_path_, "%s", p.c_str());
        // In the spectrogram mapping a dropped picture becomes the spectrogram.
        load_image_as(p, m_.prm.mapping == 2 ? 1 : 0);
    }
}

bool Painter::key_gate() {
    const auto now = std::chrono::steady_clock::now();
    if (now - last_key_ < std::chrono::milliseconds(50)) return false;
    last_key_ = now;
    return true;
}

void Painter::key_undo() {
    if (key_gate()) m_.undo();
}

void Painter::key_redo() {
    if (key_gate()) m_.redo();
}

void Painter::handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (!io.KeyCtrl || io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Z)) {
        if (io.KeyShift) key_redo();
        else key_undo();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Y)) {
        key_redo();
    }
}

bool Painter::deserialize(const std::uint8_t* data, std::size_t size) {
    if (!m_.deserialize(data, size)) return false;
    view_dirty_ = true;
    sync_live();
    return true;
}

void Painter::set_live(LiveRunner* runner, std::vector<std::string> sources, std::function<float()> meter) {
    live_ = runner;
    live_sources_ = std::move(sources);
    live_meter_ = std::move(meter);
    live_synced_ = false;
    sync_live();
}

void Painter::sync_live() {
    if (!live_) return;
    Params& p = m_.prm;
    if (live_sources_.empty()) p.live_source = 0;
    else p.live_source = std::clamp(p.live_source, 0, (int)live_sources_.size() - 1);
    if (live_synced_ && p == live_prm_) return;
    live_->configure(p);
    live_prm_ = p;
    live_synced_ = true;
}

void Painter::apply_midi() {
    const auto now = std::chrono::steady_clock::now();
    const Params& p = m_.prm;
    KsHost h;
    h.set_mix = mix_;
    h.live = live_;
    if (ks_was_on_ != p.ks_on || ks_was_mode_ != p.ks_mode) {
        ks_.reset(h);
        ks_was_on_ = p.ks_on;
        ks_was_mode_ = p.ks_mode;
    }
    ks_wanted_.store(p.ks_on, std::memory_order_relaxed);
    // Messages left from a long pause (window closed, mode off) are stale.
    if (!p.ks_on || now - last_midi_ > std::chrono::seconds(1)) midi_q_.clear();
    last_midi_ = now;
    if (!p.ks_on) return;
    MidiMsg msg;
    int n = 0;
    while (n++ < 256 && midi_q_.pop(msg)) ks_.handle(msg, m_, h);
}

void Painter::service(float fs) {
    m_.fs = fs;
    m_.host_bpm = worker_.host_bpm();
    apply_midi();
    sync_live();
    post_if_changed(fs);
}

void Painter::update(float fs) {
    apply_midi();
    sync_live();
    m_.fs = fs;
    m_.host_bpm = worker_.host_bpm();
    if ((view_dirty_ || view_rev_ != m_.revision() || m_.prm.bg_level != posted_prm_.bg_level ||
         m_.prm.painted_only != posted_prm_.painted_only) && gl_ready_) {
        std::vector<float> re, im;
        composite(m_.cv, m_.prm, re, im);
        kspace_pixels(re, im, m_.cv.peak, m_.brush.floor_db, px_);
        upload(tex_k_, px_);
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = re.data();
        g.im = im.data();
        recon_.reconstruct(g, mag_.data());
        image_pixels(mag_, px_);
        upload(tex_i_, px_);
        view_dirty_ = false;
        view_rev_ = m_.revision();
    }
    post_if_changed(fs);
}

void Painter::post_if_changed(float fs) {
    const auto now = std::chrono::steady_clock::now();
    const bool changed = force_post_ || posted_rev_ != m_.revision() || m_.prm != posted_prm_;
    if (changed && auto_apply_ && now - last_post_ > std::chrono::milliseconds(120)) post_now(fs);
}

void Painter::post_now(float fs) {
    sync_live();
    worker_.post(m_.cv, m_.prm, fs);
    posted_prm_ = m_.prm;
    posted_rev_ = m_.revision();
    force_post_ = false;
    last_post_ = std::chrono::steady_clock::now();
}

void Painter::draw_main(float fs, const std::function<void()>& extra_panel) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float panel_w = panel_width(vp->WorkSize.x);
    ImGui::BeginChild("views", ImVec2(-panel_w, 0));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    draw_views(fs, avail.x, avail.y);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("panel", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::PushItemWidth(-std::min(150.0f, 0.42f * panel_w));
    if (extra_panel) extra_panel();
    draw_panels(fs);
    ImGui::PopItemWidth();
    ImGui::EndChild();
    ImGui::End();
}

static const char* note_name(int midi) {
    static const char* n[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return n[((midi % 12) + 12) % 12];
}

void Painter::draw_views(float fs, float width, float height) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float bar = ImGui::GetFrameHeightWithSpacing();
    const float min_plot = 80.0f;
    // Toolbar, view labels, the two squares, IR label, IR plot.
    const float fixed = bar + line + line + st.ItemSpacing.y;
    float side = std::min((width - st.ItemSpacing.x) / 2.0f, height - fixed - min_plot);
    side = std::max(side, 100.0f);
    const float plot_h = std::max(min_plot, height - fixed - side);

    // ---- toolbar
    ImGui::BeginDisabled(!m_.can_undo());
    if (ImGui::Button("Undo")) m_.undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_.can_redo());
    if (ImGui::Button("Redo")) m_.redo();
    ImGui::EndDisabled();
    ImGui::SameLine(0, 18);
    ImGui::RadioButton("Brush", &tool_, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Pencil", &tool_, 1);
    ImGui::SetItemTooltip("One cell at exactly the paint level; click a painted cell to remove it.");
    ImGui::SameLine(0, 18);
    if (ImGui::Button("Fit")) fit_view();
    ImGui::SameLine();
    ImGui::Text("%.1fx", zoom_);
    ImGui::SameLine(0, 18);
    ImGui::TextDisabled("wheel: zoom  middle/space-drag: pan  Ctrl+Z/Y");

    // ---- k-space canvas (the pair is centred when the window is wider than it)
    const float spare = width - (2.0f * side + st.ItemSpacing.x);
    if (spare > 1.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 0.5f * spare);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(m_.prm.painted_only ? "k-space (paint layer only)" : "k-space");
    draw_canvas(fs, side);
    ImGui::EndGroup();
    ImGui::SameLine();
    // ---- reconstructed image
    ImGui::BeginGroup();
    ImGui::TextUnformatted("image  (inverse 2-D FFT of the canvas)");
    ImGui::Image((ImTextureID)(intptr_t)tex_i_, ImVec2(side, side));
    ImGui::EndGroup();
    // ---- impulse response
    const bool live = live_ && live_->enabled();
    int irfs = 48000;
    std::vector<float> ir;
    if (live) {
        ir = live_->snapshot(&irfs);
    } else {
        ir = worker_.last_ir();
        irfs = worker_.last_fs();
    }
    if (live && ir.empty())
        ImGui::TextUnformatted("live impulse response: waiting for the sidechain (audio must be running)");
    else if (live)
        ImGui::Text("live impulse response (sidechain snapshot): %d samples, %.3f s, %d loaded",
                    (int)ir.size(), ir.size() / (double)std::max(1, irfs), live_->loads());
    else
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
                     ImVec2(ImGui::GetContentRegionAvail().x, plot_h));
}

void Painter::draw_canvas(float fs, float side) {
    ImGuiIO& io = ImGui::GetIO();
    const float vs = NX / zoom_;  // visible cells across
    u0_ = std::clamp(u0_, 0.0f, NX - vs);
    v0_ = std::clamp(v0_, 0.0f, NY - vs);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image((ImTextureID)(intptr_t)tex_k_, ImVec2(side, side), ImVec2(u0_ / NX, v0_ / NY),
                 ImVec2((u0_ + vs) / NX, (v0_ + vs) / NY));
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("canvas", ImVec2(side, side),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const ImVec2 mp = io.MousePos;
    const float cell_px = side / vs;
    auto to_grid = [&](const ImVec2& p, float* gx, float* gy) {
        *gx = u0_ + (p.x - p0.x) / cell_px;
        *gy = v0_ + (p.y - p0.y) / cell_px;
    };
    float gx, gy;
    to_grid(mp, &gx, &gy);

    // Zoom about the cursor.
    if (hovered && io.MouseWheel != 0.0f) {
        const float z = std::clamp(zoom_ * std::pow(1.25f, io.MouseWheel), 1.0f, 16.0f);
        const float nvs = NX / z;
        u0_ = gx - (mp.x - p0.x) / side * nvs;
        v0_ = gy - (mp.y - p0.y) / side * nvs;
        zoom_ = z;
        u0_ = std::clamp(u0_, 0.0f, NX - nvs);
        v0_ = std::clamp(v0_, 0.0f, NY - nvs);
    }
    // Pan: middle drag, or space + left drag.
    const bool lmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool rmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool mmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool space = !io.WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space);
    if (ImGui::IsItemActivated()) panning_ = mmb || (lmb && space);
    if (!active) panning_ = false;
    if (panning_) {
        u0_ -= io.MouseDelta.x / cell_px;
        v0_ -= io.MouseDelta.y / cell_px;
    } else if (tool_ == 1) {
        if (ImGui::IsItemActivated() && lmb) m_.pencil_down(gx, gy);
        else if (lmb) m_.pencil_drag(gx, gy);
        else m_.pencil_up();
    } else {
        if ((lmb || rmb) && !m_.in_stroke()) m_.begin_stroke(gx, gy, rmb || brush_mode_ == 1);
        else if (lmb || rmb) m_.stroke_to(gx, gy);
        else if (m_.in_stroke()) m_.end_stroke();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + side, p0.y + side), true);
    draw_canvas_overlays(dl, p0, side);
    if (hovered && !panning_) {
        if (tool_ == 1) {
            int x0, y0, w, h;
            m_.cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
            dl->AddRect(ImVec2(p0.x + (x0 - u0_) * cell_px, p0.y + (y0 - v0_) * cell_px),
                        ImVec2(p0.x + (x0 + w - u0_) * cell_px, p0.y + (y0 + h - v0_) * cell_px),
                        IM_COL32(255, 255, 255, 200), 0.0f, 0, 1.5f);
        } else {
            const BrushSettings& br = m_.brush;
            const ImU32 col = IM_COL32(255, 255, 255, 160);
            std::vector<int> rows;
            std::vector<float> lv;
            m_.pitch_rows(gy, rows, lv);
            if ((br.type == kHarmonic || br.type == kChord) && !rows.empty()) {
                for (int y : rows) {
                    const float yy = p0.y + (y + 0.5f - v0_) * cell_px;
                    dl->AddLine(ImVec2(mp.x - br.radius * cell_px, yy), ImVec2(mp.x + br.radius * cell_px, yy), col, 2.0f);
                }
            } else if (br.type == kComb) {
                for (int k = 0; k < br.comb_count; ++k) {
                    const float o = k * br.comb_spacing * cell_px;
                    dl->AddCircle(ImVec2(mp.x + (br.comb_columns ? o : 0), mp.y + (br.comb_columns ? 0 : o)),
                                  std::max(2.0f, br.radius * cell_px), col, 24, 1.0f);
                }
            } else if (br.type == kStamp && m_.has_stamp()) {
                const float r = br.radius * cell_px;
                dl->AddRect(ImVec2(mp.x - r, mp.y - r), ImVec2(mp.x + r, mp.y + r), col, 0.0f, 0, 1.5f);
            } else {
                dl->AddCircle(mp, std::max(2.0f, br.radius * cell_px), col, 32, 1.5f);
            }
        }
    }
    dl->PopClipRect();

    // Tooltip: what the cell under the cursor becomes.
    const int ix = (int)std::floor(gx), iy = (int)std::floor(gy);
    if (hovered && !panning_ && ix >= 0 && iy >= 0 && ix < NX && iy < NY) {
        const Params& prm = m_.prm;
        std::vector<float> re, im;
        const int i = iy * NX + ix;
        const float b = prm.painted_only ? 0.0f : prm.bg_level;
        const float m = std::hypot(b * m_.cv.bg.re[i] + m_.cv.paint.re[i],
                                   b * m_.cv.bg.im[i] + m_.cv.paint.im[i]) / m_.cv.peak;
        const float db = m > 0 ? 20 * std::log10(m) : -999.0f;
        if (prm.mapping != 2) {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            std::vector<int> order(NY);
            const kc::CellLayout lay = cell_layout(prm, fs, m_.host_bpm);
            const int n = kc::cell_index(g, raster_order(prm), lay, ix, iy, order.data());
            const double t = kc::cell_sample(n, cell_period(prm, fs, m_.host_bpm)) / fs +
                             prm.predelay_ms / 1000.0;
            const double beats = t * effective_bpm(prm, m_.host_bpm) / 60.0;
            ImGui::SetTooltip("kx %d  ky %d   %.1f dB\ncell %d: echo at %.2f ms (%.2f beats)",
                              ix - NX / 2, iy - NY / 2, db, n, 1000.0 * t, beats);
        } else {
            const double f = kc::additive_row_freq(m_.additive_params(), NY, iy);
            const double t = (double)ix / (NX - 1) * prm.spec_duration_s;
            const int midi = (int)std::lround(69 + 12 * std::log2(f / 440.0));
            ImGui::SetTooltip("%.1f Hz (%s%d) at %.3f s (%.2f beats)   %.1f dB", f, note_name(midi),
                              midi / 12 - 1, t, t * effective_bpm(prm, m_.host_bpm) / 60.0, db);
        }
    }
}

void Painter::draw_canvas_overlays(ImDrawList* dl, const ImVec2& p0, float side) {
    const Params& prm = m_.prm;
    const float vs = NX / zoom_;
    const float cell_px = side / vs;
    auto sx = [&](float x) { return p0.x + (x - u0_) * cell_px; };
    auto sy = [&](float y) { return p0.y + (y - v0_) * cell_px; };
    // Fine grid from 4x zoom.
    if (zoom_ >= 4.0f) {
        const ImU32 c = IM_COL32(255, 255, 255, 28);
        for (int x = (int)u0_; x <= (int)(u0_ + vs) + 1; ++x) dl->AddLine(ImVec2(sx(x), p0.y), ImVec2(sx(x), p0.y + side), c);
        for (int y = (int)v0_; y <= (int)(v0_ + vs) + 1; ++y) dl->AddLine(ImVec2(p0.x, sy(y)), ImVec2(p0.x + side, sy(y)), c);
    }
    // Coarse raster cells: the step-sequencer grid.
    if (prm.mapping != 2 && prm.cells_per_row < NX) {
        const int b = NX / std::max(1, prm.cells_per_row);
        if (b * cell_px >= 4.0f) {
            const ImU32 c = IM_COL32(120, 220, 230, 70);
            for (int x = 0; x <= NX; x += b) dl->AddLine(ImVec2(sx(x), p0.y), ImVec2(sx(x), p0.y + side), c);
            for (int y = 0; y <= NY; y += b) dl->AddLine(ImVec2(p0.x, sy(y)), ImVec2(p0.x + side, sy(y)), c);
        }
    }
    if (prm.mapping != 2) return;
    // Spectrogram: beat lines (grid step, beats, bars) and pitch labels.
    const double T = m_.grid_step_s();
    const double beat = 60.0 / effective_bpm(prm, m_.host_bpm);
    const double cols_per_s = (NX - 1) / std::max(1e-3, (double)prm.spec_duration_s);
    if (T * cols_per_s * cell_px >= 3.0) {
        for (int k = 0; k * T <= prm.spec_duration_s + 1e-9; ++k) {
            const double t = k * T;
            const double nb = t / beat;
            const bool on_beat = std::fabs(nb - std::round(nb)) < 1e-6;
            const bool on_bar = on_beat && ((long)std::lround(nb) % 4 == 0);
            const ImU32 c = on_bar ? IM_COL32(255, 210, 120, 120)
                                   : on_beat ? IM_COL32(255, 210, 120, 60) : IM_COL32(255, 255, 255, 25);
            const float x = sx((float)(t * cols_per_s) + 0.5f);
            dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p0.y + side), c);
        }
    }
    const kc::AdditiveParams a = m_.additive_params();
    char buf[32];
    float last_y = -1e9f;
    if (prm.spec_snap) {
        // Note names: every C, plus E and G when zoomed in.
        for (int midi = 12; midi < 128; ++midi) {
            const int pc = midi % 12;
            if (!(pc == 0 || (zoom_ >= 3.0f && (pc == 4 || pc == 7)))) continue;
            const double f = 440.0 * std::pow(2.0, (midi - 69) / 12.0);
            if (f < prm.spec_fmin || f > prm.spec_fmax) continue;
            const float y = sy(kc::additive_freq_row(a, NY, f) + 0.5f);
            if (std::fabs(y - last_y) < 12.0f) continue;
            last_y = y;
            std::snprintf(buf, sizeof buf, "%s%d", note_name(midi), midi / 12 - 1);
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + 6, y), IM_COL32(255, 255, 255, 160));
            dl->AddText(ImVec2(p0.x + 8, y - 7), IM_COL32(255, 255, 255, 190), buf);
        }
    } else {
        static const double hz[] = {20, 30, 50, 100, 200, 300, 500, 1000, 2000, 3000, 5000, 10000, 15000};
        for (double f : hz) {
            if (f < prm.spec_fmin || f > prm.spec_fmax) continue;
            const float y = sy(kc::additive_freq_row(a, NY, f) + 0.5f);
            if (std::fabs(y - last_y) < 12.0f) continue;
            last_y = y;
            if (f >= 1000) std::snprintf(buf, sizeof buf, "%gk", f / 1000);
            else std::snprintf(buf, sizeof buf, "%g", f);
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + 6, y), IM_COL32(255, 255, 255, 160));
            dl->AddText(ImVec2(p0.x + 8, y - 7), IM_COL32(255, 255, 255, 190), buf);
        }
    }
}

void Painter::draw_echo_list() {
    const Params& prm = m_.prm;
    if (!events_valid_ || events_rev_ != m_.revision() || events_prm_ != prm) {
        events_ = m_.events(500);
        events_rev_ = m_.revision();
        events_prm_ = prm;
        events_valid_ = true;
    }
    const bool spec = prm.mapping == 2;
    ImGui::Text("%d event(s) in the paint layer%s", (int)events_.size(),
                events_.size() >= 500 ? " (strongest 500)" : "");
    const float bpm = effective_bpm(prm, m_.host_bpm);
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("events", spec ? 5 : 5, tf, ImVec2(0, 220))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(spec ? "time (s)" : "time (ms)");
    ImGui::TableSetupColumn("beats");
    ImGui::TableSetupColumn(spec ? "pitch (Hz)" : "cell");
    ImGui::TableSetupColumn("level (dB)");
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22.0f);
    ImGui::TableHeadersRow();
    int act = -1, what = 0;  // what: 1 time, 2 level, 3 pitch, 4 delete
    double val = 0.0;
    ImGuiListClipper clip;
    clip.Begin((int)events_.size());
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const Event& e = events_[r];
            ImGui::TableNextRow();
            ImGui::PushID(r);
            const ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            double t = spec ? e.time_s : e.time_s * 1000.0;
            if (ImGui::InputDouble("##t", &t, 0, 0, spec ? "%.3f" : "%.2f", enter)) {
                act = r; what = 1; val = spec ? t : t / 1000.0;
            }
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", e.time_s * bpm / 60.0);
            ImGui::TableNextColumn();
            if (spec) {
                ImGui::SetNextItemWidth(-1);
                double f = e.freq_hz;
                if (ImGui::InputDouble("##f", &f, 0, 0, "%.1f", enter)) { act = r; what = 3; val = f; }
            } else {
                ImGui::Text("%d", e.n);
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            float l = e.level_db;
            if (ImGui::InputFloat("##l", &l, 0, 0, "%.1f", enter)) { act = r; what = 2; val = l; }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) { act = r; what = 4; }
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
    if (act >= 0) {
        const Event e = events_[act];
        if (what == 1) m_.event_move_time(e, val);
        else if (what == 2) m_.event_set_level(e, (float)val);
        else if (what == 3) m_.event_move_freq(e, val);
        else m_.event_delete(e);
        events_valid_ = false;
    }
}

// A plain schematic of the KeyStep 37's MIDI controls: transport, four
// knobs, the two touch strips and 37 keys. The last control touched glows;
// hovering one shows what it does in the current mapping.
void Painter::draw_keystep_panel() {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("KeyStep 37 mode")) return;
    ImGui::Checkbox("Use a KeyStep 37 (MIDI)", &p.ks_on);
    ImGui::SetItemTooltip("Every MIDI control of the KeyStep drives a setting. Plugin: route the KeyStep's "
                          "MIDI to this plug-in. App: pick the MIDI input in the Audio panel.");
    ImGui::RadioButton("Another instrument (live)", &p.ks_mode, kKsLive);
    ImGui::SameLine();
    ImGui::RadioButton("Image / canvas", &p.ks_mode, kKsImage);
    if (p.ks_mode == kKsLive && live_ && !p.live_on)
        ImGui::TextDisabled("Live mode is off: press Play on the KeyStep or tick it below.");
    if (p.ks_mode == kKsImage) {
        if (ImGui::Button(p.mapping == 2 ? "Snap to semitones" : "Step grid: 16 per row, 1/16 notes")) {
            Keystep::setup_steps(m_);
        }
        ImGui::SetItemTooltip("Raster: keys become steps of a 16-step-per-row grid at the tempo. "
                              "Spectrogram: notes snap to semitones.");
    }

    // ---- schematic
    const auto now = std::chrono::steady_clock::now();
    for (int c = 0; c < kKsCount; ++c)
        if (ks_.touches[c] != ks_touch_seen_[c]) {
            ks_touch_seen_[c] = ks_.touches[c];
            ks_touch_time_[c] = now;
        }
    auto glow = [&](int c) {
        const float age = std::chrono::duration<float>(now - ks_touch_time_[c]).count();
        return std::clamp(1.0f - age / 0.8f, 0.0f, 1.0f);
    };
    auto mixc = [](float g, int base) {
        const int r = (int)(base + g * (40 - base)), gg = (int)(base + g * (220 - base)),
                  b = (int)(base + g * (200 - base));
        return IM_COL32(r, gg, b, 255);
    };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = std::max(240.0f, ImGui::GetContentRegionAvail().x), H = 150.0f;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("ks_schematic", ImVec2(W, H));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetIO().MousePos;
    int hover = -1;
    auto in = [&](float x0, float y0, float x1, float y1) {
        return hovered && mp.x >= o.x + x0 && mp.x < o.x + x1 && mp.y >= o.y + y0 && mp.y < o.y + y1;
    };
    const ImU32 edge = IM_COL32(90, 100, 110, 255), text = IM_COL32(200, 205, 210, 255);
    dl->AddRectFilled(o, ImVec2(o.x + W, o.y + H), IM_COL32(28, 31, 35, 255), 6.0f);
    // Transport (top left).
    const char* tl[3] = {"Stop", "Play", "Rec"};
    const int tc[3] = {kKsStop, kKsPlay, kKsRec};
    for (int i = 0; i < 3; ++i) {
        const float x0 = 8.0f + i * 42.0f, y0 = 10.0f;
        dl->AddRectFilled(ImVec2(o.x + x0, o.y + y0), ImVec2(o.x + x0 + 36, o.y + y0 + 22),
                          mixc(glow(tc[i]), 50), 3.0f);
        dl->AddRect(ImVec2(o.x + x0, o.y + y0), ImVec2(o.x + x0 + 36, o.y + y0 + 22), edge, 3.0f);
        dl->AddText(ImVec2(o.x + x0 + 4, o.y + y0 + 4), text, tl[i]);
        if (in(x0, y0, x0 + 36, y0 + 22)) hover = tc[i];
    }
    if ((p.ks_mode == kKsLive && ks_.rec_latch) || (p.ks_mode == kKsImage && ks_.erase_keys))
        dl->AddCircleFilled(ImVec2(o.x + 8 + 84 + 31, o.y + 15), 3.0f, IM_COL32(230, 60, 60, 255));
    // Knobs (top right).
    for (int k = 0; k < 4; ++k) {
        const int c = kKsKnob1 + k;
        const float cx = W - 26.0f - (3 - k) * 40.0f, cy = 24.0f, r = 14.0f;
        dl->AddCircleFilled(ImVec2(o.x + cx, o.y + cy), r, mixc(glow(c), 50));
        dl->AddCircle(ImVec2(o.x + cx, o.y + cy), r, edge);
        const float a = 3.14159f * (0.75f + 1.5f * ks_.value[c]);
        dl->AddLine(ImVec2(o.x + cx, o.y + cy),
                    ImVec2(o.x + cx + std::cos(a) * (r - 2), o.y + cy + std::sin(a) * (r - 2)), text, 2.0f);
        char lab[8];
        std::snprintf(lab, sizeof lab, "%d", k + 1);
        dl->AddText(ImVec2(o.x + cx - 3, o.y + cy + r + 1), text, lab);
        if (in(cx - r, cy - r, cx + r, cy + r)) hover = c;
    }
    // Touch strips (bottom left) and pedal / aftertouch markers.
    const float ky0 = 60.0f, ky1 = H - 8.0f;
    const int sc[2] = {kKsPitch, kKsMod};
    for (int i = 0; i < 2; ++i) {
        const float x0 = 8.0f + i * 18.0f;
        dl->AddRectFilled(ImVec2(o.x + x0, o.y + ky0), ImVec2(o.x + x0 + 12, o.y + ky1), mixc(glow(sc[i]), 40), 3.0f);
        dl->AddRect(ImVec2(o.x + x0, o.y + ky0), ImVec2(o.x + x0 + 12, o.y + ky1), edge, 3.0f);
        const float t = i == 0 ? 0.5f + 0.5f * ks_.value[kKsPitch] : ks_.value[kKsMod];
        const float y = ky1 - t * (ky1 - ky0);
        dl->AddLine(ImVec2(o.x + x0, o.y + y), ImVec2(o.x + x0 + 12, o.y + y), text, 2.0f);
        if (in(x0, ky0, x0 + 12, ky1)) hover = sc[i];
    }
    // Keys: 22 white keys, C to C (MIDI 48..84 shown; other octaves fold in).
    const float kx0 = 48.0f, kx1 = W - 8.0f, wk = (kx1 - kx0) / 22.0f;
    const int white[7] = {0, 2, 4, 5, 7, 9, 11};
    int lit = -1;
    if (ks_.touches[kKsKeys] > 0) {
        lit = (int)std::lround(ks_.value[kKsKeys] * 127.0f);
        while (lit < 48) lit += 12;
        while (lit > 84) lit -= 12;
    }
    const float kg = glow(kKsKeys);
    for (int i = 0; i < 22; ++i) {
        const int note = 48 + 12 * (i / 7) + white[i % 7];
        const float x = kx0 + i * wk;
        const ImU32 col = note == lit ? mixc(std::max(kg, 0.35f), 200) : IM_COL32(215, 218, 222, 255);
        dl->AddRectFilled(ImVec2(o.x + x, o.y + ky0), ImVec2(o.x + x + wk - 1, o.y + ky1), col, 2.0f);
    }
    for (int i = 0; i < 21; ++i) {
        const int pc = white[i % 7];
        if (pc == 4 || pc == 11) continue;
        const int note = 48 + 12 * (i / 7) + pc + 1;
        const float x = kx0 + (i + 1) * wk - wk * 0.3f;
        const ImU32 col = note == lit ? mixc(std::max(kg, 0.35f), 20) : IM_COL32(25, 27, 30, 255);
        dl->AddRectFilled(ImVec2(o.x + x, o.y + ky0), ImVec2(o.x + x + wk * 0.6f, o.y + ky0 + (ky1 - ky0) * 0.6f),
                          col, 1.0f);
    }
    if (in(kx0, ky0, kx1, ky1)) hover = kKsKeys;
    // Pedal and aftertouch indicators (between transport and knobs).
    const float mx = 140.0f;
    if (W - 190.0f > mx + 60.0f) {
        dl->AddText(ImVec2(o.x + mx, o.y + 8), ks_.sustain() ? IM_COL32(40, 220, 200, 255) : text,
                    ks_.sustain() ? "Pedal: down" : "Pedal: up");
        dl->AddRectFilled(ImVec2(o.x + mx, o.y + 28), ImVec2(o.x + mx + 50 * ks_.value[kKsAftertouch], o.y + 36),
                          mixc(std::max(glow(kKsAftertouch), 0.4f), 60));
        dl->AddRect(ImVec2(o.x + mx, o.y + 28), ImVec2(o.x + mx + 50, o.y + 36), edge);
        dl->AddText(ImVec2(o.x + mx + 54, o.y + 24), text, "AT");
        if (in(mx, 4, mx + 80, 24)) hover = kKsSustain;
        if (in(mx, 24, mx + 80, 40)) hover = kKsAftertouch;
    }
    if (hover >= 0)
        ImGui::SetTooltip("%s: %s", Keystep::control_name(hover), Keystep::control_action(p.ks_mode, hover));

    // ---- status and the full list
    if (!ks_.last_action.empty()) ImGui::TextWrapped("%s", ks_.last_action.c_str());
    if (p.ks_mode == kKsImage)
        ImGui::TextDisabled(p.mapping == 2 ? "step cursor at column %d" : "C3 = step %d", 
                            p.mapping == 2 ? ks_.cursor_x : ks_.raster_offset);
    for (int k = 0; k < 4; ++k) {
        char lab[48];
        if (ks_.learn == k) std::snprintf(lab, sizeof lab, "Turn knob %d...##l%d", k + 1, k);
        else std::snprintf(lab, sizeof lab, "K%d: CC %d##l%d", k + 1, p.ks_cc[k], k);
        if (ImGui::SmallButton(lab)) ks_.learn = ks_.learn == k ? -1 : k;
        ImGui::SetItemTooltip("Click, then turn the knob to assign its CC.");
        if (k < 3) ImGui::SameLine();
    }
    if (ImGui::BeginTable("ks_map", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("does");
        for (int c = 0; c < kKsCount; ++c) {
            ImGui::TableNextRow();
            if (glow(c) > 0.0f)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
                                       IM_COL32(30, 120, 110, (int)(40 + 120 * glow(c))));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Keystep::control_name(c));
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", Keystep::control_action(p.ks_mode, c));
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Shift, Hold, Chord, Arp/Seq, Tap and Octave work on the KeyStep itself; "
                        "their notes arrive as keys.");
}

void Painter::draw_live_panel(float fs) {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("Live impulse response (sidechain)")) return;
    ImGui::Checkbox("Use the sidechain as the impulse response", &p.live_on);
    ImGui::SetItemTooltip("Convolve the input with recent snapshots of a second sound, crossfading "
                          "from one snapshot to the next. The canvas comes back when this is off.");
    if (!live_sources_.empty()) {
        std::vector<const char*> names;
        for (const std::string& s : live_sources_) names.push_back(s.c_str());
        ImGui::Combo("Source", &p.live_source, names.data(), (int)names.size());
    }
    ImGui::SliderFloat("Window (ms)", &p.live_window_ms, 10.0f, 1000.0f * kLiveMaxWindowS, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Length of each snapshot, i.e. of the impulse response.");
    ImGui::SliderFloat("Update (ms)", &p.live_update_ms, 10.0f, 2000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Time between snapshots. A new one waits for the running crossfade.");
    ImGui::SliderFloat("Crossfade (ms)", &p.live_fade_ms, 3.0f, 1000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::Checkbox("Equal-power crossfade", &p.live_equal_power);
    ImGui::SetItemTooltip("Keeps the level steady between unrelated snapshots (linear dips 3 dB).");
    ImGui::SliderFloat("Edge fade (ms)", &p.live_edge_ms, 0.0f, 50.0f, "%.1f");
    ImGui::SliderFloat("Silence gate (dB)", &p.live_gate_db, -100.0f, -10.0f, "%.0f");
    int mute = p.live_mute ? 1 : 0;
    ImGui::TextUnformatted("When the sidechain is silent:");
    ImGui::RadioButton("Hold the last response", &mute, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Mute", &mute, 1);
    p.live_mute = mute == 1;
    const float block_ms = 1000.0f * 128.0f / std::max(fs, 1.0f);
    if (p.live_update_ms < p.live_fade_ms + block_ms)
        ImGui::TextDisabled("Updates come every %.0f ms (fade + load).", p.live_fade_ms + block_ms);
    if (live_meter_) {
        ImGui::ProgressBar(std::min(1.0f, live_meter_()), ImVec2(ImGui::CalcItemWidth(), 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("sidechain");
    }
    if (p.live_on && live_) {
        const float rms = live_->window_rms();
        ImGui::Text("%s (window %.0f dBFS)", live_status_text(live_->status()),
                    rms > 0.0f ? 20.0f * std::log10(rms) : -120.0f);
    }
}

void Painter::draw_presets_panel() {
    if (!ImGui::CollapsingHeader("Presets", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const auto& lib = factory_presets();
    // ---- factory library
    factory_sel_ = std::clamp(factory_sel_, 0, (int)lib.size() - 1);
    char cur[96];
    std::snprintf(cur, sizeof cur, "%s: %s", lib[factory_sel_].category, lib[factory_sel_].name);
    if (ImGui::BeginCombo("Library", cur, ImGuiComboFlags_HeightLarge)) {
        const char* cat = "";
        for (int i = 0; i < (int)lib.size(); ++i) {
            if (std::strcmp(cat, lib[i].category) != 0) {
                cat = lib[i].category;
                ImGui::SeparatorText(cat);
            }
            if (ImGui::Selectable(lib[i].name, factory_sel_ == i)) factory_sel_ = i;
            ImGui::SetItemTooltip("%s", lib[i].description);
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button("Load from library")) {
        load_factory_preset(m_, factory_sel_, m_.fs);
        message = std::string("loaded ") + lib[factory_sel_].name + " (Undo goes back)";
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", lib[factory_sel_].description);
    ImGui::PopStyleColor();

    // ---- user presets (files)
    ImGui::SeparatorText("My presets");
    if (!presets_listed_) {
        preset_folder_ = preset_folder();
        user_presets_ = list_presets(preset_folder_);
        presets_listed_ = true;
        if (user_sel_ >= (int)user_presets_.size()) user_sel_ = -1;
    }
    ImGui::InputText("Name", preset_name_, sizeof preset_name_);
    ImGui::SameLine();
    std::string err;
    if (ImGui::Button("Save")) {
        if (save_preset(m_, preset_folder_, preset_name_, err)) {
            message = std::string("saved preset ") + preset_name_;
            presets_listed_ = false;
        } else {
            message = err;
        }
    }
    if (ImGui::BeginListBox("##presets", ImVec2(-1, 5.2f * ImGui::GetTextLineHeightWithSpacing()))) {
        if (user_presets_.empty()) ImGui::TextDisabled("(none yet)");
        for (int i = 0; i < (int)user_presets_.size(); ++i)
            if (ImGui::Selectable(user_presets_[i].c_str(), user_sel_ == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                user_sel_ = i;
                std::snprintf(preset_name_, sizeof preset_name_, "%s", user_presets_[i].c_str());
                if (ImGui::IsMouseDoubleClicked(0) && load_preset(m_, preset_folder_, user_presets_[i], false, err))
                    message = "loaded preset " + user_presets_[i];
            }
        ImGui::EndListBox();
    }
    ImGui::BeginDisabled(user_sel_ < 0);
    if (ImGui::Button("Load")) {
        message = load_preset(m_, preset_folder_, user_presets_[user_sel_], false, err)
                      ? "loaded preset " + user_presets_[user_sel_] : err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Load settings only")) {
        message = load_preset(m_, preset_folder_, user_presets_[user_sel_], true, err)
                      ? "loaded the settings of " + user_presets_[user_sel_] + " (canvas kept)" : err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        message = delete_preset(preset_folder_, user_presets_[user_sel_], err) ? "deleted " + user_presets_[user_sel_]
                                                                                : err;
        presets_listed_ = false;
        user_sel_ = -1;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) presets_listed_ = false;
    ImGui::TextDisabled("Folder: %s", preset_folder_.c_str());

    // ---- text (share by pasting)
    ImGui::SeparatorText("Share as text");
    if (ImGui::Button("Copy preset as text")) {
        const std::string t = preset_to_text(m_, text_include_bg_, &last_text_info_);
        ImGui::SetClipboardText(t.c_str());
        message = "copied to the clipboard: " + last_text_info_ + ". Paste it into a chat or e-mail.";
    }
    ImGui::SetItemTooltip("Settings, paint layer and a reference to the background, as one line "
                          "starting KSC1: that anyone can paste back in.");
    ImGui::SameLine();
    if (ImGui::Button("Paste preset")) {
        const char* clip = ImGui::GetClipboardText();
        std::string note;
        if (clip && preset_from_text(m_, clip, text_settings_only_, err, &note)) message = note + " (Undo goes back)";
        else message = clip ? err : "the clipboard is empty";
    }
    ImGui::SetItemTooltip("Copy a KSC1: text from a chat or e-mail, then press this.");
    ImGui::Checkbox("Settings only", &text_settings_only_);
    ImGui::SameLine();
    ImGui::Checkbox("Include image background", &text_include_bg_);
    ImGui::SetItemTooltip("A background from an image or .cfl file is left out unless this is on "
                          "(the text then grows to a few hundred kB). Phantom, empty and library "
                          "backgrounds always travel as a short reference.");
}

void Painter::draw_panels(float fs) {
    Params& prm = m_.prm;
    BrushSettings& br = m_.brush;
    const float host = worker_.host_bpm();
    auto tempo_controls = [&] {
        const int divs[] = {4, 8, 16, 32};
        const char* dn[] = {"1/4", "1/8", "1/16", "1/32"};
        int di = 2;
        for (int k = 0; k < 4; ++k) if (divs[k] == prm.note_div) di = k;
        if (ImGui::Combo("Note", &di, dn, 4)) prm.note_div = divs[di];
        ImGui::SameLine();
        ImGui::Checkbox("Triplet", &prm.triplet);
        const bool use_host = prm.follow_host && host > 0.0f;
        ImGui::BeginDisabled(use_host);
        float shown = use_host ? host : prm.bpm;
        if (ImGui::InputFloat("BPM", &shown, 1.0f, 10.0f, "%.1f") && !use_host)
            prm.bpm = std::clamp(shown, 20.0f, 400.0f);
        ImGui::EndDisabled();
        if (host > 0.0f) ImGui::Checkbox("Follow host tempo", &prm.follow_host);
    };
    draw_presets_panel();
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
                prm.cells_per_row = 256;
                prm.tempo_sync = false;
                prm.cell_samples = 1.0f;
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
            ImGui::SeparatorText("Beat grid");
            tempo_controls();
            ImGui::Checkbox("Snap strokes to the grid", &br.beat_snap);
        }
        if (prm.mapping != 2) {
            ImGui::SeparatorText("Cell spacing");
            const int cprs[] = {16, 32, 64, 128, 256};
            const char* cn[] = {"16", "32", "64", "128", "256"};
            int ci = 4;
            for (int k = 0; k < 5; ++k) if (cprs[k] == prm.cells_per_row) ci = k;
            if (ImGui::Combo("Cells per row", &ci, cn, 5)) prm.cells_per_row = cprs[ci];
            ImGui::SetItemTooltip("Coarse cells are the mean of a block of the canvas; with a wide "
                                  "spacing the canvas reads as a step sequencer.");
            int mode = prm.tempo_sync ? 1 : 0;
            ImGui::RadioButton("Free", &mode, 0);
            ImGui::SameLine();
            ImGui::RadioButton("Tempo", &mode, 1);
            prm.tempo_sync = mode == 1;
            if (!prm.tempo_sync) {
                const float hi = std::max(1.0f, 0.1f * fs);
                char fmt[64];
                std::snprintf(fmt, sizeof fmt, "%%.1f (%.2f ms)", 1000.0 * prm.cell_samples / fs);
                ImGui::SliderFloat("Samples per cell", &prm.cell_samples, 1.0f, hi, fmt,
                                   ImGuiSliderFlags_Logarithmic);
                prm.cell_samples = std::clamp(prm.cell_samples, 1.0f, hi);
            } else {
                tempo_controls();
            }
            const float per = cell_period(prm, fs, host);
            ImGui::Text("One cell = %.2f ms%s", 1000.0 * per / fs,
                        prm.mapping == 3 && per > cell_spacing(prm, fs, host) ? " (the stretch)" : "");
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, kMaxIrSamples / std::max(fs, 1.0f), "%.2f");
            const IrSpan sp = ir_span(prm, fs, host);
            if (sp.kept + 0.5 < sp.full)
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "canvas covers %.2f s, last %.2f s cut",
                                   sp.full / fs, (sp.full - sp.kept) / fs);
            else
                ImGui::TextDisabled("canvas covers %.2f s", sp.full / fs);
        }
        ImGui::Separator();
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) post_now(fs);
        }
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginCombo("Brush type", brush_name(br.type))) {
            for (int t = 0; t < kBrushTypes; ++t)
                if (ImGui::Selectable(brush_name(t), br.type == t)) br.type = t;
            ImGui::EndCombo();
        }
        switch (br.type) {
            case kSpatter:
                ImGui::SliderInt("Dots per step", &br.spatter_density, 1, 50);
                ImGui::SliderFloat("Dot size (cells)", &br.spatter_dot, 0.5f, 5.0f, "%.1f");
                ImGui::SliderFloat("Level jitter (dB)", &br.spatter_jitter_db, 0.0f, 30.0f, "%.0f");
                ImGui::InputInt("Seed", &br.spatter_seed);
                ImGui::TextDisabled("Raster: sparse random echoes. Spectrogram: grains.");
                break;
            case kFadeLine:
                ImGui::SliderFloat("Fade per cell (dB)", &br.fade_db, 0.0f, 12.0f, "%.1f");
                ImGui::TextDisabled("Along a row: a feedback-delay echo train, g = %.3f per cell.",
                                    std::pow(10.0f, -br.fade_db / 20.0f));
                break;
            case kHarmonic:
                ImGui::SliderFloat("Roll-off p", &br.harm_rolloff, 0.0f, 3.0f, "%.2f");
                ImGui::SetItemTooltip("Harmonic k has amplitude k^-p.");
                ImGui::Checkbox("Odd harmonics only", &br.harm_odd);
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kChord:
                if (ImGui::BeginCombo("Chord / scale", chord_name(br.chord))) {
                    for (int c = 0; c < kChordPresets; ++c)
                        if (ImGui::Selectable(chord_name(c), br.chord == c)) br.chord = c;
                    ImGui::EndCombo();
                }
                if (br.chord == kChordPresets - 1)
                    ImGui::InputText("Semitones", br.chord_custom, sizeof br.chord_custom);
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kComb:
                ImGui::SliderInt("Lines", &br.comb_count, 2, 16);
                ImGui::SliderFloat("Spacing (cells)", &br.comb_spacing, 1.0f, 64.0f, "%.0f");
                ImGui::Checkbox("Offset along x (columns)", &br.comb_columns);
                break;
            case kStamp:
                if (ImGui::Button("Use image view as stamp")) {
                    std::vector<float> s(mag_);
                    const size_t k = (size_t)(0.995 * (s.size() - 1));
                    std::nth_element(s.begin(), s.begin() + k, s.end());
                    const float ref = s[k] > 0.0f ? s[k] : 1.0f;
                    for (size_t i = 0; i < mag_.size(); ++i) s[i] = std::min(1.0f, mag_[i] / ref);
                    m_.set_stamp(s, NX, NY);
                }
                ImGui::TextDisabled(m_.has_stamp() ? "Stamp loaded; brightness sets the level."
                                                   : "No stamp yet (load an image in Layers and files).");
                break;
            default:
                break;
        }
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        ImGui::SameLine();
        ImGui::Checkbox("Erase background too", &br.erase_bg);
        ImGui::SliderFloat("Radius (cells)", &br.radius, 0.5f, 40.0f, "%.1f");
        ImGui::SliderFloat("Strength", &br.strength, 0.01f, 1.0f, "%.2f");
        ImGui::SetItemTooltip("Applied at most once to each cell per stroke.");
        ImGui::SliderFloat("Paint level (dB)", &br.level_db, -80.0f, 0.0f, "%.0f");
        ImGui::Checkbox("Hard edge", &br.hard);
        ImGui::SameLine();
        ImGui::Checkbox("Random phase", &br.random_phase);
        ImGui::Checkbox("Conjugate symmetry (real image)", &br.conj_sym);
        if (ImGui::SliderFloat("Display floor (dB)", &br.floor_db, 20.0f, 140.0f, "%.0f"))
            view_dirty_ = true;
    }
    if (ImGui::CollapsingHeader("Layers and files", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(prm.painted_only);
        ImGui::SliderFloat("Background level", &prm.bg_level, 0.0f, 1.0f, "%.2f");
        ImGui::EndDisabled();
        ImGui::Checkbox("Painted only", &prm.painted_only);
        ImGui::SetItemTooltip("Hear and see only the paint layer (background level 0).");
        if (ImGui::Button("Clear paint")) {
            m_.push_undo();
            m_.clear_paint();
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear background")) {
            m_.push_undo();
            m_.clear_background();
        }
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            m_.push_undo();
            m_.load_phantom();
        }
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        ImGui::InputInt("Coil", &cfl_coil_);
        if (ImGui::Button("Load .cfl as background")) load_cfl_path(cfl_path_);
        ImGui::SeparatorText("Image (PNG / JPEG / BMP)");
        ImGui::InputText("Image file", image_path_, sizeof image_path_);
        ImGui::SetItemTooltip("Or drop an image on the window.");
        ImGui::Checkbox("Crop to fill (else letterbox)", &image_crop_);
        if (ImGui::Button("As k-space")) load_image_as(image_path_, 0);
        ImGui::SetItemTooltip("Greyscale, fitted to 256 x 256, centred 2-D FFT, into the background.");
        ImGui::SameLine();
        if (ImGui::Button("As spectrogram")) load_image_as(image_path_, 1);
        ImGui::SetItemTooltip("Brightness as magnitude, no FFT; switches to the spectrogram mapping.");
        ImGui::SameLine();
        if (ImGui::Button("As stamp")) load_image_as(image_path_, 2);
        ImGui::SameLine();
        if (ImGui::Button("To .cfl")) load_image_as(image_path_, 3);
        ImGui::SetItemTooltip("Save the image's k-space under the 'Save as' name.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("A photo has no phase, so its k-space is conjugate-symmetric.");
        ImGui::PopStyleColor();
        ImGui::SeparatorText("Save");
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        if (ImGui::Button("Save canvas .cfl")) {
            std::vector<float> re, im;
            composite(m_.cv, prm, re, im);
            std::string err;
            message = save_cfl(save_path_, NX, NY, re, im, err) ? "saved canvas (as heard)" : err;
        }
        ImGui::InputText("IR file", wav_path_, sizeof wav_path_);
        if (ImGui::Button("Export impulse response .wav")) {
            const std::vector<float> ir = worker_.last_ir();
            std::string err;
            message = save_wav_mono(wav_path_, ir.data(), (int)ir.size(), worker_.last_fs(), err)
                          ? "exported impulse response" : err;
        }
    }
    if (live_) draw_live_panel(fs);
    draw_keystep_panel();
    if (ImGui::CollapsingHeader("Echo list")) draw_echo_list();
    if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
}

}  // namespace kcui
