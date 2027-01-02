// fx_model.h - host-side helpers for the effects rack (core/fx.h): shaper
// curve presets, rack presets, the frame bank (responses for the morph and
// harmonic stages), the Volterra kernel from the canvas picture, swept-sine
// capture of an outside effect, and FxFeeder, which hands the settings and
// frames to a running FxRack.
//
// See docs/EFFECTS.md for what each stage does and the maths behind it.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "canvas_model.h"

namespace kcui {

// ---------------------------------------------------------------- shaper curves
int fx_curve_preset_count();
const char* fx_curve_preset_name(int k);
const char* fx_curve_preset_info(int k);
// Fills kFxCurveN points (y at x = -1 + 2 i / (N - 1)).
void fx_curve_preset(int k, float* curve);

// ---------------------------------------------------------------- rack presets
int fx_rack_preset_count();
const char* fx_rack_preset_name(int k);
const char* fx_rack_preset_info(int k);
// Replaces the chain, feedback loop, modulation and the tables the preset
// needs. Frames, kernel and curves the preset does not touch are kept.
void fx_rack_preset(int k, FxState& f);

// Sets a stage parameter in its own units (dB, Hz, ...).
void fx_set(kc::FxSlot& s, int param, float plain);
float fx_get(const kc::FxSlot& s, int param);
// Appends a stage with its defaults; returns its index or -1 (chain full,
// or no free instance of that type).
int fx_add_stage(kc::FxSettings& s, int type);  // stored scenes follow every change of the board
void fx_remove_stage(kc::FxSettings& s, int index);
// Moves a stage; modulation slots that point at stages follow them.
void fx_move_stage(kc::FxSettings& s, int from, int to);
// Where one modulation cable takes its knob (normalized 0..1, held at the
// knob's ends): from = with the source at its lowest, to = at its highest.
// The knob's own setting is included; other cables on the knob are not.
void fx_mod_range(const kc::FxSettings& s, const kc::FxMod& m, float& from, float& to);
// Sets amount and offset so that the cable sweeps exactly from..to (from > to: inverted).
void fx_mod_set_range(const kc::FxSettings& s, kc::FxMod& m, float from, float to);
// Latency the chain adds (its spectral stages), in samples.
int fx_latency(const kc::FxSettings& s);
// How many more stages of this type the chain can take.
int fx_free_of_type(const kc::FxSettings& s, int type);

// What a new instance has that older projects do not: stereo, spread, limiter.
void fx_new_instance(FxState& f);

// Scene buttons: glides the board from where it is to scene k.
class FxSceneGlide {
public:
    // False when scene k is not in use.
    bool start(const FxState& f, int k);
    // dt_s since the last call. True while it moves the board.
    bool tick(FxState& f, float dt_s);
    bool running() const { return to_ >= 0; }
    void stop() { to_ = -1; }

private:
    kc::FxScene from_;
    int to_ = -1;
    float t_ = 0.0f;
};

// ---------------------------------------------------------------- frames
// Frame from samples (cut to kFxFrameMaxS, trailing silence removed).
std::shared_ptr<const FxFrame> fx_make_frame(const float* h, int n, int fs, const std::string& name);
// The response the canvas (or audio file) gives now.
std::shared_ptr<const FxFrame> fx_frame_from_response(const Canvas& c, const Params& p, float fs,
                                                      float host_bpm);
// Eight frames cut from the canvas, for the morph stage:
//   0 growing  - k-space kept inside a circle that grows frame by frame
//                (dark and blurred to full detail),
//   1 rows     - eight bands of rows (in the raster mappings: eight parts
//                of the response in time; in the spectrogram: pitch bands),
//   2 columns  - eight bands of columns,
//   3 layers   - background level from 0 to 1 (painted layer always in),
//   4 rotate   - the k-space phase turned by 0..315 degrees.
constexpr int kFxStripModes = 5;
const char* fx_strip_mode_name(int mode);
void fx_frames_from_canvas(const Canvas& c, const Params& p, float fs, float host_bpm, int mode, FxState& f);

// ---------------------------------------------------------------- kernel
// The canvas picture (magnitude image) shrunk to n x n becomes the Volterra
// kernel K[i][j] (made symmetric; optionally zero-mean), decomposed into
// its 16 strongest eigen-terms.
void fx_kernel_from_canvas(const Canvas& c, const Params& p, int n, bool zero_mean, FxState& f);
// A few kernels that need no canvas: 0 diagonal (a squarer with memory),
// 1 smooth bump, 2 checker (alternating sum and difference products),
// 3 random symmetric (seeded).
constexpr int kFxKernelShapes = 4;
const char* fx_kernel_shape_name(int k);
void fx_kernel_shape(int k, int n, unsigned seed, FxState& f);
// The n x n matrix currently represented (sum of the eigen-terms), for display.
void fx_kernel_matrix(const kc::FxSettings& s, std::vector<float>& K);

// ---------------------------------------------------------------- capture
// Exponential (synchronized) swept sine after Farina / Novak:
//   x(t) = A sin(2 pi f1 L (exp(t / L) - 1)),  L = round(f1 T / ln(f2 / f1)) / f1.
// Played through an effect and deconvolved, the linear response sits at
// t = 0 and the n-th harmonic's response at t = -L ln n.
struct SweepSpec {
    float f1 = 20.0f, f2 = 20000.0f;
    float seconds = 8.0f;
    float amplitude = 0.5f;   // peak of the sweep
    float lead_s = 0.5f;      // silence before
    float tail_s = 2.5f;      // silence after (room for the effect's decay)
};
// Total samples written at fs (lead + sweep + tail).
int fx_sweep(const SweepSpec& sp, int fs, std::vector<float>& out);
// 32-bit float mono WAV.
bool fx_save_wav(const std::string& path, const float* x, int n, int fs, std::string& error);

struct CaptureResult {
    bool ok = false;
    std::string message;
    int fs = 48000;
    std::vector<float> h[kc::kFxHarmonics];  // Hammerstein branch responses (Chebyshev basis)
    float level_db[kc::kFxHarmonics] = {};   // energy of each, relative to the first
    int offset = 0;                          // samples between the sweep file and the recording
    float drive_db = 0.0f;                   // harmonic stage drive that reproduces the capture
};
// rec: the effect's output for the sweep file made with the same spec, from
// its first sample (an offline bounce lines up exactly). align: find the
// strongest peak and start there (for recordings that do not line up).
// max_s: longest response kept (each harmonic is also limited by the gap
// to the next one).
CaptureResult fx_capture_analyze(const SweepSpec& sp, const float* rec, int n, int fs, bool align,
                                 float max_s = kFxFrameMaxS);
// Puts a capture into frames first..first+3 and sets up (or adds) a
// harmonic stage that uses them.
void fx_capture_apply(const CaptureResult& r, int first_frame, FxState& f, const std::string& name);

// ---------------------------------------------------------------- feeding a rack
// Owned by a host next to its FxRack; call feed() from one thread (the
// rack's writer side), never the audio thread. Publishes the settings when
// they change and loads changed frames into the rack's banks (resampled to
// the rack's rate). Banks are filled a frame at a time while the rack fades,
// so feed() is called again until it returns true.
class FxFeeder {
public:
    // Returns true when everything is loaded.
    // seq: the host's automation that f already holds (kc::FxSettings::auto_seq).
    bool feed(const FxState& f, float bpm, kc::FxRack& rack, float fs, int max_frame, std::uint32_t seq = 0);
    // After the rack was (re)initialised: send everything again.
    void invalidate();

private:
    std::vector<std::uint8_t> last_, scratch_;
    // What each bank entry holds (kept alive, so pointers compare safely).
    std::shared_ptr<const FxFrame> morph_[kc::kFxFrames], harm_[kc::kFxHarmonics];
    bool morph_set_[kc::kFxFrames] = {};
    bool harm_set_[kc::kFxHarmonics] = {};
    float last_bpm_ = -1.0f, fs_ = 0.0f;
    std::uint32_t last_seq_ = 0;
    kc::FxSettings pub_;
    std::vector<float> tmp_;
};

// Resamples h (at fs_in) to fs_out (Catmull-Rom), at most max_n samples.
void fx_resample(const std::vector<float>& h, int fs_in, float fs_out, int max_n, std::vector<float>& out);

}  // namespace kcui
