// kspace_ir.h - turning a k-space grid into an impulse response.
//
// KGrid holds an nx-by-ny complex grid (nx readout samples per line, ny
// phase-encode lines), row-major by line: element (kx, ky) is at
// ky * nx + kx. Both dimensions must be powers of two for the image view.
//
// Mappings (each writes at most max_len samples and returns the length):
//   raster    lines laid end to end in acquisition order, real part:
//             h[n] = Re S[n mod nx, p(floor(n / nx))]
//             A painted point at (kx, ky) is one echo at delay
//             (row(ky) * nx + kx) / fs seconds.
//             With cell spacing D and C cells per row (RasterParams), the
//             grid is read as C x (C * ny / nx) cells, each the mean of a
//             block of (nx / C)^2 samples, and cell n = C * row(cy) + cx is
//             an impulse at t = round(n * D) samples. D = 1, C = nx is the
//             plain raster above.
//   additive  the grid's magnitude read as a spectrogram: x = time frames,
//             y = log-spaced frequency rows (bottom = low). Each row is a
//             phase-continuous sinusoid whose amplitude follows the row.
#pragma once
#include "arena.h"
#include "fft.h"

namespace kc {

struct KGrid {
    int nx = 0, ny = 0;
    float* re = nullptr;
    float* im = nullptr;
    float& r(int kx, int ky) { return re[ky * nx + kx]; }
    float& i(int kx, int ky) { return im[ky * nx + kx]; }
};

enum class LineOrder { Linear, Centric };

struct ShapeParams {
    float fs = 48000.0f;
    float decay_s = 0.0f;      // exponential decay time constant; 0 = none
    float predelay_s = 0.0f;   // leading silence
    bool normalize = true;     // scale to unit energy
};

// Cell spacing and grid for the raster and sonified mappings.
struct RasterParams {
    LineOrder order = LineOrder::Linear;
    double samples_per_cell = 1.0;  // D >= 1; non-integer values are rounded per cell
    int cells_per_row = 0;          // C: a power of two dividing nx; 0 = nx
};

// Sonified: clip 5 of the "MRI k-space as sound" page.
//   1. raster the complex k-space in line order (both Re and Im kept)
//   2. compand the magnitude, keep the phase:  s <- e^{j arg s} (|s|/max|s|)^gamma
//   3. upsample by an integer factor with a windowed-sinc interpolator
//   4. move onto a carrier: y[n] = Re{ s[n] e^{j 2 pi f_c n / fs} }
//      = a[n] cos(w n) - b[n] sin(w n)
// gamma = 1, stretch = 1, carrier = 0 gives the raster mapping exactly.
// With cell spacing D > 1 the companded cells sit at round(n * D) in a
// zero-filled sequence before step 3, so each painted cell is a short
// band-limited burst on the carrier at t = round(n * D) * stretch.
struct SonifyParams {
    LineOrder order = LineOrder::Linear;
    float gamma = 0.35f;
    int stretch = 4;           // 1..8
    float carrier_hz = 5600.0f;
    double samples_per_cell = 1.0;
    int cells_per_row = 0;     // 0 = nx
};

struct AdditiveParams {
    float duration_s = 2.0f;   // length of the whole grid in time (x axis)
    float f_min = 55.0f;       // bottom row
    float f_max = 7040.0f;     // top row
    bool snap_semitones = false;
    float threshold = 0.02f;   // rows below this (relative to max) are skipped
};

// Phase-encode order: the line index visited at step m.
void line_order(LineOrder o, int ny, int* order_out);

int raster_ir(const KGrid& g, LineOrder o, const ShapeParams& s, float* out, int max_len,
              int* order_scratch);
int raster_ir(const KGrid& g, const RasterParams& r, const ShapeParams& s, float* out, int max_len,
              int* order_scratch);

// Cell grid: C cells per row (0 = nx), block edge nx / C, rows ny / (nx / C).
int cell_cols(const KGrid& g, int cells_per_row);
int cell_rows(const KGrid& g, int cells_per_row);
// Mean of the block of grid samples that forms cell (cx, cy).
void cell_value(const KGrid& g, int cells_per_row, int cx, int cy, float* re, float* im);
// Samples the whole cell sequence spans: round((cells - 1) * D) + 1, times
// the sonified stretch. Compare with the length cap to see what is cut.
long long raster_span(int cells, double samples_per_cell, int stretch = 1);

// scratch must hold 2 * nx * ny floats plus ny ints (see sonified_scratch_floats).
int sonified_scratch_floats(const KGrid& g);
int sonified_ir(const KGrid& g, const SonifyParams& p, const ShapeParams& s, float* out,
                int max_len, float* scratch, int* order_scratch);

int additive_ir(const KGrid& g, const AdditiveParams& a, const ShapeParams& s, float* out,
                int max_len);
// Frequency of spectrogram row ky (row 0 at the top = f_max), snapped to
// semitones if a.snap_semitones; and the (fractional) row for a frequency.
double additive_row_freq(const AdditiveParams& a, int ny, int ky);
double additive_freq_row(const AdditiveParams& a, int ny, double f);

// Apply pre-delay, decay and normalisation in place. Returns the new length.
int shape_ir(float* h, int len, int max_len, const ShapeParams& s);

// Image view: |IFFT2(grid)| with the k-space centre at (nx/2, ny/2).
class KspaceImage {
public:
    bool init(Arena& a, int nx, int ny);
    // Writes nx*ny magnitudes (row-major), image centred.
    void reconstruct(const KGrid& g, float* mag_out);
    // The inverse: k-space of a real nx*ny image (row-major, centred),
    // S = F{rho} with k = 0 at (nx/2, ny/2), so reconstruct() gives |rho|.
    void from_image(const float* img, KGrid& g);

private:
    int nx_ = 0, ny_ = 0;
    ComplexFft fx_, fy_;
    float* wr_ = nullptr;  // nx*ny working copy
    float* wi_ = nullptr;
    float* cr_ = nullptr;  // column scratch
    float* ci_ = nullptr;
};

// Shepp-Logan phantom k-space (fully synthetic, no external data).
void shepp_logan_kspace(KGrid& g, Arena& scratch);

}  // namespace kc
