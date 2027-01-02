// canvas_model.h - the painter's data and editing logic, without any GUI.
//
// CanvasModel owns the k-space canvas (a background layer and a paint
// layer), the mapping parameters, the brush settings, undo/redo, stroke
// handling, the echo list and the state blob. The ImGui painter
// (painter.h) drives it from mouse events; tests drive it directly.
// build_ir() turns a canvas + parameters into an impulse response with the
// portable core; the painter's worker thread calls it.
#pragma once
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../core/kspace_ir.h"
#include "../../core/fx.h"
#include "../../core/live_ir.h"
#include "shape.h"

namespace kcui {

constexpr int NX = 256, NY = 256;
constexpr int kMaxIrSamples = 1 << 19;  // what the plugin and app convolvers hold

struct Params {
    int mapping = 1;  // 0 raster linear, 1 raster centric, 2 spectrogram, 3 sonified
    float max_len_s = 10.0f;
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
    // v2: cell spacing (raster and sonified).
    int cells_per_row = 256;     // 16, 32, 64, 128, 256
    float cell_samples = 1.0f;   // free spacing, 1 .. 0.1 s worth
    bool tempo_sync = false;     // spacing = one note at the tempo
    int note_div = 16;           // 4, 8, 16, 32 (also the spectrogram grid)
    bool triplet = false;
    float bpm = 120.0f;          // used unless the host tempo is followed
    bool follow_host = true;     // plugin: use the host tempo when it sends one
    // v2: layers. S = b * background + paint.
    float bg_level = 1.0f;
    bool painted_only = false;
    // v3: live impulse response from a second sound (sidechain).
    bool live_on = false;
    int live_source = 0;           // host-specific (see the host's source list)
    float live_window_ms = 500.0f; // length of the snapshot used as the response
    float live_update_ms = 30.0f;  // time between snapshots (at least the fade)
    float live_fade_ms = 15.0f;    // crossfade between snapshots
    bool live_equal_power = true;  // equal-power crossfade (else linear)
    float live_edge_ms = 5.0f;     // raised-cosine edges of the window
    float live_gate_db = -60.0f;   // window RMS below this (dBFS) is silence
    bool live_mute = false;        // on silence: mute (else hold the last response)
    bool live_instant = false;     // plugin: run live mode in the audio thread (new
                                   // snapshot every live_instant_blocks blocks)
    int live_instant_blocks = 2;   // >= 2
    // v5: MIDI control on/off (the mapping itself is CanvasModel::midi).
    bool midi_on = false;
    // v7: the response from an audio file (Canvas::clip) instead of the
    // canvas. live_on still takes priority over both.
    int ir_source = 0;            // 0 canvas, 1 audio file, 2 shape (its knobs: fx.s.shape)
    float file_start_s = 0.0f;    // where in the file the response starts
    float file_len_s = 3.0f;      // how much of it is used
    bool file_reverse = false;    // play that part backwards
    // v8: how long a new canvas / file response takes to blend in.
    float canvas_fade_ms = 15.0f;
    // v9: MRI artefacts, applied to the combined canvas (picture and
    // response alike). All zero = the canvas as painted.
    float art_motion = 0.0f;   // 0..1 random phase error per phase-encode row (motion ghosts)
    float art_ghost = 0.0f;    // 0..1 phase offset of every other row (Nyquist / EPI ghost)
    int art_under = 1;         // 1..8 keep every R-th row (aliasing, wrap-around copies)
    float art_partial = 0.0f;  // 0..0.5 rows missing on one side (partial Fourier)
    float art_gibbs = 0.0f;    // 0..1 cut the outer k-space (truncation ringing)
    float art_offres = 0.0f;   // -1..1 quadratic phase (off-resonance blur)
    float art_spike = 0.0f;    // 0..1 one bright spike (herringbone)
    int art_seed = 1;          // random choices of motion and spike
    // Saved after the rack (optional, see serialize): brightness of the response.
    float tone = 0.0f;         // -1 dark .. 0 as made .. 1 bright
    ShapeChoice shape;         // the shape source
    // The moment to build, from shape_now(): not saved, not compared.
    ShapeNow shape_at;
    bool artefacts_on() const;
    bool operator==(const Params& o) const;
    bool operator!=(const Params& o) const { return !(*this == o); }
};

struct Layer {
    std::vector<float> re, im;
    void zero();
};

// A decoded audio file used as the impulse response: mono, at the file's
// own sample rate, at most kClipMaxS long. Shared and never modified, so
// copying a Canvas (undo, the worker's jobs) stays cheap.
struct AudioClip {
    std::vector<float> s;
    int fs = 48000;
    std::string name;  // file name, for display
};
constexpr float kClipMaxS = 30.0f;

struct Canvas {
    Layer bg;     // loaded k-space or phantom
    Layer paint;  // everything the brushes do
    std::shared_ptr<const AudioClip> clip;  // audio-file response (may be empty)
    std::shared_ptr<const ShapeMesh> mesh;  // the shapes "Your 3D file" and "Your film"
    std::shared_ptr<const ShapeFilm> film;
    float peak = 1.0f;  // 0 dB reference, fixed when the background is loaded
    void set_peak();     // from the background
    // Where the background came from, so a preset can refer to it instead of
    // carrying it: -1 other (file, image), 0 empty, 1 phantom, 100 + k
    // factory preset k. Not saved in the state blob.
    int bg_tag = -1;
    // Random phantom: kBgTagRandom - seed (seed < 2^30).
    static constexpr int kBgTagRandom = -1000;
};

// Combined grid S = b * background + paint, then the MRI artefacts.
void composite(const Canvas& c, const Params& p, std::vector<float>& re, std::vector<float>& im);

// ---------------------------------------------------------------- MIDI mapping
// One binding: a MIDI source (see midi_map.h for the source and action
// lists) drives an action. lo / hi: the action's range in its own units
// (for key actions lo is the root note). Stored in the state, so the enum
// values in midi_map.h are never reordered.
struct MidiBinding {
    bool on = true;
    int src = 0;      // MidiSource
    int num = 0;      // CC number, note, program (-1 any), lowest key
    int num2 = 127;   // highest key (key range sources)
    int chan = -1;    // -1 any channel, else 0..15
    int action = 0;   // MidiAction
    float lo = 0.0f, hi = 1.0f;
    bool invert = false;
    bool operator==(const MidiBinding& o) const;
};
struct MidiMap {
    std::string name = "Empty";
    std::vector<MidiBinding> b;
    bool operator==(const MidiMap& o) const { return name == o.name && b == o.b; }
};
void serialize_midi_map(const MidiMap& m, std::vector<std::uint8_t>& out);
// Reads one map at data; *used gets the bytes read. False if malformed.
bool deserialize_midi_map(const std::uint8_t* data, std::size_t size, std::size_t* used, MidiMap& m);
// Defined in midi_map.cpp: the mapping a v0.5 "KeyStep 37 mode" project used.
MidiMap keystep_mapping(int mode, const int knob_cc[4]);
MidiMap default_midi_map();

// Live mode: snapshot parameters and crossfade for a block size.
constexpr float kLiveMaxWindowS = 2.0f;
kc::LiveIrParams live_params(const Params& p, float fs);
int live_fade_blocks(const Params& p, float fs, int block);
// Canvas edits: linear crossfade, 15 ms unless changed (50 ms before v0.8).
constexpr float kCanvasFadeMinMs = 5.0f, kCanvasFadeMaxMs = 500.0f;
int canvas_fade_blocks(float fs, int block, float fade_ms = 15.0f);

// Effective tempo, spacing and layout for a build.
float effective_bpm(const Params& p, float host_bpm);
float cell_spacing(const Params& p, float fs, float host_bpm);  // Delta in samples
kc::CellLayout cell_layout(const Params& p, float fs, float host_bpm);
kc::LineOrder raster_order(const Params& p);
// Samples from one raster/sonified cell to the next (includes the stretch).
float cell_period(const Params& p, float fs, float host_bpm);
// Length the whole canvas needs and the length kept, in samples.
struct IrSpan {
    double full = 0, kept = 0;
};
IrSpan ir_span(const Params& p, float fs, float host_bpm);

enum BrushType { kRound = 0, kSpatter, kFadeLine, kHarmonic, kChord, kComb, kStamp, kBrushTypes };
const char* brush_name(int type);

// Chord / scale presets: semitones above the clicked pitch.
constexpr int kChordPresets = 10;  // the last one is the custom list
const char* chord_name(int idx);
// Intervals of preset idx (custom: parsed from text, numbers separated by
// spaces or commas, 0..48). Returns the count written (at most 16).
int chord_intervals(int idx, const char* custom, int* out);

struct BrushSettings {
    int type = kRound;
    float radius = 6.0f;      // cells
    float strength = 0.35f;   // 0..1, applied at most once per cell per stroke
    float level_db = -20.0f;  // paint level relative to the canvas peak
    bool hard = false;        // hard edge: no Gaussian falloff
    bool conj_sym = false;    // mirror every edit to S(-k) = S*(k)
    bool random_phase = true; // new cells get a random phase
    bool erase_bg = false;    // erasing also removes the background
    bool beat_snap = false;   // spectrogram: strokes fill whole grid cells
    float floor_db = 80.0f;   // display floor; also the level of an empty cell
    // Spatter
    int spatter_density = 6;      // dots per stroke step
    float spatter_dot = 0.5f;     // dot radius (cells)
    float spatter_jitter_db = 12.0f;
    int spatter_seed = 1;
    // Fading line: level falls this much per cell along the stroke
    float fade_db = 3.0f;
    // Harmonic (spectrogram): a_k = k^-p
    float harm_rolloff = 1.0f;
    bool harm_odd = false;
    // Chord / scale (spectrogram)
    int chord = 0;
    char chord_custom[64] = "0 3 7 10 14";
    // Comb: parallel copies
    int comb_count = 4;
    float comb_spacing = 8.0f;   // cells
    bool comb_columns = false;   // offsets along x instead of y
};

// One painted event for the echo list.
struct Event {
    int x = 0, y = 0;        // grid cell (top-left of a coarse cell)
    int n = 0;               // raster index (raster/sonified)
    double time_s = 0.0;     // from the start of the response (with pre-delay)
    double freq_hz = 0.0;    // spectrogram only
    float level_db = 0.0f;   // relative to the canvas peak
};

// ---------------------------------------------------------------- effects rack
// A response in the frame bank (morph and harmonic stages): mono, at its own
// sample rate. Shared and never modified.
struct FxFrame {
    std::vector<float> h;
    int fs = 48000;
    std::string name;
};
constexpr float kFxFrameMaxS = 2.0f;
struct FxState {
    kc::FxSettings s;
    std::shared_ptr<const FxFrame> frame[kc::kFxFrames];
    // Kernel source options (how the UI last built s.kernel_*).
    int kernel_size = 16;        // n x n picture of the canvas
    bool kernel_zero_mean = true;
    // kc::FxRack::Config::fast_frames; applied when the host makes the rack.
    bool fast_frames = true;
    // Off in projects from before 0.15, which keep their sound; a new
    // instance starts with both on (fx_new_instance).
    bool stereo = false;    // both channels processed on their own
    bool limiter = false;   // kc::Limiter at the output
    float scene_glide_s = 0.5f;  // how long a scene button takes
};
// Rack blob ("FX01", appended to the state from version 9). Frames are
// written as 16-bit samples unless with_frames is false (text presets).
void serialize_fx(const FxState& f, std::vector<std::uint8_t>& out, bool with_frames = true);
bool deserialize_fx(const std::uint8_t* data, std::size_t size, std::size_t* used, FxState& f);

class CanvasModel {
public:
    CanvasModel();

    Canvas cv;
    Params prm;
    BrushSettings brush;
    MidiMap midi = default_midi_map();
    FxState fx;
    // Set by the UI each frame: sample rate and host tempo for timing.
    float fs = 48000.0f, host_bpm = 0.0f;

    void load_phantom();                         // into the background
    // A random phantom (kc::random_phantom_kspace) into the background.
    void load_random_phantom(unsigned seed);
    void set_background(const std::vector<float>& re, const std::vector<float>& im);
    void clear_paint();
    void clear_background();
    void clear() { clear_paint(); clear_background(); }

    // Undo / redo (both layers). Any new edit (push_undo / push_undo_all) clears redo.
    void push_undo();
    void push_undo_all();  // also saves prm, midi and fx
    bool undo();
    bool redo();
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }

    // A stroke: begin at the press, move on every frame the button is held,
    // end at the release. Each cell receives at most `strength` once per
    // stroke, however long the button is held or how often it is crossed.
    void begin_stroke(float gx, float gy, bool erase);
    void stroke_to(float gx, float gy);
    void end_stroke();
    bool in_stroke() const { return stroking_; }

    // Pencil: one cell (a whole coarse cell in a coarse raster layout) at
    // exactly the paint level. A click on a painted cell removes it;
    // dragging continues whatever the click did.
    void pencil_down(float gx, float gy);
    void pencil_drag(float gx, float gy);
    void pencil_up() { pencil_ = 0; }
    // One cell (block) set to level_db, or cleared: one undo step. Unlike the
    // pencil it never toggles (for MIDI keys).
    void place_cell(float gx, float gy, bool erase, float level_db, bool undo_step = true);
    bool cell_painted(float gx, float gy) const;
    // Image stamp brush: brightness 0..1, w x h, row-major (top row first).
    void set_stamp(const std::vector<float>& img, int w, int h);
    bool has_stamp() const { return stamp_w_ > 0; }
    // Rows the harmonic / chord brush paints for a click at row gy, with
    // their levels in dB (empty outside the spectrogram mapping).
    void pitch_rows(float gy, std::vector<int>& rows, std::vector<float>& level_db) const;

    // The cell rectangle the pencil and echo list use at (gx, gy).
    void cell_rect(int gx, int gy, int* x0, int* y0, int* w, int* h) const;

    // Spectrogram helpers.
    kc::AdditiveParams additive_params() const;
    double grid_step_s() const;  // one grid cell (note_div) at the tempo
    // Column range [x0, x1] of the grid cell containing column x.
    void beat_columns(float x, int* x0, int* x1) const;

    // Echo list: the strongest painted events (paint layer only).
    std::vector<Event> events(int max_events = 500) const;
    // Edits (each is one undo step). Times in seconds, levels in dB.
    void event_set_level(const Event& e, float db);
    void event_move_time(const Event& e, double time_s);
    void event_move_freq(const Event& e, double freq_hz);
    void event_delete(const Event& e);

    // Bumped on every canvas change (the painter refreshes views and
    // posts a rebuild when it moves).
    unsigned revision() const { return revision_; }
    void touch() { ++revision_; }

    // State blob (plugin state). Writes version 9, reads 1 to 9.
    void serialize(std::vector<std::uint8_t>& out) const;
    bool deserialize(const std::uint8_t* data, std::size_t size);

private:
    void stamp(float gx, float gy, float dist, float ux, float uy, bool has_dir);
    void stamp_disc(float gx, float gy, float r, float cov, float level_db);
    void stamp_rows(float gx, const std::vector<int>& rows, const std::vector<float>& level_db);
    void apply_cell(int x, int y, float cov, float target_db);
    void set_paint(int i, float re, float im);    // with the conjugate mirror
    void move_cell_block(const Event& e, int x1, int y1);
    bool coarse_raster() const;

    struct UndoEntry {
        Canvas cv;
        bool all = false;
        Params prm;
        MidiMap midi;
        FxState fx;
    };
    std::vector<UndoEntry> undo_, redo_;
    unsigned revision_ = 1;

    // Stroke state.
    bool stroking_ = false, erase_ = false;
    Canvas base_;               // canvas at the start of the stroke
    std::vector<float> cov_;    // strength already given to each cell
    std::vector<float> phase_;  // phase chosen for cells that start empty
    std::vector<int> touched_;  // cells with cov_ > 0, for a cheap reset
    float last_x_ = 0, last_y_ = 0, dist_ = 0;
    std::mt19937 rng_{1234}, spatter_rng_{1};
    std::vector<float> stamp_img_;
    int stamp_w_ = 0, stamp_h_ = 0;
    int pencil_ = 0;  // 0 idle, 1 placing, -1 removing
};

// Impulse response for the canvas: returns the length written to out.
// ear: 1 = the right one, which hears a shape from a little further round (else the same).
int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& out,
             float host_bpm = 0.0f, int ear = 0);

}  // namespace kcui
