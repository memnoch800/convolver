#include "image_io.h"
#include "shape.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

#include "../../core/kspace_ir.h"
#include "src/webp/decode.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#define STBI_ONLY_PSD
#define STBI_ONLY_PNM
#define STBI_NO_STDIO
#include "stb_image.h"

namespace kcui {
namespace {

using Bytes = std::vector<unsigned char>;
constexpr long long kMaxPixels = 150LL * 1000 * 1000;
constexpr std::uintmax_t kMaxFile = 512u << 20;

// What a file is, by its first bytes: names lie (a WebP saved as .jpg).
enum class Kind { kUnknown, kPng, kJpeg, kGif, kBmp, kPsd, kPnm, kWebp, kTiff, kHeic, kAvif, kSvg, kPdf };

Kind sniff(const Bytes& b) {
    auto at = [&](std::size_t o, const char* m, std::size_t n) { return b.size() >= o + n && std::memcmp(b.data() + o, m, n) == 0; };
    if (at(0, "\x89PNG", 4)) return Kind::kPng;
    if (at(0, "\xff\xd8\xff", 3)) return Kind::kJpeg;
    if (at(0, "GIF8", 4)) return Kind::kGif;
    if (at(0, "8BPS", 4)) return Kind::kPsd;
    if (at(0, "RIFF", 4) && at(8, "WEBP", 4)) return Kind::kWebp;
    if (at(0, "II*\0", 4) || at(0, "MM\0*", 4)) return Kind::kTiff;
    if (at(4, "ftyp", 4)) {
        if (at(8, "avif", 4) || at(8, "avis", 4)) return Kind::kAvif;
        for (const char* h : {"heic", "heix", "hevc", "heim", "heis", "mif1", "msf1"})
            if (at(8, h, 4)) return Kind::kHeic;
    }
    if (at(0, "%PDF", 4)) return Kind::kPdf;
    if (at(0, "BM", 2)) return Kind::kBmp;
    if (b.size() > 2 && b[0] == 'P' && (b[1] == '5' || b[1] == '6')) return Kind::kPnm;
    const std::string head((const char*)b.data(), std::min<std::size_t>(b.size(), 1024));
    if (head.find("<svg") != std::string::npos) return Kind::kSvg;
    return Kind::kUnknown;
}

// The Orientation tag (1..8) of a TIFF header: EXIF is one, inside a JPEG.
int tiff_orientation(const unsigned char* t, std::size_t n) {
    if (n < 8) return 1;
    const bool le = t[0] == 'I';
    auto u16 = [&](std::size_t o) { return le ? t[o] | t[o + 1] << 8 : t[o] << 8 | t[o + 1]; };
    auto u32 = [&](std::size_t o) {
        return le ? (std::uint32_t)u16(o) | (std::uint32_t)u16(o + 2) << 16 : (std::uint32_t)u16(o) << 16 | (std::uint32_t)u16(o + 2);
    };
    const std::size_t ifd = u32(4);
    if (ifd > n - 2) return 1;
    const int count = u16(ifd);
    for (int i = 0; i < count; ++i) {
        const std::size_t e = ifd + 2 + 12 * (std::size_t)i;
        if (e + 12 > n) break;
        if (u16(e) == 0x0112) {
            const int v = u16(e + 8);
            return v >= 1 && v <= 8 ? v : 1;
        }
    }
    return 1;
}

int jpeg_orientation(const Bytes& b) {
    std::size_t i = 2;
    while (i + 4 <= b.size() && b[i] == 0xff) {
        const int m = b[i + 1];
        if (m == 0xff) { ++i; continue; }      // fill byte
        if (m == 0xda || m == 0xd9) break;     // picture data: no more tags
        const std::size_t len = (std::size_t)b[i + 2] << 8 | b[i + 3];
        if (len < 2 || i + 2 + len > b.size()) break;
        if (m == 0xe1 && len > 16 && std::memcmp(&b[i + 4], "Exif\0\0", 6) == 0) return tiff_orientation(&b[i + 10], len - 8);
        i += 2 + len;
    }
    return 1;
}

// Turns the stored picture the way the camera was held.
void orient(std::vector<float>& px, int& w, int& h, int o) {
    if (o <= 1 || o > 8) return;
    const bool swap = o >= 5;
    const int W = swap ? h : w, H = swap ? w : h;
    std::vector<float> out(px.size());
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            int sx = swap ? y : x, sy = swap ? x : y;
            if (o == 2 || o == 3 || o == 7 || o == 8) sx = w - 1 - sx;
            if (o == 3 || o == 4 || o == 6 || o == 7) sy = h - 1 - sy;
            out[(std::size_t)y * W + x] = px[(std::size_t)sy * w + sx];
        }
    px.swap(out);
    w = W;
    h = H;
}

float luma(float r, float g, float b) { return 0.299f * r + 0.587f * g + 0.114f * b; }

// Transparent parts count as black, whatever colour hides in them. Black ink on
// a clear sheet (logos, drawings) would vanish that way: there the ink is the light.
void from_rgba(const unsigned char* d, int w, int h, std::vector<float>& px) {
    px.resize((std::size_t)w * h);
    float top = 0.0f, ink = 0.0f;
    bool clear = false;
    for (std::size_t i = 0; i < px.size(); ++i) {
        const float a = d[4 * i + 3] / 255.0f;
        px[i] = a * luma(d[4 * i], d[4 * i + 1], d[4 * i + 2]) / 255.0f;
        top = std::max(top, px[i]);
        ink = std::max(ink, a);
        clear |= a < 0.5f;
    }
    if (clear && ink > 0.5f && top < 0.1f)
        for (std::size_t i = 0; i < px.size(); ++i) px[i] = d[4 * i + 3] / 255.0f;
}

bool from_stb(const Bytes& b, std::vector<float>& px, int& w, int& h, std::string& why) {
    int comp = 0;
    const int len = (int)b.size();
    if (!stbi_info_from_memory(b.data(), len, &w, &h, &comp)) {
        why = "damaged, or not a picture";
        return false;
    }
    if ((long long)w * h > kMaxPixels) {
        why = "too large: " + std::to_string(w) + " x " + std::to_string(h);
        return false;
    }
    if (stbi_is_16_bit_from_memory(b.data(), len) && comp < 3) {
        // 16-bit grey: scans and microscopes often use only the lowest part of the range.
        stbi_us* d = stbi_load_16_from_memory(b.data(), len, &w, &h, &comp, 1);
        if (!d) { why = "damaged"; return false; }
        px.assign(d, d + (std::size_t)w * h);
        stbi_image_free(d);
        float top = 0.0f;
        for (float v : px) top = std::max(top, v);
        const float s = top <= 0.0f ? 0.0f : 1.0f / (top < 0.5f * 65535.0f ? top : 65535.0f);
        for (float& v : px) v *= s;
        return true;
    }
    const bool alpha = comp == 2 || comp == 4;
    unsigned char* d = stbi_load_from_memory(b.data(), len, &w, &h, &comp, alpha ? 4 : 1);
    if (!d) { why = "damaged"; return false; }
    if (alpha) {
        from_rgba(d, w, h, px);
    } else {
        px.resize((std::size_t)w * h);
        for (std::size_t i = 0; i < px.size(); ++i) px[i] = d[i] / 255.0f;
    }
    stbi_image_free(d);
    return true;
}

bool from_webp(const Bytes& b, std::vector<float>& px, int& w, int& h, std::string& why) {
    WebPBitstreamFeatures f;
    if (WebPGetFeatures(b.data(), b.size(), &f) != VP8_STATUS_OK) { why = "damaged"; return false; }
    const unsigned char* at = b.data();
    std::size_t n = b.size();
    if (f.has_animation) {  // the first frame: what follows the 16 bytes of its header
        auto u32 = [&](std::size_t o) { return (std::size_t)b[o] | (std::size_t)b[o + 1] << 8 | (std::size_t)b[o + 2] << 16 | (std::size_t)b[o + 3] << 24; };
        std::size_t o = 12;
        while (o + 8 <= b.size() && std::memcmp(&b[o], "ANMF", 4) != 0) o += 8 + u32(o + 4) + (u32(o + 4) & 1);
        if (o + 24 > b.size()) { why = "damaged"; return false; }
        at = b.data() + o + 24;
        n = std::min(b.size() - o - 24, u32(o + 4) < 16 ? 0 : u32(o + 4) - 16);
    }
    unsigned char* d = WebPDecodeRGBA(at, n, &w, &h);
    if (!d) { why = "damaged"; return false; }
    from_rgba(d, w, h, px);
    WebPFree(d);
    return true;
}

// The system's own decoders, for the formats above do not cover.
#if defined(_WIN32)
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

bool from_system(const Bytes& b, std::vector<float>& px, int& w, int& h) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ok = [&] {
        Com<IWICImagingFactory> f;
        Com<IWICStream> st;
        Com<IWICBitmapDecoder> dec;
        Com<IWICBitmapFrameDecode> fr;
        Com<IWICFormatConverter> cv;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&f.p))) return false;
        if (FAILED(f->CreateStream(&st.p)) || FAILED(st->InitializeFromMemory((BYTE*)b.data(), (DWORD)b.size()))) return false;
        if (FAILED(f->CreateDecoderFromStream(st.p, nullptr, WICDecodeMetadataCacheOnDemand, &dec.p))) return false;
        if (FAILED(dec->GetFrame(0, &fr.p)) || FAILED(f->CreateFormatConverter(&cv.p))) return false;
        if (FAILED(cv->Initialize(fr.p, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
        UINT uw = 0, uh = 0;
        if (FAILED(cv->GetSize(&uw, &uh)) || !uw || !uh || (long long)uw * uh > kMaxPixels) return false;
        std::vector<unsigned char> d((std::size_t)uw * uh * 4);
        if (FAILED(cv->CopyPixels(nullptr, uw * 4, (UINT)d.size(), d.data()))) return false;
        for (std::size_t i = 0; i < d.size(); i += 4) std::swap(d[i], d[i + 2]);
        w = (int)uw;
        h = (int)uh;
        from_rgba(d.data(), w, h, px);
        return true;
    }();
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}
#elif defined(__APPLE__)
bool from_system(const Bytes& b, std::vector<float>& px, int& w, int& h) {
    CFDataRef data = CFDataCreate(nullptr, b.data(), (CFIndex)b.size());
    if (!data) return false;
    CGImageSourceRef src = CGImageSourceCreateWithData(data, nullptr);
    CFRelease(data);
    if (!src) return false;
    CGImageRef im = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
    CFRelease(src);
    if (!im) return false;
    w = (int)CGImageGetWidth(im);
    h = (int)CGImageGetHeight(im);
    bool ok = false;
    if (w > 0 && h > 0 && (long long)w * h <= kMaxPixels) {
        std::vector<unsigned char> d((std::size_t)w * h * 4, 0);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(d.data(), (std::size_t)w, (std::size_t)h, 8, (std::size_t)w * 4, cs,
                                               (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(cs);
        if (c) {
            CGContextDrawImage(c, CGRectMake(0, 0, w, h), im);
            CGContextRelease(c);
            for (std::size_t i = 0; i < d.size(); i += 4)  // undo the premultiplied alpha
                if (d[i + 3] && d[i + 3] < 255)
                    for (int k = 0; k < 3; ++k) d[i + k] = (unsigned char)std::min(255, d[i + k] * 255 / d[i + 3]);
            from_rgba(d.data(), w, h, px);
            ok = true;
        }
    }
    CGImageRelease(im);
    return ok;
}
#else
bool from_system(const Bytes&, std::vector<float>&, int&, int&) { return false; }
#endif

}  // namespace

bool load_image_grey(const std::string& path, std::vector<float>& px, int& w, int& h,
                     std::string& error) {
    w = h = 0;
    px.clear();
    const std::size_t slash = path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    Bytes b;
    {
        std::error_code ec;
        const std::filesystem::path p = std::filesystem::u8path(path);
        const std::uintmax_t n = std::filesystem::is_regular_file(p, ec) ? std::filesystem::file_size(p, ec) : 0;
        std::ifstream f(p, std::ios::binary);
        if (ec || !f) {
            error = "Cannot open " + name + ".";
            return false;
        }
        if (n == 0 || n > kMaxFile) {
            error = name + (n ? " is too large." : " is empty.");
            return false;
        }
        b.resize((std::size_t)n);
        f.read((char*)b.data(), (std::streamsize)n);
        b.resize((std::size_t)std::max<std::streamsize>(0, f.gcount()));
    }
    const Kind k = sniff(b);
    std::string why;
    bool ok = false;
    if (k == Kind::kSvg || k == Kind::kPdf) {
        why = "a drawing made of lines; export it as PNG first";
    } else if (k == Kind::kTiff || k == Kind::kHeic || k == Kind::kAvif) {
        ok = from_system(b, px, w, h);
        if (!ok)
            why = k == Kind::kTiff ? "this TIFF cannot be read here; save it as PNG"
                  : k == Kind::kHeic ? "this computer cannot read HEIC; save it as JPEG or PNG"
                                     : "this computer cannot read AVIF; save it as JPEG or PNG";
    } else if (k == Kind::kWebp) {
        ok = from_webp(b, px, w, h, why);
    } else {
        ok = from_stb(b, px, w, h, why);
        if (!ok && k != Kind::kPng && why.rfind("too large", 0) != 0) ok = from_system(b, px, w, h);
    }
    if (!ok) {
        px.clear();
        w = h = 0;
        error = "Cannot load " + name + " (" + why + ").";
        return false;
    }
    if (k == Kind::kJpeg) orient(px, w, h, jpeg_orientation(b));
    if (k == Kind::kTiff) orient(px, w, h, tiff_orientation(b.data(), b.size()));
    return true;
}

// Target pixel t covers source [(t - o) / s, (t + 1 - o) / s); average the
// source pixels over that span, weighted by overlap, in x and in y.
void fit_image(const std::vector<float>& src, int w, int h, int n, bool crop,
               std::vector<float>& out) {
    out.assign((size_t)n * n, 0.0f);
    if (w <= 0 || h <= 0) return;
    const double s = crop ? (double)n / std::min(w, h) : (double)n / std::max(w, h);
    const double ox = 0.5 * (n - w * s), oy = 0.5 * (n - h * s);
    // Per-axis overlap weights: for each target index, the list of (source index, weight).
    auto weights = [&](int len, double o, std::vector<std::vector<std::pair<int, double>>>& wt) {
        wt.assign(n, {});
        for (int t = 0; t < n; ++t) {
            const double a = (t - o) / s, b = (t + 1 - o) / s;
            for (int i = std::max(0, (int)std::floor(a)); i < std::min(len, (int)std::ceil(b)); ++i) {
                const double ov = std::min(b, (double)i + 1) - std::max(a, (double)i);
                if (ov > 0) wt[t].push_back({i, ov * s});  // weights sum to 1 inside the image
            }
        }
    };
    std::vector<std::vector<std::pair<int, double>>> wx, wy;
    weights(w, ox, wx);
    weights(h, oy, wy);
    for (int ty = 0; ty < n; ++ty)
        for (int tx = 0; tx < n; ++tx) {
            double acc = 0.0;
            for (const auto& yy : wy[ty])
                for (const auto& xx : wx[tx]) acc += yy.second * xx.second * src[(size_t)yy.first * w + xx.first];
            out[(size_t)ty * n + tx] = (float)acc;
        }
}

void image_to_kspace(const std::vector<float>& img, int n, std::vector<float>& re,
                     std::vector<float>& im) {
    std::vector<unsigned char> mem((size_t)8 * n * n * sizeof(float) + (1 << 16));
    kc::Arena a(mem.data(), mem.size());
    kc::KspaceImage k;
    re.assign((size_t)n * n, 0.0f);
    im.assign((size_t)n * n, 0.0f);
    if (!k.init(a, n, n)) return;
    kc::KGrid g;
    g.nx = g.ny = n;
    g.re = re.data();
    g.im = im.data();
    k.forward(img.data(), g);
}

// One frame at a time: a long GIF is hundreds of megabytes when unpacked at once.
bool decode_gif(const std::vector<unsigned char>& b, FilmMaker& out) {
    stbi__context s;
    stbi__start_mem(&s, b.data(), (int)std::min<std::size_t>(b.size(), 0x7fffffff));
    if (!stbi__gif_test(&s)) return false;
    std::unique_ptr<stbi__gif, void (*)(void*)> g((stbi__gif*)std::calloc(1, sizeof(stbi__gif)), std::free);
    if (!g) return false;
    std::vector<unsigned char> keep;  // what "restore to previous" goes back to
    int n = 0;
    for (; n < 5000; ++n) {
        int comp = 0;
        unsigned char* px = stbi__gif_load_next(&s, g.get(), &comp, 4, keep.empty() ? nullptr : keep.data());
        if (!px || px == (unsigned char*)&s) break;
        if ((long long)g->w * g->h > 40LL * 1000 * 1000) break;
        const int rgb[3] = {0, 1, 2};
        out.add(px, g->w, g->h, 4, 4 * (std::ptrdiff_t)g->w, rgb);
        if ((g->eflags & 0x1c) != 0x0c) keep.assign(px, px + 4 * (std::size_t)g->w * g->h);
    }
    STBI_FREE(g->out);
    return n > 0;
}

bool is_image_file(const std::string& p) {
    std::string s = p;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    for (const char* e : {".png", ".jpg", ".jpeg", ".jfif", ".bmp", ".dib", ".gif", ".webp", ".tif", ".tiff", ".heic", ".heif",
                          ".avif", ".tga", ".psd", ".pgm", ".ppm", ".pnm", ".svg", ".pdf"}) {
        const std::string t(e);
        if (s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0) return true;
    }
    return false;
}

}  // namespace kcui
