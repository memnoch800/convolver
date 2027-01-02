#include "presets.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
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

// ---------------------------------------------------------------- constants
constexpr char kExt[] = ".kcpreset";
constexpr std::size_t kMaxNameBytes = 80;
constexpr std::size_t kMaxCategoryBytes = 40;
constexpr std::size_t kMaxNotesBytes = 500;

constexpr std::uint8_t kKsc2Version = 1;
constexpr std::uint8_t kFileTrailerVersion = 1;
constexpr std::uint32_t kFileTrailerMagic = 0x3150434Bu;  // "KCP1"
constexpr std::uint32_t kStateMagic = 0x3156434Bu;        // "KCV1"
constexpr std::uint32_t kMaxStateVersion = 9;

constexpr std::uint8_t kFlagBgMissing = 1u << 0;
constexpr std::uint8_t kFlagClipMissing = 1u << 1;
constexpr std::uint8_t kFlagFramesMissing = 1u << 2;

// Safety caps (all well below 64 MB).
constexpr std::size_t kMaxCompressedBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxRawBytes = 32u * 1024u * 1024u;
constexpr std::size_t kMaxKsc1RawBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxFileBytes = 64u * 1024u * 1024u;

// ---------------------------------------------------------------- ASCII & UTF-8 helpers
char ascii_lower(char c) {
    const unsigned char u = (unsigned char)c;
    return (u >= 'A' && u <= 'Z') ? (char)(u + 32) : c;
}

std::string ascii_lower_str(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = ascii_lower(c);
    return o;
}

bool ascii_iequals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

bool ascii_iless(const std::string& a, const std::string& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ca = (unsigned char)ascii_lower(a[i]);
        const unsigned char cb = (unsigned char)ascii_lower(b[i]);
        if (ca != cb) return ca < cb;
    }
    return a.size() < b.size();
}

// Truncate to at most max_bytes without splitting a UTF-8 code point.
std::string utf8_truncate(const std::string& s, std::size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    std::size_t n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u) --n;
    return s.substr(0, n);
}

bool is_reserved_windows_name(const std::string& name) {
    // Windows reserves these with or without an extension (e.g. "con" or "con.txt").
    const std::size_t dot = name.find('.');
    std::string base = dot == std::string::npos ? name : name.substr(0, dot);
    while (!base.empty() && base.back() == ' ') base.pop_back();
    const std::string l = ascii_lower_str(base);
    if (l == "con" || l == "prn" || l == "aux" || l == "nul") return true;
    if (l.size() == 4 && (l.compare(0, 3, "com") == 0 || l.compare(0, 3, "lpt") == 0)) {
        const char d = l[3];
        if (d >= '1' && d <= '9') return true;
    }
    return false;
}

// ---------------------------------------------------------------- checksums
std::uint32_t crc32_compute(const std::uint8_t* data, std::size_t len) {
    static const std::uint32_t* table = []() {
        static std::uint32_t t[256];
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

std::uint32_t adler32_compute(const std::uint8_t* data, std::size_t len) {
    constexpr std::uint32_t kMod = 65521u;
    std::uint32_t a = 1u, b = 0u;
    std::size_t i = 0;
    while (i < len) {
        const std::size_t chunk = std::min<std::size_t>(len - i, 5552u);
        for (std::size_t k = 0; k < chunk; ++k) {
            a += data[i + k];
            b += a;
        }
        a %= kMod;
        b %= kMod;
        i += chunk;
    }
    return (b << 16) | a;
}

// ---------------------------------------------------------------- LE binary I/O
struct BufWriter {
    std::vector<std::uint8_t>& o;

    void u8(std::uint8_t v) { o.push_back(v); }
    void u16(std::uint16_t v) {
        o.push_back((std::uint8_t)(v & 0xFFu));
        o.push_back((std::uint8_t)((v >> 8) & 0xFFu));
    }
    void u32(std::uint32_t v) {
        o.push_back((std::uint8_t)(v & 0xFFu));
        o.push_back((std::uint8_t)((v >> 8) & 0xFFu));
        o.push_back((std::uint8_t)((v >> 16) & 0xFFu));
        o.push_back((std::uint8_t)((v >> 24) & 0xFFu));
    }
    void i32(std::int32_t v) { u32((std::uint32_t)v); }
    void f32(float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        u32(bits);
    }
    void varint(std::uint32_t v) {
        while (v >= 0x80u) {
            o.push_back((std::uint8_t)((v & 0x7Fu) | 0x80u));
            v >>= 7;
        }
        o.push_back((std::uint8_t)v);
    }
    void str16(const std::string& s) {
        const std::size_t n = std::min<std::size_t>(s.size(), 65535u);
        u16((std::uint16_t)n);
        o.insert(o.end(), s.begin(), s.begin() + (std::ptrdiff_t)n);
    }
    void bytes(const std::uint8_t* p, std::size_t n) { o.insert(o.end(), p, p + n); }
};

struct BufReader {
    const std::uint8_t* p;
    std::size_t n;
    std::size_t at = 0;

    bool u8(std::uint8_t& v) {
        if (at + 1 > n) return false;
        v = p[at++];
        return true;
    }
    bool u16(std::uint16_t& v) {
        if (at + 2 > n) return false;
        v = (std::uint16_t)p[at] | ((std::uint16_t)p[at + 1] << 8);
        at += 2;
        return true;
    }
    bool u32(std::uint32_t& v) {
        if (at + 4 > n) return false;
        v = (std::uint32_t)p[at] | ((std::uint32_t)p[at + 1] << 8) | ((std::uint32_t)p[at + 2] << 16) |
            ((std::uint32_t)p[at + 3] << 24);
        at += 4;
        return true;
    }
    bool i32(std::int32_t& v) {
        std::uint32_t u = 0;
        if (!u32(u)) return false;
        v = (std::int32_t)u;
        return true;
    }
    bool f32(float& v) {
        std::uint32_t bits = 0;
        if (!u32(bits)) return false;
        std::memcpy(&v, &bits, 4);
        return true;
    }
    bool varint(std::uint32_t& v) {
        v = 0;
        unsigned shift = 0;
        for (int i = 0; i < 5; ++i) {
            std::uint8_t b = 0;
            if (!u8(b)) return false;
            if (i == 4 && (b & 0xF0u) != 0) return false;
            v |= (std::uint32_t)(b & 0x7Fu) << shift;
            if ((b & 0x80u) == 0) return true;
            shift += 7;
        }
        return false;
    }
    bool str16(std::string& s, std::size_t max_len = 65535u) {
        std::uint16_t len = 0;
        if (!u16(len) || len > max_len || at + len > n) return false;
        s.assign((const char*)p + at, len);
        at += len;
        return true;
    }
};

struct BitWriter {
    std::vector<std::uint8_t>& o;
    std::uint64_t acc = 0;
    int bits = 0;

    void put(std::uint32_t v, int nbits) {
        acc |= (std::uint64_t)(v & ((1u << nbits) - 1u)) << bits;
        bits += nbits;
        while (bits >= 8) {
            o.push_back((std::uint8_t)(acc & 0xFFu));
            acc >>= 8;
            bits -= 8;
        }
    }
    void flush() {
        if (bits > 0) {
            o.push_back((std::uint8_t)(acc & 0xFFu));
            acc = 0;
            bits = 0;
        }
    }
};

struct BitReader {
    BufReader& r;
    std::uint64_t acc = 0;
    int bits = 0;

    bool get(std::uint32_t& v, int nbits) {
        while (bits < nbits) {
            std::uint8_t b = 0;
            if (!r.u8(b)) return false;
            acc |= (std::uint64_t)b << bits;
            bits += 8;
        }
        v = (std::uint32_t)(acc & ((1u << nbits) - 1u));
        acc >>= nbits;
        bits -= nbits;
        return true;
    }
    void align() {
        acc = 0;
        bits = 0;
    }
};

std::uint32_t read_u32_le(const std::uint8_t* p) {
    return (std::uint32_t)p[0] | ((std::uint32_t)p[1] << 8) | ((std::uint32_t)p[2] << 16) |
           ((std::uint32_t)p[3] << 24);
}

std::uint32_t read_u32_be(const std::uint8_t* p) {
    return ((std::uint32_t)p[0] << 24) | ((std::uint32_t)p[1] << 16) | ((std::uint32_t)p[2] << 8) |
           (std::uint32_t)p[3];
}

void write_u32_le(std::uint8_t* p, std::uint32_t v) {
    p[0] = (std::uint8_t)(v & 0xFFu);
    p[1] = (std::uint8_t)((v >> 8) & 0xFFu);
    p[2] = (std::uint8_t)((v >> 16) & 0xFFu);
    p[3] = (std::uint8_t)((v >> 24) & 0xFFu);
}

// ---------------------------------------------------------------- zero RLE for state blob
// Format: 0x00 followed by varint(run_length - 1) encodes a run of zero bytes.
// Any non-zero byte encodes itself literally.
void rle_encode_zeros(const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>& out) {
    BufWriter w{out};
    std::size_t i = 0;
    while (i < in.size()) {
        if (in[i] == 0) {
            std::size_t j = i + 1;
            while (j < in.size() && in[j] == 0 && (j - i) < 0x7FFFFFFFu) ++j;
            w.u8(0);
            w.varint((std::uint32_t)(j - i - 1));
            i = j;
        } else {
            w.u8(in[i++]);
        }
    }
}

bool rle_decode_zeros(const std::uint8_t* data, std::size_t len, std::size_t max_out,
                      std::vector<std::uint8_t>& out) {
    out.clear();
    BufReader r{data, len};
    while (r.at < r.n) {
        std::uint8_t b = 0;
        if (!r.u8(b)) return false;
        if (b == 0) {
            std::uint32_t run_minus1 = 0;
            if (!r.varint(run_minus1)) return false;
            const std::size_t run = (std::size_t)run_minus1 + 1u;
            if (run > max_out || out.size() + run > max_out) return false;
            out.insert(out.end(), run, 0);
        } else {
            if (out.size() + 1 > max_out) return false;
            out.push_back(b);
        }
    }
    return true;
}

// ---------------------------------------------------------------- compact layer codec
constexpr int kMagBits = 14;
constexpr int kMagMax = (1 << kMagBits) - 1;  // 16383
constexpr int kPhaseBits = 13;
constexpr int kPhaseSteps = 1 << kPhaseBits;  // 8192
constexpr double kLogFloor = -13.81551055796427410411;  // ln(1e-6)

int mirror_index(int i) {
    const int x = i % NX;
    const int y = i / NX;
    return ((NY - y) % NY) * NX + ((NX - x) % NX);
}

bool is_hermitian(const Layer& l) {
    const int n = NX * NY;
    if ((int)l.re.size() != n || (int)l.im.size() != n) return false;
    for (int i = 0; i < n; ++i) {
        const int j = mirror_index(i);
        if (i <= j) {
            if (l.re[i] != l.re[j] || l.im[i] != -l.im[j]) return false;
        }
    }
    return true;
}

std::uint32_t quant_mag(double m, double peak) {
    const double lr = std::log(m / peak);
    const double t = (lr - kLogFloor) / (-kLogFloor);
    if (t <= 0.0) return 0u;
    if (t >= 1.0) return (std::uint32_t)kMagMax;
    return (std::uint32_t)std::lround(t * kMagMax);
}

double dequant_mag(std::uint32_t q, double peak) {
    const double t = (double)q / (double)kMagMax;
    return peak * std::exp(kLogFloor + t * (-kLogFloor));
}

std::uint32_t quant_phase(double re, double im) {
    const double th = std::atan2(im, re);  // [-pi, pi]
    const int q = (int)std::lround((th + kPi) / (2.0 * kPi) * kPhaseSteps);
    return (std::uint32_t)(q & (kPhaseSteps - 1));
}

void dequant_cplx(std::uint32_t qm, std::uint32_t qp, double peak, float& re, float& im) {
    const double m = dequant_mag(qm, peak);
    const double th = (double)qp / (double)kPhaseSteps * (2.0 * kPi) - kPi;
    re = (float)(m * std::cos(th));
    im = (float)(m * std::sin(th));
}

bool all_zero(const Layer& l) {
    for (std::size_t i = 0; i < l.re.size(); ++i)
        if (l.re[i] != 0.0f || l.im[i] != 0.0f) return false;
    return true;
}

bool same_layer_exact(const Layer& a, const Layer& b) {
    return a.re == b.re && a.im == b.im;
}

// Mode:
//   0 = all zeros
//   1 = sparse general
//   2 = sparse Hermitian (canonical half only)
//   3 = dense general
//   4 = dense Hermitian (canonical half only)
void encode_layer(const Layer& l, std::vector<std::uint8_t>& out) {
    BufWriter w{out};
    const int n = NX * NY;
    if ((int)l.re.size() != n || (int)l.im.size() != n) {
        w.u8(0);
        return;
    }
    double peak = 0.0;
    for (int i = 0; i < n; ++i) {
        const double m = std::hypot((double)l.re[i], (double)l.im[i]);
        if (std::isfinite(m) && m > peak) peak = m;
    }
    if (peak <= 0.0) {
        w.u8(0);
        return;
    }
    const double thresh = 1e-6 * peak;
    const bool herm = is_hermitian(l);

    std::vector<int> real_idx, cplx_idx;
    std::vector<std::uint32_t> real_mag, cplx_mag, cplx_ph;
    std::vector<std::uint8_t> real_sign;
    for (int i = 0; i < n; ++i) {
        if (herm && i > mirror_index(i)) continue;
        const double re = (double)l.re[i];
        const double im = (double)l.im[i];
        if (re == 0.0 && im == 0.0) continue;
        const double m = std::hypot(re, im);
        if (!std::isfinite(m) || m < thresh) continue;
        if (im == 0.0) {
            real_idx.push_back(i);
            real_sign.push_back(re < 0.0 ? 1u : 0u);
            real_mag.push_back(quant_mag(m, peak));
        } else {
            cplx_idx.push_back(i);
            cplx_mag.push_back(quant_mag(m, peak));
            cplx_ph.push_back(quant_phase(re, im));
        }
    }
    const std::size_t total = real_idx.size() + cplx_idx.size();
    if (total == 0) {
        w.u8(0);
        return;
    }
    const bool dense = total > (std::size_t)(n / 3);
    if (!dense) {
        w.u8(herm ? 2u : 1u);
        w.f32((float)peak);
        w.u32((std::uint32_t)real_idx.size());
        w.u32((std::uint32_t)cplx_idx.size());
        if (!real_idx.empty()) {
            int prev = -1;
            for (int idx : real_idx) {
                w.varint((std::uint32_t)(idx - prev - 1));
                prev = idx;
            }
            bool const_mag = true;
            for (std::size_t k = 1; k < real_mag.size(); ++k)
                if (real_mag[k] != real_mag[0]) { const_mag = false; break; }
            w.u8(const_mag ? 1u : 0u);
            BitWriter bw{out};
            for (std::uint8_t s : real_sign) bw.put(s, 1);
            if (const_mag) {
                bw.put(real_mag[0], kMagBits);
            } else {
                for (std::uint32_t qm : real_mag) bw.put(qm, kMagBits);
            }
            bw.flush();
        }
        if (!cplx_idx.empty()) {
            int prev = -1;
            for (int idx : cplx_idx) {
                w.varint((std::uint32_t)(idx - prev - 1));
                prev = idx;
            }
            bool const_mag = true;
            for (std::size_t k = 1; k < cplx_mag.size(); ++k)
                if (cplx_mag[k] != cplx_mag[0]) { const_mag = false; break; }
            w.u8(const_mag ? 1u : 0u);
            BitWriter bw{out};
            if (const_mag) {
                bw.put(cplx_mag[0], kMagBits);
            } else {
                for (std::uint32_t qm : cplx_mag) bw.put(qm, kMagBits);
            }
            for (std::uint32_t qp : cplx_ph) bw.put(qp, kPhaseBits);
            bw.flush();
        }
    } else {
        w.u8(herm ? 4u : 3u);
        w.f32((float)peak);
        BitWriter bw{out};
        // Bitmap of present canonical cells, followed by type/value streams.
        for (int i = 0; i < n; ++i) {
            if (herm && i > mirror_index(i)) continue;
            const double re = (double)l.re[i];
            const double im = (double)l.im[i];
            const double m = std::hypot(re, im);
            const bool keep = std::isfinite(m) && m >= thresh;
            bw.put(keep ? 1u : 0u, 1);
        }
        for (int i = 0; i < n; ++i) {
            if (herm && i > mirror_index(i)) continue;
            const double re = (double)l.re[i];
            const double im = (double)l.im[i];
            const double m = std::hypot(re, im);
            if (!std::isfinite(m) || m < thresh) continue;
            if (im == 0.0) {
                bw.put(0u, 1);  // real
                bw.put(re < 0.0 ? 1u : 0u, 1);
                bw.put(quant_mag(m, peak), kMagBits);
            } else {
                bw.put(1u, 1);  // complex
                bw.put(quant_mag(m, peak), kMagBits);
                bw.put(quant_phase(re, im), kPhaseBits);
            }
        }
        bw.flush();
    }
}

bool decode_layer(BufReader& r, Layer& l) {
    l.zero();
    std::uint8_t mode = 0;
    if (!r.u8(mode)) return false;
    if (mode == 0) return true;
    if (mode > 4) return false;
    const bool herm = (mode == 2 || mode == 4);
    const bool dense = (mode == 3 || mode == 4);
    float peak_f = 0.0f;
    if (!r.f32(peak_f) || !std::isfinite(peak_f) || peak_f <= 0.0f) return false;
    const double peak = (double)peak_f;
    const int n = NX * NY;

    auto set_cell = [&](int idx, float re, float im) {
        l.re[idx] = re;
        l.im[idx] = im;
        if (herm) {
            const int j = mirror_index(idx);
            l.re[j] = re;
            l.im[j] = (j == idx) ? 0.0f : -im;
        }
    };

    if (!dense) {
        std::uint32_t nr = 0, nc = 0;
        if (!r.u32(nr) || !r.u32(nc) || nr > (std::uint32_t)n || nc > (std::uint32_t)n) return false;
        if (nr > 0) {
            std::vector<int> idx(nr);
            std::int64_t prev = -1;
            for (std::uint32_t k = 0; k < nr; ++k) {
                std::uint32_t delta = 0;
                if (!r.varint(delta)) return false;
                const std::int64_t cur = prev + 1 + (std::int64_t)delta;
                if (cur < 0 || cur >= n) return false;
                idx[k] = (int)cur;
                prev = cur;
            }
            std::uint8_t const_mag = 0;
            if (!r.u8(const_mag) || const_mag > 1) return false;
            BitReader br{r};
            std::vector<std::uint32_t> signs(nr);
            for (std::uint32_t k = 0; k < nr; ++k)
                if (!br.get(signs[k], 1)) return false;
            std::uint32_t shared_m = 0;
            if (const_mag) {
                if (!br.get(shared_m, kMagBits)) return false;
            }
            for (std::uint32_t k = 0; k < nr; ++k) {
                std::uint32_t qm = shared_m;
                if (!const_mag && !br.get(qm, kMagBits)) return false;
                const double m = dequant_mag(qm, peak);
                const float re = (float)(signs[k] ? -m : m);
                set_cell(idx[k], re, 0.0f);
            }
            br.align();
        }
        if (nc > 0) {
            std::vector<int> idx(nc);
            std::int64_t prev = -1;
            for (std::uint32_t k = 0; k < nc; ++k) {
                std::uint32_t delta = 0;
                if (!r.varint(delta)) return false;
                const std::int64_t cur = prev + 1 + (std::int64_t)delta;
                if (cur < 0 || cur >= n) return false;
                idx[k] = (int)cur;
                prev = cur;
            }
            std::uint8_t const_mag = 0;
            if (!r.u8(const_mag) || const_mag > 1) return false;
            BitReader br{r};
            std::vector<std::uint32_t> mags(nc);
            if (const_mag) {
                std::uint32_t shared_m = 0;
                if (!br.get(shared_m, kMagBits)) return false;
                std::fill(mags.begin(), mags.end(), shared_m);
            } else {
                for (std::uint32_t k = 0; k < nc; ++k)
                    if (!br.get(mags[k], kMagBits)) return false;
            }
            for (std::uint32_t k = 0; k < nc; ++k) {
                std::uint32_t qp = 0;
                if (!br.get(qp, kPhaseBits)) return false;
                float re = 0.0f, im = 0.0f;
                dequant_cplx(mags[k], qp, peak, re, im);
                set_cell(idx[k], re, im);
            }
            br.align();
        }
    } else {
        BitReader br{r};
        std::vector<int> present;
        present.reserve((std::size_t)(n / 2));
        for (int i = 0; i < n; ++i) {
            if (herm && i > mirror_index(i)) continue;
            std::uint32_t bit = 0;
            if (!br.get(bit, 1)) return false;
            if (bit) present.push_back(i);
        }
        for (int idx : present) {
            std::uint32_t is_c = 0;
            if (!br.get(is_c, 1)) return false;
            if (!is_c) {
                std::uint32_t s = 0, qm = 0;
                if (!br.get(s, 1) || !br.get(qm, kMagBits)) return false;
                const double m = dequant_mag(qm, peak);
                set_cell(idx, (float)(s ? -m : m), 0.0f);
            } else {
                std::uint32_t qm = 0, qp = 0;
                if (!br.get(qm, kMagBits) || !br.get(qp, kPhaseBits)) return false;
                float re = 0.0f, im = 0.0f;
                dequant_cplx(qm, qp, peak, re, im);
                set_cell(idx, re, im);
            }
        }
        br.align();
    }
    return true;
}

// ---------------------------------------------------------------- base64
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

int b64_val(char c) {
    const unsigned char u = (unsigned char)c;
    if (u >= 'A' && u <= 'Z') return u - 'A';
    if (u >= 'a' && u <= 'z') return 26 + (u - 'a');
    if (u >= '0' && u <= '9') return 52 + (u - '0');
    if (u == '+' || u == '-') return 62;
    if (u == '/' || u == '_') return 63;
    return -1;
}

// Returns length of skippable sequence starting at s[i], or 0 if not skippable.
// Skips ASCII white space, '>', and UTF-8 forms of U+00A0, U+00AD,
// U+200B..U+200F, U+2028, U+2029, U+202F, U+2060, U+FEFF.
std::size_t skip_len(const std::string& s, std::size_t i, bool* is_ascii_ws = nullptr) {
    const unsigned char c = (unsigned char)s[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
        if (is_ascii_ws) *is_ascii_ws = true;
        return 1;
    }
    if (c == '>') {
        if (is_ascii_ws) *is_ascii_ws = false;
        return 1;
    }
    if (is_ascii_ws) *is_ascii_ws = false;
    if (i + 2 <= s.size() && c == 0xC2) {
        const unsigned char c1 = (unsigned char)s[i + 1];
        if (c1 == 0xA0 || c1 == 0xAD) return 2;
    }
    if (i + 3 <= s.size()) {
        const unsigned char c1 = (unsigned char)s[i + 1];
        const unsigned char c2 = (unsigned char)s[i + 2];
        if (c == 0xE2) {
            if (c1 == 0x80 && ((c2 >= 0x8B && c2 <= 0x8F) || c2 == 0xA8 || c2 == 0xA9 || c2 == 0xAF))
                return 3;
            if (c1 == 0x81 && c2 == 0xA0) return 3;
        } else if (c == 0xEF && c1 == 0xBB && c2 == 0xBF) {
            return 3;
        }
    }
    return 0;
}

// Read one base64 symbol (A-Z a-z 0-9 + / =, plus - _ and %2B %2F %3D).
bool read_b64_char(const std::string& s, std::size_t i, char& out, std::size_t& step) {
    const char c = s[i];
    if (c == '%' && i + 3 <= s.size()) {
        const char h1 = s[i + 1];
        const char h2 = ascii_lower(s[i + 2]);
        if (h1 == '2' && h2 == 'b') { out = '+'; step = 3; return true; }
        if (h1 == '2' && h2 == 'f') { out = '/'; step = 3; return true; }
        if (h1 == '3' && h2 == 'd') { out = '='; step = 3; return true; }
        return false;
    }
    if (c == '-') { out = '+'; step = 1; return true; }
    if (c == '_') { out = '/'; step = 1; return true; }
    if (c == '=' || b64_val(c) >= 0) { out = c; step = 1; return true; }
    return false;
}

// ---------------------------------------------------------------- cached reference backgrounds
const Layer& cached_phantom_bg() {
    static const Layer bg = []() {
        CanvasModel m;  // constructor calls load_phantom()
        return m.cv.bg;
    }();
    return bg;
}

const std::vector<Layer>& cached_factory_bgs() {
    static const std::vector<Layer> bgs = []() {
        std::vector<Layer> v(PKindCount);
        CanvasModel m;
        for (int i = 0; i < PKindCount; ++i) {
            if (i == PPhantom) {
                v[i] = cached_phantom_bg();
                continue;
            }
            load_factory_preset(m, i, 48000.0f);
            v[i] = m.cv.bg;
        }
        return v;
    }();
    return bgs;
}

// ---------------------------------------------------------------- background reconstruction
bool rebuild_background(Canvas& c, std::int32_t bg_kind, float fs, bool& bg_missing,
                        std::string& err, int& err_rank) {
    bg_missing = false;
    if (bg_kind == 0) {
        c.bg.zero();
        c.bg_tag = 0;
        return true;
    }
    if (bg_kind == 1) {
        c.bg = cached_phantom_bg();
        c.bg_tag = 1;
        return true;
    }
    if (bg_kind <= Canvas::kBgTagRandom) {
        const std::int64_t seed64 = (std::int64_t)Canvas::kBgTagRandom - (std::int64_t)bg_kind;
        if (seed64 < 0 || seed64 > 0x3fffffff) {
            err = "The preset text is damaged (invalid random phantom seed).";
            err_rank = 2;
            return false;
        }
        CanvasModel f;
        f.load_random_phantom((unsigned)seed64);
        c.bg = f.cv.bg;
        c.bg_tag = bg_kind;
        return true;
    }
    if (bg_kind >= 100) {
        const int idx = bg_kind - 100;
        if (idx < 0 || idx >= (int)factory_presets().size()) {
            err = "This preset references a factory preset from a newer version.";
            err_rank = 4;
            return false;
        }
        if (fs == 48000.0f || idx == PPhantom) {
            c.bg = cached_factory_bgs()[idx];
        } else {
            CanvasModel f;
            f.fs = fs;
            load_factory_preset(f, idx, fs);
            c.bg = f.cv.bg;
        }
        c.bg_tag = bg_kind;
        return true;
    }
    if (bg_kind == -2) {
        c.bg.zero();
        c.bg_tag = -1;
        bg_missing = true;
        return true;
    }
    if (bg_kind == -1) {
        c.bg_tag = -1;
        return true;
    }
    err = "The preset text is damaged (invalid background tag).";
    err_rank = 2;
    return false;
}

// Check if a failed CanvasModel::deserialize blob is actually a newer KCV1 version.
bool state_blob_is_newer(const std::uint8_t* data, std::size_t size) {
    if (size < 8) return false;
    return read_u32_le(data) == kStateMagic && read_u32_le(data + 4) > kMaxStateVersion;
}

// ---------------------------------------------------------------- file helpers
std::string folder_find_preset(const fs::path& folder, const std::string& clean_name) {
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path p = it->path();
        if (!ascii_iequals(p.extension().u8string(), kExt)) continue;
        if (ascii_iequals(p.stem().u8string(), clean_name)) return p.u8string();
    }
    return {};
}

bool read_file_bytes(const fs::path& p, std::vector<std::uint8_t>& out, std::string& err) {
    std::error_code ec;
    const auto fsize = fs::file_size(p, ec);
    if (ec) {
        err = "Could not open preset file: " + p.u8string();
        return false;
    }
    if (fsize > kMaxFileBytes) {
        err = "The preset file is too large (damaged or not a preset).";
        return false;
    }
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        err = "Could not open preset file: " + p.u8string();
        return false;
    }
    out.resize((std::size_t)fsize);
    if (fsize > 0 && !f.read((char*)out.data(), (std::streamsize)fsize)) {
        err = "Could not read preset file: " + p.u8string();
        return false;
    }
    return true;
}

void build_trailer(const PresetMeta& meta, const std::vector<std::uint8_t>& blob,
                   std::vector<std::uint8_t>& trailer_out) {
    std::vector<std::uint8_t> tp;
    BufWriter tw{tp};
    tw.u8(kFileTrailerVersion);
    tw.str16(utf8_truncate(meta.name, kMaxNameBytes));
    tw.str16(utf8_truncate(meta.category, kMaxCategoryBytes));
    tw.str16(utf8_truncate(meta.notes, kMaxNotesBytes));

    const std::uint32_t blob_crc = crc32_compute(blob.data(), blob.size());
    const std::uint32_t tp_crc = crc32_compute(tp.data(), tp.size());
    trailer_out = std::move(tp);
    BufWriter fw{trailer_out};
    fw.u32((std::uint32_t)(trailer_out.size()));
    fw.u32(blob_crc);
    fw.u32(tp_crc);
    fw.u32(kFileTrailerMagic);
}

// Parse binary preset bytes (state blob + optional trailer).
// On success, fills blob_out_end (size of state blob), meta_out, has_trailer.
bool parse_binary_preset_header(const std::vector<std::uint8_t>& data, std::size_t& blob_size,
                                PresetMeta& meta_out, bool& has_trailer, std::string& err) {
    has_trailer = false;
    meta_out = PresetMeta{};
    if (data.size() >= 16 && read_u32_le(data.data() + data.size() - 4) == kFileTrailerMagic) {
        has_trailer = true;
        const std::uint8_t* ftr = data.data() + data.size() - 16;
        const std::uint32_t tp_len = read_u32_le(ftr);
        const std::uint32_t blob_crc = read_u32_le(ftr + 4);
        const std::uint32_t tp_crc = read_u32_le(ftr + 8);
        if (tp_len > data.size() - 16) {
            err = "The preset file is damaged (invalid metadata size).";
            return false;
        }
        const std::size_t bsize = data.size() - 16 - tp_len;
        const std::uint8_t* tp_ptr = data.data() + bsize;
        if (crc32_compute(data.data(), bsize) != blob_crc) {
            err = "The preset file is damaged (checksum mismatch).";
            return false;
        }
        if (crc32_compute(tp_ptr, tp_len) != tp_crc) {
            err = "The preset file is damaged (metadata checksum mismatch).";
            return false;
        }
        BufReader r{tp_ptr, tp_len};
        std::uint8_t ver = 0;
        if (!r.u8(ver)) {
            err = "The preset file is damaged (missing metadata version).";
            return false;
        }
        if (ver != kFileTrailerVersion) {
            if (ver > kFileTrailerVersion)
                err = "This preset file is from a newer version of K-space Convolver.";
            else
                err = "The preset file is damaged (unknown metadata version).";
            return false;
        }
        if (!r.str16(meta_out.name, kMaxNameBytes) || !r.str16(meta_out.category, kMaxCategoryBytes) ||
            !r.str16(meta_out.notes, kMaxNotesBytes) || r.at != r.n) {
            err = "The preset file is damaged (corrupt metadata).";
            return false;
        }
        blob_size = bsize;
        return true;
    }
    blob_size = data.size();
    return true;
}

bool write_file_atomic(const fs::path& folder, const fs::path& target,
                       const std::uint8_t* blob, std::size_t blob_size,
                       const std::vector<std::uint8_t>& trailer, std::string& err) {
    static std::atomic<std::uint64_t> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string tmp_name =
        ".kctmp_" + std::to_string(now) + "_" + std::to_string(++counter) + ".tmp";
    const fs::path tmp_path = folder / fs::u8path(tmp_name);
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        if (!f) {
            err = "Could not create temporary file in " + folder.u8string();
            return false;
        }
        if (blob_size > 0 && !f.write((const char*)blob, (std::streamsize)blob_size)) {
            err = "Could not write preset data in " + folder.u8string();
            f.close();
            std::error_code ec;
            fs::remove(tmp_path, ec);
            return false;
        }
        if (!trailer.empty() && !f.write((const char*)trailer.data(), (std::streamsize)trailer.size())) {
            err = "Could not write preset metadata in " + folder.u8string();
            f.close();
            std::error_code ec;
            fs::remove(tmp_path, ec);
            return false;
        }
        f.flush();
        if (!f.good()) {
            err = "Could not finish writing preset in " + folder.u8string();
            f.close();
            std::error_code ec;
            fs::remove(tmp_path, ec);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp_path, target, ec);
#ifdef _WIN32
    if (ec) {
        // On older Windows CRT implementations, rename may fail when target exists.
        std::error_code ec2;
        if (fs::exists(target, ec2) && !ec2) {
            const fs::path backup = folder / fs::u8path(tmp_name + ".bak");
            ec.clear();
            fs::rename(target, backup, ec);
            if (!ec) {
                fs::rename(tmp_path, target, ec);
                if (!ec) {
                    std::error_code ec3;
                    fs::remove(backup, ec3);
                } else {
                    std::error_code ec3;
                    fs::rename(backup, target, ec3);
                }
            }
        }
    }
#endif
    if (ec) {
        err = "Could not move preset into place: " + target.u8string();
        std::error_code ec2;
        fs::remove(tmp_path, ec2);
        return false;
    }
    return true;
}

std::int64_t file_mtime_seconds(const fs::path& p) {
    std::error_code ec;
    const auto ftime = fs::last_write_time(p, ec);
    if (ec) return 0;
    const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    return std::chrono::duration_cast<std::chrono::seconds>(sctp.time_since_epoch()).count();
}

// ---------------------------------------------------------------- text parsing
bool decode_ksc2_payload(const std::uint8_t* payload, std::size_t payload_len, ParsedPreset& out,
                         std::string& err, int& err_rank) {
    if (payload_len < 5) {
        err = "The preset text is damaged (payload too short).";
        err_rank = 2;
        return false;
    }
    const std::uint8_t ver = payload[0];
    if (ver != kKsc2Version) {
        if (ver > kKsc2Version) {
            err = "This preset is from a newer version of K-space Convolver (format version " +
                  std::to_string(ver) + ").";
            err_rank = 4;
        } else {
            err = "The preset text is damaged (invalid format version).";
            err_rank = 2;
        }
        return false;
    }
    const std::uint32_t raw_len = read_u32_le(payload + 1);
    if (raw_len == 0 || raw_len > kMaxRawBytes) {
        err = "The preset text is damaged (invalid uncompressed size).";
        err_rank = 2;
        return false;
    }
    std::vector<char> raw(raw_len);
    const int got = stbi_zlib_decode_buffer(raw.data(), (int)raw_len, (const char*)payload + 5,
                                            (int)(payload_len - 5));
    if (got != (int)raw_len) {
        err = "The preset text is damaged (decompression failed).";
        err_rank = 2;
        return false;
    }

    BufReader r{reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()};
    ParsedPreset tmp;
    float sender_fs = 48000.0f;
    if (!r.f32(sender_fs) || !std::isfinite(sender_fs) || sender_fs < 1000.0f || sender_fs > 768000.0f) {
        err = "The preset text is damaged (invalid sample rate).";
        err_rank = 2;
        return false;
    }
    if (!r.str16(tmp.meta.name, kMaxNameBytes) || !r.str16(tmp.meta.category, kMaxCategoryBytes) ||
        !r.str16(tmp.meta.notes, kMaxNotesBytes)) {
        err = "The preset text is damaged (invalid metadata).";
        err_rank = 2;
        return false;
    }
    std::uint8_t flags = 0, warn_count = 0;
    if (!r.u8(flags) || !r.u8(warn_count)) {
        err = "The preset text is damaged (invalid flags).";
        err_rank = 2;
        return false;
    }
    tmp.background_missing = (flags & kFlagBgMissing) != 0;
    tmp.clip_missing = (flags & kFlagClipMissing) != 0;
    tmp.frames_missing = (flags & kFlagFramesMissing) != 0;
    for (std::uint8_t i = 0; i < warn_count; ++i) {
        std::string w;
        if (!r.str16(w, 2048)) {
            err = "The preset text is damaged (invalid warning).";
            err_rank = 2;
            return false;
        }
        tmp.warnings.push_back(std::move(w));
    }
    std::int32_t bg_kind = 0;
    float peak = 1.0f;
    std::uint32_t rle_len = 0;
    if (!r.i32(bg_kind) || !r.f32(peak) || !std::isfinite(peak) || peak <= 0.0f || !r.u32(rle_len)) {
        err = "The preset text is damaged (invalid header).";
        err_rank = 2;
        return false;
    }
    if (rle_len > r.n - r.at) {
        err = "The preset text is damaged (truncated state data).";
        err_rank = 2;
        return false;
    }
    std::vector<std::uint8_t> state_blob;
    if (!rle_decode_zeros(r.p + r.at, rle_len, kMaxRawBytes, state_blob)) {
        err = "The preset text is damaged (corrupt state data).";
        err_rank = 2;
        return false;
    }
    r.at += rle_len;
    if (!tmp.model.deserialize(state_blob.data(), state_blob.size())) {
        if (state_blob_is_newer(state_blob.data(), state_blob.size())) {
            err = "This preset is from a newer version of K-space Convolver.";
            err_rank = 4;
        } else {
            err = "The preset text is damaged (corrupt preset state).";
            err_rank = 2;
        }
        return false;
    }
    if (!decode_layer(r, tmp.model.cv.paint)) {
        err = "The preset text is damaged (corrupt paint layer).";
        err_rank = 2;
        return false;
    }
    if (bg_kind == -1) {
        if (!decode_layer(r, tmp.model.cv.bg)) {
            err = "The preset text is damaged (corrupt background layer).";
            err_rank = 2;
            return false;
        }
        tmp.model.cv.bg_tag = -1;
    } else {
        bool bg_miss = false;
        if (!rebuild_background(tmp.model.cv, bg_kind, sender_fs, bg_miss, err, err_rank)) return false;
        tmp.background_missing = tmp.background_missing || bg_miss;
    }
    if (r.at != r.n) {
        err = "The preset text is damaged (unexpected trailing data).";
        err_rank = 2;
        return false;
    }
    tmp.model.cv.peak = peak;
    tmp.model.fs = sender_fs;
    tmp.model.touch();
    out = std::move(tmp);
    return true;
}

bool try_parse_ksc2(const std::string& text, std::size_t start, ParsedPreset& out, std::string& err,
                    int& err_rank) {
    std::vector<std::uint8_t> bytes;
    unsigned acc = 0;
    int bits = 0;
    std::size_t b64_count = 0;
    std::size_t pad_count = 0;
    bool have_header = false;
    std::uint32_t payload_len = 0;
    std::uint32_t expected_crc = 0;
    std::size_t total_bytes = 0;
    std::size_t expected_b64 = 0;
    bool early_pad_err = false;

    std::size_t i = start;
    while (i < text.size()) {
        if (have_header && b64_count >= expected_b64) break;
        const std::size_t sk = skip_len(text, i);
        if (sk > 0) {
            i += sk;
            continue;
        }
        char ch = 0;
        std::size_t step = 0;
        if (!read_b64_char(text, i, ch, step)) break;
        i += step;

        ++b64_count;
        if (ch == '=') {
            ++pad_count;
            // Padding may only appear at the very end of the encoded message.
            if (!have_header || b64_count < expected_b64 - 2) {
                early_pad_err = true;
                break;
            }
        } else {
            if (pad_count > 0) {
                early_pad_err = true;
                break;
            }
            const int v = b64_val(ch);
            acc = (acc << 6) | (unsigned)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                bytes.push_back((std::uint8_t)((acc >> bits) & 0xFFu));
            }
        }

        if (!have_header && bytes.size() >= 8) {
            payload_len = read_u32_le(bytes.data());
            expected_crc = read_u32_le(bytes.data() + 4);
            if (payload_len == 0 || payload_len > kMaxCompressedBytes) {
                err = "The preset text is damaged (invalid length header).";
                err_rank = 2;
                return false;
            }
            total_bytes = 8u + (std::size_t)payload_len;
            expected_b64 = ((total_bytes + 2u) / 3u) * 4u;
            have_header = true;
        }
    }

    if (early_pad_err) {
        err = "The preset text is damaged (invalid base64 padding).";
        err_rank = 2;
        return false;
    }
    if (!have_header) {
        err = "The preset text was cut off (only " + std::to_string(b64_count) + " characters arrived).";
        err_rank = 3;
        return false;
    }
    if (b64_count < expected_b64) {
        err = "The preset text was cut off (" + std::to_string(b64_count) + " of " +
              std::to_string(expected_b64) + " characters arrived).";
        err_rank = 3;
        return false;
    }
    const std::size_t expected_pad = (3u - (total_bytes % 3u)) % 3u;
    if (pad_count != expected_pad || bytes.size() < total_bytes) {
        err = "The preset text is damaged (invalid base64 encoding).";
        err_rank = 2;
        return false;
    }
    if (crc32_compute(bytes.data() + 8, payload_len) != expected_crc) {
        err = "The preset text is damaged (checksum mismatch).";
        err_rank = 2;
        return false;
    }
    return decode_ksc2_payload(bytes.data() + 8, payload_len, out, err, err_rank);
}

bool decode_ksc1_bytes(const std::uint8_t* z, std::size_t zlen, ParsedPreset& out, std::string& err,
                       int& err_rank) {
    if (zlen < 8) {
        err = "The preset text was cut off (" + std::to_string(zlen) + " bytes arrived).";
        err_rank = 3;
        return false;
    }
    // Verify zlib header (RFC 1950): CM == 8, CINFO <= 7, (CMF*256+FLG) % 31 == 0.
    const unsigned cmf = z[0], flg = z[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u || (((cmf << 8) | flg) % 31u) != 0u) {
        err = "The preset text is damaged (invalid zlib header).";
        err_rank = 2;
        return false;
    }
    std::vector<char> raw(kMaxKsc1RawBytes);
    const int raw_len = stbi_zlib_decode_buffer(raw.data(), (int)raw.size(), (const char*)z, (int)zlen);
    if (raw_len < 0) {
        err = "The preset text is damaged or incomplete.";
        err_rank = 2;
        return false;
    }
    // stb_image does not check the Adler-32 trailer at the end of the zlib stream.
    const std::uint32_t expected_adler = read_u32_be(z + zlen - 4);
    const std::uint32_t actual_adler =
        adler32_compute(reinterpret_cast<const std::uint8_t*>(raw.data()), (std::size_t)raw_len);
    if (actual_adler != expected_adler) {
        err = "The preset text is damaged (checksum mismatch).";
        err_rank = 2;
        return false;
    }
    if (raw_len < 8 || std::memcmp(raw.data(), "KCT1", 4) != 0) {
        err = "The preset text is damaged (not a K-space Convolver preset).";
        err_rank = 2;
        return false;
    }
    const std::int32_t kind = (std::int32_t)read_u32_le(reinterpret_cast<const std::uint8_t*>(raw.data()) + 4);
    ParsedPreset tmp;
    const std::uint8_t* state_ptr = reinterpret_cast<const std::uint8_t*>(raw.data()) + 8;
    const std::size_t state_len = (std::size_t)raw_len - 8;
    if (!tmp.model.deserialize(state_ptr, state_len)) {
        if (state_blob_is_newer(state_ptr, state_len)) {
            err = "This preset is from a newer version of K-space Convolver.";
            err_rank = 4;
        } else {
            err = "The preset text is damaged (corrupt preset state).";
            err_rank = 2;
        }
        return false;
    }
    const float peak = tmp.model.cv.peak;
    bool bg_miss = false;
    if (!rebuild_background(tmp.model.cv, kind, 48000.0f, bg_miss, err, err_rank)) return false;
    tmp.model.cv.peak = peak;
    tmp.background_missing = bg_miss;
    if (bg_miss)
        tmp.warnings.push_back(
            "The custom background image/file was not included; the receiver's background will be kept.");
    tmp.model.touch();
    out = std::move(tmp);
    return true;
}

bool try_parse_ksc1(const std::string& text, std::size_t start, ParsedPreset& out, std::string& err,
                    int& err_rank) {
    std::vector<std::uint8_t> z;
    std::vector<std::size_t> ws_marks;  // byte lengths at ASCII whitespace on 4-char boundaries
    unsigned acc = 0;
    int bits = 0;
    int group = 0;
    int pad = 0;
    bool seen_pad = false;
    bool bad_pad = false;

    std::size_t i = start;
    while (i < text.size()) {
        bool is_ws = false;
        const std::size_t sk = skip_len(text, i, &is_ws);
        if (sk > 0) {
            if (is_ws && !seen_pad && group == 0 && z.size() >= 8) {
                if (ws_marks.empty() || ws_marks.back() != z.size()) ws_marks.push_back(z.size());
            }
            i += sk;
            continue;
        }
        char ch = 0;
        std::size_t step = 0;
        if (!read_b64_char(text, i, ch, step)) break;
        i += step;

        if (ch == '=') {
            seen_pad = true;
            ++pad;
            ++group;
            if (group == 4) break;
            if (group < 3) {
                bad_pad = true;
                break;
            }
            continue;
        }
        if (seen_pad) {
            bad_pad = true;
            break;
        }
        const int v = b64_val(ch);
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            z.push_back((std::uint8_t)((acc >> bits) & 0xFFu));
            if (z.size() > kMaxCompressedBytes) {
                err = "The preset text is damaged (too large).";
                err_rank = 2;
                return false;
            }
        }
        ++group;
        if (group == 4) group = 0;
    }

    if (bad_pad || pad > 2) {
        err = "The preset text is damaged (invalid base64 padding).";
        err_rank = 2;
        return false;
    }
    if (z.empty()) {
        err = "The preset text was cut off (no data arrived).";
        err_rank = 3;
        return false;
    }
    if (decode_ksc1_bytes(z.data(), z.size(), out, err, err_rank)) return true;

    // For unpadded KSC1 followed by ordinary words after white space, try stopping
    // at recent white-space boundaries (most recent first, bounded count).
    std::string sub_err;
    int sub_rank = 0;
    const std::size_t limit = ws_marks.size() > 16 ? ws_marks.size() - 16 : 0;
    for (std::size_t k = ws_marks.size(); k > limit; --k) {
        const std::size_t len = ws_marks[k - 1];
        if (len >= z.size()) continue;
        if (decode_ksc1_bytes(z.data(), len, out, sub_err, sub_rank)) return true;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------- factory presets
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
    m.push_undo_all();
    Params p = fresh(m.prm);
    m.cv.paint.zero();
    switch (i) {
        case PSmallRoom:
        case PHall:
            p.mapping = 0;
            // decay_s is the time to fall to 1/e: ln(1000) of them make 60 dB.
            p.decay_s = (i == PSmallRoom ? 0.35f : 2.2f) / 6.907755f;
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

// ---------------------------------------------------------------- user library
std::string preset_folder() {
#ifdef _WIN32
    const wchar_t* base = _wgetenv(L"APPDATA");
    if (base && *base) return (fs::path(base) / L"K-space Convolver" / L"Presets").u8string();
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home && *home)
        return (fs::u8path(home) / "Library" / "Application Support" / "K-space Convolver" / "Presets").u8string();
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return (fs::u8path(xdg) / "kspace-convolver" / "presets").u8string();
    const char* home = std::getenv("HOME");
    if (home && *home) return (fs::u8path(home) / ".config" / "kspace-convolver" / "presets").u8string();
#endif
    return "presets";
}

std::string clean_preset_name(const std::string& name) {
    std::string o;
    o.reserve(name.size());
    for (char c : name) {
        const unsigned char u = (unsigned char)c;
        if (u < 0x20u || u == 0x7Fu) continue;
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' ||
            c == '*')
            continue;
        o += c;
    }
    auto trim = [](std::string& s) {
        while (!s.empty() && s.front() == ' ') s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    };
    trim(o);
    if (o.empty()) return {};
    if (is_reserved_windows_name(o)) o += '_';
    o = utf8_truncate(o, kMaxNameBytes);
    trim(o);
    if (o.empty()) return {};
    if (is_reserved_windows_name(o) && o.size() < kMaxNameBytes) o += '_';
    return o;
}

std::vector<PresetEntry> scan_presets(const std::string& folder) {
    std::vector<PresetEntry> out;
    try {
        const fs::path dir = fs::u8path(folder);
        std::error_code ec;
        if (!fs::is_directory(dir, ec) || ec) return out;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            const fs::path p = it->path();
            if (!ascii_iequals(p.extension().u8string(), kExt)) continue;

            PresetEntry entry;
            entry.meta.name = p.stem().u8string();
            entry.modified = file_mtime_seconds(p);

            std::vector<std::uint8_t> data;
            if (!read_file_bytes(p, data, entry.error)) {
                entry.ok = false;
                out.push_back(std::move(entry));
                continue;
            }
            std::size_t blob_size = 0;
            PresetMeta meta;
            bool has_trailer = false;
            if (!parse_binary_preset_header(data, blob_size, meta, has_trailer, entry.error)) {
                entry.ok = false;
                out.push_back(std::move(entry));
                continue;
            }
            CanvasModel tmp;
            if (!tmp.deserialize(data.data(), blob_size)) {
                entry.ok = false;
                entry.error = state_blob_is_newer(data.data(), blob_size)
                                  ? "This preset file is from a newer version of K-space Convolver."
                                  : "The preset file is damaged (corrupt preset data).";
                out.push_back(std::move(entry));
                continue;
            }
            entry.ok = true;
            if (has_trailer) {
                entry.meta.category = meta.category;
                entry.meta.notes = meta.notes;
            }
            out.push_back(std::move(entry));
        }
        std::sort(out.begin(), out.end(), [](const PresetEntry& a, const PresetEntry& b) {
            if (!ascii_iequals(a.meta.name, b.meta.name)) return ascii_iless(a.meta.name, b.meta.name);
            return a.meta.name < b.meta.name;
        });
    } catch (...) {
        // scan_presets never throws.
    }
    return out;
}

bool preset_matches(const PresetMeta& m, const std::string& query) {
    const std::string nl = ascii_lower_str(m.name);
    const std::string cl = ascii_lower_str(m.category);
    const std::string tl = ascii_lower_str(m.notes);
    std::size_t i = 0;
    while (i < query.size()) {
        while (i < query.size() && std::isspace((unsigned char)query[i])) ++i;
        if (i >= query.size()) break;
        std::size_t j = i;
        while (j < query.size() && !std::isspace((unsigned char)query[j])) ++j;
        const std::string word = ascii_lower_str(query.substr(i, j - i));
        if (nl.find(word) == std::string::npos && cl.find(word) == std::string::npos &&
            tl.find(word) == std::string::npos)
            return false;
        i = j;
    }
    return true;
}

SaveResult save_preset(const CanvasModel& m, const std::string& folder, const PresetMeta& meta, bool overwrite,
                       std::string& err) {
    const std::string clean = clean_preset_name(meta.name);
    if (clean.empty()) {
        err = "Give the preset a valid name.";
        return SaveResult::Failed;
    }
    const fs::path dir = fs::u8path(folder);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        err = "Could not create preset folder: " + folder;
        return SaveResult::Failed;
    }
    const std::string existing = folder_find_preset(dir, clean);
    if (!existing.empty() && !overwrite) return SaveResult::Exists;
    const fs::path target = existing.empty() ? (dir / fs::u8path(clean + kExt)) : fs::u8path(existing);

    PresetMeta stored;
    stored.name = existing.empty() ? clean : fs::u8path(existing).stem().u8string();
    stored.category = utf8_truncate(meta.category, kMaxCategoryBytes);
    stored.notes = utf8_truncate(meta.notes, kMaxNotesBytes);

    std::vector<std::uint8_t> blob;
    m.serialize(blob);
    std::vector<std::uint8_t> trailer;
    build_trailer(stored, blob, trailer);

    if (!write_file_atomic(dir, target, blob.data(), blob.size(), trailer, err)) return SaveResult::Failed;
    return SaveResult::Saved;
}

static bool read_binary_preset_path(const fs::path& p, ParsedPreset& out, std::string& err) {
    std::vector<std::uint8_t> data;
    if (!read_file_bytes(p, data, err)) return false;
    std::size_t blob_size = 0;
    PresetMeta meta;
    bool has_trailer = false;
    if (!parse_binary_preset_header(data, blob_size, meta, has_trailer, err)) return false;
    ParsedPreset tmp;
    if (!tmp.model.deserialize(data.data(), blob_size)) {
        err = state_blob_is_newer(data.data(), blob_size)
                  ? "This preset file is from a newer version of K-space Convolver."
                  : "The preset file is damaged (corrupt preset data).";
        return false;
    }
    tmp.meta = std::move(meta);
    tmp.meta.name = p.stem().u8string();
    out = std::move(tmp);
    return true;
}

bool read_preset(const std::string& folder, const std::string& name, ParsedPreset& out, std::string& err) {
    const std::string clean = clean_preset_name(name);
    if (clean.empty()) {
        err = "Give the preset a valid name.";
        return false;
    }
    const std::string found = folder_find_preset(fs::u8path(folder), clean);
    if (found.empty()) {
        err = "Could not find the preset \"" + name + "\".";
        return false;
    }
    return read_binary_preset_path(fs::u8path(found), out, err);
}

bool read_preset_file(const std::string& path, ParsedPreset& out, std::string& err) {
    const fs::path p = fs::u8path(path);
    std::vector<std::uint8_t> data;
    if (!read_file_bytes(p, data, err)) return false;

    const bool looks_binary =
        (data.size() >= 4 && read_u32_le(data.data()) == kStateMagic) ||
        (data.size() >= 16 && read_u32_le(data.data() + data.size() - 4) == kFileTrailerMagic);
    if (looks_binary) {
        std::size_t blob_size = 0;
        PresetMeta meta;
        bool has_trailer = false;
        if (!parse_binary_preset_header(data, blob_size, meta, has_trailer, err)) return false;
        ParsedPreset tmp;
        if (!tmp.model.deserialize(data.data(), blob_size)) {
            err = state_blob_is_newer(data.data(), blob_size)
                      ? "This preset file is from a newer version of K-space Convolver."
                      : "The preset file is damaged (corrupt preset data).";
            return false;
        }
        tmp.meta = std::move(meta);
        tmp.meta.name = p.stem().u8string();
        out = std::move(tmp);
        return true;
    }

    const std::string text(reinterpret_cast<const char*>(data.data()), data.size());
    ParsedPreset tmp;
    std::string text_err;
    if (parse_preset_text(text, tmp, text_err)) {
        out = std::move(tmp);
        return true;
    }
    if (ascii_iequals(p.extension().u8string(), kExt))
        err = "The preset file is damaged (not a valid K-space Convolver preset).";
    else
        err = text_err;
    return false;
}

void apply_preset(CanvasModel& m, const ParsedPreset& p, const PresetParts& parts) {
    m.end_stroke();
    m.push_undo_all();
    if (parts.settings) m.prm = p.model.prm;
    if (parts.midi) m.midi = p.model.midi;
    if (parts.rack) {
        FxState fx = p.model.fx;
        if (p.frames_missing) {
            for (int k = 0; k < kc::kFxFrames; ++k) fx.frame[k] = m.fx.frame[k];
        }
        fx.fast_frames = m.fx.fast_frames;
        // How the plugin is set up, not part of a sound.
        fx.stereo = m.fx.stereo;
        fx.limiter = m.fx.limiter;
        fx.s.width = m.fx.s.width;
        fx.scene_glide_s = m.fx.scene_glide_s;
        std::copy_n(m.fx.s.shape, kc::kShapeKnobs, fx.s.shape);  // these belong to the settings
        m.fx = std::move(fx);
    }
    if (parts.settings) std::copy_n(p.model.fx.s.shape, kc::kShapeKnobs, m.fx.s.shape);
    if (parts.canvas) {
        const Layer old_bg = m.cv.bg;
        const int old_bg_tag = m.cv.bg_tag;
        const std::shared_ptr<const AudioClip> old_clip = m.cv.clip;
        const Canvas old = m.cv;
        m.cv = p.model.cv;
        if (!m.cv.mesh) m.cv.mesh = old.mesh;  // preset text leaves these out
        if (!m.cv.film) m.cv.film = old.film;
        if (p.background_missing) {
            m.cv.bg = old_bg;
            m.cv.bg_tag = old_bg_tag;
        }
        if (p.clip_missing) m.cv.clip = old_clip;
    }
    m.touch();
}

bool rename_preset(const std::string& folder, const std::string& from, const std::string& to, std::string& err) {
    const std::string cfrom = clean_preset_name(from);
    const std::string cto = clean_preset_name(to);
    if (cfrom.empty() || cto.empty()) {
        err = "Give the preset a valid name.";
        return false;
    }
    const fs::path dir = fs::u8path(folder);
    const std::string old_str = folder_find_preset(dir, cfrom);
    if (old_str.empty()) {
        err = "Could not find the preset \"" + from + "\".";
        return false;
    }
    const std::string existing_to = folder_find_preset(dir, cto);
    if (!existing_to.empty() && !ascii_iequals(fs::u8path(existing_to).stem().u8string(),
                                               fs::u8path(old_str).stem().u8string())) {
        err = "A preset named \"" + cto + "\" already exists.";
        return false;
    }
    const fs::path old_path = fs::u8path(old_str);
    const fs::path new_path = dir / fs::u8path(cto + kExt);
    if (old_path == new_path) return true;
    std::error_code ec;
    fs::rename(old_path, new_path, ec);
    if (ec) {
        err = "Could not rename \"" + from + "\" to \"" + cto + "\".";
        return false;
    }
    return true;
}

bool set_preset_meta(const std::string& folder, const std::string& name, const std::string& category,
                     const std::string& notes, std::string& err) {
    const std::string clean = clean_preset_name(name);
    if (clean.empty()) {
        err = "Give the preset a valid name.";
        return false;
    }
    const fs::path dir = fs::u8path(folder);
    const std::string found = folder_find_preset(dir, clean);
    if (found.empty()) {
        err = "Could not find the preset \"" + name + "\".";
        return false;
    }
    const fs::path p = fs::u8path(found);
    std::vector<std::uint8_t> data;
    if (!read_file_bytes(p, data, err)) return false;
    std::size_t blob_size = 0;
    PresetMeta old_meta;
    bool has_trailer = false;
    if (!parse_binary_preset_header(data, blob_size, old_meta, has_trailer, err)) return false;
    CanvasModel tmp;
    if (!tmp.deserialize(data.data(), blob_size)) {
        err = state_blob_is_newer(data.data(), blob_size)
                  ? "This preset file is from a newer version of K-space Convolver."
                  : "The preset file is damaged (corrupt preset data).";
        return false;
    }
    std::vector<std::uint8_t> blob(data.begin(), data.begin() + (std::ptrdiff_t)blob_size);
    PresetMeta meta;
    meta.name = p.stem().u8string();
    meta.category = utf8_truncate(category, kMaxCategoryBytes);
    meta.notes = utf8_truncate(notes, kMaxNotesBytes);
    std::vector<std::uint8_t> trailer;
    build_trailer(meta, blob, trailer);
    return write_file_atomic(dir, p, blob.data(), blob.size(), trailer, err);
}

static bool parse_deleted_name(const fs::path& p, std::string& orig_stem, std::uint64_t& seq) {
    if (!ascii_iequals(p.extension().u8string(), kExt)) return false;
    const std::string inner = p.stem().u8string();
    const std::size_t dot = inner.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= inner.size()) return false;
    std::uint64_t v = 0;
    for (std::size_t i = dot + 1; i < inner.size(); ++i) {
        const char c = inner[i];
        if (c < '0' || c > '9') return false;
        if (v > (std::numeric_limits<std::uint64_t>::max() - 9) / 10) return false;
        v = v * 10 + (std::uint64_t)(c - '0');
    }
    orig_stem = inner.substr(0, dot);
    seq = v;
    return true;
}

bool delete_preset(const std::string& folder, const std::string& name, std::string& err) {
    const std::string clean = clean_preset_name(name);
    if (clean.empty()) {
        err = "Give the preset a valid name.";
        return false;
    }
    const fs::path dir = fs::u8path(folder);
    const std::string found = folder_find_preset(dir, clean);
    if (found.empty()) {
        err = "Could not find the preset \"" + name + "\".";
        return false;
    }
    const fs::path src = fs::u8path(found);
    const fs::path del_dir = dir / fs::u8path("Deleted");
    std::error_code ec;
    fs::create_directories(del_dir, ec);
    if (ec) {
        err = "Could not create the Deleted folder.";
        return false;
    }
    std::uint64_t max_seq = 0;
    for (fs::directory_iterator it(del_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string os;
        std::uint64_t s = 0;
        if (parse_deleted_name(it->path(), os, s) && s > max_seq) max_seq = s;
    }
    const std::string dst_name = src.stem().u8string() + "." + std::to_string(max_seq + 1) + kExt;
    const fs::path dst = del_dir / fs::u8path(dst_name);
    ec.clear();
    fs::rename(src, dst, ec);
    if (ec) {
        err = "Could not delete \"" + name + "\".";
        return false;
    }
    return true;
}

bool restore_preset(const std::string& folder, const std::string& name, std::string& err) {
    const std::string clean = clean_preset_name(name);
    if (clean.empty()) {
        err = "Give the preset a valid name.";
        return false;
    }
    const fs::path dir = fs::u8path(folder);
    if (!folder_find_preset(dir, clean).empty()) {
        err = "A preset named \"" + clean + "\" already exists.";
        return false;
    }
    const fs::path del_dir = dir / fs::u8path("Deleted");
    std::error_code ec;
    if (!fs::is_directory(del_dir, ec) || ec) {
        err = "No deleted preset named \"" + name + "\" was found.";
        return false;
    }
    bool found = false;
    fs::path best_path;
    std::string best_stem;
    std::uint64_t best_seq = 0;
    std::int64_t best_time = 0;
    for (fs::directory_iterator it(del_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec) || fec) continue;
        std::string os;
        std::uint64_t s = 0;
        if (!parse_deleted_name(it->path(), os, s)) continue;
        if (!ascii_iequals(os, clean)) continue;
        const std::int64_t mt = file_mtime_seconds(it->path());
        if (!found || s > best_seq || (s == best_seq && mt > best_time)) {
            found = true;
            best_path = it->path();
            best_stem = os;
            best_seq = s;
            best_time = mt;
        }
    }
    if (!found) {
        err = "No deleted preset named \"" + name + "\" was found.";
        return false;
    }
    const fs::path dst = dir / fs::u8path(best_stem + kExt);
    ec.clear();
    fs::rename(best_path, dst, ec);
    if (ec) {
        err = "Could not restore \"" + name + "\".";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- text form
std::string preset_to_text(const CanvasModel& m, const PresetMeta& meta, bool include_custom_bg,
                           PresetTextInfo* info) {
    if (info) {
        info->chars = 0;
        info->warnings.clear();
    }

    int bg_kind = m.cv.bg_tag;
    float bg_fs = (std::isfinite(m.fs) && m.fs >= 1000.0f && m.fs <= 768000.0f) ? m.fs : 48000.0f;
    if (bg_kind == -1) {
        if (all_zero(m.cv.bg)) {
            bg_kind = 0;
        } else if (same_layer_exact(cached_phantom_bg(), m.cv.bg)) {
            bg_kind = 1;
        } else {
            const auto& bgs = cached_factory_bgs();
            for (int i = 0; i < (int)bgs.size(); ++i) {
                if (same_layer_exact(bgs[i], m.cv.bg)) {
                    bg_kind = 100 + i;
                    bg_fs = 48000.0f;
                    break;
                }
            }
        }
    }

    std::uint8_t flags = 0;
    std::vector<std::string> warnings;
    if (bg_kind == -1 && !include_custom_bg) {
        bg_kind = -2;
        flags |= kFlagBgMissing;
        warnings.push_back(
            "The custom background image/file was not included; the receiver's background will be kept.");
    }
    if (m.prm.ir_source == 1 && m.cv.clip) {
        flags |= kFlagClipMissing;
        const std::string clip_name = m.cv.clip->name.empty() ? "audio clip" : m.cv.clip->name;
        warnings.push_back("The audio clip \"" + clip_name +
                           "\" is not included in preset text; the receiver's clip will be kept.");
    }
    for (int kind : {(int)kShMesh, (int)kShFilm})
        if (m.prm.ir_source == 2 && (m.prm.shape.a == kind || m.prm.shape.b == kind))
            warnings.push_back(std::string(kind == kShMesh ? "The 3D file" : "The film") +
                               " is not included in preset text; the receiver's own will be used.");
    int frame_count = 0;
    for (int k = 0; k < kc::kFxFrames; ++k)
        if (m.fx.frame[k]) ++frame_count;
    if (frame_count > 0) {
        flags |= kFlagFramesMissing;
        warnings.push_back(std::to_string(frame_count) +
                           (frame_count == 1 ? " rack frame is" : " rack frames are") +
                           " not included in preset text; the receiver's frames will be kept.");
    }

    // Serialize settings, rack (no frames) and MIDI mapping via CanvasModel::serialize.
    CanvasModel stripped;
    stripped.prm = m.prm;
    stripped.midi = m.midi;
    stripped.fx = m.fx;
    for (auto& fr : stripped.fx.frame) fr.reset();
    stripped.cv.bg.zero();
    stripped.cv.paint.zero();
    stripped.cv.clip.reset();
    stripped.cv.peak = m.cv.peak;
    stripped.cv.bg_tag = (bg_kind == -2) ? -1 : bg_kind;

    std::vector<std::uint8_t> state_blob;
    stripped.serialize(state_blob);
    std::vector<std::uint8_t> rle_state;
    rle_encode_zeros(state_blob, rle_state);

    std::vector<std::uint8_t> raw;
    raw.reserve(rle_state.size() + 4096);
    BufWriter rw{raw};
    rw.f32(bg_fs);
    rw.str16(utf8_truncate(meta.name, kMaxNameBytes));
    rw.str16(utf8_truncate(meta.category, kMaxCategoryBytes));
    rw.str16(utf8_truncate(meta.notes, kMaxNotesBytes));
    rw.u8(flags);
    const std::uint8_t wc = (std::uint8_t)std::min<std::size_t>(warnings.size(), 255u);
    rw.u8(wc);
    for (std::uint8_t i = 0; i < wc; ++i) rw.str16(warnings[i]);
    rw.i32(bg_kind);
    rw.f32(m.cv.peak);
    rw.u32((std::uint32_t)rle_state.size());
    rw.bytes(rle_state.data(), rle_state.size());
    encode_layer(m.cv.paint, raw);
    if (bg_kind == -1) encode_layer(m.cv.bg, raw);

    int zlen = 0;
    unsigned char* z = stbi_zlib_compress(raw.data(), (int)raw.size(), &zlen, 9);
    if (!z || zlen <= 0) {
        if (z) STBIW_FREE(z);
        return {};
    }

    const std::size_t payload_len = 5u + (std::size_t)zlen;
    std::vector<std::uint8_t> packet(8u + payload_len);
    packet[8] = kKsc2Version;
    write_u32_le(packet.data() + 9, (std::uint32_t)raw.size());
    std::memcpy(packet.data() + 13, z, (std::size_t)zlen);
    STBIW_FREE(z);

    write_u32_le(packet.data(), (std::uint32_t)payload_len);
    write_u32_le(packet.data() + 4, crc32_compute(packet.data() + 8, payload_len));

    const std::string text = "KSC2:" + b64_encode(packet.data(), packet.size());
    if (info) {
        info->chars = text.size();
        info->warnings = std::move(warnings);
    }
    return text;
}

bool parse_preset_text(const std::string& text, ParsedPreset& out, std::string& err) {
    std::string best_err = "No preset text found (it starts with KSC2: or KSC1:).";
    int best_rank = 0;

    for (std::size_t i = 0; i + 5 <= text.size(); ++i) {
        if (ascii_lower(text[i]) != 'k') continue;
        if (ascii_lower(text[i + 1]) != 's' || ascii_lower(text[i + 2]) != 'c' || text[i + 4] != ':')
            continue;
        const char ver = text[i + 3];
        if (ver != '2' && ver != '1') continue;

        std::string cur_err;
        int cur_rank = 0;
        const bool ok = (ver == '2') ? try_parse_ksc2(text, i + 5, out, cur_err, cur_rank)
                                     : try_parse_ksc1(text, i + 5, out, cur_err, cur_rank);
        if (ok) return true;
        if (cur_rank > best_rank) {
            best_rank = cur_rank;
            best_err = std::move(cur_err);
        }
    }
    err = std::move(best_err);
    return false;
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
