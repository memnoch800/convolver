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
//             With a CellLayout the grid can be read as C x C coarse cells
//             (each the mean of an (nx/C) x (ny/C) block) spaced Delta
//             samples apart: cell n = C row(ky) + kx is an impulse at
//             t = round(n Delta). C = nx and Delta = 1 is the plain raster.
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

// Sonified: clip 5 of the "MRI k-space as sound" page.
//   1. raster the complex k-space in line order (both Re and Im kept)
//   2. compand the magnitude, keep the phase:  s <- e^{j arg s} (|s|/max|s|)^gamma
//   3. upsample by an integer factor with a windowed-sinc interpolator
//   4. move onto a carrier: y[n] = Re{ s[n] e^{j 2 pi f_c n / fs} }
//      = a[n] cos(w n) - b[n] sin(w n)
// gamma = 1, stretch = 1, carrier = 0 gives the raster mapping exactly.
struct SonifyParams {
    LineOrder order = LineOrder::Linear;
    float gamma = 0.35f;
    int stretch = 4;           // 1..8
    float carrier_hz = 5600.0f;
};

struct AdditiveParams {
    float duration_s = 2.0f;   // length of the whole grid in time (x axis)
    float f_min = 55.0f;       // bottom row
    float f_max = 7040.0f;     // top row
    bool snap_semitones = false;
    float threshold = 0.02f;   // rows below this (relative to max) are skipped
};

// How raster cells become events in time.
struct CellLayout {
    int cells_per_row = 0;          // C: 0 (or nx) = every grid cell; else a power of two < nx
    float samples_per_cell = 1.0f;  // Delta >= 1, need not be an integer
};

// Phase-encode order: the line index visited at step m.
void line_order(LineOrder o, int ny, int* order_out);

// Cells per row actually used (C), and the number of cells (C * C, or nx * ny).
int layout_cols(const KGrid& g, const CellLayout& lay);
int layout_count(const KGrid& g, const CellLayout& lay);
// Sample at which raster cell n starts: round(n * Delta).
inline long cell_sample(long n, float samples_per_cell) {
    return (long)((double)n * samples_per_cell + 0.5);
}
// Raster index of the cell containing grid point (kx, ky), and back.
// order_scratch holds C ints (ny for the native layout).
int cell_index(const KGrid& g, LineOrder o, const CellLayout& lay, int kx, int ky, int* order_scratch);
void cell_coords(const KGrid& g, LineOrder o, const CellLayout& lay, int n, int* cx, int* cy,
                 int* order_scratch);
// The complex value of every cell, in raster order: count values each.
int raster_sequence(const KGrid& g, LineOrder o, const CellLayout& lay, float* seq_re,
                    float* seq_im, int* order_scratch);

// Note length in samples: division 4 = quarter note, 8, 16, 32; a triplet
// is 2/3 of that.
float note_samples(float fs, float bpm, int division, bool triplet);

// S = b * S_background + S_paint, element-wise over n cells.
void mix_layers(const float* bg_re, const float* bg_im, const float* p_re, const float* p_im,
                float b, int n, float* out_re, float* out_im);

int raster_ir(const KGrid& g, LineOrder o, const ShapeParams& s, float* out, int max_len,
              int* order_scratch);
// Spaced raster: scratch holds 2 * nx * ny floats, order_scratch ny ints.
// The response is cut at max_len; *full_len (optional) receives the length
// the whole canvas would need.
int raster_ir_spaced(const KGrid& g, LineOrder o, const CellLayout& lay, const ShapeParams& s,
                     float* out, int max_len, float* scratch, int* order_scratch,
                     long* full_len = nullptr);

// scratch must hold 2 * nx * ny floats plus ny ints (see sonified_scratch_floats).
int sonified_scratch_floats(const KGrid& g);
int sonified_ir(const KGrid& g, const SonifyParams& p, const ShapeParams& s, float* out,
                int max_len, float* scratch, int* order_scratch);
// Sonified with a cell layout. Cells sit max(Delta, stretch) samples apart;
// while that is the stretch (and the layout is native) this is exactly
// sonified_ir. Wider spacing turns each cell into a grain: the stretch
// interpolation kernel around the cell, on the carrier.
// scratch: sonified_scratch_floats(g); order_scratch: ny ints.
float sonified_period(const SonifyParams& p, const CellLayout& lay);
int sonified_ir_spaced(const KGrid& g, const SonifyParams& p, const CellLayout& lay,
                       const ShapeParams& s, float* out, int max_len, float* scratch,
                       int* order_scratch, long* full_len = nullptr);

int additive_ir(const KGrid& g, const AdditiveParams& a, const ShapeParams& s, float* out,
                int max_len);
// Frequency of spectrogram row ky (row 0 = top = f_max), snapped if asked;
// and the row whose (unsnapped) frequency is nearest to f.
double additive_row_freq(const AdditiveParams& a, int ny, int ky);
int additive_freq_row(const AdditiveParams& a, int ny, double f);

// Apply pre-delay, decay and normalisation in place. Returns the new length.
int shape_ir(float* h, int len, int max_len, const ShapeParams& s);

// Image view: |IFFT2(grid)| with the k-space centre at (nx/2, ny/2).
class KspaceImage {
public:
    bool init(Arena& a, int nx, int ny);
    // Writes nx*ny magnitudes (row-major), image centred.
    void reconstruct(const KGrid& g, float* mag_out);
    // The other way: a real image (nx*ny, row-major, centred) to its
    // centred k-space, S = fftshift(FFT2(ifftshift(rho))), so k = 0 sits at
    // (nx/2, ny/2). reconstruct() of the result gives |rho| back.
    void forward(const float* image, KGrid& out);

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
// A random phantom in the same style: a head outline with a skull and a few
// to a dozen ellipses inside, some as mirrored pairs. The same seed always
// gives the same k-space.
void random_phantom_kspace(KGrid& g, unsigned seed);

}  // namespace kc
