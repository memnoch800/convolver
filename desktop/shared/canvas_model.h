// canvas_model.h - the k-space canvas, brush strokes, undo/redo, the echo
// list and the saved-state blob, with no UI or OpenGL code, so tests can
// drive it.
//
// Painter (painter.h) draws this model with Dear ImGui; the tests in
// tests/test_painter.cpp call it directly.
#pragma once
#include <cstdint>
#include <vector>

#include "../../core/kspace_ir.h"

namespace kcui {

constexpr int NX = 256, NY = 256;
// Longest impulse response the convolvers accept (10.9 s at 48 kHz).
constexpr int kMaxIr = 1 << 19;

constexpr int kNumCellNotes = 8;
extern const char* const kCellNoteNames[kNumCellNotes];  // "1/4" .. "1/32 T"
extern const double kCellNoteBeats[kNumCellNotes];        // length in quarter notes
constexpr int kNumCellGrids = 5;
extern const int kCellGrids[kNumCellGrids];               // 16, 32, 64, 128, 256

// Mapping parameters: everything that changes the impulse response.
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
    // v2: cell spacing and grid (raster and sonified)
    float cell_samples = 1.0f;  // spacing in samples when not synced to tempo
    bool cell_sync = false;     // spacing = one note at the tempo
    int cell_note = 2;          // index into kCellNoteNames
    float bpm = 120.0f;         // used when the host gives no tempo
    int cell_grid = 4;          // index into kCellGrids
    // v2: layers
    float bg_level = 1.0f;      // background level b in S = b S_bg + S_paint
    bool painted_only = false;  // b = 0
    bool operator!=(const Params& o) const;
    bool operator==(const Params& o) const { return !(*this != o); }

    int cells_per_row() const { return kCellGrids[cell_grid]; }
    float background_gain() const { return painted_only ? 0.0f : bg_level; }
    bool centric() const { return mapping == 1 || (mapping == 3 && son_centric); }
    // Spacing D in samples, at least 1.
    double spacing(float fs, float bpm_now) const;
    kc::AdditiveParams additive() const;
};

// Background (loaded k-space or phantom) and paint layer.
struct Canvas {
    std::vector<float> bg_re, bg_im;  // background
    std::vector<float> pt_re, pt_im;  // paint layer
    float peak = 1.0f;                // 0 dB reference, fixed at load time
    Canvas();
    void set_peak();
    // S = b * background + paint
    void composite(float b, std::vector<float>& re, std::vector<float>& im) const;
    bool operator==(const Canvas& o) const;
};

enum Tool : int {
    kToolRound = 0,  // soft or hard round brush
    kToolPencil,     // one cell, exact level; click again to remove
    kToolCount
};

struct Brush {
    int tool = kToolRound;
    float radius = 6.0f;      // cells
    float strength = 0.35f;   // fraction of the way to level_db, once per stroke
    float level_db = -20.0f;  // target level relative to the canvas peak
    bool hard = false;        // hard edge: no Gaussian falloff
    bool conj_sym = false;    // mirror each cell to its conjugate position
    bool random_phase = true; // new cells get a random phase
    bool erase_bg = false;    // erasing also removes the background
    bool snap_beats = false;  // spectrogram: snap strokes to beat columns
    float floor_db = 80.0f;   // levels below -floor_db count as empty
};

// One painted event in the echo list. Raster and sonified mappings list
// cells of the cell grid; the spectrogram lists canvas cells.
struct Event {
    int cx = 0, cy = 0;    // cell
    int grid = NX;         // cells per row of the grid cx, cy refer to
    double time_s = 0.0;   // includes pre-delay
    double beats = 0.0;
    double freq = 0.0;     // spectrogram only
    float level_db = 0.0f;
};

class CanvasModel {
public:
    CanvasModel();

    Canvas cv;
    Params prm;
    Brush brush;
    float host_bpm = 0.0f;  // tempo from the plugin host, 0 = none
    float bpm() const { return host_bpm > 0.0f ? host_bpm : prm.bpm; }

    // A stroke applies at most the brush strength to each cell once,
    // however long the mouse is held and whatever the frame rate: every cell
    // is recomputed from its value at stroke start with the largest weight
    // any stamp of this stroke has given it. Strokes paint into the paint
    // layer; erasing reaches the background only with brush.erase_bg.
    void stroke_begin(float gx, float gy, bool erase);
    void stroke_to(float gx, float gy);
    void stroke_end();
    bool in_stroke() const { return stroke_; }
    // Pencil: one cell of the cell grid at the exact paint level, phase 0;
    // a click on a painted cell removes it.
    void pencil_click(float gx, float gy);

    void push_undo();  // snapshot before an edit; clears the redo stack
    bool undo();
    bool redo();
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }
    void clear_history();

    void clear_paint();
    void clear_all();
    void load_phantom();                 // into the background
    void set_background(const std::vector<float>& re, const std::vector<float>& im);

    // Echo list: painted events, the `max` strongest, sorted by time.
    std::vector<Event> events(float fs, int max = 500) const;
    void event_set_time(const Event& e, double time_s, float fs);
    void event_set_freq(const Event& e, double hz);
    void event_set_level(const Event& e, float db);
    void event_delete(const Event& e);

    // Where a cell of the current cell grid sounds (raster and sonified).
    double cell_time_s(int cx, int cy, float fs) const;
    int cell_size() const { return NX / prm.cells_per_row(); }
    // Beat columns of the spectrogram, in canvas x.
    float beat_x(double beat) const;
    float snap_x(float gx) const;

    // Incremented on every canvas change (the painter watches it).
    std::uint64_t version() const { return version_; }
    void touch() { ++version_; }

    // State blob: version 2 (both layers, all Params); version 1 loads
    // into the background with an empty paint layer.
    void serialize(std::vector<std::uint8_t>& out) const;
    bool deserialize(const std::uint8_t* data, std::size_t size);

private:
    void stamp(float gx, float gy);
    void apply_cell(int x, int y, float w, float level_db);
    float stroke_phase(int i) const;
    void set_block(int grid, int cx, int cy, float re, float im);
    void block_mean(int grid, int cx, int cy, float* re, float* im) const;
    void row_order(std::vector<int>& order) const;

    std::vector<Canvas> undo_, redo_;
    bool stroke_ = false, erase_ = false;
    float last_gx_ = 0, last_gy_ = 0;
    std::uint32_t stroke_seed_ = 0;
    std::vector<float> stroke_w_;  // largest weight applied this stroke, per cell
    Canvas base_;                  // the canvas at stroke start
    std::uint64_t version_ = 1;
};

}  // namespace kcui
