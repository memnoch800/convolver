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
#include <random>
#include <string>
#include <vector>

#include "../../core/kspace_ir.h"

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
    bool operator==(const Params& o) const;
    bool operator!=(const Params& o) const { return !(*this == o); }
};

struct Layer {
    std::vector<float> re, im;
    void zero();
};

struct Canvas {
    Layer bg;     // loaded k-space or phantom
    Layer paint;  // everything the brushes do
    float peak = 1.0f;  // 0 dB reference, fixed when the background is loaded
    void set_peak();     // from the background
};

// Combined grid S = b * background + paint.
void composite(const Canvas& c, const Params& p, std::vector<float>& re, std::vector<float>& im);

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

struct BrushSettings {
    float radius = 6.0f;      // cells
    float strength = 0.35f;   // 0..1, applied at most once per cell per stroke
    float level_db = -20.0f;  // paint level relative to the canvas peak
    bool hard = false;        // hard edge: no Gaussian falloff
    bool conj_sym = false;    // mirror every edit to S(-k) = S*(k)
    bool random_phase = true; // new cells get a random phase
    bool erase_bg = false;    // erasing also removes the background
    bool beat_snap = false;   // spectrogram: strokes fill whole grid cells
    float floor_db = 80.0f;   // display floor; also the level of an empty cell
};

// One painted event for the echo list.
struct Event {
    int x = 0, y = 0;        // grid cell (top-left of a coarse cell)
    int n = 0;               // raster index (raster/sonified)
    double time_s = 0.0;     // from the start of the response (with pre-delay)
    double freq_hz = 0.0;    // spectrogram only
    float level_db = 0.0f;   // relative to the canvas peak
};

class CanvasModel {
public:
    CanvasModel();

    Canvas cv;
    Params prm;
    BrushSettings brush;
    // Set by the UI each frame: sample rate and host tempo for timing.
    float fs = 48000.0f, host_bpm = 0.0f;

    void load_phantom();                         // into the background
    void set_background(const std::vector<float>& re, const std::vector<float>& im);
    void clear_paint();
    void clear_background();
    void clear() { clear_paint(); clear_background(); }

    // Undo / redo (both layers). Any new edit (push_undo) clears redo.
    void push_undo();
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

    // State blob (plugin state). Writes version 2, reads 1 and 2.
    void serialize(std::vector<std::uint8_t>& out) const;
    bool deserialize(const std::uint8_t* data, std::size_t size);

private:
    void stamp(float gx, float gy);
    void stamp_disc(float gx, float gy, float r, float cov, float level_db);
    void apply_cell(int x, int y, float cov, float target_db);
    void set_paint(int i, float re, float im);    // with the conjugate mirror
    void move_cell_block(const Event& e, int x1, int y1);
    bool coarse_raster() const;

    std::vector<Canvas> undo_, redo_;
    unsigned revision_ = 1;

    // Stroke state.
    bool stroking_ = false, erase_ = false;
    Canvas base_;               // canvas at the start of the stroke
    std::vector<float> cov_;    // strength already given to each cell
    std::vector<float> phase_;  // phase chosen for cells that start empty
    std::vector<int> touched_;  // cells with cov_ > 0, for a cheap reset
    float last_x_ = 0, last_y_ = 0;
    std::mt19937 rng_{1234};
    int pencil_ = 0;  // 0 idle, 1 placing, -1 removing
};

// Impulse response for the canvas: returns the length written to out.
int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& out,
             float host_bpm = 0.0f);

}  // namespace kcui
