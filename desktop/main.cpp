// K-space convolver: paint on MRI k-space, hear it as an impulse response.
//
// Left: the k-space canvas (paint with the left button, erase with the
// right). Middle: the image those k-space samples encode (inverse 2-D FFT).
// Below: the impulse response derived from the canvas. Right: controls.
// Live audio from an interface (or a looping file) is convolved with the
// impulse response; every edit crossfades in over 50 ms.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <GLFW/glfw3.h>

#include "../core/kspace_ir.h"
#include "cfl_io.h"
#include "engine.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

static const int NX = 256, NY = 256;

// ---------------------------------------------------------------- state
struct Params {
    int mapping = 1;  // 0 raster linear, 1 raster centric, 2 spectrogram, 3 sonified
    float max_len_s = 10.0f;  // cap; most mappings end sooner
    float decay_s = 0.0f;
    float predelay_ms = 0.0f;
    float spec_duration_s = 2.0f;
    float spec_fmin = 55.0f, spec_fmax = 7040.0f;
    bool spec_snap = false;
    float spec_threshold = 0.02f;
    float son_gamma = 0.35f;
    int son_stretch = 4;
    float son_carrier = 5600.0f;
    bool son_centric = false;
    bool operator!=(const Params& o) const {
        return mapping != o.mapping || max_len_s != o.max_len_s || decay_s != o.decay_s ||
               predelay_ms != o.predelay_ms || spec_duration_s != o.spec_duration_s ||
               spec_fmin != o.spec_fmin || spec_fmax != o.spec_fmax || spec_snap != o.spec_snap ||
               spec_threshold != o.spec_threshold || son_gamma != o.son_gamma ||
               son_stretch != o.son_stretch || son_carrier != o.son_carrier ||
               son_centric != o.son_centric;
    }
};

struct Canvas {
    std::vector<float> re, im;
    float peak = 1.0f;  // 0 dB reference, fixed at load time
    void set_peak() {
        peak = 0.0f;
        for (size_t i = 0; i < re.size(); ++i) peak = std::max(peak, std::hypot(re[i], im[i]));
        if (peak <= 0.0f) peak = 1.0f;
    }
};

// ---------------------------------------------------------------- IR worker
// Latest-job-wins: the GUI posts snapshots; the worker builds the impulse
// response and hands it to the engine, retrying while a crossfade runs.
class IrWorker {
public:
    IrWorker(Engine& e, std::mutex& engine_mutex) : eng_(e), emu_(engine_mutex) {
        th_ = std::thread([this] { run(); });
    }
    ~IrWorker() {
        {
            std::lock_guard<std::mutex> l(mu_);
            quit_ = true;
        }
        cv_.notify_all();
        th_.join();
    }
    void post(const Canvas& c, const Params& p, float fs) {
        {
            std::lock_guard<std::mutex> l(mu_);
            job_c_ = c;
            job_p_ = p;
            job_fs_ = fs;
            pending_ = true;
        }
        cv_.notify_all();
    }
    // Copy of the most recent impulse response (for plotting / export / restarts).
    std::vector<float> last_ir() {
        std::lock_guard<std::mutex> l(res_mu_);
        return ir_;
    }
    int last_fs() {
        std::lock_guard<std::mutex> l(res_mu_);
        return ir_fs_;
    }
    std::atomic<int> generation{0};

private:
    void run() {
        std::vector<int> order(NY);
        std::vector<float> son_scratch(2 * NX * NY);
        for (;;) {
            Canvas c;
            Params p;
            float fs;
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [this] { return pending_ || quit_; });
                if (quit_) return;
                c = job_c_;
                p = job_p_;
                fs = job_fs_;
                pending_ = false;
            }
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            g.re = c.re.data();
            g.im = c.im.data();
            kc::ShapeParams s;
            s.fs = fs;
            s.decay_s = p.decay_s;
            s.predelay_s = p.predelay_ms / 1000.0f;
            const float len_s = p.mapping == 2 ? p.spec_duration_s + p.predelay_ms / 1000.0f
                                               : p.max_len_s;
            const int max_len = std::max(1, (int)(len_s * fs));
            std::vector<float> h((size_t)max_len + (size_t)(fs * 0.5f) + 8 * NX * NY, 0.0f);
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
            {
                std::lock_guard<std::mutex> l(res_mu_);
                ir_ = h;
                ir_fs_ = (int)fs;
            }
            generation++;
            // Hand to the engine; wait out any crossfade in progress, but
            // give up if a newer job arrives.
            for (;;) {
                bool done = false;
                {
                    std::lock_guard<std::mutex> l(emu_);
                    done = !eng_.running() || eng_.try_load_ir(h.data(), (int)h.size());
                }
                if (done) break;
                {
                    std::lock_guard<std::mutex> l(mu_);
                    if (pending_ || quit_) break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
    }
    Engine& eng_;
    std::mutex& emu_;
    std::thread th_;
    std::mutex mu_, res_mu_;
    std::condition_variable cv_;
    bool pending_ = false, quit_ = false;
    Canvas job_c_;
    Params job_p_;
    float job_fs_ = 48000.0f;
    std::vector<float> ir_;
    int ir_fs_ = 48000;
};

// ---------------------------------------------------------------- helpers
static GLuint make_texture() {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void upload_gray(GLuint tex, const std::vector<unsigned char>& rgba) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, NX, NY, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

// k-space display: dB relative to the canvas peak, floor at -floor_db.
// Colour map: black -> teal -> white, so painted energy is easy to see.
static void kspace_pixels(const Canvas& c, float floor_db, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    for (int i = 0; i < NX * NY; ++i) {
        const float m = std::hypot(c.re[i], c.im[i]) / c.peak;
        float db = m > 0.0f ? 20.0f * std::log10(m) : -1000.0f;
        float v = std::clamp(1.0f + db / floor_db, 0.0f, 1.0f);
        const float r = std::clamp(2.0f * v - 1.0f, 0.0f, 1.0f);
        const float g = std::clamp(1.6f * v, 0.0f, 1.0f);
        const float b = std::clamp(1.3f * v, 0.0f, 1.0f);
        px[4 * i + 0] = (unsigned char)(255 * r);
        px[4 * i + 1] = (unsigned char)(255 * g);
        px[4 * i + 2] = (unsigned char)(255 * b);
        px[4 * i + 3] = 255;
    }
}

static void image_pixels(const std::vector<float>& mag, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    // Scale by the 99.5th percentile so one bright painted pixel does not
    // blank the rest of the picture.
    std::vector<float> s(mag);
    size_t k = (size_t)(0.995 * (s.size() - 1));
    std::nth_element(s.begin(), s.begin() + k, s.end());
    float ref = s[k] > 0.0f ? s[k] : 1.0f;
    for (int i = 0; i < NX * NY; ++i) {
        unsigned char v = (unsigned char)(255.0f * std::clamp(mag[i] / ref, 0.0f, 1.0f));
        px[4 * i + 0] = px[4 * i + 1] = px[4 * i + 2] = v;
        px[4 * i + 3] = 255;
    }
}

static std::vector<std::string> g_dropped;
static void drop_cb(GLFWwindow*, int n, const char** paths) {
    for (int i = 0; i < n; ++i) g_dropped.push_back(paths[i]);
}

static bool ends_with(std::string s, const char* e) {
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    std::string t(e);
    return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

// ---------------------------------------------------------------- main
int main() {
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    GLFWwindow* win = glfwCreateWindow(1500, 900, "K-space convolver", nullptr, nullptr);
    if (!win) return 1;
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);
    glfwSetDropCallback(win, drop_cb);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "kspace_convolver.ini";
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.FrameRounding = 3.0f;
    st.Colors[ImGuiCol_SliderGrab] = ImVec4(0.22f, 0.82f, 0.88f, 1.0f);
    st.Colors[ImGuiCol_CheckMark] = ImVec4(0.22f, 0.82f, 0.88f, 1.0f);
    st.Colors[ImGuiCol_PlotLines] = ImVec4(0.22f, 0.82f, 0.88f, 1.0f);
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    // Canvas: start from the Shepp-Logan phantom.
    Canvas cv;
    cv.re.assign(NX * NY, 0.0f);
    cv.im.assign(NX * NY, 0.0f);
    std::vector<unsigned char> scratch_mem(16 << 20);
    kc::Arena scratch(scratch_mem.data(), scratch_mem.size());
    auto load_phantom = [&] {
        kc::KGrid g;
        g.nx = NX; g.ny = NY;
        g.re = cv.re.data(); g.im = cv.im.data();
        kc::Arena tmp(scratch_mem.data(), scratch_mem.size());
        kc::shepp_logan_kspace(g, tmp);
        cv.set_peak();
    };
    load_phantom();

    std::vector<unsigned char> img_mem(8 << 20);
    kc::Arena img_arena(img_mem.data(), img_mem.size());
    kc::KspaceImage recon;
    recon.init(img_arena, NX, NY);
    std::vector<float> mag(NX * NY);
    std::vector<unsigned char> px;
    GLuint tex_k = make_texture(), tex_i = make_texture();

    std::vector<Canvas> undo;
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> uphase(-3.14159265f, 3.14159265f);

    Engine eng;
    std::mutex eng_mu;
    eng.init_context();
    Engine::Config ecfg;
    IrWorker worker(eng, eng_mu);

    Params prm, posted_prm;
    bool canvas_dirty = true, view_dirty = true, auto_apply = true;
    auto last_post = std::chrono::steady_clock::now() - std::chrono::seconds(1);

    // Brush.
    int brush_mode = 0;  // 0 paint, 1 erase
    float brush_r = 6.0f, brush_strength = 0.35f, brush_target_db = -20.0f;
    bool conj_sym = true, random_phase = true;
    float floor_db = 80.0f;

    char cfl_path[512] = "data/knee";
    int cfl_coil = 0;
    char save_path[512] = "my_kspace";
    char wav_path[512] = "impulse_response.wav";
    char file_in[512] = "";
    std::string msg;
    const int block_sizes[] = {64, 128, 256, 512};
    int block_idx = 1;
    bool last_stroke = false;
    ImVec2 last_g(-1, -1);

    auto restart_audio = [&] {
        std::lock_guard<std::mutex> l(eng_mu);
        ecfg.block_size = block_sizes[block_idx];
        ecfg.file_path = file_in;
        std::vector<float> ir = worker.last_ir();
        bool ok = eng.start(ecfg, ir);
        msg = ok ? (eng.last_error().empty() ? "audio running" : eng.last_error()) : eng.last_error();
        canvas_dirty = true;  // rebuild at the device's sample rate
    };

    auto paint_at = [&](float gx, float gy, bool erase) {
        const int r = (int)std::ceil(brush_r);
        const float sigma = std::max(0.5f, brush_r * 0.5f);
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                const int x = (int)std::lround(gx) + dx, y = (int)std::lround(gy) + dy;
                if (x < 0 || y < 0 || x >= NX || y >= NY) continue;
                const float d2 = (x - gx) * (x - gx) + (y - gy) * (y - gy);
                if (d2 > brush_r * brush_r) continue;
                const float w = brush_strength * std::exp(-d2 / (2 * sigma * sigma));
                const int i = y * NX + x;
                float m = std::hypot(cv.re[i], cv.im[i]);
                float ph = std::atan2(cv.im[i], cv.re[i]);
                if (erase) {
                    m *= (1.0f - w);
                } else {
                    if (m <= 0.0f) ph = random_phase ? uphase(rng) : 0.0f;
                    float db = m > 0.0f ? 20.0f * std::log10(m / cv.peak) : -floor_db;
                    db = std::max(db, -floor_db);
                    db += w * (brush_target_db - db);
                    m = cv.peak * std::pow(10.0f, db / 20.0f);
                }
                cv.re[i] = m * std::cos(ph);
                cv.im[i] = m * std::sin(ph);
                if (conj_sym) {
                    // Hermitian symmetry about the centre keeps the image real.
                    const int mx = (NX - x) % NX, my = (NY - y) % NY;
                    const int j = my * NX + mx;
                    cv.re[j] = cv.re[i];
                    cv.im[j] = -cv.im[i];
                }
            }
        }
        view_dirty = canvas_dirty = true;
    };

    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();

        // Drag and drop: k-space files load into the canvas, audio files
        // become the file input.
        for (const std::string& p : g_dropped) {
            if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
                std::snprintf(cfl_path, sizeof cfl_path, "%s", p.c_str());
                std::vector<float> r, i;
                CflInfo info;
                std::string err;
                if (load_cfl(cfl_path, cfl_coil, NX, NY, r, i, info, err)) {
                    undo.push_back(cv);
                    cv.re = r; cv.im = i; cv.set_peak();
                    view_dirty = canvas_dirty = true;
                    msg = "loaded k-space (" + std::to_string(info.coils) + " coils)";
                } else msg = err;
            } else {
                std::snprintf(file_in, sizeof file_in, "%s", p.c_str());
                msg = "audio file set; choose File input and Start";
            }
        }
        g_dropped.clear();

        if (view_dirty) {
            kspace_pixels(cv, floor_db, px);
            upload_gray(tex_k, px);
            kc::KGrid g;
            g.nx = NX; g.ny = NY; g.re = cv.re.data(); g.im = cv.im.data();
            recon.reconstruct(g, mag.data());
            image_pixels(mag, px);
            upload_gray(tex_i, px);
            view_dirty = false;
        }
        auto now = std::chrono::steady_clock::now();
        if ((canvas_dirty || prm != posted_prm) && auto_apply &&
            now - last_post > std::chrono::milliseconds(120)) {
            worker.post(cv, prm, (float)eng.sample_rate());
            posted_prm = prm;
            canvas_dirty = false;
            last_post = now;
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        if (io.KeyCtrl && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Z) && !undo.empty()) {
            cv = undo.back();
            undo.pop_back();
            view_dirty = canvas_dirty = true;
        }
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("main", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);

        const float panel_w = 380.0f;
        ImGui::BeginChild("views", ImVec2(-panel_w, 0));
        {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float side = std::max(160.0f, std::min((avail.x - 12) / 2, avail.y - 230));
            // ---- k-space canvas
            ImGui::BeginGroup();
            ImGui::TextUnformatted("k-space  (left: paint, right: erase, Ctrl+Z: undo)");
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImGui::Image((ImTextureID)(intptr_t)tex_k, ImVec2(side, side));
            ImGui::SetCursorScreenPos(p0);
            ImGui::InvisibleButton("canvas", ImVec2(side, side),
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            const bool hovered = ImGui::IsItemHovered();
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const float gx = (mp.x - p0.x) / side * NX, gy = (mp.y - p0.y) / side * NY;
            const bool lmb = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
            const bool rmb = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Right);
            if ((lmb || rmb) && !last_stroke) {
                undo.push_back(cv);
                if (undo.size() > 30) undo.erase(undo.begin());
                last_g = ImVec2(gx, gy);
            }
            if (lmb || rmb) {
                // Interpolate along the drag so fast strokes stay continuous.
                const float dx = gx - last_g.x, dy = gy - last_g.y;
                const float dist = std::sqrt(dx * dx + dy * dy);
                const int steps = std::max(1, (int)(dist / std::max(1.0f, brush_r * 0.4f)));
                for (int s = 1; s <= steps; ++s)
                    paint_at(last_g.x + dx * s / steps, last_g.y + dy * s / steps,
                             rmb || brush_mode == 1);
                last_g = ImVec2(gx, gy);
            }
            last_stroke = lmb || rmb;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (hovered) {
                dl->AddCircle(mp, brush_r / NX * side, IM_COL32(255, 255, 255, 160), 32, 1.5f);
                const int ix = (int)gx, iy = (int)gy;
                if (ix >= 0 && iy >= 0 && ix < NX && iy < NY) {
                    // Where this cell lands in the impulse response.
                    std::vector<int> order(NY);
                    const bool centric = prm.mapping == 1 || (prm.mapping == 3 && prm.son_centric);
                    kc::line_order(centric ? kc::LineOrder::Centric : kc::LineOrder::Linear, NY,
                                   order.data());
                    const int U = prm.mapping == 3 ? prm.son_stretch : 1;
                    int row = 0;
                    for (int m = 0; m < NY; ++m) if (order[m] == iy) row = m;
                    const float fs = (float)eng.sample_rate();
                    const float m = std::hypot(cv.re[iy * NX + ix], cv.im[iy * NX + ix]) / cv.peak;
                    if (prm.mapping != 2)
                        ImGui::SetTooltip("kx %d  ky %d   %.1f dB\necho at %.2f ms", ix - NX / 2,
                                          iy - NY / 2, m > 0 ? 20 * std::log10(m) : -999.0f,
                                          1000.0f * ((row * NX + ix) * U / fs) + prm.predelay_ms);
                    else {
                        const double t = (double)(NY - 1 - iy) / (NY - 1);
                        const double f = prm.spec_fmin * std::pow(prm.spec_fmax / prm.spec_fmin, t);
                        ImGui::SetTooltip("%.1f Hz at %.2f s   %.1f dB", f,
                                          (double)ix / (NX - 1) * prm.spec_duration_s,
                                          m > 0 ? 20 * std::log10(m) : -999.0f);
                    }
                }
            }
            ImGui::EndGroup();
            ImGui::SameLine();
            // ---- reconstructed image
            ImGui::BeginGroup();
            ImGui::TextUnformatted("image  (inverse 2-D FFT of the canvas)");
            ImGui::Image((ImTextureID)(intptr_t)tex_i, ImVec2(side, side));
            ImGui::EndGroup();

            // ---- impulse response plot
            std::vector<float> ir = worker.last_ir();
            const int fs = worker.last_fs();
            ImGui::Text("impulse response: %d samples, %.3f s at %d Hz", (int)ir.size(),
                        ir.size() / (double)std::max(1, fs), fs);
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
                             ImVec2(ImGui::GetContentRegionAvail().x, 150));
        }
        ImGui::EndChild();
        ImGui::SameLine();

        ImGui::BeginChild("panel", ImVec2(0, 0), ImGuiChildFlags_Borders);
        ImGui::PushItemWidth(-150);
        // ---------------- audio
        if (ImGui::CollapsingHeader("Audio", ImGuiTreeNodeFlags_DefaultOpen)) {
            int src = ecfg.use_file ? 1 : 0;
            ImGui::RadioButton("Interface input", &src, 0);
            ImGui::SameLine();
            ImGui::RadioButton("File input", &src, 1);
            ecfg.use_file = src == 1;
            auto combo = [](const char* label, int& idx, const std::vector<DeviceEntry>& v) {
                const char* cur = idx < 0 ? "System default" : v[idx].name.c_str();
                if (ImGui::BeginCombo(label, cur)) {
                    if (ImGui::Selectable("System default", idx < 0)) idx = -1;
                    for (int i = 0; i < (int)v.size(); ++i)
                        if (ImGui::Selectable(v[i].name.c_str(), idx == i)) idx = i;
                    ImGui::EndCombo();
                }
            };
            if (!ecfg.use_file) {
                combo("Input device", ecfg.capture_index, eng.capture_devices());
                const char* chs[] = {"Average all", "1", "2", "3", "4", "5", "6", "7", "8"};
                int ch = ecfg.input_channel + 1;
                ImGui::Combo("Input channel", &ch, chs, 9);
                ecfg.input_channel = ch - 1;
            } else {
                ImGui::InputText("Audio file", file_in, sizeof file_in);
                ImGui::TextDisabled("(or drop a .wav / .mp3 / .flac on the window)");
            }
            combo("Output device", ecfg.playback_index, eng.playback_devices());
            const char* bs[] = {"64", "128", "256", "512"};
            ImGui::Combo("Block size", &block_idx, bs, 4);
            ImGui::Checkbox("WASAPI exclusive mode (lower latency)", &ecfg.exclusive);
            if (ImGui::Button(eng.running() ? "Restart audio" : "Start audio")) restart_audio();
            ImGui::SameLine();
            if (ImGui::Button("Stop")) {
                std::lock_guard<std::mutex> l(eng_mu);
                eng.stop();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rescan devices")) eng.refresh_devices();
            ImGui::TextWrapped("%s", eng.status().c_str());
            ImGui::ProgressBar(std::min(1.0f, eng.in_peak.load()), ImVec2(-150, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted("in");
            ImGui::ProgressBar(std::min(1.0f, eng.out_peak.load()), ImVec2(-150, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted("out");
            float v = eng.in_gain.load();
            if (ImGui::SliderFloat("Input gain", &v, 0.0f, 8.0f, "%.2f")) eng.in_gain = v;
            v = eng.wet.load();
            if (ImGui::SliderFloat("Wet", &v, 0.0f, 2.0f, "%.2f")) eng.wet = v;
            v = eng.dry.load();
            if (ImGui::SliderFloat("Dry", &v, 0.0f, 1.0f, "%.2f")) eng.dry = v;
            v = eng.out_gain.load();
            if (ImGui::SliderFloat("Output gain", &v, 0.0f, 2.0f, "%.2f")) eng.out_gain = v;
            bool b = eng.bypass.load();
            if (ImGui::Checkbox("Bypass", &b)) eng.bypass = b;
        }
        // ---------------- mapping
        if (ImGui::CollapsingHeader("K-space to impulse response", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* maps[] = {"Raster, linear order", "Raster, centric order",
                                  "Spectrogram (additive)", "Sonified (clip 5)"};
            ImGui::Combo("Mapping", &prm.mapping, maps, 4);
            if (prm.mapping == 3) {
                ImGui::TextWrapped("Complex raster, magnitude companded, stretched, and moved "
                                   "onto a carrier: y = Re{ s e^(j 2 pi fc t) }. Defaults match "
                                   "clip 5 of the web page.");
                ImGui::SliderFloat("Compander exponent", &prm.son_gamma, 0.05f, 1.0f, "%.2f");
                ImGui::SliderInt("Stretch (x)", &prm.son_stretch, 1, 8);
                ImGui::SliderFloat("Carrier (Hz)", &prm.son_carrier, 0.0f, 16000.0f, "%.0f");
                ImGui::Checkbox("Centric line order", &prm.son_centric);
                const float natural = (float)NX * NY * prm.son_stretch / eng.sample_rate();
                ImGui::Text("Full length %.2f s, line rate %.1f Hz", natural,
                            eng.sample_rate() / (float)(NX * prm.son_stretch));
                ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, 10.0f, "%.2f");
                if (ImGui::Button("Match clip 5")) {
                    prm.son_gamma = 0.35f;
                    prm.son_stretch = 4;
                    prm.son_carrier = 5600.0f;
                    prm.son_centric = false;
                    prm.max_len_s = 10.0f;
                }
            } else if (prm.mapping < 2) {
                ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo; "
                                   "each row is %.2f ms.", 1000.0 * NX / eng.sample_rate());
                ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, 10.0f, "%.2f");
            } else {
                ImGui::TextWrapped("x = time, y = pitch (log scale, low at the bottom). "
                                   "Horizontal strokes ring as tones.");
                ImGui::SliderFloat("Duration (s)", &prm.spec_duration_s, 0.05f, 2.7f, "%.2f");
                ImGui::SliderFloat("Lowest (Hz)", &prm.spec_fmin, 20.0f, 1000.0f, "%.0f",
                                   ImGuiSliderFlags_Logarithmic);
                ImGui::SliderFloat("Highest (Hz)", &prm.spec_fmax, 200.0f, 16000.0f, "%.0f",
                                   ImGuiSliderFlags_Logarithmic);
                ImGui::Checkbox("Snap rows to semitones", &prm.spec_snap);
                ImGui::SliderFloat("Row threshold", &prm.spec_threshold, 0.0f, 0.5f, "%.3f");
            }
            ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
            ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
            ImGui::Checkbox("Apply automatically", &auto_apply);
            if (!auto_apply) {
                ImGui::SameLine();
                if (ImGui::Button("Apply")) {
                    worker.post(cv, prm, (float)eng.sample_rate());
                    posted_prm = prm;
                    canvas_dirty = false;
                }
            }
        }
        // ---------------- brush
        if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::RadioButton("Paint", &brush_mode, 0);
            ImGui::SameLine();
            ImGui::RadioButton("Erase", &brush_mode, 1);
            ImGui::SliderFloat("Radius (cells)", &brush_r, 0.5f, 40.0f, "%.1f");
            ImGui::SliderFloat("Strength", &brush_strength, 0.01f, 1.0f, "%.2f");
            ImGui::SliderFloat("Paint level (dB)", &brush_target_db, -80.0f, 0.0f, "%.0f");
            ImGui::Checkbox("Conjugate symmetry (real image)", &conj_sym);
            ImGui::Checkbox("Random phase for new cells", &random_phase);
            if (ImGui::SliderFloat("Display floor (dB)", &floor_db, 20.0f, 140.0f, "%.0f"))
                view_dirty = true;
        }
        // ---------------- canvas
        if (ImGui::CollapsingHeader("Canvas", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::Button("Undo")) {
                if (!undo.empty()) {
                    cv = undo.back();
                    undo.pop_back();
                    view_dirty = canvas_dirty = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear")) {
                undo.push_back(cv);
                std::fill(cv.re.begin(), cv.re.end(), 0.0f);
                std::fill(cv.im.begin(), cv.im.end(), 0.0f);
                view_dirty = canvas_dirty = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Phantom")) {
                undo.push_back(cv);
                load_phantom();
                view_dirty = canvas_dirty = true;
            }
            ImGui::InputText("K-space file", cfl_path, sizeof cfl_path);
            ImGui::InputInt("Coil", &cfl_coil);
            if (ImGui::Button("Load .cfl")) {
                std::vector<float> r, i;
                CflInfo info;
                std::string err;
                if (load_cfl(cfl_path, cfl_coil, NX, NY, r, i, info, err)) {
                    undo.push_back(cv);
                    cv.re = r; cv.im = i; cv.set_peak();
                    view_dirty = canvas_dirty = true;
                    msg = "loaded k-space (" + std::to_string(info.coils) + " coils)";
                } else msg = err;
            }
            ImGui::InputText("Save as", save_path, sizeof save_path);
            if (ImGui::Button("Save canvas .cfl")) {
                std::string err;
                msg = save_cfl(save_path, NX, NY, cv.re, cv.im, err) ? "saved canvas" : err;
            }
            ImGui::InputText("IR file", wav_path, sizeof wav_path);
            if (ImGui::Button("Export impulse response .wav")) {
                std::vector<float> ir = worker.last_ir();
                std::string err;
                msg = save_wav_mono(wav_path, ir.data(), (int)ir.size(), worker.last_fs(), err)
                          ? "exported impulse response" : err;
            }
        }
        ImGui::PopItemWidth();
        if (!msg.empty()) ImGui::TextWrapped("%s", msg.c_str());
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.05f, 0.06f, 0.07f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
    }

    {
        std::lock_guard<std::mutex> l(eng_mu);
        eng.stop();
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
