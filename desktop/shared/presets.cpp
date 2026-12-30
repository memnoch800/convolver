#include "presets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <random>

// zlib: compression from stb_image_write, decompression from stb_image
// (implemented in image_io.cpp).
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
#include "stb_image.h"

namespace fs = std::filesystem;

namespace kcui {

namespace {

constexpr double kPi = 3.14159265358979323846;

enum Kind {
    PSmallRoom,
    PHall,
    PDarkPlate,
    PPhantom,
    PSlapback,
    PTempoDelay,
    PGate,
    PLowPass,
    PHighPass,
    PTelephone,
    PWahHeel,
    PWahMid,
    PWahToe,
    PAmpCab,
    PComb,
    PResonator,
    PKindCount
};

// Fresh mapping settings; live and MIDI settings carry over.
Params fresh(const Params& old) {
    Params p;
    p.live_on = old.live_on;
    p.live_source = old.live_source;
    p.live_window_ms = old.live_window_ms;
    p.live_update_ms = old.live_update_ms;
    p.live_fade_ms = old.live_fade_ms;
    p.live_equal_power = old.live_equal_power;
    p.live_edge_ms = old.live_edge_ms;
    p.live_gate_db = old.live_gate_db;
    p.live_mute = old.live_mute;
    p.live_instant = old.live_instant;
    p.live_instant_blocks = old.live_instant_blocks;
    p.midi_on = old.midi_on;
    return p;
}

// Raster: complex Gaussian noise in every cell; with the decay setting it
// becomes an exponentially decaying noise tail, the classic artificial reverb.
void noise_background(CanvasModel& m, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0.0f, 1.0f);
    std::vector<float> re((size_t)NX * NY), im((size_t)NX * NY);
    for (size_t i = 0; i < re.size(); ++i) {
        re[i] = g(rng);
        im[i] = g(rng);
    }
    m.set_background(re, im);
}

// Spectrogram: brightness(row = frequency, column = time). gain(f) shapes
// the spectrum, tau(f) the decay of each partial.
template <class Gain, class Tau>
void spectrogram_background(CanvasModel& m, Gain gain, Tau tau) {
    const kc::AdditiveParams a = m.additive_params();
    std::vector<float> re((size_t)NX * NY, 0.0f), im((size_t)NX * NY, 0.0f);
    // From the lowest row up. Partials closer together than an envelope of
    // length tau can resolve would add coherently and cancel, so rows are
    // thinned to at least 1.5 / (pi tau) Hz apart. Each kept partial is
    // weighted by the square root of the gap it covers, so gain(f) = 1 gives
    // a flat spectrum (the rows are log-spaced, denser at the bottom).
    double last_f = -1.0;
    for (int y = NY - 1; y >= 0; --y) {
        const double f = kc::additive_row_freq(a, NY, y), t0 = tau(f);
        const double min_gap = 1.5 / (kPi * t0);
        double gap;
        if (last_f < 0.0) {
            gap = f - kc::additive_row_freq(a, NY, std::min(NY - 1, y + 1));
            if (gap <= 0.0) gap = f * 0.02;
        } else {
            gap = f - last_f;
            if (gap < min_gap) continue;
        }
        last_f = f;
        const double gy = gain(f) * std::sqrt(gap / 10.0);
        if (gy <= 0.0) continue;
        // Smooth attack (t0 / 5): a step at t = 0 would spread every partial
        // across the spectrum and fill the stop bands.
        const double ta = 0.2 * t0;
        for (int x = 0; x < NX; ++x) {
            const double t = (x + 0.5) / NX * a.duration_s;
            const double att = 1.0 - std::exp(-t / ta);
            re[(size_t)y * NX + x] = (float)(gy * att * att * std::exp(-t / t0));
        }
    }
    m.set_background(re, im);
}

double bandpass(double f, double fc, double q) {
    const double r = f / fc - fc / f;
    return 1.0 / std::sqrt(1.0 + q * q * r * r);
}
double lowpass(double f, double fc, int order) { return 1.0 / std::sqrt(1.0 + std::pow(f / fc, 2 * order)); }
double highpass(double f, double fc, int order) { return 1.0 / std::sqrt(1.0 + std::pow(fc / f, 2 * order)); }

void place_step(CanvasModel& m, int n, float db, float fs) {
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    std::vector<int> scratch(NY);
    int cx = 0, cy = 0;
    kc::cell_coords(g, raster_order(m.prm), cell_layout(m.prm, fs, m.host_bpm), n, &cx, &cy, scratch.data());
    m.place_cell((float)cx, (float)cy, false, db, false);  // the preset is one undo step
}

std::string clean_name(const std::string& s) {
    std::string o;
    for (char c : s)
        if (std::isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '_' || c == '(' || c == ')' || c == '.')
            o += c;
    while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    return o;
}

const char* kExt = ".kcpreset";

}  // namespace

const std::vector<FactoryPreset>& factory_presets() {
    static const std::vector<FactoryPreset> v = {
        {"Reverb", "Small room", "Decaying noise, 0.35 s: a short, natural room."},
        {"Reverb", "Concert hall", "Decaying noise, 2.2 s with 25 ms pre-delay: a big, smooth tail."},
        {"Reverb", "Dark plate", "256 resonant partials; highs die faster than lows, like a metal plate."},
        {"Reverb", "MRI phantom (original)", "The Shepp-Logan phantom read line by line: the app's starting point."},
        {"Echo", "Slapback (100 ms)", "One quick echo, rockabilly style. Step 0 is the direct sound."},
        {"Echo", "Tempo delay (1/8, 6 repeats)", "Echoes every eighth note at the tempo, each 4 dB quieter."},
        {"Echo", "Rhythmic gate (1/16 pattern)", "A fixed 1/16 pattern of equal echoes: stutter, trance-gate feel."},
        {"Filter", "Low-pass (warm, muffled)", "Cuts above 700 Hz, 12 dB per octave: through a wall, under a blanket."},
        {"Filter", "High-pass (thin)", "Cuts below 1.5 kHz: small, tinny, lo-fi."},
        {"Filter", "Telephone (300-3400 Hz)", "Steep band-pass of a phone line."},
        {"Filter", "Wah, heel down (450 Hz)", "Resonant peak, like a wah pedal pulled back. Fixed: no sweep."},
        {"Filter", "Wah, middle (1 kHz)", "Resonant peak at the wah pedal's middle position."},
        {"Filter", "Wah, toe down (2.2 kHz)", "Resonant peak, wah pedal pushed forward: bright and vocal."},
        {"Filter", "Amp cabinet (overdrive tone)",
         "The tone of a guitar speaker cabinet: 90 Hz-4.5 kHz with a presence bump. Convolution cannot "
         "distort, so put a drive before it for real overdrive."},
        {"Special", "Comb / flanger (3 ms)", "Direct sound plus a 3 ms copy: the hollow, metallic comb of a frozen flanger."},
        {"Special", "Resonator (A minor chord)", "Only the notes A, C and E ring: any input sings in A minor."},
    };
    return v;
}

bool load_factory_preset(CanvasModel& m, int i, float fs) {
    if (i < 0 || i >= PKindCount) return false;
    m.push_undo();
    Params p = fresh(m.prm);
    m.cv.paint.zero();
    switch (i) {
        case PSmallRoom:
        case PHall:
            p.mapping = 0;
            p.decay_s = i == PSmallRoom ? 0.35f : 2.2f;
            p.predelay_ms = i == PSmallRoom ? 4.0f : 25.0f;
            p.cell_samples = i == PSmallRoom ? 1.0f : 2.0f;
            m.prm = p;
            noise_background(m, i == PSmallRoom ? 11u : 12u);
            break;
        case PDarkPlate:
            p.mapping = 2;
            p.spec_duration_s = 3.0f;
            p.spec_threshold = 0.0005f;
            m.prm = p;
            spectrogram_background(
                m, [](double) { return 1.0; },
                [](double f) { return std::clamp(1.8 * std::pow(f / 100.0, -0.35), 0.15, 1.8); });
            break;
        case PPhantom:
            m.prm = p;
            m.load_phantom();
            break;
        case PSlapback:
        case PTempoDelay:
        case PGate: {
            // (bg_tag is set at the end: an empty background with echoes painted)
            p.mapping = 0;
            p.painted_only = true;
            p.cells_per_row = 16;
            if (i == PSlapback) {
                p.tempo_sync = false;
                p.cell_samples = 0.1f * fs;
            } else {
                p.tempo_sync = true;
                p.note_div = i == PTempoDelay ? 8 : 16;
            }
            m.prm = p;
            m.cv.bg.zero();
            if (i == PSlapback) {
                place_step(m, 0, 0.0f, fs);
                place_step(m, 1, -3.0f, fs);
            } else if (i == PTempoDelay) {
                for (int k = 0; k <= 6; ++k) place_step(m, k, -4.0f * k, fs);
            } else {
                const int pat[16] = {1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1, 0};
                for (int k = 0; k < 16; ++k)
                    if (pat[k]) place_step(m, k, k == 0 ? 0.0f : -2.0f, fs);
            }
            break;
        }
        case PLowPass:
        case PHighPass:
        case PTelephone:
        case PWahHeel:
        case PWahMid:
        case PWahToe:
        case PAmpCab: {
            p.mapping = 2;
            p.spec_duration_s = 0.12f;
            p.spec_threshold = 0.0005f;
            p.spec_fmin = 30.0f;
            p.spec_fmax = 12000.0f;
            m.prm = p;
            auto tau = [](double) { return 0.02; };
            if (i == PLowPass) spectrogram_background(m, [](double f) { return lowpass(f, 700.0, 2); }, tau);
            if (i == PHighPass) spectrogram_background(m, [](double f) { return highpass(f, 1500.0, 2); }, tau);
            if (i == PTelephone)
                spectrogram_background(
                    m, [](double f) { return highpass(f, 300.0, 4) * lowpass(f, 3400.0, 4); }, tau);
            if (i == PWahHeel || i == PWahMid || i == PWahToe) {
                const double fc = i == PWahHeel ? 450.0 : i == PWahMid ? 1000.0 : 2200.0;
                spectrogram_background(m, [fc](double f) { return 0.03 + bandpass(f, fc, 5.0); },
                                       [](double) { return 0.035; });
            }
            if (i == PAmpCab)
                spectrogram_background(
                    m,
                    [](double f) {
                        return highpass(f, 90.0, 2) * lowpass(f, 4500.0, 4) * (0.6 + 0.8 * bandpass(f, 2500.0, 2.0));
                    },
                    tau);
            break;
        }
        case PComb:
            p.mapping = 0;
            p.painted_only = true;
            m.prm = p;
            m.cv.bg.zero();
            place_step(m, 0, 0.0f, fs);
            place_step(m, (int)std::lround(0.003 * fs), 0.0f, fs);
            break;
        case PResonator: {
            p.mapping = 2;
            p.spec_duration_s = 2.5f;
            p.spec_threshold = 0.0005f;
            p.spec_snap = true;
            m.prm = p;
            spectrogram_background(
                m,
                [](double f) {
                    // Pitch class of the row: A = 9, C = 0, E = 4.
                    const double midi = 69.0 + 12.0 * std::log2(f / 440.0);
                    const int pc = (((int)std::lround(midi) % 12) + 12) % 12;
                    const bool in_chord = pc == 9 || pc == 0 || pc == 4;
                    return in_chord && std::fabs(midi - std::round(midi)) < 0.25 ? 1.0 : 0.0;
                },
                [](double) { return 0.9; });
            break;
        }
        default:
            return false;
    }
    m.cv.bg_tag = 100 + i;
    m.touch();
    return true;
}

std::string preset_folder() {
#ifdef _WIN32
    const char* base = std::getenv("APPDATA");
    if (base && *base) return (fs::path(base) / "K-space Convolver" / "Presets").string();
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home && *home)
        return (fs::path(home) / "Library" / "Application Support" / "K-space Convolver" / "Presets").string();
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return (fs::path(xdg) / "kspace-convolver" / "presets").string();
    const char* home = std::getenv("HOME");
    if (home && *home) return (fs::path(home) / ".config" / "kspace-convolver" / "presets").string();
#endif
    return "presets";
}

std::vector<std::string> list_presets(const std::string& folder) {
    std::vector<std::string> v;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (p.extension() == kExt) v.push_back(p.stem().string());
    }
    std::sort(v.begin(), v.end());
    return v;
}

bool save_preset(const CanvasModel& m, const std::string& folder, const std::string& name, std::string& err) {
    const std::string n = clean_name(name);
    if (n.empty()) {
        err = "give the preset a name";
        return false;
    }
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::vector<std::uint8_t> blob;
    m.serialize(blob);
    std::ofstream f(fs::path(folder) / (n + kExt), std::ios::binary);
    if (!f || !f.write((const char*)blob.data(), (std::streamsize)blob.size())) {
        err = "could not write the preset in " + folder;
        return false;
    }
    return true;
}

bool load_preset(CanvasModel& m, const std::string& folder, const std::string& name, bool settings_only,
                 std::string& err) {
    std::ifstream f(fs::path(folder) / (clean_name(name) + kExt), std::ios::binary);
    if (!f) {
        err = "could not open the preset " + name;
        return false;
    }
    std::vector<std::uint8_t> blob((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CanvasModel tmp;
    if (!tmp.deserialize(blob.data(), blob.size())) {
        err = "not a K-space Convolver preset (or a newer version)";
        return false;
    }
    m.push_undo();
    m.prm = tmp.prm;
    m.midi = tmp.midi;
    m.fx = tmp.fx;
    if (!settings_only) m.cv = tmp.cv;
    m.touch();
    return true;
}

bool delete_preset(const std::string& folder, const std::string& name, std::string& err) {
    std::error_code ec;
    if (!fs::remove(fs::path(folder) / (clean_name(name) + kExt), ec) || ec) {
        err = "could not delete " + name;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- text form
namespace {

const char* kTextPrefix = "KSC1:";
const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64_encode(const unsigned char* d, std::size_t n) {
    std::string o;
    o.reserve((n + 2) / 3 * 4);
    for (std::size_t i = 0; i < n; i += 3) {
        const unsigned v = (unsigned)d[i] << 16 | (i + 1 < n ? (unsigned)d[i + 1] << 8 : 0u) |
                           (i + 2 < n ? (unsigned)d[i + 2] : 0u);
        o += kB64[(v >> 18) & 63];
        o += kB64[(v >> 12) & 63];
        o += i + 1 < n ? kB64[(v >> 6) & 63] : '=';
        o += i + 2 < n ? kB64[v & 63] : '=';
    }
    return o;
}

bool b64_decode(const std::string& s, std::vector<unsigned char>& out) {
    int val[256];
    for (int& v : val) v = -1;
    for (int i = 0; i < 64; ++i) val[(unsigned char)kB64[i]] = i;
    val[(unsigned char)'-'] = 62;  // also accept the URL-safe alphabet
    val[(unsigned char)'_'] = 63;
    unsigned acc = 0;
    int bits = 0;
    for (char c : s) {
        if (c == '=' || std::isspace((unsigned char)c)) continue;
        const int v = val[(unsigned char)c];
        if (v < 0) return false;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((unsigned char)((acc >> bits) & 0xFF));
        }
    }
    return true;
}

bool all_zero(const Layer& l) {
    for (std::size_t i = 0; i < l.re.size(); ++i)
        if (l.re[i] != 0.0f || l.im[i] != 0.0f) return false;
    return true;
}

}  // namespace

std::string preset_to_text(const CanvasModel& m, bool include_custom_bg, std::string* note) {
    int tag = m.cv.bg_tag;
    if (tag == -1 && all_zero(m.cv.bg)) tag = 0;
    if (tag == -1) {
        CanvasModel ph;  // starts with the phantom
        ph.load_phantom();
        if (ph.cv.bg.re == m.cv.bg.re && ph.cv.bg.im == m.cv.bg.im) tag = 1;
    }
    std::int32_t kind = tag;
    CanvasModel c;
    c.prm = m.prm;
    c.midi = m.midi;
    c.cv = m.cv;
    if (tag == -1) kind = include_custom_bg ? -1 : -2;
    if (kind != -1) c.cv.bg.zero();
    c.cv.clip.reset();  // an audio file would make the text huge; it stays in project files and presets
    c.fx = m.fx;
    for (auto& fr : c.fx.frame) fr.reset();  // frames too (the receiver keeps its own)
    std::vector<std::uint8_t> blob;
    c.serialize(blob);
    std::vector<std::uint8_t> payload(8);
    std::memcpy(payload.data(), "KCT1", 4);
    std::memcpy(payload.data() + 4, &kind, 4);
    payload.insert(payload.end(), blob.begin(), blob.end());
    int zlen = 0;
    unsigned char* z = stbi_zlib_compress(payload.data(), (int)payload.size(), &zlen, 9);
    if (!z) return std::string();
    std::string text = std::string(kTextPrefix) + b64_encode(z, (std::size_t)zlen);
    STBIW_FREE(z);
    if (note) {
        const char* bg = kind == 0 ? "empty background" : kind == 1 ? "phantom background"
                         : kind >= 100 ? "factory background" : kind == -1 ? "background included"
                                       : "background not included (an image or file)";
        char buf[160];
        std::snprintf(buf, sizeof buf, "%zu characters; settings, paint layer, %s", text.size(), bg);
        *note = buf;
    }
    return text;
}

bool preset_from_text(CanvasModel& m, const std::string& text, bool settings_only, std::string& err,
                      std::string* note) {
    std::size_t at = text.find(kTextPrefix);
    if (at == std::string::npos) {
        err = "no preset text found (it starts with KSC1:)";
        return false;
    }
    std::vector<unsigned char> z;
    if (!b64_decode(text.substr(at + std::strlen(kTextPrefix)), z) || z.empty()) {
        err = "the preset text is damaged (not base64)";
        return false;
    }
    int len = 0;
    char* raw = stbi_zlib_decode_malloc((const char*)z.data(), (int)z.size(), &len);
    if (!raw) {
        err = "the preset text is damaged or incomplete";
        return false;
    }
    std::vector<std::uint8_t> payload(raw, raw + len);
    free(raw);
    std::int32_t kind = 0;
    if (payload.size() < 8 || std::memcmp(payload.data(), "KCT1", 4) != 0) {
        err = "not a K-space Convolver preset";
        return false;
    }
    std::memcpy(&kind, payload.data() + 4, 4);
    CanvasModel tmp;
    if (!tmp.deserialize(payload.data() + 8, payload.size() - 8)) {
        err = "the preset is from a newer version or damaged";
        return false;
    }
    m.push_undo();
    m.prm = tmp.prm;
    m.midi = tmp.midi;
    {
        FxState fx = tmp.fx;
        for (int k = 0; k < kc::kFxFrames; ++k) fx.frame[k] = m.fx.frame[k];
        fx.fast_frames = m.fx.fast_frames;  // a setting of this machine, not of the preset
        m.fx = fx;
    }
    if (!settings_only) {
        const float peak = tmp.cv.peak;
        Canvas c = tmp.cv;
        if (kind == 0) {
            c.bg.zero();
            c.bg_tag = 0;
        } else if (kind == 1) {
            CanvasModel ph;
            ph.load_phantom();
            c.bg = ph.cv.bg;
            c.bg_tag = 1;
        } else if (kind <= Canvas::kBgTagRandom) {
            CanvasModel f;
            f.load_random_phantom((unsigned)(Canvas::kBgTagRandom - kind));
            c.bg = f.cv.bg;
            c.bg_tag = kind;
        } else if (kind >= 100) {
            CanvasModel f;
            load_factory_preset(f, kind - 100);
            c.bg = f.cv.bg;
            c.bg_tag = kind;
        } else if (kind == -2) {
            c.bg = m.cv.bg;  // keep the receiver's background
            c.bg_tag = m.cv.bg_tag;
        }
        c.peak = peak;
        m.cv = c;
    }
    m.touch();
    if (note)
        *note = settings_only ? "settings loaded from text"
                : kind == -2  ? "loaded from text; the sender's background was an image or file and was not "
                                "included, so yours is kept"
                              : "preset loaded from text";
    return true;
}

std::string midi_map_to_text(const MidiMap& m) {
    std::vector<std::uint8_t> raw;
    serialize_midi_map(m, raw);
    return "KSM1:" + b64_encode(raw.data(), raw.size());
}

bool midi_map_from_text(const std::string& text, MidiMap& m, std::string& err) {
    const std::size_t at = text.find("KSM1:");
    if (at == std::string::npos) {
        err = "no mapping text found (it starts with KSM1:)";
        return false;
    }
    std::vector<unsigned char> raw;
    std::size_t used = 0;
    MidiMap out;
    if (!b64_decode(text.substr(at + 5), raw) || !deserialize_midi_map(raw.data(), raw.size(), &used, out)) {
        err = "the mapping text is damaged or incomplete";
        return false;
    }
    m = out;
    return true;
}

}  // namespace kcui
