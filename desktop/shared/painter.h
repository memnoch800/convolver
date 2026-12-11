// painter.h - the k-space painting UI and impulse-response worker, shared by
// the standalone app and the VST3 plugin.
//
// Painter owns the canvas, the mapping parameters, undo, and a worker
// thread that turns the canvas into an impulse response and hands it to a
// sink (the standalone engine, or the plugin's convolver). The OpenGL
// textures are created and destroyed separately (init_gl / shutdown_gl),
// so the plugin can keep a Painter alive while its editor is closed.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../core/kspace_ir.h"
#include "canvas_model.h"

namespace kcui {

// Builds impulse responses off the UI and audio threads. The sink is called
// from the worker thread; it returns true when the response was accepted
// (or there is nowhere to put it), false to be retried shortly.
class IrWorker {
public:
    using Sink = std::function<bool(const float*, int)>;
    explicit IrWorker(Sink sink);
    ~IrWorker();
    // re/im: the composite canvas S = b S_background + S_paint.
    void post(const std::vector<float>& re, const std::vector<float>& im, const Params& p, float fs);
    std::vector<float> last_ir();
    int last_fs();
    // Resend the last response to the sink (e.g. after an audio restart).
    void resend();
    // Host tempo (BPM, 0 = none). Lock-free, so the audio thread may set
    // it; a tempo-synced response is rebuilt when it changes.
    std::atomic<float> host_bpm{0.0f};

private:
    void run();
    Sink sink_;
    std::thread th_;
    std::mutex mu_, res_mu_;
    std::condition_variable cv_;
    bool pending_ = false, resend_ = false, quit_ = false;
    std::vector<float> job_re_, job_im_;
    Params job_p_;
    float job_fs_ = 48000.0f;
    std::vector<float> ir_;
    int ir_fs_ = 48000;
};

// Spacing, span and cut of the current raster/sonified grid.
struct Coverage {
    double spacing = 1.0;   // samples per cell
    double covers_s = 0.0;  // whole canvas
    double cut_s = 0.0;     // beyond the length cap
};
Coverage coverage(const Params& p, float fs, float bpm);

class Painter {
public:
    explicit Painter(IrWorker::Sink sink);
    ~Painter();

    // OpenGL resources (call with the GL context current).
    void init_gl();
    void shutdown_gl();

    // Once per frame, before drawing: refresh textures, post edits.
    void update(float fs);
    // Toolbar, canvas, image and impulse-response plot, sized to the region given.
    void draw_views(float fs, float width, float height);
    // Mapping, brush and canvas/file panels.
    void draw_panels(float fs);
    void handle_shortcuts();
    void handle_drop(const std::string& path);

    // Ctrl+Z / Ctrl+Y from the host (VST3 onKeyDown). Ignored when the same
    // key press already reached the window through Dear ImGui.
    bool key_undo();
    bool key_redo();
    void undo();
    void redo();

    // Host tempo for tempo-synced cell spacing (plugin), 0 = none.
    void set_host_bpm(float bpm) { worker_.host_bpm = bpm; }

    // Ask the worker for a fresh response now (e.g. new sample rate).
    void request_rebuild() { force_post_ = true; }
    // Build and send a response immediately (no UI needed), e.g. after
    // the plugin loads state or the sample rate changes.
    void post_now(float fs);
    IrWorker& worker() { return worker_; }
    CanvasModel& model() { return m_; }

    // Plugin state: parameters + canvas.
    void serialize(std::vector<std::uint8_t>& out) const { m_.serialize(out); }
    bool deserialize(const std::uint8_t* data, std::size_t size);

    std::string message;

private:
    bool load_cfl_path(const std::string& path);
    // Image converter: 0 background (k-space of the picture), 1 spectrogram
    // (brightness as magnitude), 2 stamp brush, 3 save its k-space as .cfl.
    bool load_image(const std::string& path, int target);
    bool recent_key_edit();
    void draw_canvas(float fs, float side);
    void draw_overlay(const float p0x, const float p0y, float side);
    void draw_echo_list(float fs);
    void zoom_about(float u, float v, float new_zoom);

    CanvasModel m_;
    Params posted_prm_;
    std::uint64_t posted_version_ = 0, view_version_ = 0;
    float posted_bg_ = -1.0f;
    IrWorker worker_;
    bool force_post_ = true, auto_apply_ = true;
    std::chrono::steady_clock::time_point last_post_, last_key_edit_;
    std::vector<float> comp_re_, comp_im_;

    int brush_mode_ = 0;  // 0 paint, 1 erase

    // Canvas view: zoom 1..16 about the visible centre (u, v) in 0..1.
    float zoom_ = 1.0f, view_u_ = 0.5f, view_v_ = 0.5f;
    bool panning_ = false;

    // Echo list cache.
    std::vector<Event> events_;
    std::uint64_t events_version_ = 0;
    Params events_prm_;
    float events_fs_ = 0.0f, events_bpm_ = 0.0f;

    // Image view.
    std::vector<unsigned char> img_mem_;
    kc::Arena img_arena_;
    kc::KspaceImage recon_;
    std::vector<float> mag_;
    std::vector<unsigned char> px_;
    unsigned tex_k_ = 0, tex_i_ = 0;
    bool gl_ready_ = false;

    char cfl_path_[512] = "data/knee";
    int cfl_coil_ = 0;
    char save_path_[512] = "my_kspace";
    char wav_path_[512] = "impulse_response.wav";
    char img_path_[512] = "";
    bool img_crop_ = false, stamp_kspace_ = false;
    int drop_target_ = 0;  // where dropped images go (see load_image)
};

}  // namespace kcui
