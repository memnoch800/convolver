// canvas_model.h - the painter's data and editing logic, without any GUI.
//
// CanvasModel owns the k-space canvas, the mapping parameters, the brush
// settings, undo/redo and stroke handling, and the state blob. The ImGui
// painter (painter.h) drives it from mouse events; tests drive it directly.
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
    bool operator==(const Params& o) const;
    bool operator!=(const Params& o) const { return !(*this == o); }
};

struct Canvas {
    std::vector<float> re, im;
    float peak = 1.0f;  // 0 dB reference, fixed at load time
    void set_peak();
};

struct BrushSettings {
    float radius = 6.0f;      // cells
    float strength = 0.35f;   // 0..1, applied at most once per cell per stroke
    float level_db = -20.0f;  // paint level relative to the canvas peak
    bool hard = false;        // hard edge: no Gaussian falloff
    bool conj_sym = false;    // mirror every edit to S(-k) = S*(k)
    bool random_phase = true; // new cells get a random phase
    float floor_db = 80.0f;   // display floor; also the level of an empty cell
};

class CanvasModel {
public:
    CanvasModel();

    Canvas cv;
    Params prm;
    BrushSettings brush;

    void load_phantom();
    void clear();

    // Undo / redo. Any new edit (push_undo) clears the redo stack.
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

    // Bumped on every canvas change (the painter refreshes views and
    // posts a rebuild when it moves).
    unsigned revision() const { return revision_; }
    void touch() { ++revision_; }

    // State blob (plugin state). Version 1.
    void serialize(std::vector<std::uint8_t>& out) const;
    bool deserialize(const std::uint8_t* data, std::size_t size);

private:
    void stamp(float gx, float gy);
    void apply_cell(int x, int y, float cov, float target_db);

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
};

// Impulse response for the canvas: returns the length written to out.
int build_ir(const Canvas& c, const Params& p, float fs, std::vector<float>& out);

}  // namespace kcui
