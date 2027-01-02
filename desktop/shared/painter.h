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

#include "chord_ear.h"
#include "canvas_model.h"
#include "fx_model.h"
#include "live_runner.h"
#include "../../core/key_synth.h"
#include "keyboard_panel.h"
#include "midi_map.h"
#include "preset_browser.h"
#include "rack_board.h"
#include "sound_panel.h"

struct ImDrawList;
struct ImVec2;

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
    std::vector<float> last_ir(bool right = false);
    // Worker thread, inside the sink: the right side's response, as long as the left one
    // that the sink was given; null when both are the same.
    const float* right_ir() const { return right_; }
    int last_fs();
    // Resend the last response to the sink (e.g. after an audio restart).
    void resend();
    // Host tempo (plugin audio thread; lock-free). A tempo-synced response
    // is rebuilt by the worker itself when this changes, editor open or not.
    void set_host_bpm(float bpm) { host_bpm_.store(bpm, std::memory_order_relaxed); }
    // Change smoothing (ms) of the response being handed to the sink, so
    // the sink can set the crossfade before loading it.
    // Milliseconds the last response took to compute and hand over.
    float build_ms() const { return build_ms_.load(std::memory_order_relaxed); }
    float fade_ms() const { return fade_ms_.load(std::memory_order_relaxed); }
    float host_bpm() const { return host_bpm_.load(std::memory_order_relaxed); }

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
    std::vector<float> ir_, ir_r_;  // ir_r_ empty: as ir_
    const float* right_ = nullptr;
    int ir_fs_ = 48000;
    std::atomic<float> host_bpm_{0.0f};
    std::atomic<float> fade_ms_{15.0f}, build_ms_{0.0f};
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
    // The whole window: a top bar (presets, Paint / Live, undo, MIDI,
    // Advanced), the screen of the current mode, and at the bottom the
    // host's strip (strip: the plugin's mix knobs and meters). extra_panel:
    // host settings (the app's audio devices), shown in a side panel; with
    // Advanced on, that panel also holds every detailed setting.
    void draw_main(float fs, const std::function<void()>& extra_panel,
                   const std::function<void()>& strip = std::function<void()>());
    // Every setting in detail (the Advanced panel).
    void draw_panels(float fs);
    // Height draw_main gives the host strip.
    static float strip_height();
    void handle_shortcuts();
    // A dropped or chosen file: k-space (.cfl/.hdr), picture, or audio
    // (.wav/.mp3/.flac: becomes the response, Audio file mode).
    void handle_drop(const std::string& path);
    // True once after "Choose audio file" was pressed: the host then runs
    // open_file_dialog (audio_clip.h) outside the ImGui frame and
    // passes the result to handle_drop.
    int take_open_request() {  // 0 none, 1 a sound, 2 a picture, 3 a 3D file, 4 a film
        const int r = want_open_;
        want_open_ = 0;
        return r;
    }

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
    // Live mode (sidechain as the impulse response). The host owns the
    // runner; sources are the host's names for Params::live_source, meter
    // returns the sidechain peak (0..1). The painter keeps the runner's
    // settings in step with the parameters.
    void set_live(LiveRunner* runner, std::vector<std::string> sources, std::function<float()> meter);
    // Hosts that run instant live mode (the plugin) give their block size.
    void set_instant_block(int block) { instant_block_ = block; }
    CanvasModel& model() { return m_; }
    // The Advanced side panel (every setting in detail).
    bool advanced() const { return advanced_; }
    void set_advanced(bool on) { advanced_ = on; }

    // MIDI control. Hosts push every raw MIDI message into midi_queue() from
    // one thread (lock-free) and say how to set wet / dry. update() applies
    // them (monitor, learn and, when MIDI control is on, the mapping);
    // service() does the same without drawing (a plugin whose window is
    // closed).
    MidiQueue& midi_queue() { return midi_q_; }
    // Notes that the mapping plays as strings go to the synth at once, without
    // waiting for the window. from: 0 the MIDI thread, 1 the window.
    void play_midi(const MidiMsg& m, kc::KeySynth& synth, int from);
    // Window thread, after the synth was started: sounds the keys
    // still held, or the last one briefly if it was only tapped.
    void play_held(kc::KeySynth& synth);
    // Window thread, with no MIDI input open: a keyboard that is gone holds no keys.
    void release_keys(kc::KeySynth& synth);
    bool plays_notes() const { return play_.load() >> 31; }
    void set_mix_handler(std::function<void(int which, float value)> f) { mix_ = std::move(f); }
    // Effects rack of the host: shown (latency, modulation meters) and fed
    // through tick, which update() (ui = true) and service() (ui = false)
    // call with the painter's lock held.
    void set_rack(kc::FxRack* rack, std::function<void(bool ui)> tick) {
        rack_ = rack;
        rack_tick_ = std::move(tick);
    }
    // What the sound panel needs from the host; empty functions leave their controls out.
    struct HomeHost {
        std::function<void(float& dry, float& wet)> get_levels;
        std::function<void(float dry, float wet)> set_levels;
        std::function<int()> get_test;  // kc::TestSound
        std::function<void(int)> set_test;
        std::function<std::string()> audio_problem;
        std::function<void()> fix_audio;
        KeyboardPanel::Host keyboard;  // devices; the panel's own parts are filled in here
        std::function<std::string()> midi_problem;
        std::function<kc::KeySynth*()> synth;
    };
    void set_home(HomeHost h) { home_ = std::move(h); }
    void service(float fs);
    // Audio thread: the song's position in beats while the host plays.
    void set_song(double beats, bool playing) {
        song_beats_.store(beats, std::memory_order_relaxed);
        song_on_.store(playing, std::memory_order_relaxed);
    }
    // A scene button: glides the board there. False when it is not stored.
    bool go_scene(int k);
    // True while a scene button moves the knobs.
    bool scene_moving() const { return scene_glide_.running(); }
    const MidiMapper& midi_mapper() const { return mapper_; }
    // The floating mapping window (drawn by draw_main).
    bool show_midi_window = false;
    // The app: its device settings (extra_panel) in a window of their own.
    bool has_audio_window = false, show_audio_window = false;
    // The floating effects rack window (drawn by draw_main).
    bool show_rack_window = false;

    // Plugin state: parameters + canvas.
    void serialize(std::vector<std::uint8_t>& out) const { m_.serialize(out); }
    bool deserialize(const std::uint8_t* data, std::size_t size);

    std::string message;

private:
    bool load_cfl_path(const std::string& path);
    // The simplified screens (widgets.h controls).
    void draw_topbar(float fs);
    void draw_sound_panel(float fs);
    void draw_paint_screen(float fs);
    void draw_paint_column(float fs);
    void draw_live_screen(float fs);
    void draw_file_screen(float fs);
    // The shape source (shape_ui.cpp).
    void draw_shape_screen(float fs);
    void draw_shape_view(float w, float h);
    bool shape_knob_ui(int k, const char* fmt);
    bool load_shape_file(const std::string& path);
    void tick_shape();
    void shape_edit();  // one undo step per gesture, before the first change
    double shape_turns_ = 0.0;
    std::chrono::steady_clock::time_point shape_time_;
    std::atomic<double> song_beats_{0.0};
    std::atomic<bool> song_on_{false};
    ChordEar shape_ear_;
    int shape_note_ = -1;          // the last key
    bool shape_moved_ = false, shape_gesture_ = false, shape_note_new_ = false;
    int shape_drag_ = 0;           // 1 turning, 2 strike point, 3 listening point
    ShapeWire shape_wire_[2];
    int shape_wire_of_[2] = {-1, -1};
    float shape_wire_dim_[2] = {};
    const void* shape_wire_mesh_ = nullptr;
    std::vector<float> shape_xyz_;
    bool load_audio_path(const std::string& path);
    void draw_response(float fs, float height, bool live);
    void draw_preset_menu();
    void midi_host(struct MidiHost& h);
    void new_random_scan();
    // what: 0 background k-space, 1 spectrogram background, 2 stamp, 3 save .cfl
    bool load_image_as(const std::string& path, int what);
    bool key_gate();
    void draw_canvas(float fs, float side);
    void draw_canvas_overlays(ImDrawList* dl, const ImVec2& p0, float side);
    void draw_echo_list();
    void draw_live_panel(float fs);
    void draw_midi_panel();
    void draw_midi_window();
    void draw_midi_monitor(int lines);
    void apply_midi();
    void post_if_changed(float fs);
    void sync_live();
    void fit_view() { zoom_ = 1.0f; u0_ = v0_ = 0.0f; }
    // Effects rack window (rack_ui.cpp).
    void draw_rack_window();
    void draw_rack_chain();
    void draw_rack_stage(int i);
    void draw_rack_params(kc::FxSlot& s, int slot_index);
    void draw_rack_mod();
    void draw_rack_frames();
    void draw_rack_capture();
    void draw_rack_kernel();
    void draw_artefacts();
    bool draw_curve_editor(float* curve);
    bool draw_map_editor(float* map);
    bool rack_drop(const std::string& path);
    void draw_mod_source(int src);  // details of an LFO, envelope or macro
    RackBoard board_;
    FxSceneGlide scene_glide_;
    std::chrono::steady_clock::time_point scene_time_;
    void tick_scenes();
    void draw_scenes();
    void draw_steps();
    bool rack_gesture_ = false;  // an undo step was made for the drag or click in progress
    SoundPanel sound_;
    HomeHost home_;
    int pending_drop_ = 0;      // the next chosen audio file: 1..8 into that frame, 100 capture
    SweepSpec sweep_;
    char sweep_path_[512] = "";
    char drop_path_[512] = "";
    bool cap_align_ = false;
    int cap_first_ = 1;
    std::string cap_msg_;
    int strip_mode_ = 0;
    int kernel_shape_ = 1;
    int kernel_seed_ = 1;
    float map_brush_db_ = -40.0f;
    int curve_preset_ = 1;
    float curve_last_x_ = -2.0f, curve_last_y_ = 0.0f;

    CanvasModel m_;
    Params posted_prm_;
    std::shared_ptr<const ShapeMesh> posted_mesh_;
    std::shared_ptr<const ShapeFilm> posted_film_;
    LiveRunner* live_ = nullptr;
    std::vector<std::string> live_sources_;
    std::function<float()> live_meter_;
    int instant_block_ = 0;
    Params live_prm_;
    // MIDI control.
    MidiMapper mapper_;
    MidiQueue midi_q_;
    std::function<void(int, float)> mix_;
    kc::FxRack* rack_ = nullptr;
    std::function<void(bool)> rack_tick_;
    bool midi_was_on_ = false;
    std::vector<MidiBinding> midi_shape_;  // to notice a changed mapping
    std::chrono::steady_clock::time_point last_midi_;
    int midi_preset_sel_ = 8;
    KeyboardPanel keyboard_;
    std::atomic<std::uint32_t> play_{0};  // the keys to play, packed for the MIDI thread
    std::atomic<int> last_note_{-1};
    std::atomic<std::int16_t> sounding_[2][128];       // key -> note, per sender
    bool live_synced_ = false;
    IrWorker worker_;
    unsigned posted_rev_ = 0, view_rev_ = 0;
    bool force_post_ = true, view_dirty_ = true, auto_apply_ = true;
    std::chrono::steady_clock::time_point last_post_, last_key_;

    int want_open_ = 0;     // "Choose audio file" pressed (take_open_request)
    // Waveform of the loaded clip, min/max per bin (rebuilt when it changes).
    const AudioClip* peaks_of_ = nullptr;
    std::vector<float> peaks_;
    bool advanced_ = false;      // Advanced panel shown
    bool show_guides_ = true;
    bool show_picture_ = true;   // decoded picture beside the canvas
    std::string shown_msg_;      // message shown as a toast since msg_time_
    std::chrono::steady_clock::time_point msg_time_;
    int brush_mode_ = 0;  // 0 paint, 1 erase
    int tool_ = 0;        // 0 brush, 1 pencil
    // View: zoom 1..16 about the cursor; (u0, v0) = top-left visible cell.
    float zoom_ = 1.0f, u0_ = 0.0f, v0_ = 0.0f;
    bool panning_ = false;
    // Echo list cache.
    std::vector<Event> events_;
    unsigned events_rev_ = 0;
    Params events_prm_;
    bool events_valid_ = false;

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
    char image_path_[512] = "";
    bool image_crop_ = false;
    char wav_path_[512] = "impulse_response.wav";
    // Presets.
    int factory_sel_ = 0;
    PresetBrowser presets_;
};

}  // namespace kcui
