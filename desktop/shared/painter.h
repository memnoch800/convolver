// painter.h - the k-space painting UI and impulse-response worker, shared by
// the standalone app and the VST3 plugin.
//
// Painter draws a CanvasModel (canvas_model.h) with Dear ImGui and runs a
// worker thread that turns the canvas into an impulse response and hands it
// to a sink (the standalone engine, or the plugin's convolver). The OpenGL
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
    void post(const Canvas& c, const Params& p, float fs);
    std::vector<float> last_ir();
    int last_fs();
    // Resend the last response to the sink (e.g. after an audio restart).
    void resend();

private:
    void run();
    Sink sink_;
    std::thread th_;
    std::mutex mu_, res_mu_;
    std::condition_variable cv_;
    bool pending_ = false, resend_ = false, quit_ = false;
    Canvas job_c_;
    Params job_p_;
    float job_fs_ = 48000.0f;
    std::vector<float> ir_;
    int ir_fs_ = 48000;
};

// Right-hand panel width for a window of the given width (300..420 px).
float panel_width(float window_width);

class Painter {
public:
    explicit Painter(IrWorker::Sink sink);
    ~Painter();

    // OpenGL resources (call with the GL context current).
    void init_gl();
    void shutdown_gl();

    // Once per frame, before drawing: refresh textures, post edits.
    void update(float fs);
    // The whole window: views on the left, panels on the right. extra_panel
    // draws host-specific controls (audio devices, plugin parameters) at the
    // top of the right panel.
    void draw_main(float fs, const std::function<void()>& extra_panel);
    // Canvas + image + impulse-response plot, sized to the region given.
    void draw_views(float fs, float width, float height);
    // Mapping, brush and canvas/file panels.
    void draw_panels(float fs);
    void handle_shortcuts();
    void handle_drop(const std::string& path);

    // Undo / redo from a key event delivered outside ImGui (the VST3 host's
    // onKeyDown). A second delivery of the same key press within 50 ms (the
    // window also seeing it) is ignored.
    void key_undo();
    void key_redo();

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
    bool key_gate();

    CanvasModel m_;
    Params posted_prm_;
    IrWorker worker_;
    unsigned posted_rev_ = 0, view_rev_ = 0;
    bool force_post_ = true, view_dirty_ = true, auto_apply_ = true;
    std::chrono::steady_clock::time_point last_post_, last_key_;

    int brush_mode_ = 0;  // 0 paint, 1 erase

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
};

}  // namespace kcui
