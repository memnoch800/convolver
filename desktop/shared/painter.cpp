#include "painter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/gl3.h>
#else
#include <GL/gl.h>
#endif

#include "../cfl_io.h"
#include "image_io.h"
#include "presets.h"
#include "style.h"
#include "widgets.h"
#include "audio_clip.h"
#include "imgui.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace kcui {

// ---------------------------------------------------------------- IrWorker
IrWorker::IrWorker(Sink sink) : sink_(std::move(sink)) {
    th_ = std::thread([this] { run(); });
}

IrWorker::~IrWorker() {
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    th_.join();
}

void IrWorker::post(const Canvas& c, const Params& p, float fs) {
    {
        std::lock_guard<std::mutex> l(mu_);
        job_c_ = c;
        job_p_ = p;
        job_fs_ = fs;
        pending_ = true;
    }
    cv_.notify_all();
}

void IrWorker::resend() {
    {
        std::lock_guard<std::mutex> l(mu_);
        resend_ = true;
    }
    cv_.notify_all();
}

std::vector<float> IrWorker::last_ir(bool right) {
    std::lock_guard<std::mutex> l(res_mu_);
    return right && !ir_r_.empty() ? ir_r_ : ir_;
}

int IrWorker::last_fs() {
    std::lock_guard<std::mutex> l(res_mu_);
    return ir_fs_;
}

void IrWorker::run() {
    Canvas last_c;
    Params last_p;
    float last_fs = 48000.0f, built_bpm = 0.0f;
    bool have_last = false;
    for (;;) {
        Canvas c;
        Params p;
        float fs = 48000.0f;
        bool build = false;
        {
            std::unique_lock<std::mutex> l(mu_);
            // Wake periodically to follow host tempo changes.
            cv_.wait_for(l, std::chrono::milliseconds(100), [this] { return pending_ || resend_ || quit_; });
            if (quit_) return;
            if (pending_) {
                build = true;
                c = job_c_;
                p = job_p_;
                fs = job_fs_;
            } else if (!resend_) {
                const float hb = host_bpm();
                if (!have_last || !last_p.tempo_sync || !last_p.follow_host || hb <= 0.0f ||
                    std::fabs(effective_bpm(last_p, hb) - built_bpm) < 0.01f)
                    continue;
                build = true;  // host tempo moved: rebuild the last job
                c = last_c;
                p = last_p;
                fs = last_fs;
            }
            pending_ = false;
            resend_ = false;
        }
        std::vector<float> h, hr;
        std::chrono::steady_clock::time_point t0;
        if (build) {
            const float hb = host_bpm();
            t0 = std::chrono::steady_clock::now();
            build_ir(c, p, fs, h, hb);
            if (p.ir_source == 2) {
                build_ir(c, p, fs, hr, hb, 1);
                hr.resize(h.size(), 0.0f);
            }
            built_bpm = effective_bpm(p, hb);
            fade_ms_.store(p.canvas_fade_ms, std::memory_order_relaxed);
            last_c = std::move(c);
            last_p = p;
            last_fs = fs;
            have_last = true;
            std::lock_guard<std::mutex> l(res_mu_);
            ir_ = h;
            ir_r_ = hr;
            ir_fs_ = (int)fs;
        } else {
            std::lock_guard<std::mutex> l(res_mu_);
            h = ir_;
            hr = ir_r_;
            if (h.empty()) continue;
        }
        right_ = hr.empty() ? nullptr : hr.data();
        bool first = true;
        std::chrono::steady_clock::duration built{};
        // Hand over; retry while a crossfade is running, unless newer work arrives.
        for (;;) {
            const auto t1 = std::chrono::steady_clock::now();
            const bool taken = sink_(h.data(), (int)h.size());
            if (build) {  // without the wait for a crossfade to end
                const auto t2 = std::chrono::steady_clock::now();
                if (first) built = t1 - t0;
                first = false;
                build_ms_.store(std::chrono::duration<float, std::milli>(built + (t2 - t1)).count(), std::memory_order_relaxed);
            }
            if (taken) break;
            {
                std::lock_guard<std::mutex> l(mu_);
                if (pending_ || quit_) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

// ---------------------------------------------------------------- helpers
static void kspace_pixels(const std::vector<float>& re, const std::vector<float>& im, float peak,
                          float floor_db, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    for (int i = 0; i < NX * NY; ++i) {
        const float m = std::hypot(re[i], im[i]) / peak;
        const float db = m > 0.0f ? 20.0f * std::log10(m) : -1000.0f;
        const float v = std::clamp(1.0f + db / floor_db, 0.0f, 1.0f);
        // black -> teal -> white; the curve keeps full, noisy canvases from glaring.
        static const float ramp[5][3] = {{10, 12, 15}, {12, 62, 70}, {28, 128, 140}, {80, 204, 216}, {236, 252, 253}};
        const float u = 4.0f * std::pow(v, 3.2f);
        const int k = std::min(3, (int)u);
        for (int c = 0; c < 3; ++c) px[4 * i + c] = (unsigned char)(ramp[k][c] + (u - (float)k) * (ramp[k + 1][c] - ramp[k][c]));
        px[4 * i + 3] = 255;
    }
}

static void image_pixels(const std::vector<float>& mag, std::vector<unsigned char>& px) {
    px.resize((size_t)NX * NY * 4);
    std::vector<float> s(mag);
    const size_t k = (size_t)(0.995 * (s.size() - 1));
    std::nth_element(s.begin(), s.begin() + k, s.end());
    const float ref = s[k] > 0.0f ? s[k] : 1.0f;
    for (int i = 0; i < NX * NY; ++i) {
        const float v = std::clamp(mag[i] / ref, 0.0f, 1.0f);
        px[4 * i + 0] = (unsigned char)(10.0f + 205.0f * v);
        px[4 * i + 1] = (unsigned char)(12.0f + 205.0f * v);
        px[4 * i + 2] = (unsigned char)(15.0f + 205.0f * v);
        px[4 * i + 3] = 255;
    }
}

static unsigned make_texture() {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void upload(unsigned tex, const std::vector<unsigned char>& rgba) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, NX, NY, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

static bool ends_with(std::string s, const char* e) {
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    const std::string t(e);
    return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

float panel_width(float w) { return std::clamp(0.28f * w, 300.0f, 420.0f); }

// ---------------------------------------------------------------- Painter
Painter::Painter(IrWorker::Sink sink) : worker_(std::move(sink)) {
    for (auto& s : sounding_)
        for (auto& n : s) n = -1;
    img_mem_.assign(4 << 20, 0);
    img_arena_.reset(img_mem_.data(), img_mem_.size());
    recon_.init(img_arena_, NX, NY);
    mag_.assign(NX * NY, 0.0f);
    last_post_ = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    last_key_ = last_post_;
    last_midi_ = std::chrono::steady_clock::now();
    // Start with a real reverb (a loaded state or preset replaces it).
    // KC_STARTUP_SEED: a random phantom instead (tests).
    if (const char* e = std::getenv("KC_STARTUP_SEED")) {
        m_.load_random_phantom((unsigned)std::strtoul(e, nullptr, 10));
    } else {
        m_ = CanvasModel();
        load_factory_preset(m_, 1);  // Concert hall
        m_ = [&] { CanvasModel c; c.cv = m_.cv; c.prm = m_.prm; return c; }();  // nothing to undo
    }
}

Painter::~Painter() {}

void Painter::init_gl() {
    if (gl_ready_) return;
    tex_k_ = make_texture();
    tex_i_ = make_texture();
    gl_ready_ = true;
    view_dirty_ = true;
}

void Painter::shutdown_gl() {
    if (!gl_ready_) return;
    GLuint t[2] = {tex_k_, tex_i_};
    glDeleteTextures(2, t);
    tex_k_ = tex_i_ = 0;
    gl_ready_ = false;
}

bool Painter::load_cfl_path(const std::string& path) {
    std::vector<float> r, i;
    CflInfo info;
    std::string err;
    if (!load_cfl(path, cfl_coil_, NX, NY, r, i, info, err)) {
        message = err;
        return false;
    }
    m_.push_undo();
    m_.set_background(r, i);
    message = "loaded k-space into the background (" + std::to_string(info.coils) + " coil(s))";
    return true;
}

bool Painter::load_image_as(const std::string& path, int what) {
    std::vector<float> px, fit;
    int w = 0, h = 0;
    std::string err;
    if (!load_image_grey(path, px, w, h, err)) {
        message = err;
        return false;
    }
    fit_image(px, w, h, NX, image_crop_, fit);
    char info[96];
    std::snprintf(info, sizeof info, " (%d x %d, %s)", w, h, image_crop_ ? "cropped" : "letterboxed");
    if (what == 2) {
        m_.set_stamp(fit, NX, NY);
        m_.brush.type = kStamp;
        message = std::string("image loaded as the stamp brush") + info;
        return true;
    }
    if (what == 1) {
        // Brightness as magnitude, no FFT: the picture is the spectrogram.
        m_.push_undo();
        m_.set_background(fit, std::vector<float>((size_t)NX * NY, 0.0f));
        m_.prm.mapping = 2;
        m_.prm.ir_source = 0;  // from any screen: now the picture sounds
        m_.prm.live_on = false;
        message = std::string("image loaded as a spectrogram") + info;
        return true;
    }
    std::vector<float> re, im;
    image_to_kspace(fit, NX, re, im);
    if (what == 3) {
        const bool ok = save_cfl(save_path_, NX, NY, re, im, err);
        message = ok ? std::string("saved the image's k-space as ") + save_path_ + ".cfl" : err;
        return ok;
    }
    m_.push_undo();
    m_.set_background(re, im);
    m_.prm.ir_source = 0;
    m_.prm.live_on = false;
    message = std::string("image k-space loaded as the background") + info +
              ". A photo has no phase, so its k-space is conjugate-symmetric.";
    return true;
}

void Painter::handle_drop(const std::string& p) {
    if (pending_drop_ && rack_drop(p)) return;  // a file the rack window asked for
    if (presets_.drop_file(p, message)) return;
    if (is_audio_file(p)) {
        load_audio_path(p);
    } else if (ends_with(p, ".cfl") || ends_with(p, ".hdr")) {
        std::snprintf(cfl_path_, sizeof cfl_path_, "%s", p.c_str());
        load_cfl_path(p);
    } else if (ends_with(p, ".stl") || (is_film_file(p) && (!ends_with(p, ".gif") || (m_.prm.ir_source == 2 && !m_.prm.live_on)))) {
        load_shape_file(p);
    } else if (is_image_file(p)) {
        std::snprintf(image_path_, sizeof image_path_, "%s", p.c_str());
        // In the spectrogram mapping a dropped picture becomes the spectrogram.
        load_image_as(p, m_.prm.mapping == 2 ? 1 : 0);
    } else {
        const std::size_t slash = p.find_last_of("/\\");
        message = "Cannot use " + (slash == std::string::npos ? p : p.substr(slash + 1)) +
                  ". Drop a picture (png, jpg, webp, gif, tiff ...), a sound (wav, mp3, flac), a 3D file (stl), a film (mp4, gif), a preset or a .cfl scan.";
    }
}

bool Painter::key_gate() {
    const auto now = std::chrono::steady_clock::now();
    if (now - last_key_ < std::chrono::milliseconds(50)) return false;
    last_key_ = now;
    return true;
}

void Painter::key_undo() {
    if (key_gate()) m_.undo();
}

void Painter::key_redo() {
    if (key_gate()) m_.redo();
}

void Painter::handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (!io.KeyCtrl || io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Z)) {
        if (io.KeyShift) key_redo();
        else key_undo();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Y)) {
        key_redo();
    }
}

bool Painter::deserialize(const std::uint8_t* data, std::size_t size) {
    if (!m_.deserialize(data, size)) return false;
    view_dirty_ = true;
    sync_live();
    return true;
}

void Painter::set_live(LiveRunner* runner, std::vector<std::string> sources, std::function<float()> meter) {
    live_ = runner;
    live_sources_ = std::move(sources);
    live_meter_ = std::move(meter);
    live_synced_ = false;
    sync_live();
}

void Painter::sync_live() {
    if (!live_) return;
    Params& p = m_.prm;
    if (live_sources_.empty()) p.live_source = 0;
    else p.live_source = std::clamp(p.live_source, 0, (int)live_sources_.size() - 1);
    if (live_synced_ && p == live_prm_) return;
    live_->configure(p);
    live_prm_ = p;
    live_synced_ = true;
}

void Painter::apply_midi() {
    const auto now = std::chrono::steady_clock::now();
    MidiHost h;
    h.set_mix = mix_;
    h.live = live_;
    // A mapping switched off, loaded or rewired releases holds and freezes.
    auto same_shape = [&] {
        const auto& b = m_.midi.b;
        if (b.size() != midi_shape_.size()) return false;
        for (std::size_t i = 0; i < b.size(); ++i) {
            const MidiBinding &x = b[i], &y = midi_shape_[i];
            if (x.on != y.on || x.src != y.src || x.num != y.num || x.num2 != y.num2 || x.chan != y.chan ||
                x.action != y.action)
                return false;
        }
        return true;
    };
    if (midi_was_on_ != m_.prm.midi_on || !same_shape()) {
        mapper_.reset(h);
        midi_was_on_ = m_.prm.midi_on;
        midi_shape_ = m_.midi.b;
    }
    if (mapper_.learn >= (int)m_.midi.b.size()) mapper_.learn = -1;
    // Messages left from a long pause (window closed and nothing serviced) are stale.
    if (now - last_midi_ > std::chrono::seconds(1)) midi_q_.clear();
    last_midi_ = now;
    MidiMsg msg;
    int n = 0;
    while (n++ < 256 && midi_q_.pop(msg)) {
        if ((msg.status & 0xF0) == 0x90 && msg.d2 > 0) shape_note_ = msg.d1 & 127, shape_note_new_ = true;
        mapper_.handle(msg, m_, h);
    }
    std::uint32_t play = 0;
    if (m_.prm.midi_on)
        for (const MidiBinding& b : m_.midi.b)
            if (b.on && b.src == kSrcKeys && b.action == kActKeysPlay && !play)
                play = 0x80000000u | (std::uint32_t)(b.num & 127) | (std::uint32_t)(b.num2 & 127) << 7 |
                       (std::uint32_t)(b.chan + 1) << 14 | (std::uint32_t)(std::clamp((int)std::lround(b.lo), -127, 127) + 128) << 19;
    play_.store(play);
}

void Painter::play_midi(const MidiMsg& m, kc::KeySynth& synth, int from) {
    const int type = m.status & 0xF0, key = m.d1 & 127;
    std::atomic<std::int16_t>& note = sounding_[from][key];
    if (type == 0x80 || type == 0x90) {
        if (note >= 0) synth.key(note, 0.0f, from);
        note = -1;
        const std::uint32_t p = play_.load();
        const int chan = (int)(p >> 14 & 31) - 1, to = key + (int)(p >> 19 & 255) - 128;
        if (type == 0x80 || m.d2 == 0 || !(p >> 31) || key < (int)(p & 127) || key > (int)(p >> 7 & 127) ||
            (chan >= 0 && chan != (m.status & 15)) || to < 0 || to > 127)
            return;
        note = (std::int16_t)to;
        last_note_ = to;
        synth.key(to, (float)(m.d2 & 127) / 127.0f, from);
    } else if (type == 0xB0 && m.d1 == 64) {
        synth.sustain(m.d2 >= 64, from);
    } else if (type == 0xB0 && (m.d1 == 120 || m.d1 == 123)) {
        synth.all_off(from);
        for (auto& n : sounding_[from]) n = -1;
    }
}

void Painter::release_keys(kc::KeySynth& synth) {
    synth.all_off(1);
    for (auto& n : sounding_[0]) n = -1;
    MidiHost h;
    h.set_mix = mix_;
    h.live = live_;
    mapper_.reset(h);
    std::fill(std::begin(mapper_.down), std::end(mapper_.down), false);
}

void Painter::play_held(kc::KeySynth& synth) {
    bool any = false;
    for (const auto& n : sounding_[0])
        if (n >= 0) {
            synth.key(n, 0.8f, 1);  // key up reaches it by its note
            any = true;
        }
    if (!any && last_note_ >= 0) {
        synth.key(last_note_, 0.8f, 1);
        synth.key(last_note_, 0.0f, 1);
    }
}

void Painter::service(float fs) {
    m_.fs = fs;
    m_.host_bpm = worker_.host_bpm();
    apply_midi();
    tick_scenes();
    sync_live();
    post_if_changed(fs);
    if (rack_tick_) rack_tick_(false);
}

void Painter::update(float fs) {
    apply_midi();
    tick_scenes();
    sync_live();
    if (rack_tick_) rack_tick_(true);
    m_.fs = fs;
    m_.host_bpm = worker_.host_bpm();
    if ((view_dirty_ || view_rev_ != m_.revision() || m_.prm.bg_level != posted_prm_.bg_level ||
         m_.prm.painted_only != posted_prm_.painted_only) && gl_ready_) {
        std::vector<float> re, im;
        composite(m_.cv, m_.prm, re, im);
        kspace_pixels(re, im, m_.cv.peak, m_.brush.floor_db, px_);
        upload(tex_k_, px_);
        kc::KGrid g;
        g.nx = NX;
        g.ny = NY;
        g.re = re.data();
        g.im = im.data();
        recon_.reconstruct(g, mag_.data());
        image_pixels(mag_, px_);
        upload(tex_i_, px_);
        view_dirty_ = false;
        view_rev_ = m_.revision();
    }
    post_if_changed(fs);
}

void Painter::post_if_changed(float fs) {
    m_.fs = fs;
    tick_shape();
    const bool shape = m_.prm.ir_source == 2;
    shape_moved_ = false;
    if (shape && auto_apply_ && (std::memcmp(m_.prm.shape_at.v, posted_prm_.shape_at.v, sizeof m_.prm.shape_at.v) ||
                                  std::memcmp(m_.prm.shape_at.pc, posted_prm_.shape_at.pc, sizeof m_.prm.shape_at.pc))) {
        // A moving shape is built anew again and again: every 40 ms, or as often as
        // keeps the worker near a fifth of one core. A key is heard at once.
        const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - last_post_).count();
        shape_moved_ = true;
        if (shape_note_new_ || ms >= std::clamp(5.0f * worker_.build_ms(), 40.0f, 400.0f)) post_now(fs);
        return;
    }
    const bool changed = force_post_ || (!shape && posted_rev_ != m_.revision()) || m_.prm != posted_prm_ ||
                         (shape && (m_.cv.mesh != posted_mesh_ || m_.cv.film != posted_film_));
    // Post every change: the worker always takes the newest job, so a fast
    // drag costs nothing extra and the first stroke is heard at once.
    if (changed && auto_apply_) post_now(fs);
}

void Painter::post_now(float fs) {
    sync_live();
    if (m_.prm.ir_source == 2) {  // without the painted layers
        Canvas c;
        c.mesh = posted_mesh_ = m_.cv.mesh;
        c.film = posted_film_ = m_.cv.film;
        Params p = m_.prm;
        // While it moves, one response blends into the next all the time; jumps stay jumps.
        const float every = std::clamp(5.0f * worker_.build_ms(), 40.0f, 400.0f);
        if (shape_moved_ && !shape_note_new_)
            p.canvas_fade_ms = std::clamp(0.9f * every * (1.0f - 0.8f * p.shape_at.v[kSkMotion]), 8.0f, kCanvasFadeMaxMs);
        worker_.post(c, p, fs);
        shape_note_new_ = false;
    } else {
        worker_.post(m_.cv, m_.prm, fs);
    }
    posted_prm_ = m_.prm;
    posted_rev_ = m_.revision();
    force_post_ = false;
    last_post_ = std::chrono::steady_clock::now();
}

static const char* note_name(int midi) {
    static const char* n[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return n[((midi % 12) + 12) % 12];
}

// ---------------------------------------------------------------- simplified screens
// Layout: top bar, the current mode's screen (Paint or Live), the host's
// strip at the bottom; with Advanced on (or a host panel), a side panel.

namespace {
constexpr float kKnobW = 76.0f;

// Places knobs (or other fixed-width items) in rows that wrap.
struct Row {
    int per = 1, i = 0;
    explicit Row(float item_w = kKnobW) {
        const float sp = ImGui::GetStyle().ItemSpacing.x;
        per = std::max(1, (int)((ImGui::GetContentRegionAvail().x + sp) / (item_w + sp)));
    }
    void next() {
        if (i++ % per) ImGui::SameLine();
    }
};

KnobOpt kopt(float def, bool lg = false, ImU32 c = col::kAccent) {
    KnobOpt o;
    o.def = def;
    o.log = lg;
    o.accent = c;
    o.width = kKnobW;
    return o;
}

const char* const kMapNames[4] = {"Echoes", "Echoes, loud first", "Tones", "Texture"};
const char* const kMapHelp[4] = {
    "Each painted dot is one echo. The canvas is read like a page, row by row from the top: "
    "left-to-right and top-to-bottom is earlier-to-later.",
    "Like Echoes, but rows are read from the middle outwards, so the bright centre of the canvas "
    "sounds first: a loud start that thins out.",
    "The canvas is a picture of sound, like a piano roll: left to right is time, bottom to top is "
    "pitch, brightness is loudness. Horizontal strokes ring as notes.",
    "The raw scan data made audible as a texture: evened out, slowed down and moved up in pitch."};
}  // namespace

float Painter::strip_height() { return knob_cell_height() + 2.0f * ImGui::GetStyle().WindowPadding.y + 2.0f; }

void Painter::midi_host(MidiHost& h) {
    h.set_mix = mix_;
    h.live = live_;
    h.scene = [this](int k) { return go_scene(k); };
}

bool Painter::go_scene(int k) {
    scene_time_ = std::chrono::steady_clock::now();
    return scene_glide_.start(m_.fx, k);
}

void Painter::tick_scenes() {
    const auto now = std::chrono::steady_clock::now();
    if (scene_glide_.running()) scene_glide_.tick(m_.fx, std::chrono::duration<float>(now - scene_time_).count());
    scene_time_ = now;
}

void Painter::new_random_scan() {
    std::random_device rd;
    const unsigned seed = (rd() ^ (unsigned)std::chrono::steady_clock::now().time_since_epoch().count()) & 0x3fffffffu;
    m_.push_undo();
    m_.load_random_phantom(seed);
    message = "New random scan #" + std::to_string(seed) + " (Undo goes back)";
}

void Painter::draw_main(float fs, const std::function<void()>& extra_panel, const std::function<void()>& strip) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    const ImGuiStyle& st = ImGui::GetStyle();
    draw_topbar(fs);
    const float sh = strip ? strip_height() : 0.0f;
    const float below = strip ? -(sh + st.ItemSpacing.y) : 0.0f;
    const bool side = advanced_;
    const float side_w = side ? panel_width(vp->WorkSize.x) : 0.0f;
    const bool live_mode = live_ && m_.prm.live_on;
    const bool file_mode = !live_mode && m_.prm.ir_source == 1, shape_mode = !live_mode && m_.prm.ir_source == 2;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("stage", ImVec2(side ? -(side_w + st.ItemSpacing.x) : 0.0f, below), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    const ImVec2 s0 = ImGui::GetWindowPos(), ssz = ImGui::GetWindowSize();
    if (live_mode || file_mode || shape_mode) {
        // The same sound panel as beside the canvas (Advanced has it in its own panel).
        const float all = ImGui::GetContentRegionAvail().x;
        const float col_w = advanced_ ? 0.0f : std::clamp(all * 0.36f, 300.0f, 440.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("screen", ImVec2(advanced_ ? 0.0f : all - col_w - st.ItemSpacing.x, 0.0f), ImGuiChildFlags_None);
        ImGui::PopStyleColor();
        if (live_mode) draw_live_screen(fs);
        else if (shape_mode) draw_shape_screen(fs);
        else draw_file_screen(fs);
        ImGui::EndChild();
        if (!advanced_) {
            ImGui::SameLine();
            ImGui::BeginChild("soundcol", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
            draw_sound_panel(fs);
            ImGui::EndChild();
        }
    } else {
        draw_paint_screen(fs);
    }
    // Messages ("loaded ...", errors) as a toast at the bottom left for a few seconds.
    if (message != shown_msg_) {
        shown_msg_ = message;
        msg_time_ = std::chrono::steady_clock::now();
    }
    const float age = std::chrono::duration<float>(std::chrono::steady_clock::now() - msg_time_).count();
    if (!shown_msg_.empty() && age < 6.0f) {
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float a = std::min(1.0f, 6.0f - age);
        const ImVec2 ts = ImGui::CalcTextSize(shown_msg_.c_str(), nullptr, false, ssz.x - 40.0f);
        const ImVec2 b0(s0.x + 8.0f, s0.y + ssz.y - ts.y - 22.0f);
        const ImVec2 b1(b0.x + ts.x + 20.0f, b0.y + ts.y + 14.0f);
        dl->AddRectFilled(b0, b1, IM_COL32(68, 73, 83, (int)(245 * a)), 6.0f);
        dl->AddText(nullptr, 0.0f, ImVec2(b0.x + 10.0f, b0.y + 7.0f), IM_COL32(225, 228, 232, (int)(255 * a)),
                    shown_msg_.c_str(), nullptr, ssz.x - 40.0f);
    }
    ImGui::EndChild();

    if (side) {
        ImGui::SameLine();
        ImGui::BeginChild("panel", ImVec2(0, below), ImGuiChildFlags_Borders);
        ImGui::PushItemWidth(-std::min(150.0f, 0.42f * side_w));
        draw_sound_panel(fs);
        draw_panels(fs);
        ImGui::PopItemWidth();
        ImGui::EndChild();
    }
    if (strip) {
        ImGui::BeginChild("strip", ImVec2(0, 0), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        strip();
        ImGui::EndChild();
    }
    ImGui::End();
    if (show_midi_window) draw_midi_window();
    if (show_rack_window) draw_rack_window();
    presets_.draw(m_, message);
    if (extra_panel && show_audio_window) {
        ImGui::SetNextWindowSize(ImVec2(440.0f, 560.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 0.5f * vp->WorkSize.x - 220.0f, vp->WorkPos.y + 60.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Audio settings", &show_audio_window)) {
            ImGui::PushItemWidth(-140.0f);
            extra_panel();
            ImGui::PopItemWidth();
        }
        ImGui::End();
    }
}

void Painter::draw_preset_menu() {
    const auto& lib = factory_presets();
    const int n = (int)lib.size();
    factory_sel_ = std::clamp(factory_sel_, 0, n - 1);
    auto load = [&](int i) {
        factory_sel_ = (i % n + n) % n;
        load_factory_preset(m_, factory_sel_, m_.fs);
        message = std::string("Loaded ") + lib[factory_sel_].name + " (Undo goes back)";
    };
    // The box names what the background is: a library preset, or a random scan.
    const int tag = m_.cv.bg_tag;
    if (tag >= 100 && tag < 100 + n) factory_sel_ = tag - 100;
    if (ImGui::GetWindowWidth() < 1100.0f) {  // small windows: the Presets window has the list
        if (ImGui::Button("Presets")) presets_.open = !presets_.open;
        tip("Your own presets and the library in one list.");
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, ImGui::GetStyle().ItemSpacing.y));
    if (ImGui::ArrowButton("##prev", ImGuiDir_Left)) load(factory_sel_ - 1);
    tip("Previous preset (loads straight away; Undo goes back).");
    ImGui::SameLine();
    char cur[96];
    if (tag <= Canvas::kBgTagRandom)
        std::snprintf(cur, sizeof cur, "Random sound #%d", Canvas::kBgTagRandom - tag);
    else if (tag >= 100 && tag < 100 + n)
        std::snprintf(cur, sizeof cur, "%s  \xc2\xb7  %s", lib[factory_sel_].category, lib[factory_sel_].name);
    else
        std::snprintf(cur, sizeof cur, "%s", tag == 0 ? "Empty background" : tag == 1 ? "MRI phantom" : "Own background");
    ImGui::SetNextItemWidth(ImGui::GetWindowWidth() < 1200.0f ? 150.0f : 250.0f);
    if (ImGui::BeginCombo("##preset", cur, ImGuiComboFlags_HeightLarge)) {
        const char* cat = "";
        for (int i = 0; i < n; ++i) {
            if (std::strcmp(cat, lib[i].category) != 0) {
                cat = lib[i].category;
                ImGui::SeparatorText(cat);
            }
            if (ImGui::Selectable(lib[i].name, tag == 100 + i)) load(i);
            tip("%s", lib[i].description);
        }
        ImGui::EndCombo();
    }
    if (tag >= 100 && tag < 100 + n)
        tip("%s\n\nPick a ready-made sound; it loads straight away. Undo goes back.", lib[factory_sel_].description);
    else
        tip("Pick a ready-made sound; it loads straight away. Undo goes back.");
    ImGui::SameLine();
    if (ImGui::ArrowButton("##next", ImGuiDir_Right)) load(factory_sel_ + 1);
    tip("Next preset (loads straight away; Undo goes back).");
    ImGui::PopStyleVar();
    ImGui::SameLine();
    if (ImGui::Button("Presets")) presets_.open = !presets_.open;
    tip("Your own presets and the library in one list: search, save, and share a preset as a line of text.");
}

void Painter::draw_sound_panel(float fs) {
    SoundPanel::Host h;
    h.fs = fs;
    h.host_bpm = m_.host_bpm;
    h.get_levels = home_.get_levels;
    h.set_levels = home_.set_levels;
    h.get_test = home_.get_test;
    h.set_test = home_.set_test;
    if (home_.audio_problem) h.audio_problem = home_.audio_problem();
    h.fix_audio = home_.fix_audio;
    h.open_rack = [this](int stage) {
        show_rack_window = true;
        if (stage >= 0) board_.select(stage);
    };
    sound_.draw(m_, h, message);

    KeyboardPanel::Host k = home_.keyboard;
    if (home_.midi_problem) k.problem = home_.midi_problem();
    k.open_mapping = [this] { show_midi_window = true; };
    if (home_.synth)
        k.key = [this](int note, float v) {
            MidiMsg e;
            e.status = v > 0.0f ? 0x90 : 0x80;
            e.d1 = (std::uint8_t)note;
            e.d2 = (std::uint8_t)std::lround(127.0f * v);
            apply_midi();  // the click may just have switched the keyboard on
            if (kc::KeySynth* s = home_.synth()) play_midi(e, *s, 1);
            if (v > 0.0f) shape_note_ = note, shape_note_new_ = true;
            MidiHost mh;
            mh.set_mix = mix_;
            mh.live = live_;
            mapper_.handle(e, m_, mh);
        };
    keyboard_.draw(m_, mapper_, k, message);
}

void Painter::draw_topbar(float fs) {
    (void)fs;
    draw_preset_menu();
    // Narrow windows: drop the caption and shorten the mode names so the
    // right-hand buttons still fit.
    const bool narrow = ImGui::GetWindowWidth() < 1500.0f;
    {
        ImGui::SameLine(0.0f, narrow ? 10.0f : 28.0f);
        if (!narrow) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Sound from");
            ImGui::SameLine();
        }
        Params& p = m_.prm;
        int mode = (live_ && p.live_on) ? 3 : p.ir_source;
        const char* names[4] = {narrow ? "Canvas" : "Painted canvas", narrow ? "File" : "Audio file", "Shape",
                                narrow ? "Sidechain" : "Live sidechain"};
        if (segmented("mode", &mode, names, live_ ? 4 : 3, 0.0f, mode == 3 ? col::kLive : col::kAccent)) {
            p.live_on = mode == 3;
            if (mode < 3) p.ir_source = mode;
        }
        tip("Where the effect's 'room' comes from.\n\nPainted canvas: the picture you paint is turned "
            "into an echo / reverb pattern.\n\nAudio file: any recording (wav, mp3, flac) becomes the "
            "room. A clap or a drum hit sounds like a space; a longer clip smears your playing into its "
            "texture.\n\nShape: geometry becomes the room, or something that rings: cubes in up to eight dimensions, Klein "
            "bottles, your own 3D files and films. It can turn, step and glitch while you play.\n\nLive sidechain: a second sound (e.g. a drum track sent to this plug-in's "
            "sidechain input) is used as the room, live, so your guitar or bass takes on its rhythm "
            "and tone.");
    }
    // Right-aligned: undo, redo, MIDI, Advanced.
    const ImGuiStyle& st = ImGui::GetStyle();
    const char* labels[6] = {"Undo", "Redo", "Effects", "MIDI", "Advanced", ImGui::GetWindowWidth() < 1100.0f ? "Audio" : "Audio settings"};
    float w = 0.0f;
    for (const char* l : labels) {
        if (l == labels[5] && !has_audio_window) continue;
        w += ImGui::CalcTextSize(l).x + 2.0f * st.FramePadding.x + st.ItemSpacing.x;
    }
    const float x = ImGui::GetWindowContentRegionMax().x - w + st.ItemSpacing.x;
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(x, ImGui::GetCursorPosX() + 16.0f));
    ImGui::BeginDisabled(!m_.can_undo());
    if (ImGui::Button("Undo")) m_.undo();
    ImGui::EndDisabled();
    tip("Step back through changes: painting, clearing, loading presets and backgrounds. Ctrl+Z.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_.can_redo());
    if (ImGui::Button("Redo")) m_.redo();
    ImGui::EndDisabled();
    tip("Put back what Undo took away. Ctrl+Y.");
    ImGui::SameLine();
    {
        const kc::FxSettings& fs_ = m_.fx.s;
        bool busy = fs_.n != 1 || fs_.slot[0].type != kc::kFxResponse || fs_.feedback.on || m_.prm.artefacts_on();
        bool on = show_rack_window;
        if (toggle_button("Effects", &on, ImVec2(0, 0), col::kAccent)) show_rack_window = on;
        if (busy && !show_rack_window) {
            const ImVec2 a = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(a.x - 5.0f, ImGui::GetItemRectMin().y + 5.0f), 3.0f, col::kLive);
        }
    }
    tip("A pedalboard around the reverb: put echo, distortion, chorus and filters before or after it, and plug in "
        "cables that move the knobs for you. An amber dot: more than the plain reverb is running.");
    ImGui::SameLine();
    toggle_button("MIDI", &show_midi_window);
    tip("Play and tweak the effect from a MIDI keyboard or controller: choose a mapping, teach it "
        "your knobs with Learn, and watch incoming MIDI.");
    ImGui::SameLine();
    if (has_audio_window) {
        toggle_button(labels[5], &show_audio_window);
        tip("Which devices the sound comes in and goes out through.");
        ImGui::SameLine();
    }
    {
    toggle_button("Advanced", &advanced_);
    tip("Show every setting in a side panel: file loading and export, detailed brush and mapping "
        "settings, the list of painted echoes and MIDI details. Nothing here is needed for "
        "everyday use.");
    }
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
}

bool Painter::load_audio_path(const std::string& path) {
    auto a = std::make_shared<AudioClip>();
    bool truncated = false;
    std::string err;
    if (!load_audio_clip(path, *a, &truncated, err)) {
        message = err;
        return false;
    }
    const float dur = (float)a->s.size() / (float)a->fs;
    m_.push_undo();
    m_.cv.clip = a;
    Params& p = m_.prm;
    p.ir_source = 1;
    p.live_on = false;
    p.file_start_s = 0.0f;
    p.file_len_s = std::min(dur, 4.0f);
    p.file_reverse = false;
    m_.touch();
    char buf[640];
    std::snprintf(buf, sizeof buf, "Loaded %s (%.1f s%s). Undo goes back.", a->name.c_str(), dur,
                  truncated ? ", first 30 s kept" : "");
    message = buf;
    return true;
}

void Painter::draw_file_screen(float fs) {
    Params& p = m_.prm;
    const ImGuiStyle& st = ImGui::GetStyle();
    const AudioClip* a = m_.cv.clip.get();
    const float dur = a ? (float)a->s.size() / (float)a->fs : 0.0f;

    // ---- file row
    {
        FontScope f(true);
        if (ImGui::Button(a ? "Choose another file..." : "Choose audio file...", ImVec2(0.0f, 30.0f))) want_open_ = 1;
    }
    tip("Pick a recording (wav, mp3 or flac) to use as the effect. You can also drag a file onto the window.");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (a) {
        {
            FontScope f(true);
            ImGui::TextUnformatted(a->name.c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%.1f s  \xc2\xb7  %.1f kHz", dur, a->fs / 1000.0f);
    } else {
        ImGui::TextDisabled("No file yet");
    }

    // ---- waveform of the whole clip, the part in use highlighted
    const float controls_h = ImGui::GetTextLineHeightWithSpacing() + knob_cell_height() + 3.0f * st.ItemSpacing.y +
                             2.0f * ImGui::GetTextLineHeightWithSpacing() + 8.0f;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float rest = std::max(160.0f, avail.y - controls_h);
    const float wave_h = std::max(70.0f, 0.45f * rest - ImGui::GetTextLineHeightWithSpacing());
    const float resp_h = std::max(60.0f, rest - wave_h - 2.0f * ImGui::GetTextLineHeightWithSpacing());
    {
        FontScope f(true);
        ImGui::TextUnformatted("The sound used as the room");
    }
    if (a) {
        ImGui::SameLine();
        ImGui::TextDisabled("%.2f s used, from %.2f s%s", std::min(p.file_len_s, std::max(0.0f, dur - p.file_start_s)),
                            p.file_start_s, p.file_reverse ? ", reversed" : "");
    }
    const ImVec2 w0 = ImGui::GetCursorScreenPos();
    const ImVec2 wsz(avail.x, wave_h);
    ImGui::InvisibleButton("##wave", wsz);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(w0, ImVec2(w0.x + wsz.x, w0.y + wsz.y), col::kFilm, col::kRound);
    if (!a) {
        const char* t = "Drop a .wav, .mp3 or .flac file here, or press Choose audio file";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(w0.x + 0.5f * (wsz.x - ts.x), w0.y + 0.5f * (wsz.y - ts.y)), col::kFilmDim, t);
    } else {
        // Peaks: 2048 bins over the clip, rebuilt when the clip changes.
        const int bins = 2048;
        if (peaks_of_ != a) {
            peaks_.assign(2 * bins, 0.0f);
            const std::size_t n = a->s.size();
            for (int b = 0; b < bins; ++b) {
                const std::size_t i0 = n * b / bins, i1 = std::max(i0 + 1, n * (b + 1) / bins);
                float lo = 0.0f, hi = 0.0f;
                for (std::size_t i = i0; i < i1 && i < n; ++i) {
                    lo = std::min(lo, a->s[i]);
                    hi = std::max(hi, a->s[i]);
                }
                peaks_[2 * b] = lo;
                peaks_[2 * b + 1] = hi;
            }
            peaks_of_ = a;
        }
        float pk = 1e-6f;
        for (float v : peaks_) pk = std::max(pk, std::fabs(v));
        const float x_of = wsz.x / std::max(dur, 1e-3f);
        const float sx0 = w0.x + p.file_start_s * x_of;
        const float sx1 = std::min(w0.x + wsz.x, sx0 + p.file_len_s * x_of);
        dl->AddRectFilled(ImVec2(sx0, w0.y), ImVec2(std::max(sx1, sx0 + 2.0f), w0.y + wsz.y),
                          col::kFilmLine);
        const float mid = w0.y + 0.5f * wsz.y, amp = 0.46f * wsz.y / pk;
        const int cols = std::max(1, (int)wsz.x);
        for (int xcol = 0; xcol < cols; ++xcol) {
            const int b0 = xcol * bins / cols, b1 = std::max(b0 + 1, (xcol + 1) * bins / cols);
            float lo = 0.0f, hi = 0.0f;
            for (int b = b0; b < b1 && b < bins; ++b) {
                lo = std::min(lo, peaks_[2 * b]);
                hi = std::max(hi, peaks_[2 * b + 1]);
            }
            const float x = w0.x + xcol + 0.5f;
            const bool in = x >= sx0 && x <= sx1;
            dl->AddLine(ImVec2(x, mid - hi * amp), ImVec2(x, mid - lo * amp + 1.0f), in ? col::kTrace : IM_COL32(74, 80, 90, 255));
        }
        dl->AddLine(ImVec2(sx0, w0.y), ImVec2(sx0, w0.y + wsz.y), col::kText, 2.0f);
        // Click or drag on the waveform: the used part starts there.
        if (active || (hovered && ImGui::IsMouseClicked(0))) {
            const float t = (ImGui::GetIO().MousePos.x - w0.x) / x_of;
            p.file_start_s = std::clamp(t, 0.0f, std::max(0.0f, dur - 0.01f));
        }
    }
    tip(a ? "The whole recording. The bright part is what the effect uses; click or drag to choose where it "
            "starts."
          : "Drop a recording here: a clap, a drum hit, a chord, a bit of a song, a field recording.");

    // ---- what you hear
    draw_response(fs, resp_h, false);

    // ---- knobs
    Row r;
    r.next();
    const float max_len = std::min(kMaxIrSamples / std::max(fs, 8000.0f), 10.0f);
    ImGui::BeginDisabled(!a);
    knob("Start", &p.file_start_s, 0.0f, std::max(0.01f, dur - 0.01f), "%.2f s", kopt(0.0f));
    tip("Where in the recording the effect starts. You can also click on the waveform.");
    r.next();
    knob("Length", &p.file_len_s, 0.02f, max_len, p.file_len_s < 1.0f ? "%.0f ms" : "%.2f s", kopt(3.0f, true));
    tip("How much of the recording is used. Short (under 0.3 s): a tone colour or a tight slap. Long: a "
        "smear or a 'reverb' made of this sound. Longer costs more CPU.");
    r.next();
    knob("Decay", &p.decay_s, 0.0f, 3.0f, p.decay_s <= 0.0f ? "off" : "%.2f s", kopt(0.0f));
    tip("Fades the sound out over time so the effect tails off naturally. Off: used as it is.");
    r.next();
    knob("Pre-delay", &p.predelay_ms, 0.0f, 250.0f, "%.0f ms", kopt(0.0f));
    tip("A gap before the effect starts, separating your dry note from the effect.");
    r.next();
    knob("Smoothing", &p.canvas_fade_ms, kCanvasFadeMinMs, kCanvasFadeMaxMs, "%.0f ms", kopt(15.0f, true));
    tip("How long the sound takes to blend into the new version when you change Start, Length or another "
        "setting. Longer is smoother; a new change waits until the blend is done.");
    r.next();
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0.0f, 0.5f * (knob_cell_height() - 30.0f) - 2.0f));
    toggle_button("Reverse", &p.file_reverse, ImVec2(kKnobW + 10.0f, 30.0f));
    ImGui::EndGroup();
    tip("Play the chosen part backwards: the effect swells up into each note instead of dying away.");
    ImGui::EndDisabled();
    // file_start_s may now be past the end of a shorter clip.
    if (a) p.file_start_s = std::clamp(p.file_start_s, 0.0f, std::max(0.0f, dur - 0.01f));
    hint("Your live input is played through this sound (convolution): every note you play triggers the whole "
         "recording. Short sounds work like a room or a speaker cabinet; longer ones blend your playing "
         "into their rhythm and tone.");
}

void Painter::draw_response(float fs, float height, bool live) {
    (void)fs;
    int irfs = 48000;
    std::vector<float> ir;
    if (live) {
        ir = live_->snapshot(&irfs);
    } else {
        ir = worker_.last_ir();
        irfs = worker_.last_fs();
    }
    const float secs = ir.size() / (float)std::max(1, irfs);
    {
        FontScope f(true);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(live ? col::kLive : col::kText), "What you hear");
    }
    ImGui::SameLine();
    if (secs >= 0.001f) ImGui::TextDisabled("%.2f s long", secs);
    else ImGui::TextDisabled("(nothing yet)");
    tip("The effect's response: how one short click on your input would come out. Tall at the start "
        "means a strong, early effect; a long low tail means a long reverb or echo trail.");
    envelope_plot(ir.data(), (int)ir.size(), ImVec2(ImGui::GetContentRegionAvail().x, height),
                  live ? col::kLive : col::kAccent,
                  live ? "Waiting for sidechain audio" : "Paint on the canvas to make a sound");
    if (!ir.empty()) time_ruler(secs);
}

void Painter::draw_paint_screen(float fs) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    // With Advanced on, the side panel has every setting: no knob column.
    const float col_w = advanced_ ? 0.0f : std::clamp(avail.x * 0.36f, 300.0f, 440.0f);
    const float resp_h = std::clamp(avail.y * 0.15f, 56.0f, 110.0f);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("paintleft", ImVec2(advanced_ ? 0.0f : avail.x - col_w - st.ItemSpacing.x, 0.0f),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    // ---- tools
    int tool = tool_ == 1 ? 1 : (brush_mode_ == 1 ? 2 : 0);
    const char* tn[3] = {"Brush", "Pencil", "Eraser"};
    if (segmented("tool", &tool, tn, 3)) {
        tool_ = tool == 1 ? 1 : 0;
        brush_mode_ = tool == 2 ? 1 : 0;
    }
    tip("Brush: paint freely (right-drag erases). Pencil: place exactly one cell, like entering a "
        "single note; click a painted cell again to remove it. Eraser: the brush removes paint.");
    if (tool != 1) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(112.0f);
        BrushSettings& br = m_.brush;
        if (ImGui::BeginCombo("##brushtype", brush_name(br.type))) {
            for (int t = 0; t < kBrushTypes; ++t)
                if (ImGui::Selectable(brush_name(t), br.type == t)) br.type = t;
            ImGui::EndCombo();
        }
        tip("Brush shape. Round: a soft or hard dot. Spatter: random dots. Fading line: an echo train "
            "that gets quieter. Harmonic and Chord: notes with overtones or several pitches at once "
            "(Tones only). Comb: parallel copies. Image stamp: paints a picture.");
    }
    ImGui::SameLine(0.0f, 16.0f);
    if (ImGui::Button("Fit")) fit_view();
    tip("Show the whole canvas. Mouse wheel zooms in on the pointer; middle-drag or Space + drag pans.");
    ImGui::SameLine();
    toggle_button("Guides", &show_guides_);
    tip("Marks on the canvas that show how it is read: where the sound starts, which way time and pitch go.");
    ImGui::SameLine();
    toggle_button("Picture", &show_picture_);
    tip("Show the picture the canvas decodes to, next to it. The canvas is the raw 'scan' (MRI "
        "k-space); the picture is what that scan shows.");
    // All three beside the tools, with short names where space is short.
    const char* long_names[3] = {"Open picture...", "Random sound", "Clear paint"};
    const char* short_names[3] = {"Open...###Open picture...", "Random###Random sound", "Clear###Clear paint"};
    float need = 0.0f;
    for (const char* l : long_names) need += ImGui::CalcTextSize(l).x + 2.0f * st.FramePadding.x + st.ItemSpacing.x;
    const bool roomy = ImGui::GetItemRectMax().x + need + 8.0f <= ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    const char* const* names = roomy ? long_names : short_names;
    auto same_line_if_room = [&](const char* label, float gap) {
        const float w = gap + ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * st.FramePadding.x;
        if (ImGui::GetItemRectMax().x + w <= ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine(0.0f, gap);
    };
    same_line_if_room(names[0], 16.0f);
    if (ImGui::Button(names[0])) want_open_ = 2;
    tip("Turn a picture into sound: png, jpg, webp, gif, tiff, bmp, and heic where the system can read it. Or drop one "
        "on the window. With Tones it is read as notes, left to right; otherwise it becomes the scan under your paint. "
        "Undo goes back.");
    same_line_if_room(names[1], st.ItemSpacing.x);
    if (ImGui::Button(names[1])) new_random_scan();
    tip("Replace the background with a new randomly generated scan: a different texture to hear and "
        "paint over every time. Undo goes back.");
    same_line_if_room(names[2], st.ItemSpacing.x);
    if (ImGui::Button(names[2])) {
        m_.push_undo();
        m_.clear_paint();
        message = "Cleared your paint (Undo brings it back)";
    }
    tip("Remove everything you painted; the background stays. Undo brings it back.");

    // ---- canvas (and picture)
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    const float h_avail = rest.y - resp_h - 2.0f * lh - 2.0f * st.ItemSpacing.y;
    float side = show_picture_ ? std::min((rest.x - st.ItemSpacing.x) * 0.5f, h_avail) : std::min(rest.x, h_avail);
    side = std::max(side, 80.0f);
    const float used = show_picture_ ? 2.0f * side + st.ItemSpacing.x : side;
    if (rest.x > used) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 0.5f * (rest.x - used));
    ImGui::BeginGroup();
    draw_canvas(fs, side);
    ImGui::EndGroup();
    if (show_picture_) {
        ImGui::SameLine();
        ImGui::Image((ImTextureID)(intptr_t)tex_i_, ImVec2(side, side));
        tip("The picture this canvas decodes to (inverse 2-D Fourier transform).");
    }
    ImGui::TextDisabled("%s", rest.x > 620.0f ? "Drag to paint, right-drag to erase, wheel to zoom, middle-drag to move. Hover to see when a spot sounds."
                                              : "Drag to paint, right-drag to erase, wheel to zoom.");
    // ---- response
    draw_response(fs, std::max(40.0f, ImGui::GetContentRegionAvail().y - lh), false);
    ImGui::EndChild();
    if (advanced_) return;

    ImGui::SameLine();
    ImGui::BeginChild("paintcol", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    draw_paint_column(fs);
    ImGui::EndChild();
}

void Painter::draw_paint_column(float fs) {
    Params& prm = m_.prm;
    BrushSettings& br = m_.brush;
    const ImGuiStyle& st = ImGui::GetStyle();
    const float host = worker_.host_bpm();

    draw_sound_panel(fs);

    // ---- how the canvas becomes sound
    section("How the picture becomes sound");
    {
        const float bw = 0.5f * (ImGui::GetContentRegionAvail().x - st.ItemSpacing.x);
        for (int i = 0; i < 4; ++i) {
            if (i % 2) ImGui::SameLine();
            bool on = prm.mapping == i;
            if (toggle_button(kMapNames[i], &on, ImVec2(bw, 30.0f))) prm.mapping = i;
            tip("%s", kMapHelp[i]);
        }
        hint(kMapHelp[std::clamp(prm.mapping, 0, 3)]);
    }

    // ---- timing
    auto tempo_row = [&] {
        static const int divs[4] = {4, 8, 16, 32};
        const char* dn[4] = {"1/4", "1/8", "1/16", "1/32"};
        int di = 2;
        for (int k = 0; k < 4; ++k)
            if (divs[k] == prm.note_div) di = k;
        if (segmented("note", &di, dn, 4, 200.0f)) prm.note_div = divs[di];
        tip("Note value of one step at the tempo: 1/4 = one beat, 1/8 = half a beat, 1/16 = a "
            "quarter beat.");
        ImGui::SameLine();
        toggle_button("Triplet", &prm.triplet);
        tip("Make the note value a triplet: three in the time of two.");
        const bool use_host = prm.follow_host && host > 0.0f;
        if (host > 0.0f) {
            toggle_button("Follow DAW tempo", &prm.follow_host);
            tip("Use the DAW project's tempo and follow its changes.");
        }
        if (use_host) {
            ImGui::SameLine();
            ImGui::TextDisabled("%.1f BPM", host);
        } else {
            Row r;
            r.next();
            knob("Tempo", &prm.bpm, 40.0f, 240.0f, "%.0f BPM", kopt(120.0f));
            tip("Tempo in beats per minute for the note values. Shift+drag for fine steps.");
        }
    };
    if (prm.mapping == 2) {
        section("Time and pitch");
        hint("What the edges of the picture mean: left to right in time, bottom to top in pitch.");
        Row r;
        r.next();
        knob("Length", &prm.spec_duration_s, 0.05f, 10.0f, "%.2f s", kopt(2.0f, true));
        tip("How long the canvas lasts from its left edge to its right edge.");
        r.next();
        knob("Lowest", &prm.spec_fmin, 20.0f, 1000.0f, "%.0f Hz", kopt(55.0f, true));
        tip("Pitch of the bottom row (55 Hz = A1, 110 = A2, 220 = A3).");
        r.next();
        knob("Highest", &prm.spec_fmax, 200.0f, 16000.0f, "%.0f Hz", kopt(7040.0f, true));
        tip("Pitch of the top row. High values add air and sizzle; lower ones keep it darker.");
        r.next();
        knob("Clean-up", &prm.spec_threshold, 0.0f, 0.5f, "%.3f", kopt(0.02f));
        tip("Silences rows much quieter than the loudest one, removing faint haze. 0 plays everything.");
        toggle_button("Snap to notes", &prm.spec_snap);
        tip("Tune every row to the nearest note of the 12-note scale, so painted lines play in tune.");
        ImGui::SameLine();
        toggle_button("Snap to beat grid", &br.beat_snap);
        tip("Painted strokes start and stop exactly on the beat grid, like quantising.");
        tempo_row();
    } else {
        section("Timing");
        hint("How fast the picture is read: close together it is a reverb, further apart you hear single echoes.");
        const int cprs[5] = {16, 32, 64, 128, 256};
        const char* cn[5] = {"16", "32", "64", "128", "256"};
        int ci = 4;
        for (int k = 0; k < 5; ++k)
            if (cprs[k] == prm.cells_per_row) ci = k;
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Steps per row");
        ImGui::SameLine();
        if (segmented("cpr", &ci, cn, 5, ImGui::GetContentRegionAvail().x)) prm.cells_per_row = cprs[ci];
        tip("How finely each row is cut into time steps. 16 makes the canvas a 16-step sequencer (with "
            "Tempo on, each row is one bar of 1/16 notes); 256 makes every pixel its own echo.");
        int mode = prm.tempo_sync ? 1 : 0;
        const char* sm[2] = {"Free time", "Tempo"};
        if (segmented("sync", &mode, sm, 2, ImGui::GetContentRegionAvail().x)) prm.tempo_sync = mode == 1;
        tip("Free time: set the gap between steps in milliseconds. Tempo: each step is a note value "
            "at the song's tempo, so echoes land on the beat.");
        if (prm.tempo_sync) tempo_row();
        Row r;
        if (!prm.tempo_sync) {
            const float lo = 1000.0f / std::max(fs, 1.0f), hi = 100.0f;
            float ms = prm.cell_samples * 1000.0f / std::max(fs, 1.0f);
            r.next();
            if (knob("Step gap", &ms, lo, hi, ms < 1.0f ? "%.2f ms" : "%.1f ms", kopt(lo, true)))
                prm.cell_samples = std::clamp(ms * fs / 1000.0f, 1.0f, std::max(1.0f, 0.1f * fs));
            tip("Time between steps. At the minimum the whole canvas plays as one dense burst (heard as "
                "a tone or a noisy reverb); larger gaps spread it into separate echoes and rhythms.");
        }
        r.next();
        knob("Max length", &prm.max_len_s, 0.05f, kMaxIrSamples / std::max(fs, 1.0f), "%.2f s", kopt(10.0f, true));
        tip("Cuts the sound off after this long, so wide step gaps don't make it last minutes.");
        if (prm.mapping == 3) {
            r.next();
            knob("Squash", &prm.son_gamma, 0.05f, 1.0f, "%.2f", kopt(0.35f));
            tip("Evens out loud and quiet parts, like heavy compression. Lower = more even.");
            r.next();
            knob_int("Stretch", &prm.son_stretch, 1, 8, "%dx", kopt(4.0f));
            tip("Slows the read-out down: longer and lower, like a sample played slower.");
            r.next();
            knob("Shift", &prm.son_carrier, 0.0f, 16000.0f, "%.0f Hz", kopt(5600.0f));
            tip("Moves the whole texture up in frequency (ring-modulator style).");
        }
        const IrSpan sp = ir_span(prm, fs, host);
        if (sp.kept + 0.5 < sp.full)
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "The canvas lasts %.2f s; the last %.2f s are cut.",
                               sp.full / fs, (sp.full - sp.kept) / fs);
        else
            ImGui::TextDisabled("The canvas lasts %.2f s.", sp.full / fs);
    }

    // ---- overall shape
    section("Layers");
    hint("The background picture and your own paint sound together.");
    {
        Row r;
        r.next();
        ImGui::BeginDisabled(prm.painted_only);
        knob("Background", &prm.bg_level, 0.0f, 1.0f, "%.2f", kopt(1.0f));
        ImGui::EndDisabled();
        tip("Level of the background scan under your paint. 0: hear only what you painted.");
        r.next();
        knob("Smoothing", &prm.canvas_fade_ms, kCanvasFadeMinMs, kCanvasFadeMaxMs, "%.0f ms", kopt(15.0f, true));
        tip("How long the sound takes to blend into the new version after any change (painting, a knob, "
            "a MIDI key). Short (15 ms) feels instant; longer (100-300 ms) makes big jumps, such as playing "
            "pitches from MIDI keys, glide instead of click. A new change waits until the blend is done.");
    }
    toggle_button("Paint only", &prm.painted_only);
    tip("Hear and see only your own paint, as if the background were silent.");

    // ---- brush
    if (tool_ == 1) {
        section("Pencil");
        Row r;
        r.next();
        knob("Level", &br.level_db, -80.0f, 0.0f, "%.0f dB", kopt(-20.0f));
        tip("How loud each placed cell is, relative to the loudest point (0 dB). -6 dB is about half.");
        return;
    }
    section(brush_mode_ == 1 ? "Eraser" : "Brush");
    hint("Paint on the canvas to add echoes and tones. Every stroke is heard at once.");
    Row r;
    r.next();
    knob("Size", &br.radius, 0.5f, 40.0f, "%.1f", kopt(6.0f, true));
    tip("Brush size in canvas cells (the canvas is 256 x 256).");
    r.next();
    knob("Strength", &br.strength, 0.01f, 1.0f, "%.2f", kopt(0.35f));
    tip("How much one stroke lays down. Low values build up gently, like an airbrush.");
    if (brush_mode_ == 0) {
        r.next();
        knob("Level", &br.level_db, -80.0f, 0.0f, "%.0f dB", kopt(-20.0f));
        tip("How loud painted cells are, relative to the loudest point (0 dB).");
    }
    switch (br.type) {
        case kSpatter:
            r.next();
            knob_int("Dots", &br.spatter_density, 1, 50, "%d", kopt(8.0f));
            tip("Random dots per bit of stroke: more = denser texture.");
            r.next();
            knob("Jitter", &br.spatter_jitter_db, 0.0f, 30.0f, "%.0f dB", kopt(6.0f));
            tip("Random loudness per dot, for a more natural, uneven texture.");
            break;
        case kFadeLine:
            r.next();
            knob("Fade/step", &br.fade_db, 0.0f, 12.0f, "%.1f dB", kopt(3.0f));
            tip("Each step quieter by this much: drawn along a row, a classic echo train.");
            break;
        case kHarmonic:
            r.next();
            knob("Roll-off", &br.harm_rolloff, 0.0f, 3.0f, "%.2f", kopt(1.0f));
            tip("How fast the overtones fade: 0 bright and buzzy, 1 like a sawtooth, 3 nearly pure.");
            break;
        case kComb:
            r.next();
            knob_int("Lines", &br.comb_count, 2, 16, "%d", kopt(4.0f));
            tip("Parallel copies of the stroke.");
            r.next();
            knob("Spacing", &br.comb_spacing, 1.0f, 64.0f, "%.0f", kopt(8.0f, true));
            tip("Distance between the copies, in cells.");
            break;
        default:
            break;
    }
    toggle_button("Hard edge", &br.hard);
    tip("Full level right to the edge of the brush. Off: a soft, feathered edge.");
    ImGui::SameLine();
    toggle_button("Diffuse", &br.random_phase);
    tip("On: painted areas sound smooth and noisy, like a dense reverb. Off: clicky, buzzy or tonal.");
    if (br.type == kHarmonic) {
        ImGui::SameLine();
        toggle_button("Odd only", &br.harm_odd);
        tip("Only odd overtones: hollow, clarinet-like.");
    }
    if (br.type == kComb) {
        ImGui::SameLine();
        toggle_button("Side by side", &br.comb_columns);
        tip("Copies side by side (later in time) instead of stacked.");
    }
    if (br.type == kChord) {
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##chord", chord_name(br.chord))) {
            for (int c = 0; c < kChordPresets; ++c)
                if (ImGui::Selectable(chord_name(c), br.chord == c)) br.chord = c;
            ImGui::EndCombo();
        }
        tip("Which notes the brush paints together; the row you click is the root.");
    }
    if ((br.type == kHarmonic || br.type == kChord) && prm.mapping != 2)
        hint("Harmonic and Chord brushes work with Tones; here they paint like Round.");
    if (br.type == kStamp && !m_.has_stamp()) hint("No stamp picture yet: load one under Advanced > Layers and files.");
}

void Painter::draw_live_screen(float fs) {
    Params& p = m_.prm;
    const ImGuiStyle& st = ImGui::GetStyle();
    MidiHost h;
    midi_host(h);
    const bool instant_ok = instant_block_ > 0;
    const bool instant = instant_ok && p.live_instant;

    // ---- status
    int irfs = 48000;
    const std::vector<float> snap = live_->snapshot(&irfs);
    const int s = live_->status();
    ImU32 sc = col::kDim;
    const char* text = "Waiting for sidechain audio. Send a track to this plug-in's sidechain input and press play.";
    if (mapper_.frozen()) {
        sc = col::kAccent;
        text = "Frozen: holding this sound. Press Freeze again to follow the sidechain.";
    } else if (s == kc::LiveIr::kLoaded || s == kc::LiveIr::kBusy) {
        sc = col::kGood;
        text = "Following the sidechain";
    } else if (s == kc::LiveIr::kSilentHold) {
        sc = col::kWarn;
        text = "Sidechain is quiet: keeping the last sound";
    } else if (s == kc::LiveIr::kSilentMuted) {
        sc = col::kWarn;
        text = "Sidechain is quiet: effect muted";
    } else if (!snap.empty()) {
        sc = col::kGood;
        text = "Following the sidechain";
    }
    {
        const ImVec2 c = ImGui::GetCursorScreenPos();
        const float lh = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(c.x + 6.0f, c.y + 0.5f * lh + 1.0f), 5.0f, sc);
        ImGui::SetCursorScreenPos(ImVec2(c.x + 18.0f, c.y));
        FontScope f(true);
        ImGui::PushStyleColor(ImGuiCol_Text, sc);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }

    // ---- display + sidechain meter
    const float controls_h = ImGui::GetTextLineHeightWithSpacing() + 34.0f + knob_cell_height() +
                             3.0f * st.ItemSpacing.y + 4.0f;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float disp_h = std::max(90.0f, avail.y - controls_h);
    const float meter_w = 18.0f;
    const float plot_h = disp_h - ImGui::GetTextLineHeightWithSpacing();
    ImGui::BeginGroup();
    {
        FontScope f(true);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kLive), "The sound used as the room");
    }
    if (!snap.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%.0f ms", 1000.0f * snap.size() / std::max(1, irfs));
    }
    envelope_plot(snap.data(), (int)snap.size(), ImVec2(avail.x - meter_w - st.ItemSpacing.x, plot_h), col::kLive,
                  "Waiting for sidechain audio");
    ImGui::EndGroup();
    tip("The latest slice of the sidechain sound. Your main input is played through it, so it takes on "
        "this sound's rhythm and tone. The newest sound is at the right.");
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextDisabled("SC");
    meter("sc", live_meter_ ? live_meter_() : 0.0f, ImVec2(meter_w, plot_h));
    ImGui::EndGroup();
    tip("Sidechain level. If this stays empty, no audio reaches the sidechain input.");

    // ---- buttons
    const ImVec2 bs(112.0f, 34.0f);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
    if (instant_ok) {
        FontScope f(true);
        toggle_button("Instant", &p.live_instant, bs, col::kLive);
        tip("Follows the sidechain within about 1 ms, so every hit is heard straight away: tight, "
            "rhythmic cross-synthesis. Uses more CPU, growing with Length.");
        ImGui::SameLine();
    }
    {
        FontScope f(true);
        bool fr = mapper_.frozen();
        if (toggle_button("Freeze", &fr, bs, col::kAccent)) mapper_.set_latch(fr, h);
        tip("Hold the current sound as the room and stop following the sidechain. Press again to follow "
            "it again.");
        ImGui::SameLine();
        if (ImGui::Button("Grab", bs)) mapper_.grab_now(h);
        tip("Take a fresh slice of the sidechain right now. While frozen, the new slice replaces the "
            "frozen one.");
    }
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::BeginGroup();
    ImGui::TextDisabled("When the sidechain is quiet");
    int mute = p.live_mute ? 1 : 0;
    const char* mn[2] = {"Keep last sound", "Mute effect"};
    if (segmented("mute", &mute, mn, 2, 260.0f, col::kLive)) p.live_mute = mute == 1;
    tip("Keep last sound: the effect keeps ringing with the last slice. Mute effect: the effect only "
        "sounds while the sidechain plays, like a gate.");
    ImGui::EndGroup();
    if (live_sources_.size() > 1) {
        ImGui::SameLine(0.0f, 24.0f);
        ImGui::BeginGroup();
        ImGui::TextDisabled("Sidechain from");
        std::vector<const char*> names;
        for (const std::string& n : live_sources_) names.push_back(n.c_str());
        ImGui::SetNextItemWidth(220.0f);
        ImGui::Combo("##source", &p.live_source, names.data(), (int)names.size());
        tip("Where the second sound comes from: the plug-in's sidechain input, or the right channel of "
            "the main input (main sound on the left).");
        ImGui::EndGroup();
    }

    // ---- knobs
    Row r;
    r.next();
    knob("Length", &p.live_window_ms, 10.0f, 1000.0f * kLiveMaxWindowS, "%.0f ms", kopt(500.0f, true, col::kLive));
    tip("How long a slice of the sidechain is used, which is also how long the effect rings. Short "
        "(10-50 ms): your sound takes on the sidechain's tone and stays tight. Long (0.5-2 s): "
        "smeared, reverb-like washes.");
    r.next();
    knob("Smooth edges", &p.live_edge_ms, 0.0f, 50.0f, "%.1f ms", kopt(5.0f, false, col::kLive));
    tip("Fades each slice in and out so it doesn't click. 0 = hard cut: punchier, may tick.");
    r.next();
    knob("Quiet below", &p.live_gate_db, -100.0f, -10.0f, "%.0f dB", kopt(-60.0f, false, col::kLive));
    tip("Sidechain quieter than this counts as silence (see 'When the sidechain is quiet'). Raise it "
        "to ignore hiss, hum or bleed.");
    if (instant) {
        static const int kEvery[4] = {2, 4, 8, 16};
        int sel = 0;
        for (int i = 0; i < 4; ++i)
            if (p.live_instant_blocks >= kEvery[i]) sel = i;
        ImGui::SameLine(0.0f, 16.0f);
        const float ms_per = 1000.0f * instant_block_ / std::max(fs, 1.0f);
        char lbl[4][24];
        const char* ln[4];
        for (int i = 0; i < 4; ++i) {
            std::snprintf(lbl[i], sizeof lbl[i], "%.1f", kEvery[i] * ms_per);
            ln[i] = lbl[i];
        }
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::TextDisabled("New slice every (ms)");
        if (segmented("every", &sel, ln, 4, 220.0f, col::kLive)) p.live_instant_blocks = kEvery[sel];
        ImGui::EndGroup();
        tip("How often Instant takes a new slice. Faster follows more tightly; slower is smoother and "
            "uses about half the CPU at the third setting. Slow it down if you hear a buzz or 'zipper'.");
    } else {
        r.next();
        knob("Update", &p.live_update_ms, 10.0f, 2000.0f, "%.0f ms", kopt(30.0f, true, col::kLive));
        tip("How often a new slice is taken. Short: follows closely. Long: changes in steps, holding "
            "each sound for a while.");
        r.next();
        knob("Crossfade", &p.live_fade_ms, 3.0f, 1000.0f, "%.0f ms", kopt(15.0f, true, col::kLive));
        tip("How long the change from one slice to the next takes. Long: smooth morphing.");
    }
}

void Painter::draw_canvas(float fs, float side) {
    ImGuiIO& io = ImGui::GetIO();
    const float vs = NX / zoom_;  // visible cells across
    u0_ = std::clamp(u0_, 0.0f, NX - vs);
    v0_ = std::clamp(v0_, 0.0f, NY - vs);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image((ImTextureID)(intptr_t)tex_k_, ImVec2(side, side), ImVec2(u0_ / NX, v0_ / NY),
                 ImVec2((u0_ + vs) / NX, (v0_ + vs) / NY));
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("canvas", ImVec2(side, side),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const ImVec2 mp = io.MousePos;
    const float cell_px = side / vs;
    auto to_grid = [&](const ImVec2& p, float* gx, float* gy) {
        *gx = u0_ + (p.x - p0.x) / cell_px;
        *gy = v0_ + (p.y - p0.y) / cell_px;
    };
    float gx, gy;
    to_grid(mp, &gx, &gy);

    // Zoom about the cursor.
    if (hovered && io.MouseWheel != 0.0f) {
        const float z = std::clamp(zoom_ * std::pow(1.25f, io.MouseWheel), 1.0f, 16.0f);
        const float nvs = NX / z;
        u0_ = gx - (mp.x - p0.x) / side * nvs;
        v0_ = gy - (mp.y - p0.y) / side * nvs;
        zoom_ = z;
        u0_ = std::clamp(u0_, 0.0f, NX - nvs);
        v0_ = std::clamp(v0_, 0.0f, NY - nvs);
    }
    // Pan: middle drag, or space + left drag.
    const bool lmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool rmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    const bool mmb = active && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool space = !io.WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space);
    if (ImGui::IsItemActivated()) panning_ = mmb || (lmb && space);
    if (!active) panning_ = false;
    if (panning_) {
        u0_ -= io.MouseDelta.x / cell_px;
        v0_ -= io.MouseDelta.y / cell_px;
    } else if (tool_ == 1) {
        if (ImGui::IsItemActivated() && lmb) m_.pencil_down(gx, gy);
        else if (lmb) m_.pencil_drag(gx, gy);
        else m_.pencil_up();
    } else {
        if ((lmb || rmb) && !m_.in_stroke()) m_.begin_stroke(gx, gy, rmb || brush_mode_ == 1);
        else if (lmb || rmb) m_.stroke_to(gx, gy);
        else if (m_.in_stroke()) m_.end_stroke();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + side, p0.y + side), true);
    draw_canvas_overlays(dl, p0, side);
    if (hovered && !panning_) {
        if (tool_ == 1) {
            int x0, y0, w, h;
            m_.cell_rect((int)gx, (int)gy, &x0, &y0, &w, &h);
            dl->AddRect(ImVec2(p0.x + (x0 - u0_) * cell_px, p0.y + (y0 - v0_) * cell_px),
                        ImVec2(p0.x + (x0 + w - u0_) * cell_px, p0.y + (y0 + h - v0_) * cell_px),
                        IM_COL32(255, 255, 255, 200), 0.0f, 0, 1.5f);
        } else {
            const BrushSettings& br = m_.brush;
            const ImU32 col = IM_COL32(255, 255, 255, 160);
            std::vector<int> rows;
            std::vector<float> lv;
            m_.pitch_rows(gy, rows, lv);
            if ((br.type == kHarmonic || br.type == kChord) && !rows.empty()) {
                for (int y : rows) {
                    const float yy = p0.y + (y + 0.5f - v0_) * cell_px;
                    dl->AddLine(ImVec2(mp.x - br.radius * cell_px, yy), ImVec2(mp.x + br.radius * cell_px, yy), col, 2.0f);
                }
            } else if (br.type == kComb) {
                for (int k = 0; k < br.comb_count; ++k) {
                    const float o = k * br.comb_spacing * cell_px;
                    dl->AddCircle(ImVec2(mp.x + (br.comb_columns ? o : 0), mp.y + (br.comb_columns ? 0 : o)),
                                  std::max(2.0f, br.radius * cell_px), col, 24, 1.0f);
                }
            } else if (br.type == kStamp && m_.has_stamp()) {
                const float r = br.radius * cell_px;
                dl->AddRect(ImVec2(mp.x - r, mp.y - r), ImVec2(mp.x + r, mp.y + r), col, 0.0f, 0, 1.5f);
            } else {
                dl->AddCircle(mp, std::max(2.0f, br.radius * cell_px), col, 32, 1.5f);
            }
        }
    }
    dl->PopClipRect();

    // Tooltip: what the cell under the cursor becomes.
    const int ix = (int)std::floor(gx), iy = (int)std::floor(gy);
    if (hovered && !panning_ && ix >= 0 && iy >= 0 && ix < NX && iy < NY) {
        const Params& prm = m_.prm;
        std::vector<float> re, im;
        const int i = iy * NX + ix;
        const float b = prm.painted_only ? 0.0f : prm.bg_level;
        const float m = std::hypot(b * m_.cv.bg.re[i] + m_.cv.paint.re[i],
                                   b * m_.cv.bg.im[i] + m_.cv.paint.im[i]) / m_.cv.peak;
        const float db = m > 0 ? 20 * std::log10(m) : -999.0f;
        if (prm.mapping != 2) {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            std::vector<int> order(NY);
            const kc::CellLayout lay = cell_layout(prm, fs, m_.host_bpm);
            const int n = kc::cell_index(g, raster_order(prm), lay, ix, iy, order.data());
            const double t = kc::cell_sample(n, cell_period(prm, fs, m_.host_bpm)) / fs +
                             prm.predelay_ms / 1000.0;
            const double beats = t * effective_bpm(prm, m_.host_bpm) / 60.0;
            ImGui::SetTooltip("kx %d  ky %d   %.1f dB\ncell %d: echo at %.2f ms (%.2f beats)",
                              ix - NX / 2, iy - NY / 2, db, n, 1000.0 * t, beats);
        } else {
            const double f = kc::additive_row_freq(m_.additive_params(), NY, iy);
            const double t = (double)ix / (NX - 1) * prm.spec_duration_s;
            const int midi = (int)std::lround(69 + 12 * std::log2(f / 440.0));
            ImGui::SetTooltip("%.1f Hz (%s%d) at %.3f s (%.2f beats)   %.1f dB", f, note_name(midi),
                              midi / 12 - 1, t, t * effective_bpm(prm, m_.host_bpm) / 60.0, db);
        }
    }
}

void Painter::draw_canvas_overlays(ImDrawList* dl, const ImVec2& p0, float side) {
    const Params& prm = m_.prm;
    const float vs = NX / zoom_;
    const float cell_px = side / vs;
    auto sx = [&](float x) { return p0.x + (x - u0_) * cell_px; };
    auto sy = [&](float y) { return p0.y + (y - v0_) * cell_px; };
    // Fine grid from 4x zoom.
    if (zoom_ >= 4.0f) {
        const ImU32 c = IM_COL32(255, 255, 255, 28);
        for (int x = (int)u0_; x <= (int)(u0_ + vs) + 1; ++x) dl->AddLine(ImVec2(sx(x), p0.y), ImVec2(sx(x), p0.y + side), c);
        for (int y = (int)v0_; y <= (int)(v0_ + vs) + 1; ++y) dl->AddLine(ImVec2(p0.x, sy(y)), ImVec2(p0.x + side, sy(y)), c);
    }
    // Coarse raster cells: the step-sequencer grid.
    if (prm.mapping != 2 && prm.cells_per_row < NX) {
        const int b = NX / std::max(1, prm.cells_per_row);
        if (b * cell_px >= 4.0f) {
            const ImU32 c = IM_COL32(120, 220, 230, 70);
            for (int x = 0; x <= NX; x += b) dl->AddLine(ImVec2(sx(x), p0.y), ImVec2(sx(x), p0.y + side), c);
            for (int y = 0; y <= NY; y += b) dl->AddLine(ImVec2(p0.x, sy(y)), ImVec2(p0.x + side, sy(y)), c);
        }
    }
    // How the canvas is read, in words at its edges.
    if (show_guides_ && zoom_ <= 1.0f && side > 200.0f) {
        const bool arrows = ImGui::GetFontBaked()->FindGlyphNoFallback((ImWchar)0x2192) != nullptr;
        const char* right = arrows ? " \xe2\x86\x92" : " >";
        const char* up = arrows ? " \xe2\x86\x91" : " ^";
        auto label = [&](const std::string& t, float ax, float ay) {  // ax, ay: 0..1 inside the canvas
            const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
            const ImVec2 q(p0.x + 6.0f + ax * (side - ts.x - 12.0f), p0.y + 5.0f + ay * (side - ts.y - 10.0f));
            dl->AddRectFilled(ImVec2(q.x - 4.0f, q.y - 2.0f), ImVec2(q.x + ts.x + 4.0f, q.y + ts.y + 2.0f),
                              IM_COL32(18, 20, 24, 200), 4.0f);
            dl->AddText(q, col::kText, t.c_str());
        };
        switch (prm.mapping) {
            case 0:
                label(std::string("starts here, reads like a page") + right, 0.0f, 0.0f);
                label("ends here", 1.0f, 1.0f);
                break;
            case 1:
                label(std::string("starts here") + right, 0.5f, 0.5f);
                label("the end", 0.5f, 0.0f);
                label("the end", 0.5f, 1.0f);
                break;
            case 2:
                label(std::string("time") + right, 1.0f, 1.0f);
                label(std::string("higher pitch") + up, 0.5f, 0.0f);
                label("bright = loud", 1.0f, 0.0f);
                break;
            default: label("the whole picture as one texture", 0.0f, 0.0f); break;
        }
    }
    if (prm.mapping != 2) return;
    // Spectrogram: beat lines (grid step, beats, bars) and pitch labels.
    const double T = m_.grid_step_s();
    const double beat = 60.0 / effective_bpm(prm, m_.host_bpm);
    const double cols_per_s = (NX - 1) / std::max(1e-3, (double)prm.spec_duration_s);
    if (T * cols_per_s * cell_px >= 3.0) {
        for (int k = 0; k * T <= prm.spec_duration_s + 1e-9; ++k) {
            const double t = k * T;
            const double nb = t / beat;
            const bool on_beat = std::fabs(nb - std::round(nb)) < 1e-6;
            const bool on_bar = on_beat && ((long)std::lround(nb) % 4 == 0);
            const ImU32 c = on_bar ? IM_COL32(255, 210, 120, 120)
                                   : on_beat ? IM_COL32(255, 210, 120, 60) : IM_COL32(255, 255, 255, 25);
            const float x = sx((float)(t * cols_per_s) + 0.5f);
            dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p0.y + side), c);
        }
    }
    const kc::AdditiveParams a = m_.additive_params();
    char buf[32];
    float last_y = -1e9f;
    if (prm.spec_snap) {
        // Note names: every C, plus E and G when zoomed in.
        for (int midi = 12; midi < 128; ++midi) {
            const int pc = midi % 12;
            if (!(pc == 0 || (zoom_ >= 3.0f && (pc == 4 || pc == 7)))) continue;
            const double f = 440.0 * std::pow(2.0, (midi - 69) / 12.0);
            if (f < prm.spec_fmin || f > prm.spec_fmax) continue;
            const float y = sy(kc::additive_freq_row(a, NY, f) + 0.5f);
            if (std::fabs(y - last_y) < 12.0f) continue;
            last_y = y;
            std::snprintf(buf, sizeof buf, "%s%d", note_name(midi), midi / 12 - 1);
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + 6, y), IM_COL32(255, 255, 255, 160));
            dl->AddText(ImVec2(p0.x + 8, y - 7), IM_COL32(255, 255, 255, 190), buf);
        }
    } else {
        static const double hz[] = {20, 30, 50, 100, 200, 300, 500, 1000, 2000, 3000, 5000, 10000, 15000};
        for (double f : hz) {
            if (f < prm.spec_fmin || f > prm.spec_fmax) continue;
            const float y = sy(kc::additive_freq_row(a, NY, f) + 0.5f);
            if (std::fabs(y - last_y) < 12.0f) continue;
            last_y = y;
            if (f >= 1000) std::snprintf(buf, sizeof buf, "%gk", f / 1000);
            else std::snprintf(buf, sizeof buf, "%g", f);
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + 6, y), IM_COL32(255, 255, 255, 160));
            dl->AddText(ImVec2(p0.x + 8, y - 7), IM_COL32(255, 255, 255, 190), buf);
        }
    }
}

void Painter::draw_echo_list() {
    const Params& prm = m_.prm;
    if (!events_valid_ || events_rev_ != m_.revision() || events_prm_ != prm) {
        events_ = m_.events(500);
        events_rev_ = m_.revision();
        events_prm_ = prm;
        events_valid_ = true;
    }
    const bool spec = prm.mapping == 2;
    ImGui::Text("%d event(s) in the paint layer%s", (int)events_.size(),
                events_.size() >= 500 ? " (strongest 500)" : "");
    const float bpm = effective_bpm(prm, m_.host_bpm);
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("events", spec ? 5 : 5, tf, ImVec2(0, 220))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(spec ? "time (s)" : "time (ms)");
    ImGui::TableSetupColumn("beats");
    ImGui::TableSetupColumn(spec ? "pitch (Hz)" : "cell");
    ImGui::TableSetupColumn("level (dB)");
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22.0f);
    ImGui::TableHeadersRow();
    int act = -1, what = 0;  // what: 1 time, 2 level, 3 pitch, 4 delete
    double val = 0.0;
    ImGuiListClipper clip;
    clip.Begin((int)events_.size());
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const Event& e = events_[r];
            ImGui::TableNextRow();
            ImGui::PushID(r);
            const ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            double t = spec ? e.time_s : e.time_s * 1000.0;
            if (ImGui::InputDouble("##t", &t, 0, 0, spec ? "%.3f" : "%.2f", enter)) {
                act = r; what = 1; val = spec ? t : t / 1000.0;
            }
            tip("When this event sounds, counted from the start of the response (pre-delay "
                "included). Type a new time and press Enter to move it there exactly.");
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", e.time_s * bpm / 60.0);
            ImGui::TableNextColumn();
            if (spec) {
                ImGui::SetNextItemWidth(-1);
                double f = e.freq_hz;
                if (ImGui::InputDouble("##f", &f, 0, 0, "%.1f", enter)) { act = r; what = 3; val = f; }
                tip("Pitch of this tone in hertz (440 = A4, 220 = A3, 880 = A5). Type a new "
                    "frequency and press Enter to move it to the nearest row.");
            } else {
                ImGui::Text("%d", e.n);
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            float l = e.level_db;
            if (ImGui::InputFloat("##l", &l, 0, 0, "%.1f", enter)) { act = r; what = 2; val = l; }
            tip("Loudness of this event in dB, relative to the loudest point of the canvas (0 dB). "
                "-6 dB is about half as loud, -20 dB a tenth. Type a value and press Enter.");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) { act = r; what = 4; }
            tip("Delete this event (Undo brings it back).");
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
    if (act >= 0) {
        const Event e = events_[act];
        if (what == 1) m_.event_move_time(e, val);
        else if (what == 2) m_.event_set_level(e, (float)val);
        else if (what == 3) m_.event_move_freq(e, val);
        else m_.event_delete(e);
        events_valid_ = false;
    }
}

// ---------------------------------------------------------------- MIDI
namespace {
bool binding_uses_keys(const MidiMap& m, int action) {
    for (const MidiBinding& b : m.b)
        if (b.on && b.action == action) return true;
    return false;
}

}  // namespace

void Painter::draw_midi_monitor(int lines) {
    const auto now = MidiMapper::Clock::now();
    int shown = 0;
    for (const auto& e : mapper_.monitor) {
        if (shown++ >= lines) break;
        const float age = std::chrono::duration<float>(now - e.t).count();
        const bool unmapped = e.result == "unmapped" || e.result == "MIDI control is off";
        ImGui::PushStyleColor(ImGuiCol_Text, age < 0.6f ? ImGui::ColorConvertU32ToFloat4(col::kAccent)
                                                        : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::TextUnformatted(e.text.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, unmapped ? ImGui::ColorConvertU32ToFloat4(col::kWarn)
                                                      : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("-> %s", e.result.c_str());
        ImGui::PopStyleColor();
    }
}

// Compact panel: on / off, mapping preset, last messages, step cursor.
void Painter::draw_midi_panel() {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("MIDI control")) return;
    ImGui::Checkbox("MIDI control on", &p.midi_on);
    tip("Play and tweak the effect from a MIDI keyboard, pad controller or knob box: keys can paint "
        "notes or steps, knobs and faders can move any setting. What each control does is set by the "
        "mapping below. Plug-in: route the instrument's MIDI to this plug-in's track. App: pick the "
        "MIDI input in the Audio panel.");
    ImGui::SameLine();
    if (ImGui::Button(show_midi_window ? "Close mapping window" : "Mapping window...")) show_midi_window = !show_midi_window;
    tip("Opens the mapping editor: see which control does what, change it, teach the effect a new "
        "knob or key with Learn, and watch every MIDI message as it arrives.");
    ImGui::Text("Mapping: %s (%d bindings)", m_.midi.name.c_str(), (int)m_.midi.b.size());
    midi_preset_sel_ = std::clamp(midi_preset_sel_, 0, midi_preset_count() - 1);
    if (ImGui::BeginCombo("##midipreset", midi_preset_name(midi_preset_sel_))) {
        for (int i = 0; i < midi_preset_count(); ++i) {
            if (ImGui::Selectable(midi_preset_name(i), i == midi_preset_sel_)) midi_preset_sel_ = i;
            tip("%s", midi_preset_help(i));
        }
        ImGui::EndCombo();
    }
    tip("Ready-made mappings for known controllers and general layouts. Hover an entry for what it "
        "does; nothing changes until you press Load mapping.");
    ImGui::SameLine();
    if (ImGui::Button("Load mapping")) {
        m_.midi = midi_preset(midi_preset_sel_);
        mapper_.learn = -1;
        message = std::string("MIDI mapping: ") + m_.midi.name;
    }
    tip("Replace the current mapping with the one chosen on the left.");
    if (p.midi_on && binding_uses_keys(m_.midi, kActKeysPaint)) {
        if (ImGui::SmallButton(p.mapping == 2 ? "Snap notes to semitones" : "Step grid: 16 per row, 1/16 notes"))
            midi_setup_steps(m_);
        tip("Sets the canvas up for playing it from keys. Raster mappings: the canvas becomes a step "
            "sequencer with 16 steps per row, one 1/16 note each at the tempo, and keys place steps. "
            "Spectrogram: rows snap to semitones so every key paints an in-tune pitch.");
        ImGui::Text("Step cursor: %s %d%s", p.mapping == 2 ? "column" : "offset",
                    p.mapping == 2 ? mapper_.cursor_x : mapper_.raster_offset,
                    mapper_.erase_keys ? "  (keys erase)" : "");
    }
    if (p.midi_on && binding_uses_keys(m_.midi, kActKeysPitch)) {
        if (p.mapping == 2) {
            ImGui::TextDisabled("Keys pitch works with the Echoes and Texture mappings.");
        } else {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            const int cols = std::max(1, kc::layout_cols(g, cell_layout(p, m_.fs, m_.host_bpm)));
            const double top = m_.fs / (double)cols;  // spacing of one sample
            const int note = (int)std::floor(69.0 + 12.0 * std::log2(top / 440.0));
            ImGui::TextDisabled("Highest key at %d steps per row: %s (%.0f Hz)", cols, midi_note_name(note).c_str(), top);
            tip("Above this key the canvas plays an octave lower. Fewer steps per row reach higher keys.");
        }
    }
    if (p.midi_on && binding_uses_keys(m_.midi, kActKeysGrab)) {
        if (live_ && !p.live_on) ImGui::TextDisabled("Live mode is off: the keys grab only once it is on.");
        if (mapper_.frozen()) ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.8f, 1.0f), "Snapshot frozen");
    }
    if (mapper_.received == 0) {
        ImGui::TextDisabled("No MIDI received yet.");
        tip("Check that the instrument's MIDI reaches this %s: the monitor in the mapping "
            "window lists every message that arrives.",
            live_ ? "plug-in / app" : "window");
    } else {
        ImGui::TextDisabled("%u MIDI messages received; last:", mapper_.received);
        draw_midi_monitor(3);
    }
    if (!mapper_.last_action.empty()) ImGui::TextWrapped("Last action: %s", mapper_.last_action.c_str());
}

// The full mapping editor and MIDI monitor.
void Painter::draw_midi_window() {
    Params& p = m_.prm;
    MidiMap& mm = m_.midi;
    ImGui::SetNextWindowSize(ImVec2(1040, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60, 60), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("MIDI mapping", &show_midi_window)) {
        ImGui::End();
        return;
    }
    const auto now = MidiMapper::Clock::now();
    // ---- top row: on / preset / name / share
    ImGui::Checkbox("MIDI control on", &p.midi_on);
    tip("Let the bindings below act on incoming MIDI. Off: messages still show in the monitor but do "
        "nothing.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260);
    midi_preset_sel_ = std::clamp(midi_preset_sel_, 0, midi_preset_count() - 1);
    if (ImGui::BeginCombo("##preset", midi_preset_name(midi_preset_sel_))) {
        for (int i = 0; i < midi_preset_count(); ++i) {
            if (ImGui::Selectable(midi_preset_name(i), i == midi_preset_sel_)) midi_preset_sel_ = i;
            tip("%s", midi_preset_help(i));
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Load preset")) {
        mm = midi_preset(midi_preset_sel_);
        mapper_.learn = -1;
        message = std::string("MIDI mapping: ") + mm.name;
    }
    tip("Replaces the bindings below. Known instruments are presets; any other "
        "instrument works by learning its controls.");
    char name[64];
    std::snprintf(name, sizeof name, "%s", mm.name.c_str());
    ImGui::SetNextItemWidth(260);
    if (ImGui::InputText("Mapping name", name, sizeof name)) mm.name = name;
    tip("A name for this mapping, shown in the MIDI panel and carried in shared texts and presets.");
    ImGui::SameLine();
    if (ImGui::Button("Copy as text")) {
        const std::string t = midi_map_to_text(mm);
        ImGui::SetClipboardText(t.c_str());
        message = "MIDI mapping copied (" + std::to_string(t.size()) + " characters, starts KSM1:)";
    }
    tip("The mapping alone as one line of text to paste into a chat. Saved presets "
        "and KSC2: preset texts carry the mapping too.");
    ImGui::SameLine();
    if (ImGui::Button("Paste")) {
        const char* clip = ImGui::GetClipboardText();
        std::string err;
        MidiMap in;
        if (clip && midi_map_from_text(clip, in, err)) {
            mm = in;
            mapper_.learn = -1;
            message = "pasted MIDI mapping " + mm.name;
        } else {
            message = clip ? err : "the clipboard is empty";
        }
    }
    tip("Load a mapping someone shared as text (one line starting KSM1:). Copy it first, then press "
        "this. Replaces the bindings below.");

    // ---- add / learn
    if (ImGui::Button("+ Add binding")) mm.b.push_back(midi_binding_for(kSrcCC, 1, kActNone));
    tip("Adds an empty row to fill in by hand: pick its Source, number, channel and Action. "
        "'Learn a new control' is usually quicker.");
    ImGui::SameLine();
    if (ImGui::Button("+ Learn a new control")) {
        mm.b.push_back(midi_binding_for(kSrcCC, 1, kActNone));
        mapper_.learn = (int)mm.b.size() - 1;
    }
    tip("Adds a row and waits for the next knob, key, pad, strip or button you move; "
        "then pick what it does in the Action column.");
    ImGui::SameLine();
    if (mapper_.learn >= 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Learning row %d: move a control on your instrument...",
                           mapper_.learn + 1);
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel")) mapper_.learn = -1;
    } else {
        ImGui::TextDisabled("Rows light up when their control moves. Hover a column for help.");
    }

    // ---- bindings table
    const float monitor_h = 190.0f;
    const float table_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - monitor_h);
    int remove = -1, move_up = -1;
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY |
                               ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("bindings", 9, tf, ImVec2(0, table_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("On");
        ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 118);
        ImGui::TableSetupColumn("Number / keys", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("Ch", ImGuiTableColumnFlags_WidthFixed, 68);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Range / root", ImGuiTableColumnFlags_WidthFixed, 160);
        ImGui::TableSetupColumn("Inv");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableHeadersRow();
        for (int i = 0; i < (int)mm.b.size(); ++i) {
            MidiBinding& b = mm.b[i];
            const MidiActionInfo& info = midi_action_info(b.action);
            ImGui::PushID(i);
            ImGui::TableNextRow();
            float act = 0.0f, val = 0.0f;
            if (i < (int)mapper_.moved.size() && mapper_.moved[i] != MidiMapper::Clock::time_point()) {
                act = std::clamp(1.0f - std::chrono::duration<float>(now - mapper_.moved[i]).count() / 0.8f, 0.0f, 1.0f);
                val = mapper_.value[i];
            }
            if (mapper_.learn == i)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(92, 74, 28, 255));
            else if (act > 0.0f)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(56, 209, 224, (int)(20 + 70 * act)));
            // #
            ImGui::TableNextColumn();
            ImGui::Text("%d", i + 1);
            // On
            ImGui::TableNextColumn();
            ImGui::Checkbox("##on", &b.on);
            tip("Turn this binding on or off without deleting it.");
            // Source
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##src", midi_source_name(b.src))) {
                static const char* src_help[kSrcCount] = {
                    "Every key in a range: what the keys play (or any setting, by velocity).",
                    "One key or pad: a button, or its velocity for a setting.",
                    "A knob, fader, wheel, pedal or button sending a control change.",
                    "Pitch bend wheel or strip: the centre is the middle of the range.",
                    "Channel or key aftertouch (pressure).",
                    "The velocity of every note not taken by a Note row.",
                    "Program change: one program (a button) or any (the number is the value).",
                    "MIDI Start / Continue, or the host starting to play (plug-in).",
                    "MIDI Stop, or the host stopping (plug-in).",
                    "The host's record button (plug-in)."};
                for (int s = 0; s < kSrcCount; ++s)
                    if (ImGui::Selectable(midi_source_name(s), s == b.src) && s != b.src) {
                        b.src = s;
                        if (s == kSrcKeys) {
                            b.num = 0;
                            b.num2 = 127;
                        } else if (s == kSrcNote) {
                            b.num = b.num2 = std::clamp(b.num, 0, 127);
                        } else if (s == kSrcProgram) {
                            b.num = b.num2 = -1;
                        }
                    } else {
                        tip("%s", src_help[s]);
                    }
                ImGui::EndCombo();
            }
            // Number / keys
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (b.src == kSrcKeys) {
                ImGui::DragIntRange2("##keys", &b.num, &b.num2, 0.2f, 0, 127, "%d", "%d");
                tip("This row listens to keys %s to %s (C3 = 60). Drag either number to change the range, e.g. "
                    "to split the keyboard so the left hand does one thing and the right hand another.",
                    midi_note_name(b.num).c_str(), midi_note_name(b.num2).c_str());
            } else if (b.src == kSrcNote || b.src == kSrcCC) {
                char fmt[32];
                if (b.src == kSrcNote) std::snprintf(fmt, sizeof fmt, "%%d  %s", midi_note_name(b.num).c_str());
                else std::snprintf(fmt, sizeof fmt, "CC %%d");
                if (ImGui::DragInt("##num", &b.num, 0.2f, 0, 127, fmt)) b.num2 = b.num;
                tip(b.src == kSrcNote ? "Which key or pad this row listens to (C3 = 60). Drag to change, "
                                        "or press Learn and hit the key."
                                      : "Which controller number (CC) this row listens to. Every knob or "
                                        "fader sends its own number; press Learn and move it to fill this in.");
            } else if (b.src == kSrcProgram) {
                ImGui::DragInt("##num", &b.num, 0.2f, -1, 127, b.num < 0 ? "any" : "%d");
                tip("-1 = any program: the program number becomes the value (0..127). "
                    "Otherwise this program change is a button press. Numbers count from 0 "
                    "(the monitor shows them from 1).");
                b.num2 = b.num;
            } else {
                ImGui::TextDisabled("-");
            }
            // Channel
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            char ch[8];
            std::snprintf(ch, sizeof ch, b.chan < 0 ? "any" : "%d", b.chan + 1);
            if (ImGui::BeginCombo("##ch", ch, ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("any", b.chan < 0)) b.chan = -1;
                for (int c = 0; c < 16; ++c) {
                    std::snprintf(ch, sizeof ch, "%d", c + 1);
                    if (ImGui::Selectable(ch, b.chan == c)) b.chan = c;
                }
                ImGui::EndCombo();
            }
            tip("MIDI channel (1-16) this row listens to. 'any' reacts on all channels; pick one when "
                "several instruments share the same MIDI input.");
            // Action
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##act", info.name, ImGuiComboFlags_HeightLargest)) {
                const char* group = nullptr;
                for (int a = 0; a < kActCount; ++a) {
                    const MidiActionInfo& ai = midi_action_info(a);
                    if (a > 0 && (!group || std::strcmp(group, ai.group) != 0)) {
                        group = ai.group;
                        ImGui::SeparatorText(group);
                    }
                    if (ImGui::Selectable(ai.name, a == b.action) && a != b.action) {
                        b.action = a;
                        b.lo = ai.lo;
                        b.hi = ai.hi;
                        b.invert = false;
                        if (ai.kind == kKindKeys && b.src != kSrcKeys) {
                            b.src = kSrcKeys;
                            b.num = 0;
                            b.num2 = 127;
                        }
                    }
                    if (ai.help[0]) tip("%s", ai.help);
                }
                ImGui::EndCombo();
            }
            if (info.help[0]) tip("%s", info.help);
            // Range / root
            ImGui::TableNextColumn();
            if (info.kind == kKindValue) {
                const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                const float span = std::max(std::fabs(info.hi - info.lo), 1e-3f);
                const float sp = span / 300.0f;
                char fmt[24];
                const char* f = span < 5.0f ? "%.2f" : span < 100.0f ? "%.1f" : "%.0f";
                ImGui::SetNextItemWidth(w);
                ImGui::DragFloat("##lo", &b.lo, sp, 0.0f, 0.0f, f);
                tip("Setting value when the control is at its lowest (knob fully down, softest velocity), in %s.", info.unit);
                ImGui::SameLine();
                std::snprintf(fmt, sizeof fmt, "%s %s", f, info.unit[0] == '#' ? "" : info.unit);
                ImGui::SetNextItemWidth(w);
                ImGui::DragFloat("##hi", &b.hi, sp, 0.0f, 0.0f, fmt);
                tip("Setting value when the control is at its highest (Inv flips the direction).%s",
                    info.log ? " In between, the value changes exponentially, which feels even for "
                               "times and frequencies." : "");
            } else if (b.action == kActKeysPitch) {
                int tr = (int)std::lround(b.lo);
                ImGui::SetNextItemWidth(-1);
                if (ImGui::DragInt("##tr", &tr, 0.2f, -48, 48, "transpose %+d")) b.lo = (float)tr;
                tip("Semitones added to every key (12 = an octave up). 0: A4 plays 440 Hz.");
            } else if (info.kind == kKindKeys) {
                int root = (int)std::lround(b.lo);
                char fmt[32];
                std::snprintf(fmt, sizeof fmt, "root %%d  %s", midi_note_name(root).c_str());
                ImGui::SetNextItemWidth(-1);
                if (ImGui::DragInt("##root", &root, 0.2f, 0, 127, fmt)) b.lo = (float)root;
                tip(b.action == kActKeysGrab ? "The key that plays the snapshot as heard."
                                             : "The key that paints step 0 (raster).");
            } else {
                ImGui::TextDisabled(info.kind == kKindTrigger ? "button" : info.kind == kKindHold ? "hold"
                                    : info.kind == kKindFlick ? "flick" : "-");
            }
            // Invert
            ImGui::TableNextColumn();
            if (info.kind != kKindKeys && info.kind != kKindNone) {
                ImGui::Checkbox("##inv", &b.invert);
                tip("Invert: the control works upside down (knob or fader fully up gives the bottom "
                    "of the range).");
            }
            // Activity, learn, order, delete
            ImGui::TableNextColumn();
            {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 q = ImGui::GetCursorScreenPos();
                const float bw = 26.0f, bh = ImGui::GetFrameHeight();
                dl->AddRectFilled(q, ImVec2(q.x + bw, q.y + bh), col::kFilm);
                dl->AddRectFilled(ImVec2(q.x, q.y + bh * (1.0f - val)), ImVec2(q.x + bw, q.y + bh),
                                  col::mix(col::kFilmDim, col::kTrace, act));
                ImGui::Dummy(ImVec2(bw, bh));
                tip("The last value this control sent: a quick check that the right knob or key is bound.");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(mapper_.learn == i ? "..." : "Learn")) mapper_.learn = mapper_.learn == i ? -1 : i;
            tip("Press, then move a knob, key, pad or fader on your instrument: it becomes this row's source.");
            ImGui::SameLine();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up)) move_up = i;
            ImGui::EndDisabled();
            tip("Move this binding one row up.");
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) remove = i;
            tip("Delete this binding.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        mm.b.erase(mm.b.begin() + remove);
        if (mapper_.learn == remove) mapper_.learn = -1;
        else if (mapper_.learn > remove) --mapper_.learn;
    }
    if (move_up > 0) {
        std::swap(mm.b[move_up], mm.b[move_up - 1]);
        if (mapper_.learn == move_up) --mapper_.learn;
        else if (mapper_.learn == move_up - 1) ++mapper_.learn;
    }

    // ---- monitor
    ImGui::SeparatorText("MIDI monitor");
    ImGui::Checkbox("Pause", &mapper_.monitor_paused);
    tip("Freeze the list so you can read it; MIDI control keeps working meanwhile.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) mapper_.monitor.clear();
    tip("Empty the message list.");
    ImGui::SameLine();
    ImGui::TextDisabled("%u messages received. Every message is listed, MIDI control on or off.", mapper_.received);
    if (ImGui::BeginTable("monitor", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
                          ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Age", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthFixed, 280);
        ImGui::TableSetupColumn("What it did", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        if (mapper_.monitor.empty()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Nothing yet.");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("If keys and knobs show nothing here, the MIDI does not reach the %s: check the "
                                "track's MIDI input / monitoring in the DAW, or the input in the Audio panel.",
                                live_ ? "plug-in or app" : "window");
        }
        for (const auto& e : mapper_.monitor) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%.1f s", std::chrono::duration<float>(now - e.t).count());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.text.c_str());
            ImGui::TableNextColumn();
            const bool unmapped = e.result == "unmapped" || e.result == "MIDI control is off";
            if (unmapped) ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1.0f), "%s", e.result.c_str());
            else ImGui::TextWrapped("%s", e.result.c_str());
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void Painter::draw_live_panel(float fs) {
    Params& p = m_.prm;
    if (!ImGui::CollapsingHeader("Live impulse response (sidechain)")) return;
    ImGui::Checkbox("Use the sidechain as the impulse response", &p.live_on);
    tip("Use a second sound as the 'room' instead of the canvas. The effect keeps grabbing the last "
        "moments of the second sound (a snapshot) and plays your main audio through it, so the main "
        "sound takes on the second one's tone, rhythm and texture: drums through a vocal, a pad "
        "through rain, a voice through a synth. In a DAW, send the second track to this plug-in's "
        "sidechain input. Turn off to go back to the canvas.");
    if (!live_sources_.empty()) {
        std::vector<const char*> names;
        for (const std::string& s : live_sources_) names.push_back(s.c_str());
        ImGui::Combo("Source", &p.live_source, names.data(), (int)names.size());
        tip("Where the second sound comes from: the plug-in's sidechain input, an input channel of "
            "your audio interface, or an audio file, depending on what this host offers.");
    }
    ImGui::SliderFloat("Window (ms)", &p.live_window_ms, 10.0f, 1000.0f * kLiveMaxWindowS, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How much of the most recent second sound each snapshot holds, which is also how long the "
        "effect rings after each note. Short (10-50 ms): the main sound takes on the second sound's "
        "tone colour and stays tight and rhythmic. Long (0.5-2 s): smeared, reverb-like washes made "
        "of the second sound. Long windows also cost more CPU in Instant mode.");
    const bool instant = instant_block_ > 0 && p.live_instant;
    if (instant_block_ > 0) {
        ImGui::Checkbox("Instant (follows within ~1 ms)", &p.live_instant);
        tip("Follows the second sound almost immediately: a hit on the sidechain is heard in the "
            "effect about 1 ms later, instead of tens of milliseconds with Update and Crossfade. A "
            "fresh snapshot replaces the old one every few audio blocks, computed right in the "
            "audio engine. Best for tight, rhythmic cross-synthesis. Costs much more CPU, growing "
            "with Window: a few percent of a core at 50 ms, roughly a sixth to a third of a core at "
            "2 s.");
        if (p.live_instant) {
            static const int kEvery[4] = {2, 4, 8, 16};
            int sel = 0;
            for (int i = 0; i < 4; ++i)
                if (p.live_instant_blocks >= kEvery[i]) sel = i;
            char cur[64];
            std::snprintf(cur, sizeof cur, "every %d blocks (%.2f ms)", kEvery[sel],
                          1000.0f * kEvery[sel] * instant_block_ / std::max(fs, 1.0f));
            if (ImGui::BeginCombo("Snapshots", cur)) {
                for (int i = 0; i < 4; ++i) {
                    char it[64];
                    std::snprintf(it, sizeof it, "every %d blocks (%.2f ms)", kEvery[i],
                                  1000.0f * kEvery[i] * instant_block_ / std::max(fs, 1.0f));
                    if (ImGui::Selectable(it, sel == i)) p.live_instant_blocks = kEvery[i];
                }
                ImGui::EndCombo();
            }
            tip("How often Instant mode takes a new snapshot. Fewer blocks: follows the second "
                "sound faster. More blocks: smoother and about half the CPU at 8 compared with 2; "
                "use more if you hear a buzzing or 'zipper' texture from the constant updates. Each "
                "snapshot fades in over all but one of its blocks.");
        }
    }
    ImGui::BeginDisabled(instant);
    ImGui::SliderFloat("Update (ms)", &p.live_update_ms, 10.0f, 2000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How often a new snapshot of the second sound is taken. Short: the effect follows the "
        "second sound closely. Long: it changes in steps, holding each 'room' for a while, which "
        "can be used rhythmically. A new snapshot always waits for the previous crossfade to "
        "finish. (Greyed out in Instant mode.)");
    ImGui::SliderFloat("Crossfade (ms)", &p.live_fade_ms, 3.0f, 1000.0f, "%.0f",
                       ImGuiSliderFlags_Logarithmic);
    tip("How long the change from one snapshot to the next takes. Short: quick, possibly audible "
        "switching. Long: smooth morphing between snapshots, but each change arrives later.");
    ImGui::Checkbox("Equal-power crossfade", &p.live_equal_power);
    tip("Shape of the crossfade. On: the loudness stays steady while moving between two quite "
        "different snapshots. Off (linear): the level dips by about 3 dB halfway through each fade, "
        "which is fine when one snapshot is much like the next.");
    ImGui::EndDisabled();
    ImGui::SliderFloat("Edge fade (ms)", &p.live_edge_ms, 0.0f, 50.0f, "%.1f");
    tip("Fades each snapshot in and out at its ends, so the piece cut from the second sound doesn't "
        "start or stop with a click. 0 = hard cut: punchier, but can tick.");
    ImGui::SliderFloat("Silence gate (dB)", &p.live_gate_db, -100.0f, -10.0f, "%.0f");
    tip("If the second sound stays below this level for the whole window, it counts as silent and "
        "the choice below applies. Raise it to ignore hiss, hum or bleed; lower it to keep very "
        "quiet sounds. 0 dB is full scale, so -60 dB is very quiet.");
    int mute = p.live_mute ? 1 : 0;
    ImGui::TextUnformatted("When the sidechain is silent:");
    ImGui::RadioButton("Hold the last response", &mute, 0);
    tip("Keep using the last snapshot while the second sound is silent, so the effect keeps sounding.");
    ImGui::SameLine();
    ImGui::RadioButton("Mute", &mute, 1);
    tip("The effect goes silent while the second sound is silent and only sounds when it plays, "
        "like a gate keyed by the sidechain.");
    p.live_mute = mute == 1;
    const float block_ms = 1000.0f * 128.0f / std::max(fs, 1.0f);
    if (!instant && p.live_update_ms < p.live_fade_ms + block_ms)
        ImGui::TextDisabled("Updates come every %.0f ms (fade + load).", p.live_fade_ms + block_ms);
    if (live_meter_) {
        ImGui::ProgressBar(std::min(1.0f, live_meter_()), ImVec2(ImGui::CalcItemWidth(), 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("sidechain");
    }
    if (p.live_on && live_) {
        const float rms = live_->window_rms();
        ImGui::Text("%s (window %.0f dBFS)", live_status_text(live_->status()),
                    rms > 0.0f ? 20.0f * std::log10(rms) : -120.0f);
    }
}

void Painter::draw_panels(float fs) {
    Params& prm = m_.prm;
    BrushSettings& br = m_.brush;
    const float host = worker_.host_bpm();
    auto tempo_controls = [&] {
        const int divs[] = {4, 8, 16, 32};
        const char* dn[] = {"1/4", "1/8", "1/16", "1/32"};
        int di = 2;
        for (int k = 0; k < 4; ++k) if (divs[k] == prm.note_div) di = k;
        if (ImGui::Combo("Note", &di, dn, 4)) prm.note_div = divs[di];
        tip(prm.mapping == 2
                ? "Length of one step of the beat grid drawn over the spectrogram, as a note value at "
                  "the tempo: 1/4 = one beat, 1/8 = half a beat, 1/16 = a quarter beat."
                : "Time from one cell to the next, as a note value at the tempo: 1/4 = one beat, "
                  "1/8 = half a beat, 1/16 = a quarter beat. Every painted cell then lands on the "
                  "song's rhythmic grid, like steps in a step sequencer.");
        ImGui::SameLine();
        ImGui::Checkbox("Triplet", &prm.triplet);
        tip("Make the note value a triplet: 2/3 as long, three in the time of two.");
        const bool use_host = prm.follow_host && host > 0.0f;
        ImGui::BeginDisabled(use_host);
        float shown = use_host ? host : prm.bpm;
        if (ImGui::InputFloat("BPM", &shown, 1.0f, 10.0f, "%.1f") && !use_host)
            prm.bpm = std::clamp(shown, 20.0f, 400.0f);
        ImGui::EndDisabled();
        tip("Tempo in beats per minute for the note values (20-400). Greyed out while the host's "
            "tempo is followed.");
        if (host > 0.0f) {
            ImGui::Checkbox("Follow host tempo", &prm.follow_host);
            tip("Use the DAW project's tempo, and follow its tempo changes, instead of the BPM box.");
        }
    };
    if (ImGui::CollapsingHeader("K-space to impulse response", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* maps[] = {"Raster, linear order", "Raster, centric order",
                              "Spectrogram (additive)", "Sonified (clip 5)"};
        ImGui::Combo("Mapping", &prm.mapping, maps, 4);
        tip("How the picture becomes sound. The result is the impulse response: the 'room' or echo "
            "pattern your audio is played through, as in a convolution reverb.\n\n"
            "Raster, linear order: the canvas is read like a page of text, row by row from the top, "
            "each cell one moment in time. A painted dot is one echo at one delay, like a tap on a "
            "multi-tap delay.\n\n"
            "Raster, centric order: the same, but rows are read from the middle outwards (centre "
            "row, then one above, one below, ...). The bright centre of MRI data then comes first, "
            "so the loud part lands at the start.\n\n"
            "Spectrogram: the canvas is a picture of sound. Left to right is time, bottom to top is "
            "pitch, brightness is loudness. Horizontal lines ring as tones, like a piano roll.\n\n"
            "Sonified (clip 5): the raster reading made audible as texture: loudness evened out, "
            "slowed down and shifted up in pitch.");
        if (prm.mapping == 3) {
            ImGui::TextWrapped("Complex raster, magnitude companded, stretched, and moved onto a "
                               "carrier: y = Re{ s e^(j 2 pi fc t) }.");
            ImGui::SliderFloat("Compander exponent", &prm.son_gamma, 0.05f, 1.0f, "%.2f");
            tip("Evens out loud and quiet parts before playback. 1 = untouched: the very loud centre "
                "of the data dominates and the rest is barely audible. Lower values lift quiet detail "
                "towards the loud parts, like heavy compression. 0.35 is the original clip's setting; "
                "0.05 makes nearly everything equally loud.");
            ImGui::SliderInt("Stretch (x)", &prm.son_stretch, 1, 8);
            tip("Slows the read-out down by this factor, filling in smoothly between cells. The "
                "response gets longer and its raw content lower in pitch, like playing a sample at "
                "slower speed. 1 = no stretch.");
            ImGui::SliderFloat("Carrier (Hz)", &prm.son_carrier, 0.0f, 16000.0f, "%.0f");
            tip("Shifts the whole sound up in frequency by this amount, ring-modulator style, so the "
                "low rumble of the raw data becomes a brighter, audible texture centred around this "
                "pitch. 0 = no shift.");
            ImGui::Checkbox("Centric line order", &prm.son_centric);
            tip("Read the rows from the middle outwards instead of top to bottom, so the loud centre "
                "of the data comes first.");
            if (ImGui::Button("Match clip 5")) {
                prm.son_gamma = 0.35f;
                prm.son_stretch = 4;
                prm.son_carrier = 5600.0f;
                prm.son_centric = false;
                prm.max_len_s = 10.0f;
                prm.cells_per_row = 256;
                prm.tempo_sync = false;
                prm.cell_samples = 1.0f;
            }
            tip("Set these controls (and cell spacing and maximum length) to the values of clip 5 "
                "on the 'MRI k-space as sound' page that this mapping recreates.");
        } else if (prm.mapping < 2) {
            ImGui::TextWrapped("Lines laid end to end, real part. One cell = one echo.");
        } else {
            ImGui::TextWrapped("x = time, y = pitch (log scale, low at the bottom). Horizontal "
                               "strokes ring as tones.");
            ImGui::SliderFloat("Duration (s)", &prm.spec_duration_s, 0.05f, 10.0f, "%.2f");
            tip("How long the canvas lasts from its left edge to its right edge, which is the length "
                "of the response. Longer: everything you painted plays out more slowly.");
            ImGui::SliderFloat("Lowest (Hz)", &prm.spec_fmin, 20.0f, 1000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            tip("Pitch of the bottom row (55 Hz = A1, 110 = A2, 220 = A3). The rows in between are "
                "spaced evenly in musical pitch, as on a keyboard. A narrower range gives more rows "
                "per octave, so finer pitch steps.");
            ImGui::SliderFloat("Highest (Hz)", &prm.spec_fmax, 200.0f, 16000.0f, "%.0f",
                               ImGuiSliderFlags_Logarithmic);
            tip("Pitch of the top row (1760 Hz = A6, 7040 Hz = A8). Very high values add air and "
                "sizzle; lower values keep the result darker.");
            ImGui::Checkbox("Snap rows to semitones", &prm.spec_snap);
            tip("Tune every row to the nearest note of the usual 12-note scale (A4 = 440 Hz), so "
                "painted lines play in tune instead of at in-between pitches. Neighbouring rows may "
                "then share a note.");
            ImGui::SliderFloat("Row threshold", &prm.spec_threshold, 0.0f, 0.5f, "%.3f");
            tip("Rows quieter than this fraction of the loudest row stay silent. Raise it to clean "
                "up faint haze from the background or soft brush edges; 0 plays everything. 0.02 "
                "drops rows more than about 34 dB below the loudest, 0.1 about 20 dB.");
            ImGui::SeparatorText("Beat grid");
            tempo_controls();
            ImGui::Checkbox("Snap strokes to the grid", &br.beat_snap);
            tip("Brush strokes fill whole grid steps in time, so painted notes start and stop exactly "
                "on the beat grid, like quantising in a piano roll.");
        }
        if (prm.mapping != 2) {
            ImGui::SeparatorText("Cell spacing");
            const int cprs[] = {16, 32, 64, 128, 256};
            const char* cn[] = {"16", "32", "64", "128", "256"};
            int ci = 4;
            for (int k = 0; k < 5; ++k) if (cprs[k] == prm.cells_per_row) ci = k;
            if (ImGui::Combo("Cells per row", &ci, cn, 5)) prm.cells_per_row = cprs[ci];
            tip("How finely the canvas is cut into time steps. 256 = every pixel is its own echo "
                "(65,536 possible echoes). Fewer cells = bigger blocks, each becoming one echo at the "
                "average of what is painted inside it. With 16 cells per row and Tempo spacing the "
                "canvas works like a 16-step sequencer: each row is one bar of 1/16 notes.");
            int mode = prm.tempo_sync ? 1 : 0;
            ImGui::RadioButton("Free", &mode, 0);
            tip("Set the time between cells freely, in samples (shown in milliseconds too), "
                "independent of the song's tempo.");
            ImGui::SameLine();
            ImGui::RadioButton("Tempo", &mode, 1);
            tip("Each cell lasts one note value at the tempo, so echoes fall on the beat grid of "
                "your song.");
            prm.tempo_sync = mode == 1;
            if (!prm.tempo_sync) {
                const float hi = std::max(1.0f, 0.1f * fs);
                char fmt[64];
                std::snprintf(fmt, sizeof fmt, "%%.1f (%.2f ms)", 1000.0 * prm.cell_samples / fs);
                ImGui::SliderFloat("Samples per cell", &prm.cell_samples, 1.0f, hi, fmt,
                                   ImGuiSliderFlags_Logarithmic);
                tip("Time from one cell to the next. At 1 sample the whole canvas plays as one dense "
                    "burst (256 x 256 cells at 48 kHz last about 1.4 s), heard as a tone or noisy "
                    "reverb. Larger values spread the cells into separate echoes, rhythms or grains. "
                    "48 samples = 1 ms at 48 kHz.");
                prm.cell_samples = std::clamp(prm.cell_samples, 1.0f, hi);
            } else {
                tempo_controls();
            }
            const float per = cell_period(prm, fs, host);
            ImGui::Text("One cell = %.2f ms%s", 1000.0 * per / fs,
                        prm.mapping == 3 && per > cell_spacing(prm, fs, host) ? " (the stretch)" : "");
            ImGui::SliderFloat("Max length (s)", &prm.max_len_s, 0.05f, kMaxIrSamples / std::max(fs, 1.0f), "%.2f");
            tip("Cuts the response off after this long. With wide cell spacing a full canvas can last "
                "minutes; this keeps it to a useful length (at most about 11 s at 48 kHz). The line "
                "below tells you when part of the canvas is cut away.");
            const IrSpan sp = ir_span(prm, fs, host);
            if (sp.kept + 0.5 < sp.full)
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "canvas covers %.2f s, last %.2f s cut",
                                   sp.full / fs, (sp.full - sp.kept) / fs);
            else
                ImGui::TextDisabled("canvas covers %.2f s", sp.full / fs);
        }
        ImGui::Separator();
        ImGui::SliderFloat("Decay (s, 0 = off)", &prm.decay_s, 0.0f, 3.0f, "%.2f");
        tip("Fades the whole response out over time, like making a room more absorbent. After this "
            "many seconds the level is down to about a third (-8.7 dB); after about 7 times as long "
            "it is practically silent. 0 = no fade: late echoes stay as loud as you painted them.");
        ImGui::SliderFloat("Pre-delay (ms)", &prm.predelay_ms, 0.0f, 250.0f, "%.0f");
        tip("Silence before the response starts, like the gap before a reverb's first reflection. "
            "Every echo moves later by this much, which separates the dry sound from the effect.");
        ImGui::Checkbox("Apply automatically", &auto_apply_);
        tip("Rebuild the sound as you paint and change settings. Turn off to make several changes and "
            "then hear them all at once with Apply.");
        if (!auto_apply_) {
            ImGui::SameLine();
            if (ImGui::Button("Apply")) post_now(fs);
            tip("Rebuild the response from the current canvas and settings now.");
        }
    }
    if (ImGui::CollapsingHeader("Brush", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginCombo("Brush type", brush_name(br.type))) {
            for (int t = 0; t < kBrushTypes; ++t)
                if (ImGui::Selectable(brush_name(t), br.type == t)) br.type = t;
            ImGui::EndCombo();
        }
        tip("Round: a soft or hard disc. Spatter: random dots. Fading line: each step quieter than "
            "the last, an echo train. Harmonic: a note with its overtones (spectrogram). Chord / "
            "scale: several pitches at once (spectrogram). Comb: parallel copies of the stroke. "
            "Image stamp: paints a picture, its brightness as loudness.");
        switch (br.type) {
            case kSpatter:
                ImGui::SliderInt("Dots per step", &br.spatter_density, 1, 50);
                tip("How many random dots each bit of the stroke drops. More = denser texture: more "
                    "random echoes in the raster mappings, more grains in the spectrogram.");
                ImGui::SliderFloat("Dot size (cells)", &br.spatter_dot, 0.5f, 5.0f, "%.1f");
                tip("Radius of each dot in canvas cells. Small dots are single echoes or short grains; "
                    "bigger ones are little clusters.");
                ImGui::SliderFloat("Level jitter (dB)", &br.spatter_jitter_db, 0.0f, 30.0f, "%.0f");
                tip("Random loudness change per dot. 0 = all dots equally loud; 30 = some far quieter "
                    "than others, for a more natural, uneven texture.");
                ImGui::InputInt("Seed", &br.spatter_seed);
                tip("Number that picks the random pattern. The same seed gives the same spatter again; "
                    "change it for a new pattern.");
                ImGui::TextDisabled("Raster: sparse random echoes. Spectrogram: grains.");
                break;
            case kFadeLine:
                ImGui::SliderFloat("Fade per cell (dB)", &br.fade_db, 0.0f, 12.0f, "%.1f");
                tip("How much quieter each cell gets along the stroke. Drawn along a row in a raster "
                    "mapping this is a classic feedback-delay echo train: each repeat this many dB "
                    "softer than the one before. 0 = no fade; 6 dB = each echo about half as loud.");
                ImGui::TextDisabled("Along a row: a feedback-delay echo train, g = %.3f per cell.",
                                    std::pow(10.0f, -br.fade_db / 20.0f));
                break;
            case kHarmonic:
                ImGui::SliderFloat("Roll-off p", &br.harm_rolloff, 0.0f, 3.0f, "%.2f");
                tip("How fast the overtones get quieter: overtone k plays at 1/k^p of the "
                    "fundamental's level. 0 = all overtones equally loud (bright, buzzy); 1 = "
                    "sawtooth-like; 2 = soft and mellow; 3 = close to a pure tone.");
                ImGui::Checkbox("Odd harmonics only", &br.harm_odd);
                tip("Leave out the even overtones (2nd, 4th, 6th...) for a hollow, clarinet-like "
                    "tone. With roll-off 1 this is a square wave's spectrum, with 2 a triangle's.");
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kChord:
                if (ImGui::BeginCombo("Chord / scale", chord_name(br.chord))) {
                    for (int c = 0; c < kChordPresets; ++c)
                        if (ImGui::Selectable(chord_name(c), br.chord == c)) br.chord = c;
                    ImGui::EndCombo();
                }
                tip("Which pitches the brush paints together. The row you click is the root; the "
                    "other notes are stacked above it.");
                if (br.chord == kChordPresets - 1) {
                    ImGui::InputText("Semitones", br.chord_custom, sizeof br.chord_custom);
                    tip("Your own chord or scale: semitone steps above the clicked pitch, separated by "
                        "spaces or commas (0-48, up to 16 notes). 0 4 7 11 = major 7th; 0 3 7 10 14 = "
                        "minor 9th; 0 2 4 7 9 = major pentatonic.");
                }
                if (prm.mapping != 2) ImGui::TextDisabled("Spectrogram mapping only (round brush here).");
                break;
            case kComb:
                ImGui::SliderInt("Lines", &br.comb_count, 2, 16);
                tip("Number of parallel copies of the stroke the brush paints at once.");
                ImGui::SliderFloat("Spacing (cells)", &br.comb_spacing, 1.0f, 64.0f, "%.0f");
                tip("Distance between the copies, in canvas cells. Stacked vertically in the "
                    "spectrogram the copies are pitches a fixed step apart; in a raster mapping each "
                    "copy is the same gesture repeated later in time.");
                ImGui::Checkbox("Offset along x (columns)", &br.comb_columns);
                tip("Place the copies side by side (along x) instead of stacked (along y). In the "
                    "spectrogram that turns them into repeats in time.");
                break;
            case kStamp:
                if (ImGui::Button("Use image view as stamp")) {
                    std::vector<float> s(mag_);
                    const size_t k = (size_t)(0.995 * (s.size() - 1));
                    std::nth_element(s.begin(), s.begin() + k, s.end());
                    const float ref = s[k] > 0.0f ? s[k] : 1.0f;
                    for (size_t i = 0; i < mag_.size(); ++i) s[i] = std::min(1.0f, mag_[i] / ref);
                    m_.set_stamp(s, NX, NY);
                }
                tip("Use the picture currently in the image view (right) as the stamp. Wherever you "
                    "click, its brightness sets how loud each painted cell is.");
                ImGui::TextDisabled(m_.has_stamp() ? "Stamp loaded; brightness sets the level."
                                                   : "No stamp yet (load an image in Layers and files).");
                break;
            default:
                break;
        }
        ImGui::RadioButton("Paint", &brush_mode_, 0);
        tip("The brush adds sound to the canvas.");
        ImGui::SameLine();
        ImGui::RadioButton("Erase", &brush_mode_, 1);
        tip("The brush removes what you painted.");
        ImGui::SameLine();
        ImGui::Checkbox("Erase background too", &br.erase_bg);
        tip("When erasing, also remove the loaded background (phantom, image or file) under the "
            "brush, not just your own paint.");
        ImGui::SliderFloat("Radius (cells)", &br.radius, 0.5f, 40.0f, "%.1f");
        tip("Brush size in canvas cells (the canvas is 256 x 256 cells).");
        ImGui::SliderFloat("Strength", &br.strength, 0.01f, 1.0f, "%.2f");
        tip("How much of the Paint level one stroke lays down. 1 = full level at once; small values "
            "build up gently over several strokes, like an airbrush. One stroke never adds more than "
            "this to a cell, however long you scrub over it.");
        ImGui::SliderFloat("Paint level (dB)", &br.level_db, -80.0f, 0.0f, "%.0f");
        tip("How loud painted cells are, relative to the loudest point of the canvas (0 dB). -6 dB is "
            "about half as loud, -20 dB a tenth. In the raster mappings this is each echo's volume, "
            "in the spectrogram each tone's.");
        ImGui::Checkbox("Hard edge", &br.hard);
        tip("Full level right up to the edge of the brush. Off: a soft, feathered edge that fades out.");
        ImGui::SameLine();
        ImGui::Checkbox("Random phase", &br.random_phase);
        tip("Give each newly painted cell a random phase, i.e. a random starting point in its wave "
            "cycle. On: painted areas sound diffuse and noisy, like a dense reverb, and look grainy in "
            "the image view. Off: all cells start in step, which sounds more clicky, buzzy or tonal.");
        ImGui::Checkbox("Conjugate symmetry (real image)", &br.conj_sym);
        tip("Mirror every edit to the opposite point through the centre of the canvas, which is how "
            "the k-space of a real photo or scan is built. Keeps the image view a clean picture; in "
            "the raster mappings every painted echo gets a mirrored twin somewhere else in time.");
        if (ImGui::SliderFloat("Display floor (dB)", &br.floor_db, 20.0f, 140.0f, "%.0f"))
            view_dirty_ = true;
        tip("How deep the canvas display goes: anything more than this many dB below the loudest "
            "point shows as black. Raise it to see fainter detail. It also counts as the level of an "
            "empty cell: soft brush edges and low Strength fade up from it, so a deeper floor makes "
            "them quieter. And it sets how quiet an event can be and still appear in the Echo list.");
    }
    if (ImGui::CollapsingHeader("Layers and files", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(prm.painted_only);
        ImGui::SliderFloat("Background level", &prm.bg_level, 0.0f, 1.0f, "%.2f");
        tip("Volume of the loaded background (phantom, image or .cfl data) under your paint. 1 = full; "
            "0 = silent, so you hear only what you painted on top.");
        ImGui::EndDisabled();
        ImGui::Checkbox("Painted only", &prm.painted_only);
        tip("Hear and see only what you painted, as if Background level were 0. Handy for checking "
            "your own strokes against a busy background.");
        if (ImGui::Button("Clear paint")) {
            m_.push_undo();
            m_.clear_paint();
        }
        tip("Remove everything you painted and keep the background. Undo brings it back.");
        ImGui::SameLine();
        if (ImGui::Button("Clear background")) {
            m_.push_undo();
            m_.clear_background();
        }
        tip("Remove the loaded background and keep your paint. Undo brings it back.");
        ImGui::SameLine();
        if (ImGui::Button("Phantom")) {
            m_.push_undo();
            m_.load_phantom();
        }
        tip("Load the Shepp-Logan phantom as the background: the standard synthetic 'head scan' used "
            "to test MRI systems. A rich starting texture to paint over.");
        ImGui::InputText("K-space file", cfl_path_, sizeof cfl_path_);
        tip("Path to a .cfl file: raw MRI scan data (k-space), as written by the BART toolbox or this "
            "app. Load it below to use real scan data as the background.");
        ImGui::InputInt("Coil", &cfl_coil_);
        tip("Scans made with several receiver coils store one dataset per coil. Pick which one to "
            "load (0 = the first).");
        if (ImGui::Button("Load .cfl as background")) load_cfl_path(cfl_path_);
        tip("Load the .cfl file above into the background layer.");
        ImGui::SeparatorText("Image");
        ImGui::InputText("Image file", image_path_, sizeof image_path_);
        tip("Path to a picture (png, jpg, webp, gif, tiff, bmp, heic ...), used by the buttons below. You can "
            "also drop a picture onto the window.");
        ImGui::Checkbox("Crop to fill (else letterbox)", &image_crop_);
        tip("For pictures that aren't square: crop the edges so the picture fills the square canvas. "
            "Off: fit the whole picture and pad the rest with black.");
        if (ImGui::Button("As k-space")) load_image_as(image_path_, 0);
        tip("Treat the picture as if it were an MRI image and work out the scan data (k-space) that "
            "would produce it. The canvas shows that data, the image view shows your picture, and "
            "what you hear is your photo's 'scan'. Replaces the background; Undo goes back.");
        ImGui::SameLine();
        if (ImGui::Button("As spectrogram")) load_image_as(image_path_, 1);
        tip("Use the picture directly as a spectrogram: left to right is time, bottom to top is pitch, "
            "brightness is loudness. Replaces the background and switches the mapping to Spectrogram, so "
            "you hear the picture. Undo goes back.");
        ImGui::SameLine();
        if (ImGui::Button("As stamp")) load_image_as(image_path_, 2);
        tip("Load the picture as the shape for the Image stamp brush and switch to that brush.");
        ImGui::SameLine();
        if (ImGui::Button("To .cfl")) load_image_as(image_path_, 3);
        tip("Convert the picture to scan data (k-space) and save it as a .cfl file under the "
            "'Save as' name, without changing the canvas.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("A photo has no phase, so its k-space is conjugate-symmetric.");
        ImGui::PopStyleColor();
        ImGui::SeparatorText("Save");
        ImGui::InputText("Save as", save_path_, sizeof save_path_);
        tip("File path for Save canvas .cfl and To .cfl.");
        if (ImGui::Button("Save canvas .cfl")) {
            std::vector<float> re, im;
            composite(m_.cv, prm, re, im);
            std::string err;
            message = save_cfl(save_path_, NX, NY, re, im, err) ? "saved canvas (as heard)" : err;
        }
        tip("Save the canvas as you hear it (background at its level plus your paint) as a .cfl file, "
            "which MRI tools such as BART, or this app, can open again.");
        ImGui::InputText("IR file", wav_path_, sizeof wav_path_);
        tip("File path for the exported impulse response (.wav).");
        if (ImGui::Button("Export impulse response .wav")) {
            const std::vector<float> ir = worker_.last_ir();
            std::string err;
            message = save_wav_mono(wav_path_, ir.data(), (int)ir.size(), worker_.last_fs(), err)
                          ? "exported impulse response" : err;
        }
        tip("Save the current response (the 'room' made from the canvas) as a mono WAV file at the "
            "current sample rate. Load it into any convolution reverb or IR loader to use this sound "
            "in other projects.");
    }
    if (live_) draw_live_panel(fs);
    draw_midi_panel();
    if (ImGui::CollapsingHeader("Echo list")) draw_echo_list();
    tip("Everything you painted as a list of events: when each one sounds, where it falls in beats, "
        "its cell or pitch, and its level. Type new values to place events exactly.");
    if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
}

}  // namespace kcui
