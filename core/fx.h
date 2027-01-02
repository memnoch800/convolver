// fx.h - the effects rack: a chain of processing stages around the main
// convolution, with modulation and a feedback loop.
//
// Every stage is one of the module types below; the chain order is free and
// any stage can be bypassed or mixed with its own input. The main
// convolution (the canvas, file or live response the host runs) is the
// "Response" stage, so the rack can put distortion before or after it,
// a filter in front of it, a modulated delay behind it, and so on.
//
//   Response   the host's convolver (canvas / file / live response)
//   Shaper     drawn transfer curve with anti-aliasing (ADAA)
//   Motion     modulated delay voices: chorus, flanger, vibrato, Doppler
//   Filter     resonant state-variable filter (low / band / high / notch / peak)
//   Spectral   STFT painter: time-frequency gain map, freeze, smear,
//              phase scramble, pitch shift, cross-synthesis with the sidechain
//   Morph      up to 8 responses ("frames"); a position blends between them,
//              so the response changes over time (linear time-varying)
//   Harmonic   Chebyshev Hammerstein model: order n of the input convolved
//              with its own response (captured with a swept sine)
//   Kernel     2nd-order Volterra kernel (a picture as K(i, j)), run as a few
//              squared FIR filters (its eigenvectors)
//   Echo       a delay line with repeats: time or note value, damping, low cut
//   Talkbox    drive into mouth-shaped resonances; the sidechain (a voice) can
//              shape the sound instead, without delay
//
// Modulation: 2 LFOs, 2 envelope followers, a step sequencer and 4 macros (set
// by the host, e.g. from MIDI) drive any stage parameter through 8 matrix slots.
// Feedback: the chain's output, delayed, damped and saturated, is added to
// its input.
//
// Rules as in the rest of core/: memory only in init(), no locks, threads,
// exceptions or OS calls. Settings travel from the UI to the audio thread
// through a lock-free mailbox (three copies, newest wins).
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "arena.h"
#include "fft.h"
#include "fx_talkbox.h"
#include "zl_convolver.h"

namespace kc {

enum FxType {
    kFxNone = 0,
    kFxResponse,
    kFxShaper,
    kFxMotion,
    kFxFilter,
    kFxSpectral,
    kFxMorph,
    kFxHarmonic,
    kFxKernel,
    kFxEcho,
    kFxTalkbox,  // numbers are saved in projects: add new types here
    kFxTypes,
    kFxFeedback = 100  // the feedback loop's own parameter set (not a chain stage)
};

constexpr int kFxSlots = 8;     // stages in the chain
constexpr int kFxParams = 10;   // parameters per stage (normalized 0..1)
constexpr int kFxLfos = 2, kFxEnvs = 2, kFxMacros = 4, kFxModSlots = 8;
constexpr int kFxCurveN = 257;  // shaper curve: x = -1 .. 1
constexpr int kFxMapT = 32, kFxMapF = 48;  // spectral map: time columns x log-frequency bands
constexpr int kFxKernelN = 64, kFxKernelRank = 16;
constexpr int kFxFrames = 8;    // morph / harmonic response bank
constexpr int kFxHarmonics = 4;
// How many stages of each type a chain may hold (pools in the rack).
constexpr int kFxMaxOfType[kFxTypes] = {kFxSlots, 1, 3, 2, 3, 2, 1, 1, 1, 2, 2};
constexpr int kFxSteps = 16;    // step sequencer
constexpr int kFxSub = 32;      // sub-block: modulation rate and minimum feedback delay

struct FxParamInfo {
    const char* name;
    float lo, hi, def;  // plain units
    int scale;          // 0 linear, 1 logarithmic, 2 integer, 3 switch, 4 choice
    const char* unit;
    const char* choices;  // scale 4: '|' separated
};
// Parameter table of a type (kFxFeedback included); count via fx_param_count.
const FxParamInfo* fx_params(int type);
int fx_param_count(int type);
const char* fx_type_name(int type);
float fx_to_plain(const FxParamInfo& p, float norm);
float fx_to_norm(const FxParamInfo& p, float plain);

struct FxSlot {
    int type = kFxNone;
    bool on = true;
    float mix = 1.0f;  // 0 = only this stage's input, 1 = only its output
    float p[kFxParams] = {};
};

enum FxLfoShape { kLfoSine = 0, kLfoTriangle, kLfoSawUp, kLfoSawDown, kLfoSquare, kLfoHold, kLfoDrift, kLfoShapes };
struct FxLfo {
    int shape = kLfoSine;
    float rate_hz = 0.5f;
    bool sync = false;      // rate from the tempo: one cycle every `beats`
    float beats = 4.0f;
    float offset = 0.0f;    // -1..1, added to the wave: +1 swings 0..2, -1 swings -2..0
    bool retrig = false;    // every played note starts the wave again
};
// A pattern of levels, one after the other in time with the song.
struct FxSteps {
    int n = 8;             // steps in use, 1..kFxSteps
    float beats = 0.25f;   // length of one step
    float glide = 0.0f;    // 0 = jumps, 1 = slides during the whole step
    float v[kFxSteps] = {};  // -1..1
};
enum FxEnvSource { kEnvInput = 0, kEnvSidechain, kEnvOutput };
struct FxEnv {
    int source = kEnvInput;
    float attack_ms = 5.0f, release_ms = 150.0f;
    float gain_db = 0.0f;  // sensitivity: the envelope reaches 1 at -gain_db dBFS
};
enum FxModSource {
    kModNone = 0,
    kModLfo1,
    kModLfo2,
    kModEnv1,
    kModEnv2,
    kModMacro1,
    kModMacro2,
    kModMacro3,
    kModMacro4,
    kModSteps,  // numbers are saved in projects: add new sources here
    kModSources
};
struct FxMod {
    int src = kModNone;
    int slot = 0;   // 0..kFxSlots-1, or kFxSlots for the feedback loop
    int param = 0;  // -1 = the stage's mix
    float amount = 0.0f;  // -1..1 of the parameter's range
    float offset = 0.0f;  // -1..1, a constant shift: adds amount * source + offset
    float smooth_ms = 0.0f;  // slows the cable's movement down (0 = as it is)
    bool active() const { return src > kModNone && src < kModSources && (amount != 0.0f || offset != 0.0f); }
};

constexpr int kShapeKnobs = 18;  // knobs of a shape (desktop/shared/shape.h)
constexpr int kFxScenes = 4;
// What a scene remembers. Index kFxSlots of `slot` is the feedback loop.
// Curves, painted maps, responses and the order of the pedals are not part of it.
struct FxScene {
    bool used = false;
    int n = 0;                            // stages when it was stored
    FxSlot slot[kFxSlots + 1];
    FxLfo lfo[kFxLfos];
    FxEnv env[kFxEnvs];
    FxSteps steps;
    float macro[kFxMacros] = {};
    FxMod mod[kFxModSlots];
};

struct FxSettings {
    int n = 1;  // stages in use
    FxSlot slot[kFxSlots];
    FxSlot feedback;  // type kFxFeedback; on = loop active
    FxLfo lfo[kFxLfos];
    FxEnv env[kFxEnvs];
    float macro[kFxMacros] = {};
    FxSteps steps;
    FxMod mod[kFxModSlots];
    // Tables of the k-th stage of a type in the chain.
    float curve[3][kFxCurveN];             // shaper k: y at x = -1 + 2 i / (N-1)
    float map[2][kFxMapT * kFxMapF];       // spectral k: gain in dB, [t * kFxMapF + band]
    // Kernel: K ~ sum_r lambda_r v_r v_r^T (computed by the host).
    int kernel_n = 0, kernel_rank = 0;
    float kernel_lambda[kFxKernelRank] = {};
    float kernel_v[kFxKernelRank][kFxKernelN] = {};
    float bpm = 120.0f;
    float width = 0.0f;  // 0..1: how far stereo processing spreads the two sides
    FxScene scene[kFxScenes];
    float scene_pos = 0.0f;  // the scene knob (see fx_scenes.h)
    // Knobs of the shape whose sound is the main response, normalized. The rack does
    // not use them: they are here because hosts automate everything in this struct.
    float shape[kShapeKnobs];
    // Something outside the rack watches mod_value(): keep the sources running. Not saved.
    bool watched = false;
    float strike = 0.0f;  // FxStriker in front of the main response, 0..1 (not saved: worked out from the shape)
    bool listen = false;  // fill FxRack::tap with the input (not saved)
    // The writer has seen the host's automation up to this number (FxRack::automate).
    std::uint32_t auto_seq = 0;
    FxSettings();
    // Defaults for a stage of this type (parameters, mix).
    static void defaults(FxSlot& s, int type);
};

// Knobs a host can automate, as one list of normalized values (0..1). The
// numbers are saved in the host's projects: only ever add at the end.
enum {
    kAutoMacro = 0,       // .. + kFxMacros
    kAutoScene = 4,       // scene_pos; setting it blends the scenes
    kAutoWidth = 5,
    kAutoFbOn = 6,
    kAutoFb = 7,          // .. + 5: the feedback loop's knobs
    kAutoPedal = 12,      // per pedal: on, mix, then its kFxParams knobs
    kAutoPerPedal = 2 + kFxParams,
    kAutoShape = kAutoPedal + kFxSlots * kAutoPerPedal,
    kAutoCount = kAutoShape + kShapeKnobs
};
float fx_auto_get(const FxSettings& s, int id);
void fx_auto_set(FxSettings& s, int id, float v);

// One writer, one reader; the reader always gets the newest complete copy
// (a triple buffer: the writer fills its own copy and swaps it with the
// middle one; the reader swaps the middle one in when it is newer).
class FxMailbox {
public:
    // Writer: copies s and publishes it.
    void publish(const FxSettings& s);
    // Reader: the newest copy, or nullptr if nothing new since the last call.
    // The copy stays valid until the next fetch() that returns non-null.
    FxSettings* fetch();  // (the reader may change its copy)
    // Which stages the newest published copy has, in which order: a change here
    // needs a short dip, everything else glides.
    std::uint32_t structure() const { return structure_.load(std::memory_order_acquire); }
    static std::uint32_t structure_of(const FxSettings& s);

private:
    static constexpr int kDirty = 4;
    FxSettings buf_[3];
    int w_ = 0, r_ = 2;
    std::atomic<std::uint32_t> structure_{0};
    std::atomic<int> mid_{1};
};

// ------------------------------------------------------------------ stages
class FxShaper {
public:
    void reset();
    // u = drive * x + bias through the curve (first-order ADAA), DC removed.
    void process(const float* curve, float drive, float bias, float out_gain, float* x, int n, float fs);

private:
    float prev_u_ = 0.0f, dc_x_ = 0.0f, dc_y_ = 0.0f;
    float integ_[kFxCurveN] = {};
    float curve_copy_[kFxCurveN] = {};
    bool have_ = false;
};

class FxMotion {
public:
    bool init(Arena& a, int max_samples);
    void reset();
    // turn: added to the sweep's phase, in rounds (the right side of a stereo pair).
    void process(float rate_hz, float depth_ms, float delay_ms, int voices, float fb, float spread, float* x,
                 int n, float fs, float turn = 0.0f);

private:
    float* buf_ = nullptr;
    int size_ = 0, w_ = 0;
    double phase_ = 0.0;
    float cur_delay_ = -1.0f, cur_depth_ = 0.0f, fb_state_ = 0.0f;
};

// Echo: the input plus its repeats, y = x + level * w, w = x and tone(repeats * w)
// one delay time ago. The repeats stay below self-oscillation.
class FxEcho {
public:
    static std::size_t bytes_needed(int max_samples);
    bool init(Arena& a, int max_samples);
    void reset();
    // time_s glides to a new value within about 60 ms (like a tape or
    // bucket-brigade delay: no clicks). tone_hz: low-pass, low_hz: high-pass in the loop.
    void process(float time_s, float repeats, float level, float tone_hz, float low_hz, float* x, int n, float fs);

private:
    float* buf_ = nullptr;
    int size_ = 0, w_ = 0, max_ = 0;
    double cur_ = -1.0;  // delay in samples now, < 0 after a reset
    float lp_ = 0.0f, hp_x_ = 0.0f, hp_y_ = 0.0f;
    float rep_ = 0.0f, lev_ = 0.0f;
};

// Stereo spread of one side: y = (x + w d) / sqrt(1 + w^2), with d a short
// diffuse echo of x. The two sides use opposite w, so their sum has no echo in
// it (mono stays clean). w = 0: y = x exactly.
class FxWiden {
public:
    static std::size_t bytes_needed(float fs);
    bool init(Arena& a, float fs);
    void reset();
    void process(float w, float* x, int n);

private:
    static constexpr int kStages = 4;  // a delay, then three all-passes
    float* buf_[kStages] = {};
    int len_[kStages] = {}, at_[kStages] = {};
    float w_ = 0.0f, rate_ = 0.0f, in_ = 0.0f;  // in_: the echo's input eases in
    int warm_ = 0, warm_len_ = 0;  // samples until the echo is complete and may be heard
    bool dirty_ = false;
};

class FxFilter {
public:
    void reset() { ic1_ = ic2_ = 0.0f; g_prev_ = -1.0f; }
    void process(int mode, float cutoff_hz, float reso, float gain_db, float* x, int n, float fs);

private:
    float ic1_ = 0.0f, ic2_ = 0.0f, g_prev_ = -1.0f, k_prev_ = 1.0f;
};

class FxSpectral {
public:
    static constexpr int kMaxN = 2048;
    static std::size_t bytes_needed();
    bool init(Arena& a);
    void reset(int n);
    // Output = input delayed by one frame (N samples) when nothing changes.
    int latency() const { return N_; }
    int size() const { return N_; }
    struct Ctl {
        const float* map = nullptr;  // kFxMapT x kFxMapF dB
        float position = 0.0f;       // 0..1 in the map
        float depth = 1.0f;
        float freeze = 0.0f, smear = 0.0f, scramble = 0.0f, cross = 0.0f;
        float shift_semi = 0.0f;
        float fs = 48000.0f;
    };
    void process(const Ctl& c, float* x, const float* side, int n);

private:
    void frame(const Ctl& c, bool have_side);
    RealFft fft_[4];  // 256, 512, 1024, 2048
    RealFft* f_ = nullptr;
    int N_ = 1024, hop_ = 256, rover_ = 0;
    float *in_ = nullptr, *side_in_ = nullptr, *out_ = nullptr, *acc_ = nullptr, *win_ = nullptr, *tmp_ = nullptr;
    float *re_ = nullptr, *im_ = nullptr, *sre_ = nullptr, *sim_ = nullptr;
    float *mag_ = nullptr, *frq_ = nullptr, *last_ph_ = nullptr, *sum_ph_ = nullptr, *smag_ = nullptr;
    float *frozen_ = nullptr, *ffrq_ = nullptr, *smooth_ = nullptr, *omag_ = nullptr, *ofrq_ = nullptr;
    float *env_a_ = nullptr, *env_b_ = nullptr;
    bool frozen_valid_ = false;
    std::uint32_t rng_ = 22222;
};

class FxKernel {
public:
    bool init(Arena& a);
    void reset();
    void process(const FxSettings& s, float drive, int spacing, int rank, float out_gain, float* x, int n, float fs);

private:
    static constexpr int kHist = 8192;  // >= kFxKernelN * max spacing
    float* hist_ = nullptr;  // every sample twice, kHist apart: any window is contiguous
    int w_ = 0;
    float dc_x_ = 0.0f, dc_y_ = 0.0f;
};

// A bank of convolvers whose responses are loaded from the host's frames.
class FxConvBank {
public:
    // same_input: every response gets the same signal, so response 0
    // transforms it for all. Then process() all of them every block,
    // loaded or not, in order.
    // fast: see FxRack::Config::fast_frames.
    static std::size_t bytes_needed(int count, int block, int max_len, bool same_input = false, bool fast = false);
    bool init(Arena& a, int count, int block, int max_len, int fade_blocks, bool same_input = false, bool fast = false);
    // Writer side: load response k (n == 0: empty). False while busy (retry).
    bool try_load(int k, const float* h, int n);
    int length(int k) const { return len_[k].load(std::memory_order_acquire); }
    int count() const { return count_; }
    ZlConvolver& conv(int k) { return cv_[k]; }
    void reset_state();

private:
    ZlConvolver cv_[kFxFrames];
    std::atomic<int> len_[kFxFrames];
    int count_ = 0;
    float zero_[1] = {0.0f};
};

// Plays the main response like an instrument. A convolution only ever returns what is in
// the input; here every attack in it also makes a hit with all frequencies, as loud as the
// note and harder (shorter, brighter) the louder it is, so that the whole response rings.
class FxStriker {
public:
    bool active(float amount) const { return amount > 0.0f || amt_ > 0.0f; }
    // y = x with the hits; amount 0 is x unchanged. y may equal x.
    void process(const float* x, float* y, int n, float amount, float fs);
    // Afterwards, on what the response gives back: holds the ring up at about the loudness of
    // the playing, so that it is heard beside it and not only in its first moment.
    void sustain(float* y, int n, float fs);
    void reset() { *this = FxStriker(); }
    unsigned hits() const { return hits_; }
private:
    static constexpr int kGrid = 32;
    float amt_ = 0.0f, lp_ = 0.0f, peak_ = 0.0f, loud_ = 0.0f, sum_ = 0.0f, fast_ = 0.0f, slow_ = 0.0f;
    float in_sq_ = 0.0f, in_ = 0.0f, out_ = 0.0f, gain_ = 1.0f;
    float amp_ = 0.0f, width_ = 1.0f, tail_ = 0.0f, tail_k_ = 0.0f;
    int at_ = 0, wait_ = 0, pos_ = -1;
    unsigned hits_ = 0;
    std::uint32_t rng_ = 0x2545F491u;
};

// The latest input at a quarter of the sample rate, written by the audio thread and
// read by any other. A reader may catch the writer at work: fine for listening.
class InputTap {
public:
    static constexpr int kEvery = 4, kLen = 16384;
    void push(const float* x, int n) {
        std::uint32_t w = w_.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i) {
            sum_ += x[i];
            if (++k_ == kEvery) {
                buf_[w++ & (kLen - 1)].store(sum_ / kEvery, std::memory_order_relaxed);
                sum_ = 0.0f;
                k_ = 0;
            }
        }
        w_.store(w, std::memory_order_release);
    }
    // The last n samples, oldest first; false before that many have come.
    bool last(float* out, int n) const {
        const std::uint32_t w = w_.load(std::memory_order_acquire);
        if (n > kLen || w < (std::uint32_t)n) return false;
        for (int i = 0; i < n; ++i) out[i] = buf_[(w - (std::uint32_t)n + (std::uint32_t)i) & (kLen - 1)].load(std::memory_order_relaxed);
        return true;
    }
private:
    std::atomic<float> buf_[kLen] = {};
    std::atomic<std::uint32_t> w_{0};
    float sum_ = 0.0f;  // audio side
    int k_ = 0;
};

// ------------------------------------------------------------------ rack
class FxRack {
public:
    // The Response stage: the host's convolver. offset is the position of
    // `in` in the current process() call.
    using MainFn = void (*)(void* ctx, const float* in, float* out, int n, int offset);

    struct Config {
        float fs = 48000.0f;
        int block = 32;            // convolver block of the frame banks, >= kFxSub
        int max_frame = 96000;     // longest morph / harmonic response
        float max_feedback_s = 2.0f;
        float max_motion_s = 0.25f;
        float max_echo_s = 2.0f;
        // Frame banks: false = about 3 times less CPU, a changed response is fully
        // in after about 90 ms (block 32) to 160 ms (block 64); true = after
        // about 25 to 30 ms. Its start is heard at once either way.
        bool fast_frames = false;
    };
    static std::size_t bytes_needed(const Config& c);
    bool init(Arena& a, const Config& c, MainFn main, void* ctx);
    // Audio thread. side may be nullptr (no sidechain). Picks up new
    // settings from mailbox() first. y may equal x.
    // env_in: what the envelopes set to Input listen to (nullptr: x); the two
    // sides of a stereo pair share one, so that the image stays put.
    void process(const float* x, const float* side, float* y, int n, const float* env_in = nullptr);
    void reset_state();
    // Which side of a stereo pair this rack is: 0 none (width does nothing), -1
    // left, 1 right; in between while stereo fades in or out.
    void set_side(float side) { side_ = side; }
    // Audio thread: take over LFO phases, envelopes, the step sequencer and new
    // automation from the other side, so that both always move together.
    void follow(const FxRack& o);
    // Audio thread: the host's value for one automated knob (kAuto...), from now
    // on. It holds until settings arrive whose auto_seq is seq or later.
    void automate(int id, float v, std::uint32_t seq);
    // Audio thread, before process(): the song's position in beats at its first
    // sample, so that the step sequencer stays in time.
    void set_song(double beats, float bpm, bool playing) {
        song_ = beats;
        song_bpm_ = bpm;
        song_on_ = playing;
    }
    // Any thread: a note was played (restarts the LFOs set to do so; so does a
    // clear attack in the input).
    void note_on() { notes_.fetch_add(1, std::memory_order_relaxed); }
    // Latency of the chain in samples (spectral stages), for the host.
    int latency() const { return latency_.load(std::memory_order_relaxed); }
    FxMailbox& mailbox() { return mail_; }
    unsigned strikes() const { return striker_.hits(); }
    InputTap tap;  // the input, for whoever wants to know what is played
    // Another core: run convolution units of the frame banks ahead of time;
    // returns how many ran. Not while process() takes new settings that add,
    // remove or move a stage (it clears the stage's history).
    // main: the Response stage's convolver, nullptr if it takes no help.
    int help(int max_units, ZlConvolver* main = nullptr) {
        ZlConvolver* cv[1 + kFxFrames + kFxHarmonics];
        int n = 0, done = 0;
        cv[n++] = main;
        for (int k = 0; k < morph_.count(); ++k) cv[n++] = &morph_.conv(k);
        for (int k = 0; k < harm_.count(); ++k) cv[n++] = &harm_.conv(k);
        while (done < max_units && ZlConvolver::help_most_urgent(cv, n)) ++done;
        return done;
    }
    // Writer side (same thread as publish): frame banks.
    FxConvBank& morph_bank() { return morph_; }
    FxConvBank& harmonic_bank() { return harm_; }
    // Audio side: current modulation values (for the UI meters).
    float mod_value(int src) const { return modv_[src].load(std::memory_order_relaxed); }
    bool ready() const { return main_ != nullptr; }  // init() was called
    bool fast_frames() const { return cfg_.fast_frames; }
    // True when the settings hold only an enabled Response stage at mix 1
    // with no feedback (the rack then costs nothing extra).
    bool trivial() const { return trivial_; }

private:
    void apply(FxSettings& s);
    void find_trivial();
    void run(const float* x, const float* side, float* y, int n, const float* env_in);
    void update_mods(const float* x, const float* side, int n);
    float eff(int slot, int param, float norm) const;  // modulated normalized value
    void run_stage(int i, float* buf, const float* side, int n, int offset);

    Config cfg_;
    MainFn main_ = nullptr;
    void* ctx_ = nullptr;
    FxMailbox mail_;
    FxSettings* s_ = nullptr;
    bool trivial_ = true;
    std::atomic<int> latency_{0};
    // Knob values on their way to the settings (index 0 = mix, 0 while the
    // stage is off; k + 1 = parameter k), one step per sub-block.
    void glide();
    float sm_[kFxSlots + 1][kFxParams + 1] = {};
    float gain_[kFxSlots] = {}, mixed_[kFxSlots] = {};  // reached at the end of the last sub-block
    float fb_amt_ = 0.0f, fb_in_ = 0.0f;  // loop return and loop input levels
    bool settled_ = false;         // every knob has arrived
    std::uint32_t structure_ = 0;  // of the settings in use
    float duck_ = 1.0f, duck0_ = 1.0f;  // level around a change of the stages (now, one sub-block ago)
    float in_[kFxSlots] = {};      // level of each stage's input (fades with its lamp)
    int inst_[kFxSlots] = {};   // pool index of each stage
    int types_[kFxSlots] = {};  // types the pools were reset for
    int lat_[kFxSlots] = {};

    FxShaper shaper_[3];
    FxMotion motion_[2];
    FxEcho echo_[2];
    FxFilter filter_[3];
    FxSpectral spectral_[2];
    FxKernel kernel_;
    FxTalkbox talk_[2];
    FxWiden widen_;
    float side_ = 0.0f, wide_ = 0.0f;  // wide_: side_ x width, gliding
    FxConvBank morph_, harm_;
    float* mtmp_ = nullptr;  // kFxSub scratch for the banks
    float* macc_ = nullptr;
    float* hbuf_ = nullptr;
    float morph_pos_ = -1.0f;
    float harm_dc_x_ = 0.0f, harm_dc_y_ = 0.0f;
    double spec_clock_[2] = {};
    float off_[kFxSlots + 1][kFxParams + 1] = {};  // modulation offsets [slot][param + 1]
    float morph_w_[kFxFrames] = {};
    float* dry_[kFxSlots] = {};   // per-stage dry delay lines (latency compensation)
    int dry_size_ = 0, dry_w_[kFxSlots] = {};
    float* fb_ = nullptr;
    int fb_size_ = 0, fb_w_ = 0;
    float fb_lp_ = 0.0f, fb_dc_x_ = 0.0f, fb_dc_y_ = 0.0f;
    float *a_ = nullptr, *b_ = nullptr, *xin_ = nullptr;

    // Modulation.
    double lfo_ph_[kFxLfos] = {};
    float lfo_hold_[kFxLfos] = {}, lfo_prev_[kFxLfos] = {}, lfo_next_[kFxLfos] = {};
    float env_[kFxEnvs] = {};
    float mods_[kModSources] = {};
    std::atomic<float> modv_[kModSources];
    std::uint32_t rng_ = 12345;
    double steps_at_ = 0.0;  // the sequencer's position in steps while the song stands still
    float step_v_ = 0.0f;
    double song_ = 0.0;
    float song_bpm_ = 120.0f;
    bool song_on_ = false;
    std::atomic<std::uint32_t> notes_{0};
    std::uint32_t notes_seen_ = 0;
    float hit_fast_ = 0.0f, hit_slow_ = 0.0f;  // attack detector
    int hit_wait_ = 0;
    FxStriker striker_;
    void main_response(const float* x, float* y, int n, int offset);
    float cable_[kFxModSlots] = {};
    bool cable_on_[kFxModSlots] = {};
    // Automated values the settings do not hold yet.
    struct Pending {
        bool on = false;
        float v = 0.0f;
        std::uint32_t seq = 0;
    };
    Pending pend_[kAutoCount];
    bool any_pend_ = false;
    std::uint32_t auto_last_ = 0;  // number of the newest one seen
    int pending_in_order(int* ids) const;  // oldest first
    float last_out_[kFxSub] = {};
};

// Kernel helper for hosts: eigen-decompose a symmetric n x n kernel
// (row-major, n <= kFxKernelN) into s.kernel_* (the `rank` largest by
// magnitude, normalized so sum |lambda| = 1). Uses scratch of 2 n^2 floats.
void fx_kernel_from_matrix(const float* K, int n, int rank, FxSettings& s, float* scratch);

}  // namespace kc
