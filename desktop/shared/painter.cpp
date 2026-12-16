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
#include "style.h"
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
    last_midi_ = std::chrono::steady_clock::now();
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
    MidiHost h;
    h.set_mix = mix_;
    h.live = live_;
    // A mapping switched off, loaded or rewired releases holds and freezes.
    auto same_shape = [&] {
        const auto& b = m_.midi.b;
        if (b.size() != midi_shape_.size()) return false;
        for (std::size_t i = 0; i < b.size(); ++i) {
            const MidiBinding &x = b[i], &y = midi_shape_[i];
            if (x.on != y.on || x.src != y.src || x.num != y.num || x.num2 != y.num2 || x.chan != y.chan ||
                x.action != y.action)
                return false;
        }
        return true;
    };
    if (midi_was_on_ != m_.prm.midi_on || !same_shape()) {
        mapper_.reset(h);
        midi_was_on_ = m_.prm.midi_on;
        midi_shape_ = m_.midi.b;
    }
    if (mapper_.learn >= (int)m_.midi.b.size()) mapper_.learn = -1;
    // Messages left from a long pause (window closed and nothing serviced) are stale.
    if (now - last_midi_ > std::chrono::seconds(1)) midi_q_.clear();
    last_midi_ = now;
    MidiMsg msg;
    int n = 0;
    while (n++ < 256 && midi_q_.pop(msg)) mapper_.handle(msg, m_, h);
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
    const bool changed = force_post_ || posted_rev_ != m_.revision() || m_.prm != posted_prm_;
    // Post every change: the worker always takes the newest job, so a fast
    // drag costs nothing extra and the first stroke is heard at once.
    if (changed && auto_apply_) post_now(fs);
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
    if (show_midi_window) draw_midi_window();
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
    tip("Step back through changes to the canvas: brush and pencil strokes, erasing, clearing, and "
        "loading a background. Shortcut: Ctrl+Z.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_.can_redo());
    if (ImGui::Button("Redo")) m_.redo();
    ImGui::EndDisabled();
    tip("Put back what Undo just took away. Shortcut: Ctrl+Y. Any new edit clears the redo history.");
    ImGui::SameLine(0, 18);
    ImGui::RadioButton("Brush", &tool_, 0);
    tip("Paint freely with the settings in the Brush panel (shape, size, strength, level). Good for "
        "textures, washes and gestures rather than exact notes.");
    ImGui::SameLine();
    ImGui::RadioButton("Pencil", &tool_, 1);
    tip("Places exactly one cell at the Paint level, like entering a single note in a piano roll. "
        "In the raster mappings one cell is one echo at one exact time. Click a painted cell again to "
        "remove it; dragging keeps placing (or removing).");
    ImGui::SameLine(0, 18);
    if (ImGui::Button("Fit")) fit_view();
    tip("Zoom out so the whole canvas fits. Mouse wheel zooms in on the pointer; middle-drag or "
        "hold Space and drag to pan.");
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
            tip("When this event sounds, counted from the start of the response (pre-delay "
                "included). Type a new time and press Enter to move it there exactly.");
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", e.time_s * bpm / 60.0);
            ImGui::TableNextColumn();
            if (spec) {
                ImGui::SetNextItemWidth(-1);
                double f = e.freq_hz;
                if (ImGui::InputDouble("##f", &f, 0, 0, "%.1f", enter)) { act = r; what = 3; val = f; }
                tip("Pitch of this tone in hertz (440 = A4, 220 = A3, 880 = A5). Type a new "
                    "frequency and press Enter to move it to the nearest row.");
            } else {
                ImGui::Text("%d", e.n);
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            float l = e.level_db;
            if (ImGui::InputFloat("##l", &l, 0, 0, "%.1f", enter)) { act = r; what = 2; val = l; }
            tip("Loudness of this event in dB, relative to the loudest point of the canvas (0 dB). "
                "-6 dB is about half as loud, -20 dB a tenth. Type a value and press Enter.");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) { act = r; what = 4; }
            tip("Delete this event (Undo brings it back).");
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

// ---------------------------------------------------------------- MIDI
namespace {
bool binding_uses_keys(const MidiMap& m, int action) {
    for (const MidiBinding& b : m.b)
        if (b.on && b.action == action) return true;
    return false;
}

}  // namespace

void Painter::draw_midi_monitor(int lines) {
    const auto now = MidiMapper::Clock::now();
    int shown = 0;
    for (const auto& e : mapper_.monitor) {
        if (shown++ >= lines) break;
        const float age = std::chrono::duration<float>(now - e.t).count();
        const bool unmapped = e.result == "unmapped" || e.result == "MIDI control is off";
        ImGui::PushStyleColor(ImGuiCol_Text, age < 0.6f ? ImVec4(0.2f, 0.9f, 0.8f, 1.0f)
                                                        : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::TextUnformatted(e.text.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, unmapped ? ImVec4(0.95f, 0.6f, 0.3f, 1.0f)
                                                      : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("-> %s", e.result.c_str());
        ImGui::PopStyleColor();
    }
}

// Compact panel: on / off, mapping preset, last messages, step cursor.
void Painter::draw_midi_panel() {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("MIDI control")) return;
    ImGui::Checkbox("MIDI control on", &p.midi_on);
    tip("Play and tweak the effect from a MIDI keyboard, pad controller or knob box: keys can paint "
        "notes or steps, knobs and faders can move any setting. What each control does is set by the "
        "mapping below. Plug-in: route the instrument's MIDI to this plug-in's track. App: pick the "
        "MIDI input in the Audio panel.");
    ImGui::SameLine();
    if (ImGui::Button(show_midi_window ? "Close mapping window" : "Mapping window...")) show_midi_window = !show_midi_window;
    tip("Opens the mapping editor: see which control does what, change it, teach the effect a new "
        "knob or key with Learn, and watch every MIDI message as it arrives.");
    ImGui::Text("Mapping: %s (%d bindings)", m_.midi.name.c_str(), (int)m_.midi.b.size());
    midi_preset_sel_ = std::clamp(midi_preset_sel_, 0, midi_preset_count() - 1);
    if (ImGui::BeginCombo("##midipreset", midi_preset_name(midi_preset_sel_))) {
        for (int i = 0; i < midi_preset_count(); ++i) {
            if (ImGui::Selectable(midi_preset_name(i), i == midi_preset_sel_)) midi_preset_sel_ = i;
            tip("%s", midi_preset_help(i));
        }
        ImGui::EndCombo();
    }
    tip("Ready-made mappings for known controllers and general layouts. Hover an entry for what it "
        "does; nothing changes until you press Load mapping.");
    ImGui::SameLine();
    if (ImGui::Button("Load mapping")) {
        m_.midi = midi_preset(midi_preset_sel_);
        mapper_.learn = -1;
        message = std::string("MIDI mapping: ") + m_.midi.name;
    }
    tip("Replace the current mapping with the one chosen on the left.");
    if (p.midi_on && binding_uses_keys(m_.midi, kActKeysPaint)) {
        if (ImGui::SmallButton(p.mapping == 2 ? "Snap notes to semitones" : "Step grid: 16 per row, 1/16 notes"))
            midi_setup_steps(m_);
        tip("Sets the canvas up for playing it from keys. Raster mappings: the canvas becomes a step "
            "sequencer with 16 steps per row, one 1/16 note each at the tempo, and keys place steps. "
            "Spectrogram: rows snap to semitones so every key paints an in-tune pitch.");
        ImGui::Text("Step cursor: %s %d%s", p.mapping == 2 ? "column" : "offset",
                    p.mapping == 2 ? mapper_.cursor_x : mapper_.raster_offset,
                    mapper_.erase_keys ? "  (keys erase)" : "");
    }
    if (p.midi_on && binding_uses_keys(m_.midi, kActKeysGrab)) {
        if (live_ && !p.live_on) ImGui::TextDisabled("Live mode is off: the keys grab only once it is on.");
        if (mapper_.frozen()) ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.8f, 1.0f), "Snapshot frozen");
    }
    if (mapper_.received == 0) {
        ImGui::TextDisabled("No MIDI received yet.");
        tip("Check that the instrument's MIDI reaches this %s: the monitor in the mapping "
            "window lists every message that arrives.",
            live_ ? "plug-in / app" : "window");
    } else {
        ImGui::TextDisabled("%u MIDI messages received; last:", mapper_.received);
        draw_midi_monitor(3);
    }
    if (!mapper_.last_action.empty()) ImGui::TextWrapped("Last action: %s", mapper_.last_action.c_str());
}

// The full mapping editor and MIDI monitor.
void Painter::draw_midi_window() {
    Params& p = m_.prm;
    MidiMap& mm = m_.midi;
    ImGui::SetNextWindowSize(ImVec2(1040, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60, 60), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("MIDI mapping", &show_midi_window)) {
        ImGui::End();
        return;
    }
    const auto now = MidiMapper::Clock::now();
    // ---- top row: on / preset / name / share
    ImGui::Checkbox("MIDI control on", &p.midi_on);
    tip("Let the bindings below act on incoming MIDI. Off: messages still show in the monitor but do "
        "nothing.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260);
    midi_preset_sel_ = std::clamp(midi_preset_sel_, 0, midi_preset_count() - 1);
    if (ImGui::BeginCombo("##preset", midi_preset_name(midi_preset_sel_))) {
        for (int i = 0; i < midi_preset_count(); ++i) {
            if (ImGui::Selectable(midi_preset_name(i), i == midi_preset_sel_)) midi_preset_sel_ = i;
            tip("%s", midi_preset_help(i));
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Load preset")) {
        mm = midi_preset(midi_preset_sel_);
        mapper_.learn = -1;
        message = std::string("MIDI mapping: ") + mm.name;
    }
    tip("Replaces the bindings below. Known instruments are presets; any other "
        "instrument works by learning its controls.");
    char name[64];
    std::snprintf(name, sizeof name, "%s", mm.name.c_str());
    ImGui::SetNextItemWidth(260);
    if (ImGui::InputText("Mapping name", name, sizeof name)) mm.name = name;
    tip("A name for this mapping, shown in the MIDI panel and carried in shared texts and presets.");
    ImGui::SameLine();
    if (ImGui::Button("Copy as text")) {
        const std::string t = midi_map_to_text(mm);
        ImGui::SetClipboardText(t.c_str());
        message = "MIDI mapping copied (" + std::to_string(t.size()) + " characters, starts KSM1:)";
    }
    tip("The mapping alone as one line of text to paste into a chat. Saved presets "
        "and KSC1: preset texts carry the mapping too.");
    ImGui::SameLine();
    if (ImGui::Button("Paste")) {
        const char* clip = ImGui::GetClipboardText();
        std::string err;
        MidiMap in;
        if (clip && midi_map_from_text(clip, in, err)) {
            mm = in;
            mapper_.learn = -1;
            message = "pasted MIDI mapping " + mm.name;
        } else {
            message = clip ? err : "the clipboard is empty";
        }
    }
    tip("Load a mapping someone shared as text (one line starting KSM1:). Copy it first, then press "
        "this. Replaces the bindings below.");

    // ---- add / learn
    if (ImGui::Button("+ Add binding")) mm.b.push_back(midi_binding_for(kSrcCC, 1, kActNone));
    tip("Adds an empty row to fill in by hand: pick its Source, number, channel and Action. "
        "'Learn a new control' is usually quicker.");
    ImGui::SameLine();
    if (ImGui::Button("+ Learn a new control")) {
        mm.b.push_back(midi_binding_for(kSrcCC, 1, kActNone));
        mapper_.learn = (int)mm.b.size() - 1;
    }
    tip("Adds a row and waits for the next knob, key, pad, strip or button you move; "
        "then pick what it does in the Action column.");
    ImGui::SameLine();
    if (mapper_.learn >= 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Learning row %d: move a control on your instrument...",
                           mapper_.learn + 1);
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel")) mapper_.learn = -1;
    } else {
        ImGui::TextDisabled("Rows light up when their control moves. Hover a column for help.");
    }

    // ---- bindings table
    const float monitor_h = 190.0f;
    const float table_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - monitor_h);
    int remove = -1, move_up = -1;
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY |
                               ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("bindings", 9, tf, ImVec2(0, table_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("On");
        ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 118);
        ImGui::TableSetupColumn("Number / keys", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("Ch", ImGuiTableColumnFlags_WidthFixed, 52);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Range / root", ImGuiTableColumnFlags_WidthFixed, 160);
        ImGui::TableSetupColumn("Inv");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableHeadersRow();
        for (int i = 0; i < (int)mm.b.size(); ++i) {
            MidiBinding& b = mm.b[i];
            const MidiActionInfo& info = midi_action_info(b.action);
            ImGui::PushID(i);
            ImGui::TableNextRow();
            float act = 0.0f, val = 0.0f;
            if (i < (int)mapper_.moved.size() && mapper_.moved[i] != MidiMapper::Clock::time_point()) {
                act = std::clamp(1.0f - std::chrono::duration<float>(now - mapper_.moved[i]).count() / 0.8f, 0.0f, 1.0f);
                val = mapper_.value[i];
            }
            if (mapper_.learn == i)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(120, 90, 20, 160));
            else if (act > 0.0f)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(30, 160, 140, (int)(40 + 120 * act)));
            // #
            ImGui::TableNextColumn();
            ImGui::Text("%d", i + 1);
            // On
            ImGui::TableNextColumn();
            ImGui::Checkbox("##on", &b.on);
            tip("Turn this binding on or off without deleting it.");
            // Source
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##src", midi_source_name(b.src))) {
                static const char* src_help[kSrcCount] = {
                    "Every key in a range: what the keys play (or any setting, by velocity).",
                    "One key or pad: a button, or its velocity for a setting.",
                    "A knob, fader, wheel, pedal or button sending a control change.",
                    "Pitch bend wheel or strip: the centre is the middle of the range.",
                    "Channel or key aftertouch (pressure).",
                    "The velocity of every note not taken by a Note row.",
                    "Program change: one program (a button) or any (the number is the value).",
                    "MIDI Start / Continue, or the host starting to play (plug-in).",
                    "MIDI Stop, or the host stopping (plug-in).",
                    "The host's record button (plug-in)."};
                for (int s = 0; s < kSrcCount; ++s)
                    if (ImGui::Selectable(midi_source_name(s), s == b.src) && s != b.src) {
                        b.src = s;
                        if (s == kSrcKeys) {
                            b.num = 0;
                            b.num2 = 127;
                        } else if (s == kSrcNote) {
                            b.num = b.num2 = std::clamp(b.num, 0, 127);
                        } else if (s == kSrcProgram) {
                            b.num = b.num2 = -1;
                        }
                    } else {
                        tip("%s", src_help[s]);
                    }
                ImGui::EndCombo();
            }
            // Number / keys
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (b.src == kSrcKeys) {
                ImGui::DragIntRange2("##keys", &b.num, &b.num2, 0.2f, 0, 127, "%d", "%d");
                tip("This row listens to keys %s to %s (C3 = 60). Drag either number to change the range, e.g. "
                    "to split the keyboard so the left hand does one thing and the right hand another.",
                    midi_note_name(b.num).c_str(), midi_note_name(b.num2).c_str());
            } else if (b.src == kSrcNote || b.src == kSrcCC) {
                char fmt[32];
                if (b.src == kSrcNote) std::snprintf(fmt, sizeof fmt, "%%d  %s", midi_note_name(b.num).c_str());
                else std::snprintf(fmt, sizeof fmt, "CC %%d");
                if (ImGui::DragInt("##num", &b.num, 0.2f, 0, 127, fmt)) b.num2 = b.num;
                tip(b.src == kSrcNote ? "Which key or pad this row listens to (C3 = 60). Drag to change, "
                                        "or press Learn and hit the key."
                                      : "Which controller number (CC) this row listens to. Every knob or "
                                        "fader sends its own number; press Learn and move it to fill this in.");
            } else if (b.src == kSrcProgram) {
                ImGui::DragInt("##num", &b.num, 0.2f, -1, 127, b.num < 0 ? "any" : "%d");
                tip("-1 = any program: the program number becomes the value (0..127). "
                    "Otherwise this program change is a button press. Numbers count from 0 "
                    "(the monitor shows them from 1).");
                b.num2 = b.num;
            } else {
                ImGui::TextDisabled("-");
            }
            // Channel
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            char ch[8];
            std::snprintf(ch, sizeof ch, b.chan < 0 ? "any" : "%d", b.chan + 1);
            if (ImGui::BeginCombo("##ch", ch, ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("any", b.chan < 0)) b.chan = -1;
                for (int c = 0; c < 16; ++c) {
                    std::snprintf(ch, sizeof ch, "%d", c + 1);
                    if (ImGui::Selectable(ch, b.chan == c)) b.chan = c;
                }
                ImGui::EndCombo();
            }
            tip("MIDI channel (1-16) this row listens to. 'any' reacts on all channels; pick one when "
                "several instruments share the same MIDI input.");
            // Action
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##act", info.name, ImGuiComboFlags_HeightLargest)) {
                const char* group = nullptr;
                for (int a = 0; a < kActCount; ++a) {
                    const MidiActionInfo& ai = midi_action_info(a);
                    if (a > 0 && (!group || std::strcmp(group, ai.group) != 0)) {
                        group = ai.group;
                        ImGui::SeparatorText(group);
                    }
                    if (ImGui::Selectable(ai.name, a == b.action) && a != b.action) {
                        b.action = a;
                        b.lo = ai.lo;
                        b.hi = ai.hi;
                        b.invert = false;
                        if (ai.kind == kKindKeys && b.src != kSrcKeys) {
                            b.src = kSrcKeys;
                            b.num = 0;
                            b.num2 = 127;
                        }
                    }
                    if (ai.help[0]) tip("%s", ai.help);
                }
                ImGui::EndCombo();
            }
            if (info.help[0]) tip("%s", info.help);
            // Range / root
            ImGui::TableNextColumn();
            if (info.kind == kKindValue) {
                const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                const float span = std::max(std::fabs(info.hi - info.lo), 1e-3f);
                const float sp = span / 300.0f;
                char fmt[24];
                const char* f = span < 5.0f ? "%.2f" : span < 100.0f ? "%.1f" : "%.0f";
                ImGui::SetNextItemWidth(w);
                ImGui::DragFloat("##lo", &b.lo, sp, 0.0f, 0.0f, f);
                tip("Setting value when the control is at its lowest (knob fully down, softest velocity), in %s.", info.unit);
                ImGui::SameLine();
                std::snprintf(fmt, sizeof fmt, "%s %s", f, info.unit[0] == '#' ? "" : info.unit);
                ImGui::SetNextItemWidth(w);
                ImGui::DragFloat("##hi", &b.hi, sp, 0.0f, 0.0f, fmt);
                tip("Setting value when the control is at its highest (Inv flips the direction).%s",
                    info.log ? " In between, the value changes exponentially, which feels even for "
                               "times and frequencies." : "");
            } else if (info.kind == kKindKeys) {
                int root = (int)std::lround(b.lo);
                char fmt[32];
                std::snprintf(fmt, sizeof fmt, "root %%d  %s", midi_note_name(root).c_str());
                ImGui::SetNextItemWidth(-1);
                if (ImGui::DragInt("##root", &root, 0.2f, 0, 127, fmt)) b.lo = (float)root;
                tip(b.action == kActKeysGrab ? "The key that plays the snapshot as heard."
                                             : "The key that paints step 0 (raster).");
            } else {
                ImGui::TextDisabled(info.kind == kKindTrigger ? "button" : info.kind == kKindHold ? "hold"
                                    : info.kind == kKindFlick ? "flick" : "-");
            }
            // Invert
            ImGui::TableNextColumn();
            if (info.kind != kKindKeys && info.kind != kKindNone) {
                ImGui::Checkbox("##inv", &b.invert);
                tip("Invert: the control works upside down (knob or fader fully up gives the bottom "
                    "of the range).");
            }
            // Activity, learn, order, delete
            ImGui::TableNextColumn();
            {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 q = ImGui::GetCursorScreenPos();
                const float bw = 26.0f, bh = ImGui::GetFrameHeight();
                dl->AddRectFilled(q, ImVec2(q.x + bw, q.y + bh), IM_COL32(40, 40, 46, 255));
                dl->AddRectFilled(ImVec2(q.x, q.y + bh * (1.0f - val)), ImVec2(q.x + bw, q.y + bh),
                                  IM_COL32(30, (int)(120 + 100 * act), 170, 255));
                ImGui::Dummy(ImVec2(bw, bh));
                tip("The last value this control sent: a quick check that the right knob or key is bound.");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(mapper_.learn == i ? "..." : "Learn")) mapper_.learn = mapper_.learn == i ? -1 : i;
            tip("Press, then move a knob, key, pad or fader on your instrument: it becomes this row's source.");
            ImGui::SameLine();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up)) move_up = i;
            ImGui::EndDisabled();
            tip("Move this binding one row up.");
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) remove = i;
            tip("Delete this binding.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        mm.b.erase(mm.b.begin() + remove);
        if (mapper_.learn == remove) mapper_.learn = -1;
        else if (mapper_.learn > remove) --mapper_.learn;
    }
    if (move_up > 0) {
        std::swap(mm.b[move_up], mm.b[move_up - 1]);
        if (mapper_.learn == move_up) --mapper_.learn;
        else if (mapper_.learn == move_up - 1) ++mapper_.learn;
    }

    // ---- monitor
    ImGui::SeparatorText("MIDI monitor");
    ImGui::Checkbox("Pause", &mapper_.monitor_paused);
    tip("Freeze the list so you can read it; MIDI control keeps working meanwhile.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) mapper_.monitor.clear();
    tip("Empty the message list.");
    ImGui::SameLine();
    ImGui::TextDisabled("%u messages received. Every message is listed, MIDI control on or off.", mapper_.received);
    if (ImGui::BeginTable("monitor", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
                          ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Age", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthFixed, 280);
        ImGui::TableSetupColumn("What it did", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        if (mapper_.monitor.empty()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Nothing yet.");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("If keys and knobs show nothing here, the MIDI does not reach the %s: check the "
                                "track's MIDI input / monitoring in the DAW, or the input in the Audio panel.",
                                live_ ? "plug-in or app" : "window");
        }
        for (const auto& e : mapper_.monitor) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%.1f s", std::chrono::duration<float>(now - e.t).count());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.text.c_str());
            ImGui::TableNextColumn();
            const bool unmapped = e.result == "unmapped" || e.result == "MIDI control is off";
            if (unmapped) ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1.0f), "%s", e.result.c_str());
            else ImGui::TextWrapped("%s", e.result.c_str());
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void Painter::draw_live_panel(float fs) {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("Live impulse response (sidechain)")) return;
    ImGui::Checkbox("Use the sidechain as the impulse response", &p.live_on);
    tip("Use a second sound as the 'room' instead of the canvas. The effect keeps grabbing the last "
        "moments of the second sound (a snapshot) and plays your main audio through it, so the main "
        "sound takes on the second one's tone, rhythm and texture: drums through a vocal, a pad "
        "through rain, a voice through a synth. In a DAW, send the second track to this plug-in's "
        "sidechain input. Turn off to go back to the canvas.");
    if (!live_sources_.empty()) {
        std::vector<const char*> names;
        for (const std::string& s : live_sources_) names.push_back(s.c_str());
        ImGui::Combo("Source", &p.live_source, names.data(), (int)names.size());
        tip("Where the second sound comes from: the plug-in's sidechain input, an input channel of "
            "your audio interface, or an audio file, depending on what this host offers.");
    }
    ImGui::SliderFloat("Window (ms)", &p.live_window_ms, 10.0f, 1000.0f * kLiveMaxWindowS, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How much of the most recent second sound each snapshot holds, which is also how long the "
        "effect rings after each note. Short (10-50 ms): the main sound takes on the second sound's "
        "tone colour and stays tight and rhythmic. Long (0.5-2 s): smeared, reverb-like washes made "
        "of the second sound. Long windows also cost more CPU in Instant mode.");
    const bool instant = instant_block_ > 0 && p.live_instant;
    if (instant_block_ > 0) {
        ImGui::Checkbox("Instant (follows within ~1 ms)", &p.live_instant);
        tip("Follows the second sound almost immediately: a hit on the sidechain is heard in the "
            "effect about 1 ms later, instead of tens of milliseconds with Update and Crossfade. A "
            "fresh snapshot replaces the old one every few audio blocks, computed right in the "
            "audio engine. Best for tight, rhythmic cross-synthesis. Costs much more CPU, growing "
            "with Window: a few percent of a core at 50 ms, roughly a sixth to a third of a core at "
            "2 s.");
        if (p.live_instant) {
            static const int kEvery[4] = {2, 4, 8, 16};
            int sel = 0;
            for (int i = 0; i < 4; ++i)
                if (p.live_instant_blocks >= kEvery[i]) sel = i;
            char cur[64];
            std::snprintf(cur, sizeof cur, "every %d blocks (%.2f ms)", kEvery[sel],
                          1000.0f * kEvery[sel] * instant_block_ / std::max(fs, 1.0f));
            if (ImGui::BeginCombo("Snapshots", cur)) {
                for (int i = 0; i < 4; ++i) {
                    char it[64];
                    std::snprintf(it, sizeof it, "every %d blocks (%.2f ms)", kEvery[i],
                                  1000.0f * kEvery[i] * instant_block_ / std::max(fs, 1.0f));
                    if (ImGui::Selectable(it, sel == i)) p.live_instant_blocks = kEvery[i];
                }
                ImGui::EndCombo();
            }
            tip("How often Instant mode takes a new snapshot. Fewer blocks: follows the second "
                "sound faster. More blocks: smoother and about half the CPU at 8 compared with 2; "
                "use more if you hear a buzzing or 'zipper' texture from the constant updates. Each "
                "snapshot fades in over all but one of its blocks.");
        }
    }
    ImGui::BeginDisabled(instant);
    ImGui::SliderFloat("Update (ms)", &p.live_update_ms, 10.0f, 2000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How often a new snapshot of the second sound is taken. Short: the effect follows the "
        "second sound closely. Long: it changes in steps, holding each 'room' for a while, which "
        "can be used rhythmically. A new snapshot always waits for the previous crossfade to "
        "finish. (Greyed out in Instant mode.)");
    ImGui::SliderFloat("Crossfade (ms)", &p.live_fade_ms, 3.0f, 1000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How long the change from one snapshot to the next takes. Short: quick, possibly audible "
        "switching. Long: smooth morphing between snapshots, but each change arrives later.");
    ImGui::Checkbox("Equal-power crossfade", &p.live_equal_power);
    tip("Shape of the crossfade. On: the loudness stays steady while moving between two quite "
        "different snapshots. Off (linear): the level dips by about 3 dB halfway through each fade, "
        "which is fine when one snapshot is much like the next.");
    ImGui::EndDisabled();
    ImGui::SliderFloat("Edge fade (ms)", &p.live_edge_ms, 0.0f, 50.0f, "%.1f");
    tip("Fades each snapshot in and out at its ends, so the piece cut from the second sound doesn't "
        "start or stop with a click. 0 = hard cut: punchier, but can tick.");
    ImGui::SliderFloat("Silence gate (dB)", &p.live_gate_db, -100.0f, -10.0f, "%.0f");
    tip("If the second sound stays below this level for the whole window, it counts as silent and "
        "the choice below applies. Raise it to ignore hiss, hum or bleed; lower it to keep very "
        "quiet sounds. 0 dB is full scale, so -60 dB is very quiet.");
    int mute = p.live_mute ? 1 : 0;
    ImGui::TextUnformatted("When the sidechain is silent:");
    ImGui::RadioButton("Hold the last response", &mute, 0);
    tip("Keep using the last snapshot while the second sound is silent, so the effect keeps sounding.");
    ImGui::SameLine();
    ImGui::RadioButton("Mute", &mute, 1);
    tip("The effect goes silent while the second sound is silent and only sounds when it plays, "
        "like a gate keyed by the sidechain.");
    p.live_mute = mute == 1;
    const float block_ms = 1000.0f * 128.0f / std::max(fs, 1.0f);
    if (!instant && p.live_update_ms < p.live_fade_ms + block_ms)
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
            tip("%s", lib[i].description);
        }
        ImGui::EndCombo();
    }
    tip("Ready-made starting points, grouped by kind. Hover an entry to read what it does; nothing "
        "changes until you press Load from library.");
    if (ImGui::Button("Load from library")) {
        load_factory_preset(m_, factory_sel_, m_.fs);
        message = std::string("loaded ") + lib[factory_sel_].name + " (Undo goes back)";
    }
    tip("Replace the canvas and settings with the chosen preset. Undo goes back.");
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
    tip("Name to save your own preset under. Clicking a preset in the list fills this in, so saving "
        "again updates that preset.");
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
    tip("Save the canvas, all settings and the MIDI mapping as a preset file in the folder shown "
        "below. A preset with the same name is overwritten.");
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
    tip("Your saved presets. Click to select, double-click to load.");
    ImGui::BeginDisabled(user_sel_ < 0);
    if (ImGui::Button("Load")) {
        message = load_preset(m_, preset_folder_, user_presets_[user_sel_], false, err)
                      ? "loaded preset " + user_presets_[user_sel_] : err;
    }
    tip("Load the selected preset: canvas and settings.");
    ImGui::SameLine();
    if (ImGui::Button("Load settings only")) {
        message = load_preset(m_, preset_folder_, user_presets_[user_sel_], true, err)
                      ? "loaded the settings of " + user_presets_[user_sel_] + " (canvas kept)" : err;
    }
    tip("Take only the settings from the selected preset and keep your current canvas: hear the "
        "same drawing with another preset's mapping, timing and live settings.");
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        message = delete_preset(preset_folder_, user_presets_[user_sel_], err) ? "deleted " + user_presets_[user_sel_]
                                                                                : err;
        presets_listed_ = false;
        user_sel_ = -1;
    }
    tip("Delete the selected preset file from disk. This can't be undone.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) presets_listed_ = false;
    tip("Read the preset folder again, e.g. after copying preset files into it by hand.");
    ImGui::TextDisabled("Folder: %s", preset_folder_.c_str());

    // ---- text (share by pasting)
    ImGui::SeparatorText("Share as text");
    if (ImGui::Button("Copy preset as text")) {
        const std::string t = preset_to_text(m_, text_include_bg_, &last_text_info_);
        ImGui::SetClipboardText(t.c_str());
        message = "copied to the clipboard: " + last_text_info_ + ". Paste it into a chat or e-mail.";
    }
    tip("Copies the whole preset to the clipboard as one line of text starting KSC1: the settings, "
        "everything you painted and a reference to the background. Paste it into a chat, forum or "
        "e-mail; anyone with the app or plug-in can load it with Paste preset.");
    ImGui::SameLine();
    if (ImGui::Button("Paste preset")) {
        const char* clip = ImGui::GetClipboardText();
        std::string note;
        if (clip && preset_from_text(m_, clip, text_settings_only_, err, &note)) message = note + " (Undo goes back)";
        else message = clip ? err : "the clipboard is empty";
    }
    tip("Load a preset someone shared as text: copy the whole line starting KSC1: from the chat or "
        "e-mail, then press this. Undo goes back.");
    ImGui::Checkbox("Settings only", &text_settings_only_);
    tip("When pasting, take only the settings from the text and keep your current canvas.");
    ImGui::SameLine();
    ImGui::Checkbox("Include image background", &text_include_bg_);
    tip("When copying: a background loaded from an image or .cfl file is left out unless this is "
        "on, because it makes the text a few hundred kB long. Phantom, empty and library "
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
        tip(prm.mapping == 2
                ? "Length of one step of the beat grid drawn over the spectrogram, as a note value at "
                  "the tempo: 1/4 = one beat, 1/8 = half a beat, 1/16 = a quarter beat."
                : "Time from one cell to the next, as a note value at the tempo: 1/4 = one beat, "
                  "1/8 = half a beat, 1/16 = a quarter beat. Every painted cell then lands on the "
                  "song's rhythmic grid, like steps in a step sequencer.");
        ImGui::SameLine();
        ImGui::Checkbox("Triplet", &prm.triplet);
        tip("Make the note value a triplet: 2/3 as long, three in the time of two.");
        const bool use_host = prm.follow_host && host > 0.0f;
        ImGui::BeginDisabled(use_host);
        float shown = use_host ? host : prm.bpm;
        if (ImGui::InputFloat("BPM", &shown, 1.0f, 10.0f, "%.1f") && !use_host)
            prm.bpm = std::clamp(shown, 20.0f, 400.0f);
        ImGui::EndDisabled();
        tip("Tempo in beats per minute for the note values (20-400). Greyed out while the host's "
            "tempo is followed.");
        if (host > 0.0f) {
            ImGui::Checkbox("Follow host tempo", &prm.follow_host);
            tip("Use the DAW project's tempo, and follow its tempo changes, instead of the BPM box.");
        }
    };
    draw_presets_panel();
    if (ImGui::CollapsingHeader("K-space to impulse response", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* maps[] = {"Raster, linear order", "Raster, centric order",
                              "Spectrogram (additive)", "Sonified (clip 5)"};
        ImGui::Combo("Mapping", &prm.mapping, maps, 4);
        tip("How the picture becomes sound. The result is the impulse response: the 'room' or echo "
            "pattern your audio is played through, as in a convolution reverb.\n\n"
            "Raster, linear order: the canvas is read like a page of text, row by row from the top, "
            "each cell one moment in time. A painted dot is one echo at one delay, like a tap on a "
            "multi-tap delay.\n\n"
            "Raster, centric order: the same, but rows are read from the middle outwards (centre "
            "row, then one above, one below, ...). The bright centre of MRI data then comes first, "
            "so the loud part lands at the start.\n\n"
            "Spectrogram: the canvas is a picture of sound. Left to right is time, bottom to top is "
            "pitch, brightness is loudness. Horizontal lines ring as tones, like a piano roll.\n\n"
            "Sonified (clip 5): the raster reading made audible as texture: loudness evened out, "
            "slowed down and shifted up in pitch.");
        if (prm.mapping == 3) {
            ImGui::TextWrapped("Complex raster, magnitude companded, stretched, and moved onto a "
                               "carrier: y = Re{ s e^(j 2 pi fc t) }.");
            ImGui::SliderFloat("Compander exponent", &prm.son_gamma, 0.05f, 1.0f, "%.2f");
            tip("Evens out loud and quiet parts before playback. 1 = untouched: the very loud centre "
                "of the data dominates and the rest is barely audible. Lower values lift quiet detail "
                "towards the loud parts, like heavy compression. 0.35 is the original clip's setting; "
                "0.05 makes nearly everything equally loud.");
            ImGui::SliderInt("Stretch (x)", &prm.son_stretch, 1, 8);
            tip("Slows the read-out down by this factor, filling in smoothly between cells. The "
                "response gets longer and its raw content lower in pitch, like playing a sample at "
                "slower speed. 1 = no stretch.");
            ImGui::SliderFloat("Carrier (Hz)", &prm.son_carrier, 0.0f, 16000.0f, "%.0f");
            tip("Shifts the whole sound up in frequency by this amount, ring-modulator style, so the "
                "low rumble of the raw data becomes a brighter, audible texture centred around this "
                "pitch. 0 = no shift.");
            ImGui::Checkbox("Centric line order", &prm.son_centric);
            tip("Read the rows from the middle outwards instead of top to bottom, so the loud centre "
                "of the data comes first.");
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
            tip("Set these controls (and cell spacing and maximum length) to the values of clip 5 "
                "on the 'MRI k-space as sound' page that this mapping recreates.");
        } else if (prm.mapping < 2) {
            ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo.");
        } else {
            ImGui::TextWrapped("x = time, y = pitch (log scale, low at the bottom). Horizontal "
                               "strokes ring as tones.");
            ImGui::SliderFloat("Duration (s)", &prm.spec_duration_s, 0.05f, 10.0f, "%.2f");
            tip("How long the canvas lasts from its left edge to its right edge, which is the length "
                "of the response. Longer: everything you painted plays out more slowly.");
            ImGui::SliderFloat("Lowest (Hz)", &prm.spec_fmin, 20.0f, 1000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            tip("Pitch of the bottom row (55 Hz = A1, 110 = A2, 220 = A3). The rows in between are "
                "spaced evenly in musical pitch, as on a keyboard. A narrower range gives more rows "
                "per octave, so finer pitch steps.");
            ImGui::SliderFloat("Highest (Hz)", &prm.spec_fmax, 200.0f, 16000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            tip("Pitch of the top row (1760 Hz = A6, 7040 Hz = A8). Very high values add air and "
                "sizzle; lower values keep the result darker.");
            ImGui::Checkbox("Snap rows to semitones", &prm.spec_snap);
            tip("Tune every row to the nearest note of the usual 12-note scale (A4 = 440 Hz), so "
                "painted lines play in tune instead of at in-between pitches. Neighbouring rows may "
                "then share a note.");
            ImGui::SliderFloat("Row threshold", &prm.spec_threshold, 0.0f, 0.5f, "%.3f");
            tip("Rows quieter than this fraction of the loudest row stay silent. Raise it to clean "
                "up faint haze from the background or soft brush edges; 0 plays everything. 0.02 "
                "drops rows more than about 34 dB below the loudest, 0.1 about 20 dB.");
            ImGui::SeparatorText("Beat grid");
            tempo_controls();
            ImGui::Checkbox("Snap strokes to the grid", &br.beat_snap);
            tip("Brush strokes fill whole grid steps in time, so painted notes start and stop exactly "
                "on the beat grid, like quantising in a piano roll.");
        }
        if (prm.mapping != 2) {
            ImGui::SeparatorText("Cell spacing");
            const int cprs[] = {16, 32, 64, 128, 256};
            const char* cn[] = {"16", "32", "64", "128", "256"};
            int ci = 4;
            for (int k = 0; k < 5; ++k) if (cprs[k] == prm.cells_per_row) ci = k;
            if (ImGui::Combo("Cells per row", &ci, cn, 5)) prm.cells_per_row = cprs[ci];
            tip("How finely the canvas is cut into time steps. 256 = every pixel is its own echo "
                "(65,536 possible echoes). Fewer cells = bigger blocks, each becoming one echo at the "
                "average of what is painted inside it. With 16 cells per row and Tempo spacing the "
                "canvas works like a 16-step sequencer: each row is one bar of 1/16 notes.");
            int mode = prm.tempo_sync ? 1 : 0;
            ImGui::RadioButton("Free", &mode, 0);
            tip("Set the time between cells freely, in samples (shown in milliseconds too), "
                "independent of the song's tempo.");
            ImGui::SameLine();
            ImGui::RadioButton("Tempo", &mode, 1);
            tip("Each cell lasts one note value at the tempo, so echoes fall on the beat grid of "
                "your song.");
            prm.tempo_sync = mode == 1;
            if (!prm.tempo_sync) {
                const float hi = std::max(1.0f, 0.1f * fs);
                char fmt[64];
                std::snprintf(fmt, sizeof fmt, "%%.1f (%.2f ms)", 1000.0 * prm.cell_samples / fs);
                ImGui::SliderFloat("Samples per cell", &prm.cell_samples, 1.0f, hi, fmt,
                                   ImGuiSliderFlags_Logarithmic);
                tip("Time from one cell to the next. At 1 sample the whole canvas plays as one dense "
                    "burst (256 x 256 cells at 48 kHz last about 1.4 s), heard as a tone or noisy "
                    "reverb. Larger values spread the cells into separate echoes, rhythms or grains. "
                    "48 samples = 1 ms at 48 kHz.");
                prm.cell_samples = std::clamp(prm.cell_samples, 1.0f, hi);
            } else {
                tempo_controls();
            }
            const float per = cell_period(prm, fs, host);
            ImGui::Text("One cell = %.2f ms%s", 1000.0 * per / fs,
                        prm.mapping == 3 && per > cell_spacing(prm, fs, host) ? " (the stretch)" : "");
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, kMaxIrSamples / std::max(fs, 1.0f), "%.2f");
            tip("Cuts the response off after this long. With wide cell spacing a full canvas can last "
                "minutes; this keeps it to a useful length (at most about 11 s at 48 kHz). The line "
                "below tells you when part of the canvas is cut away.");
            const IrSpan sp = ir_span(prm, fs, host);
            if (sp.kept + 0.5 < sp.full)
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "canvas covers %.2f s, last %.2f s cut",
                                   sp.full / fs, (sp.full - sp.kept) / fs);
            else
                ImGui::TextDisabled("canvas covers %.2f s", sp.full / fs);
        }
        ImGui::Separator();
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
        tip("Fades the whole response out over time, like making a room more absorbent. After this "
            "many seconds the level is down to about a third (-8.7 dB); after about 7 times as long "
            "it is practically silent. 0 = no fade: late echoes stay as loud as you painted them.");
        ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
        tip("Silence before the response starts, like the gap before a reverb's first reflection. "
            "Every echo moves later by this much, which separates the dry sound from the effect.");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        tip("Rebuild the sound as you paint and change settings. Turn off to make several changes and "
            "then hear them all at once with Apply.");
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) post_now(fs);
            tip("Rebuild the response from the current canvas and settings now.");
        }
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginCombo("Brush type", brush_name(br.type))) {
            for (int t = 0; t < kBrushTypes; ++t)
                if (ImGui::Selectable(brush_name(t), br.type == t)) br.type = t;
            ImGui::EndCombo();
        }
        tip("Round: a soft or hard disc. Spatter: random dots. Fading line: each step quieter than "
            "the last, an echo train. Harmonic: a note with its overtones (spectrogram). Chord / "
            "scale: several pitches at once (spectrogram). Comb: parallel copies of the stroke. "
            "Image stamp: paints a picture, its brightness as loudness.");
        switch (br.type) {
            case kSpatter:
                ImGui::SliderInt("Dots per step", &br.spatter_density, 1, 50);
                tip("How many random dots each bit of the stroke drops. More = denser texture: more "
                    "random echoes in the raster mappings, more grains in the spectrogram.");
                ImGui::SliderFloat("Dot size (cells)", &br.spatter_dot, 0.5f, 5.0f, "%.1f");
                tip("Radius of each dot in canvas cells. Small dots are single echoes or short grains; "
                    "bigger ones are little clusters.");
                ImGui::SliderFloat("Level jitter (dB)", &br.spatter_jitter_db, 0.0f, 30.0f, "%.0f");
                tip("Random loudness change per dot. 0 = all dots equally loud; 30 = some far quieter "
                    "than others, for a more natural, uneven texture.");
                ImGui::InputInt("Seed", &br.spatter_seed);
                tip("Number that picks the random pattern. The same seed gives the same spatter again; "
                    "change it for a new pattern.");
                ImGui::TextDisabled("Raster: sparse random echoes. Spectrogram: grains.");
                break;
            case kFadeLine:
                ImGui::SliderFloat("Fade per cell (dB)", &br.fade_db, 0.0f, 12.0f, "%.1f");
                tip("How much quieter each cell gets along the stroke. Drawn along a row in a raster "
                    "mapping this is a classic feedback-delay echo train: each repeat this many dB "
                    "softer than the one before. 0 = no fade; 6 dB = each echo about half as loud.");
                ImGui::TextDisabled("Along a row: a feedback-delay echo train, g = %.3f per cell.",
                                    std::pow(10.0f, -br.fade_db / 20.0f));
                break;
            case kHarmonic:
                ImGui::SliderFloat("Roll-off p", &br.harm_rolloff, 0.0f, 3.0f, "%.2f");
                tip("How fast the overtones get quieter: overtone k plays at 1/k^p of the "
                    "fundamental's level. 0 = all overtones equally loud (bright, buzzy); 1 = "
                    "sawtooth-like; 2 = soft and mellow; 3 = close to a pure tone.");
                ImGui::Checkbox("Odd harmonics only", &br.harm_odd);
                tip("Leave out the even overtones (2nd, 4th, 6th...) for a hollow, clarinet-like "
                    "tone. With roll-off 1 this is a square wave's spectrum, with 2 a triangle's.");
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kChord:
                if (ImGui::BeginCombo("Chord / scale", chord_name(br.chord))) {
                    for (int c = 0; c < kChordPresets; ++c)
                        if (ImGui::Selectable(chord_name(c), br.chord == c)) br.chord = c;
                    ImGui::EndCombo();
                }
                tip("Which pitches the brush paints together. The row you click is the root; the "
                    "other notes are stacked above it.");
                if (br.chord == kChordPresets - 1) {
                    ImGui::InputText("Semitones", br.chord_custom, sizeof br.chord_custom);
                    tip("Your own chord or scale: semitone steps above the clicked pitch, separated by "
                        "spaces or commas (0-48, up to 16 notes). 0 4 7 11 = major 7th; 0 3 7 10 14 = "
                        "minor 9th; 0 2 4 7 9 = major pentatonic.");
                }
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kComb:
                ImGui::SliderInt("Lines", &br.comb_count, 2, 16);
                tip("Number of parallel copies of the stroke the brush paints at once.");
                ImGui::SliderFloat("Spacing (cells)", &br.comb_spacing, 1.0f, 64.0f, "%.0f");
                tip("Distance between the copies, in canvas cells. Stacked vertically in the "
                    "spectrogram the copies are pitches a fixed step apart; in a raster mapping each "
                    "copy is the same gesture repeated later in time.");
                ImGui::Checkbox("Offset along x (columns)", &br.comb_columns);
                tip("Place the copies side by side (along x) instead of stacked (along y). In the "
                    "spectrogram that turns them into repeats in time.");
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
                tip("Use the picture currently in the image view (right) as the stamp. Wherever you "
                    "click, its brightness sets how loud each painted cell is.");
                ImGui::TextDisabled(m_.has_stamp() ? "Stamp loaded; brightness sets the level."
                                                   : "No stamp yet (load an image in Layers and files).");
                break;
            default:
                break;
        }
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        tip("The brush adds sound to the canvas.");
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        tip("The brush removes what you painted.");
        ImGui::SameLine();
        ImGui::Checkbox("Erase background too", &br.erase_bg);
        tip("When erasing, also remove the loaded background (phantom, image or file) under the "
            "brush, not just your own paint.");
        ImGui::SliderFloat("Radius (cells)", &br.radius, 0.5f, 40.0f, "%.1f");
        tip("Brush size in canvas cells (the canvas is 256 x 256 cells).");
        ImGui::SliderFloat("Strength", &br.strength, 0.01f, 1.0f, "%.2f");
        tip("How much of the Paint level one stroke lays down. 1 = full level at once; small values "
            "build up gently over several strokes, like an airbrush. One stroke never adds more than "
            "this to a cell, however long you scrub over it.");
        ImGui::SliderFloat("Paint level (dB)", &br.level_db, -80.0f, 0.0f, "%.0f");
        tip("How loud painted cells are, relative to the loudest point of the canvas (0 dB). -6 dB is "
            "about half as loud, -20 dB a tenth. In the raster mappings this is each echo's volume, "
            "in the spectrogram each tone's.");
        ImGui::Checkbox("Hard edge", &br.hard);
        tip("Full level right up to the edge of the brush. Off: a soft, feathered edge that fades out.");
        ImGui::SameLine();
        ImGui::Checkbox("Random phase", &br.random_phase);
        tip("Give each newly painted cell a random phase, i.e. a random starting point in its wave "
            "cycle. On: painted areas sound diffuse and noisy, like a dense reverb, and look grainy in "
            "the image view. Off: all cells start in step, which sounds more clicky, buzzy or tonal.");
        ImGui::Checkbox("Conjugate symmetry (real image)", &br.conj_sym);
        tip("Mirror every edit to the opposite point through the centre of the canvas, which is how "
            "the k-space of a real photo or scan is built. Keeps the image view a clean picture; in "
            "the raster mappings every painted echo gets a mirrored twin somewhere else in time.");
        if (ImGui::SliderFloat("Display floor (dB)", &br.floor_db, 20.0f, 140.0f, "%.0f"))
            view_dirty_ = true;
        tip("How deep the canvas display goes: anything more than this many dB below the loudest "
            "point shows as black. Raise it to see fainter detail. It also counts as the level of an "
            "empty cell: soft brush edges and low Strength fade up from it, so a deeper floor makes "
            "them quieter. And it sets how quiet an event can be and still appear in the Echo list.");
    }
    if (ImGui::CollapsingHeader("Layers and files", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(prm.painted_only);
        ImGui::SliderFloat("Background level", &prm.bg_level, 0.0f, 1.0f, "%.2f");
        tip("Volume of the loaded background (phantom, image or .cfl data) under your paint. 1 = full; "
            "0 = silent, so you hear only what you painted on top.");
        ImGui::EndDisabled();
        ImGui::Checkbox("Painted only", &prm.painted_only);
        tip("Hear and see only what you painted, as if Background level were 0. Handy for checking "
            "your own strokes against a busy background.");
        if (ImGui::Button("Clear paint")) {
            m_.push_undo();
            m_.clear_paint();
        }
        tip("Remove everything you painted and keep the background. Undo brings it back.");
        ImGui::SameLine();
        if (ImGui::Button("Clear background")) {
            m_.push_undo();
            m_.clear_background();
        }
        tip("Remove the loaded background and keep your paint. Undo brings it back.");
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            m_.push_undo();
            m_.load_phantom();
        }
        tip("Load the Shepp-Logan phantom as the background: the standard synthetic 'head scan' used "
            "to test MRI systems. A rich starting texture to paint over.");
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        tip("Path to a .cfl file: raw MRI scan data (k-space), as written by the BART toolbox or this "
            "app. Load it below to use real scan data as the background.");
        ImGui::InputInt("Coil", &cfl_coil_);
        tip("Scans made with several receiver coils store one dataset per coil. Pick which one to "
            "load (0 = the first).");
        if (ImGui::Button("Load .cfl as background")) load_cfl_path(cfl_path_);
        tip("Load the .cfl file above into the background layer.");
        ImGui::SeparatorText("Image (PNG / JPEG / BMP)");
        ImGui::InputText("Image file", image_path_, sizeof image_path_);
        tip("Path to a PNG, JPEG or BMP picture, used by the buttons below. You can also drop an "
            "image onto the window.");
        ImGui::Checkbox("Crop to fill (else letterbox)", &image_crop_);
        tip("For pictures that aren't square: crop the edges so the picture fills the square canvas. "
            "Off: fit the whole picture and pad the rest with black.");
        if (ImGui::Button("As k-space")) load_image_as(image_path_, 0);
        tip("Treat the picture as if it were an MRI image and work out the scan data (k-space) that "
            "would produce it. The canvas shows that data, the image view shows your picture, and "
            "what you hear is your photo's 'scan'. Replaces the background; Undo goes back.");
        ImGui::SameLine();
        if (ImGui::Button("As spectrogram")) load_image_as(image_path_, 1);
        tip("Use the picture directly as a spectrogram: left to right is time, bottom to top is pitch, "
            "brightness is loudness. Replaces the background and switches the mapping to Spectrogram, so "
            "you hear the picture. Undo goes back.");
        ImGui::SameLine();
        if (ImGui::Button("As stamp")) load_image_as(image_path_, 2);
        tip("Load the picture as the shape for the Image stamp brush and switch to that brush.");
        ImGui::SameLine();
        if (ImGui::Button("To .cfl")) load_image_as(image_path_, 3);
        tip("Convert the picture to scan data (k-space) and save it as a .cfl file under the "
            "'Save as' name, without changing the canvas.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("A photo has no phase, so its k-space is conjugate-symmetric.");
        ImGui::PopStyleColor();
        ImGui::SeparatorText("Save");
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        tip("File path for Save canvas .cfl and To .cfl.");
        if (ImGui::Button("Save canvas .cfl")) {
            std::vector<float> re, im;
            composite(m_.cv, prm, re, im);
            std::string err;
            message = save_cfl(save_path_, NX, NY, re, im, err) ? "saved canvas (as heard)" : err;
        }
        tip("Save the canvas as you hear it (background at its level plus your paint) as a .cfl file, "
            "which MRI tools such as BART, or this app, can open again.");
        ImGui::InputText("IR file", wav_path_, sizeof wav_path_);
        tip("File path for the exported impulse response (.wav).");
        if (ImGui::Button("Export impulse response .wav")) {
            const std::vector<float> ir = worker_.last_ir();
            std::string err;
            message = save_wav_mono(wav_path_, ir.data(), (int)ir.size(), worker_.last_fs(), err)
                          ? "exported impulse response" : err;
        }
        tip("Save the current response (the 'room' made from the canvas) as a mono WAV file at the "
            "current sample rate. Load it into any convolution reverb or IR loader to use this sound "
            "in other projects.");
    }
    if (live_) draw_live_panel(fs);
    draw_midi_panel();
    if (ImGui::CollapsingHeader("Echo list")) draw_echo_list();
    tip("Everything you painted as a list of events: when each one sounds, where it falls in beats, "
        "its cell or pitch, and its level. Type new values to place events exactly.");
    if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
}

}  // namespace kcui
