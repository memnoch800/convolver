// Films for shape.h: GIF everywhere, MP4 and MOV with what Windows or macOS brings.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "shape.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace kcui {

void FilmMaker::add(const std::uint8_t* px, int w, int h, int step, std::ptrdiff_t stride, const int rgb[3]) {
    if (w < 1 || h < 1 || seen_++ % every_) return;
    const std::size_t one = (std::size_t)kFilmW * kFilmH, at = px_.size();
    px_.resize(at + one);
    for (int y = 0; y < kFilmH; ++y) {
        // Up to 6 x 6 samples per cell are plenty for a mean.
        const int y0 = (int)((long long)y * h / kFilmH), y1 = std::max(y0 + 1, (int)((long long)(y + 1) * h / kFilmH));
        const int dy = std::max(1, (y1 - y0) / 6);
        for (int x = 0; x < kFilmW; ++x) {
            const int x0 = (int)((long long)x * w / kFilmW), x1 = std::max(x0 + 1, (int)((long long)(x + 1) * w / kFilmW));
            const int dx = std::max(1, (x1 - x0) / 6);
            unsigned sum = 0, n = 0;
            for (int j = y0; j < y1 && j < h; j += dy)
                for (int i = x0; i < x1 && i < w; i += dx, ++n) {
                    const std::uint8_t* q = px + j * stride + (std::ptrdiff_t)i * step;
                    sum += 77u * q[rgb[0]] + 150u * q[rgb[1]] + 29u * q[rgb[2]];
                }
            px_[at + (std::size_t)(y * kFilmW + x)] = (std::uint8_t)(n ? sum / n >> 8 : 0);
        }
    }
    // Twice as many as needed: keep every other one, and take half as many from here on.
    if (px_.size() >= 2 * one * kFilmMax) {
        for (std::size_t k = 1; k < (std::size_t)kFilmMax; ++k) std::memcpy(&px_[k * one], &px_[2 * k * one], one);
        px_.resize(one * kFilmMax);
        every_ *= 2;
    }
}

bool FilmMaker::finish(ShapeFilm& out) {
    const std::size_t one = (std::size_t)kFilmW * kFilmH, n = px_.size() / one;
    if (n == 0) return false;
    out.frames = (int)std::min<std::size_t>(n, kFilmMax);
    out.px.resize(one * (std::size_t)out.frames);
    for (int k = 0; k < out.frames; ++k)
        std::memcpy(&out.px[(std::size_t)k * one], &px_[(std::size_t)k * n / (std::size_t)out.frames * one], one);
    return true;
}

static std::string ending(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    std::string e = dot == std::string::npos ? "" : path.substr(dot);
    for (char& c : e) c = (char)std::tolower((unsigned char)c);
    return e;
}
bool is_film_file(const std::string& path) {
    const std::string e = ending(path);
    return e == ".gif" || e == ".mp4" || e == ".mov" || e == ".m4v";
}

constexpr double kFilmSeconds = 30.0;  // of the film
constexpr double kFilmPatience = 8.0;  // of the user

#if defined(_WIN32)
// Media Foundation, looked up at run time: Windows N editions come without it, and the
// plugin has to load there too.
static bool decode_video(const std::string& path, FilmMaker& out) {
    HMODULE plat = LoadLibraryW(L"mfplat.dll"), rw = LoadLibraryW(L"mfreadwrite.dll");
    bool ok = false;
    if (plat && rw) {
        const auto startup = (HRESULT(WINAPI*)(ULONG, DWORD))(void*)GetProcAddress(plat, "MFStartup");
        const auto shutdown = (HRESULT(WINAPI*)())(void*)GetProcAddress(plat, "MFShutdown");
        const auto attributes = (HRESULT(WINAPI*)(IMFAttributes**, UINT32))(void*)GetProcAddress(plat, "MFCreateAttributes");
        const auto media_type = (HRESULT(WINAPI*)(IMFMediaType**))(void*)GetProcAddress(plat, "MFCreateMediaType");
        const auto reader = (HRESULT(WINAPI*)(LPCWSTR, IMFAttributes*, IMFSourceReader**))(void*)GetProcAddress(rw, "MFCreateSourceReaderFromURL");
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (startup && shutdown && attributes && media_type && reader && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE))) {
            std::wstring wide((std::size_t)std::max(1, MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0)), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wide[0], (int)wide.size());
            IMFAttributes* a = nullptr;
            IMFSourceReader* r = nullptr;
            IMFMediaType *t = nullptr, *now = nullptr;
            const DWORD video = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
            if (SUCCEEDED(attributes(&a, 1)) && SUCCEEDED(a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) &&
                SUCCEEDED(reader(wide.c_str(), a, &r)) && SUCCEEDED(media_type(&t)) &&
                SUCCEEDED(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) && SUCCEEDED(t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) &&
                SUCCEEDED(r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE)) &&
                SUCCEEDED(r->SetStreamSelection(video, TRUE)) && SUCCEEDED(r->SetCurrentMediaType(video, nullptr, t))) {
                const auto start = std::chrono::steady_clock::now();
                for (;;) {
                    DWORD flags = 0;
                    LONGLONG time = 0;
                    IMFSample* s = nullptr;
                    if (FAILED(r->ReadSample(video, 0, nullptr, &flags, &time, &s))) break;
                    if (s) {
                        UINT64 size = 0;
                        UINT32 stride = 0;
                        if (now) now->Release();
                        now = nullptr;
                        IMFMediaBuffer* b = nullptr;
                        BYTE* p = nullptr;
                        DWORD len = 0;
                        if (SUCCEEDED(r->GetCurrentMediaType(video, &now)) && SUCCEEDED(now->GetUINT64(MF_MT_FRAME_SIZE, &size)) &&
                            SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &len))) {
                            const int w = (int)(size >> 32), h = (int)(size & 0xffffffff);
                            int line = SUCCEEDED(now->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? (int)stride : 4 * w;
                            const int rgb[3] = {2, 1, 0};
                            if (w > 0 && h > 0 && std::abs(line) >= 4 * w && (std::uint64_t)std::abs(line) * h <= len) {
                                const BYTE* top = line < 0 ? p + (std::size_t)(-line) * (h - 1) : p;  // rows from the bottom up
                                out.add(top, w, h, 4, line, rgb);
                                ok = true;
                            }
                            b->Unlock();
                        }
                        if (b) b->Release();
                        s->Release();
                    }
                    if ((flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) || time > (LONGLONG)(kFilmSeconds * 1e7) ||
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > kFilmPatience)
                        break;
                }
            }
            if (now) now->Release();
            if (t) t->Release();
            if (r) r->Release();
            if (a) a->Release();
            shutdown();
        }
        if (SUCCEEDED(co)) CoUninitialize();
    }
    if (rw) FreeLibrary(rw);
    if (plat) FreeLibrary(plat);
    return ok;
}
#elif defined(__APPLE__)
bool decode_video_mac(const std::string& path, double seconds, double patience, FilmMaker& out);  // shape_film_mac.mm
static bool decode_video(const std::string& path, FilmMaker& out) { return decode_video_mac(path, kFilmSeconds, kFilmPatience, out); }
#else
static bool decode_video(const std::string&, FilmMaker&) { return false; }
#endif

bool load_film(const std::string& path, ShapeFilm& out, std::string& error) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    std::vector<unsigned char> b;
    std::error_code ec;
    const auto p = std::filesystem::u8path(path);
    const std::uintmax_t n = std::filesystem::is_regular_file(p, ec) ? std::filesystem::file_size(p, ec) : 0;
    std::ifstream f(p, std::ios::binary);
    if (ec || !f || n == 0) {
        error = "Cannot open " + name + ".";
        return false;
    }
    char head[4] = {};
    f.read(head, 4);
    FilmMaker m;
    bool ok = false;
    if (std::memcmp(head, "GIF8", 4) == 0) {
        if (n > 300u << 20) {
            error = name + " is too large (over 300 MB).";
            return false;
        }
        b.resize((std::size_t)n);
        f.seekg(0);
        f.read((char*)b.data(), (std::streamsize)n);
        b.resize((std::size_t)std::max<std::streamsize>(0, f.gcount()));
        ok = decode_gif(b, m);
    } else {
        f.close();
        ok = decode_video(path, m);
    }
    ShapeFilm film;
    if (!ok || !m.finish(film)) {
        error = "Cannot read " + name;
#if defined(_WIN32)
        error += ending(path) == ".gif" ? " (damaged?)." : ". Windows may lack its codec (H.264 always works; HEVC is an extra in the Store). A GIF works everywhere.";
#elif defined(__APPLE__)
        error += ending(path) == ".gif" ? " (damaged?)." : ". Films macOS plays in QuickTime work, and GIFs.";
#else
        error += ending(path) == ".gif" ? " (damaged?)." : ": on Linux only GIFs work.";
#endif
        return false;
    }
    film.name = name;
    out = std::move(film);
    return true;
}

}  // namespace kcui
