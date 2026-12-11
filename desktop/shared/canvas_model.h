// canvas_model.h - the k-space canvas, brush strokes, undo/redo and the
// saved-state blob, with no UI or OpenGL code, so tests can drive it.
//
// Painter (painter.h) draws this model with Dear ImGui; the tests in
// tests/test_painter.cpp call it directly.
#pragma once
#include <cstdint>
#include <vector>

namespace kcui {

constexpr int NX = 256, NY = 256;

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
    bool operator!=(const Params& o) const;
};

struct Canvas {
    std::vector<float> re, im;
    float peak = 1.0f;  // 0 dB reference, fixed at load time
    Canvas();
    void set_peak();
};

struct Brush {
    float radius = 6.0f;      // cells
    float strength = 0.35f;   // fraction of the way to level_db, once per stroke
    float level_db = -20.0f;  // target level relative to the canvas peak
    bool hard = false;        // hard edge: no Gaussian falloff
    bool conj_sym = false;    // mirror each cell to its conjugate position
    bool random_phase = true; // new cells get a random phase
    float floor_db = 80.0f;   // levels below -floor_db count as empty
};

class CanvasModel {
public:
    CanvasModel();

    Canvas cv;
    Params prm;
    Brush brush;

    // A stroke applies at most the brush strength to each cell once,
    // however long the mouse is held and whatever the frame rate: every cell
    // is recomputed from its value at stroke start with the largest weight
    // any stamp of this stroke has given it.
    void stroke_begin(float gx, float gy, bool erase);
    void stroke_to(float gx, float gy);
    void stroke_end();
    bool in_stroke() const { return stroke_; }

    void push_undo();  // snapshot before an edit; clears the redo stack
    bool undo();
    bool redo();
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }
    void clear_history();

    void clear();
    void load_phantom();

    // Incremented on every canvas change (the painter watches it).
    std::uint64_t version() const { return version_; }
    void touch() { ++version_; }

    void serialize(std::vector<std::uint8_t>& out) const;
    bool deserialize(const std::uint8_t* data, std::size_t size);

private:
    void stamp(float gx, float gy);
    void apply_cell(int x, int y, float w, float level_db);
    float stroke_phase(int i) const;

    std::vector<Canvas> undo_, redo_;
    bool stroke_ = false, erase_ = false;
    float last_gx_ = 0, last_gy_ = 0;
    std::uint32_t stroke_seed_ = 0;
    std::vector<float> stroke_w_;  // largest weight applied this stroke, per cell
    Canvas base_;                  // the canvas at stroke start
    std::uint64_t version_ = 1;
};

}  // namespace kcui
