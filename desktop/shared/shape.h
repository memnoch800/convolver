// shape.h - geometry as sound: a shape becomes an impulse response in two ways.
//
//   Ring  the shape is struck and rings: its Laplace eigenvalues lambda_m are
//         its notes, f_m ~ lambda_m^(1/2) (a drum skin) up to lambda_m (a stiff
//         plate), each as loud as the eigenfunction is at the strike point
//         times at the listening point.
//   Room  a clap inside the shape: one echo per straight path (geodesic) from
//         the strike point to the listening point.
//
// Turning a shape does not change its notes, only where the listener is, so
// the loudness of every note moves. Everything here runs on the response
// worker's thread (it allocates); the audio thread only sees the response.
//
// What is exact and what is not: sphere, torus, Moebius strip, Klein bottle and
// hypercube use closed formulas in any (also broken) number of dimensions.
// Meshes, the fractal drum and the hyperbolic drum use piecewise linear finite
// elements. The rooms of meshes and point sets scatter sound between their
// points instead of tracing rays. Late echoes, too many to list, are random
// with the right loudness.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../../core/fx.h"

namespace kcui {

// Numbers are saved in projects: add new shapes at the end.
enum ShapeKind {
    kShSphere = 0, kShTorus, kShMoebius, kShKlein, kShCube, kSh24Cell, kSh600Cell, kShHyperbolic,
    kShMesh, kShFilm, kShAttractor, kShFractal, kShQuasi, kShKnot, kShZeta, kShapeKinds
};
const char* shape_name(int kind);
const char* shape_help(int kind);

// Knobs, kept as normalized values in kc::FxSettings::shape so that hosts can
// automate them. Saved by number: add at the end (and raise kc::kShapeKnobs).
enum ShapeKnob {
    kSkSize = 0, kSkDim, kSkTurn, kSkTwist, kSkSpeed, kSkMotion, kSkRoom, kSkMorph, kSkTime, kSkMaterial,
    kSkStiff, kSkStrikeX, kSkStrikeY, kSkListenX, kSkListenY, kSkHarmony, kSkBloom, kSkHit
};
const kc::FxParamInfo& shape_knob(int k);
// Does this knob do anything for this shape?
bool shape_uses(int kind, int knob);

// A triangle mesh (an STL file), simplified to at most kMeshMaxVerts points,
// centred and scaled to radius 1.
constexpr int kMeshMaxVerts = 1500;
struct ShapeMesh {
    std::string name;
    std::vector<float> p;          // 3 per point
    std::vector<std::uint16_t> t;  // 3 per triangle
};
// Binary or text STL.
bool load_stl(const std::string& path, ShapeMesh& out, std::string& error);

// Pictures in a row (GIF; MP4 and MOV through Windows or macOS), squeezed into a square.
constexpr int kFilmW = 64, kFilmH = 64, kFilmMax = 64;
struct ShapeFilm {
    std::string name;
    int frames = 0;
    std::vector<std::uint8_t> px;  // frames x kFilmH x kFilmW, brightness, top row first
};
// Collects any number of frames and keeps kFilmMax evenly spread ones.
class FilmMaker {
public:
    // Brightness 0..255 of one frame, w x h, `step` bytes from pixel to pixel
    // and `stride` from row to row; rgb: the offsets of the three colours.
    void add(const std::uint8_t* px, int w, int h, int step, std::ptrdiff_t stride, const int rgb[3]);
    bool finish(ShapeFilm& out);
private:
    int every_ = 1, seen_ = 0;
    std::vector<std::uint8_t> px_;
};
bool decode_gif(const std::vector<unsigned char>& file, FilmMaker& out);  // image_io.cpp
bool load_film(const std::string& path, ShapeFilm& out, std::string& error);
bool is_film_file(const std::string& path);  // .gif .mp4 .mov .m4v

// Which notes Harmony lets ring. Saved by number: add at the end.
enum ShapeScale { kScFollow = 0, kScMajor, kScMinor, kScMajorPenta, kScMinorPenta, kScFifths, kScDorian, kScWhole, kScChromatic, kShapeScales };
const char* shape_scale_name(int s);

// Choices that are not knobs (part of Params).
struct ShapeChoice {
    int a = kShCube, b = kShKlein;  // Morph goes from a to b
    bool sync = false;      // one turn every `beats` instead of Speed
    float beats = 4.0f;
    bool keys = false;      // the last played key sets the size
    int scale = kScFollow;  // Harmony: what you play, or a scale on `key` (0 = C)
    int key = 9;
    int src[kc::kShapeKnobs] = {};    // kc::FxModSource moving each knob
    float amt[kc::kShapeKnobs] = {};  // -1..1 of its range
    bool operator==(const ShapeChoice& o) const;
};

// One moment: every knob in plain units, cables and motion added.
struct ShapeNow {
    float v[kc::kShapeKnobs];
    float pc[12];  // how much each of the twelve notes may ring, C first
    ShapeNow();  // the defaults
};
// Position in the turn (in turns) after the Motion knob: 0 smooth, then steps
// (16 per turn), then jumps to places that depend only on the step's number.
double shape_motion(double turns, float motion);
// Knobs (normalized) + cables (mod: one value per kc::FxModSource, may be null) + motion
// + the last key (-1 none) + the twelve notes heard (ChordEar; null: nothing yet) -> the moment to build. turns: time as turns of the shape.
ShapeNow shape_now(const ShapeChoice& c, const float* knobs, const float* mod, double turns, int note,
                   const float* heard = nullptr);

// Ready-made settings to start from.
struct ShapeStart {
    const char *name, *help;
    int a, b;
    float beats;          // > 0: one turn every so many beats
    float v[kSkStrikeX];  // Size .. Stiffness, plain units
    float harmony, bloom;
    int scale;  // ShapeScale; the key stays as it is
};
const std::vector<ShapeStart>& shape_starts();
void apply_shape_start(const ShapeStart& s, ShapeChoice& c, float* knobs);

// One note: frequency relative to the lowest one, loudness (signed).
struct ShapeTone { float ratio, amp; };
// One echo: time in units of half the lowest note's period, loudness.
struct ShapeEcho { float t, amp; };
void shape_tones(int kind, const ShapeNow& s, const ShapeMesh* mesh, const ShapeFilm* film, std::vector<ShapeTone>& out);
// Echoes up to time t_max (in units); late ones at most about `rate` per unit.
void shape_echoes(int kind, const ShapeNow& s, const ShapeMesh* mesh, const ShapeFilm* film, float t_max, float rate,
                  std::vector<ShapeEcho>& out);

// The response at sample rate fs, at most max_len samples, unit energy or less. ear: 0 left,
// 1 right, which hears the shape from a few degrees further round.
void shape_response(const ShapeChoice& c, const ShapeNow& s, const ShapeMesh* mesh, const ShapeFilm* film, float fs,
                    int max_len, std::vector<float>& h, int ear = 0);

// Lines to draw, in 3 to 8 dimensions, each about 1 in size.
struct ShapeWire {
    int dims = 3;
    std::vector<float> p;    // dims per point
    std::vector<int> line;   // 2 per line
};
void shape_wire(int kind, float dim, const ShapeMesh* mesh, ShapeWire& out);
// Turns points the way the sound does and projects them: x, y, depth (-1..1).
void shape_project(const ShapeWire& w, float turn_deg, float twist_deg, std::vector<float>& xyz);

// ------------------------------------------------------------------ inside (tests use them)
// Standing waves known at points: notes and eigenfunctions.
struct ShapeModes {
    int n = 0, m = 0, dims = 3;    // points, modes
    std::vector<float> pos;        // n x dims
    std::vector<float> lambda;     // m eigenvalues, ascending, without 0
    std::vector<float> phi;        // m x n, mass-normalized
};
// Lowest `want` eigenpairs of K x = lambda M x; K as rows of (column, value).
struct SparseRow { std::vector<int> j; std::vector<double> v; };
void lowest_modes(const std::vector<SparseRow>& K, const std::vector<double>& M, int want, std::vector<double>& lambda,
                  std::vector<std::vector<double>>& x);
// All eigenpairs of a symmetric n x n matrix (destroyed; eigenvalues ascending,
// vectors as rows of v).
void symmetric_eigen(std::vector<double>& a, int n, std::vector<double>& w, std::vector<double>& v);
void mesh_modes(const ShapeMesh& m, int want, ShapeModes& out);
const ShapeModes& hyperbolic_modes();
const ShapeModes& fractal_modes();
const ShapeModes& polytope_modes(int kind);
void polytope_points(int kind, std::vector<float>& p4, std::vector<int>& edges);
const std::vector<double>& zeta_zeros();  // imaginary parts, ascending, up to 450

}  // namespace kcui
