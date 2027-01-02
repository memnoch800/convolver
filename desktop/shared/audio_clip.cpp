#include "audio_clip.h"

#include <algorithm>
#include <cctype>
#include <vector>

#include "miniaudio.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace kcui {

static std::string lower_ext(const std::string& p) {
    const std::size_t dot = p.find_last_of('.');
    if (dot == std::string::npos) return std::string();
    std::string e = p.substr(dot);
    for (char& ch : e) ch = (char)std::tolower((unsigned char)ch);
    return e;
}

bool is_audio_file(const std::string& path) {
    const std::string e = lower_ext(path);
    return e == ".wav" || e == ".mp3" || e == ".flac";
}

#ifdef _WIN32
static std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}
static std::string narrow(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}
#endif

bool load_audio_clip(const std::string& path, AudioClip& out, bool* truncated, std::string& error) {
    ma_decoder dec;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 1, 0);  // mono, file's rate
#ifdef _WIN32
    const ma_result r = ma_decoder_init_file_w(widen(path).c_str(), &cfg, &dec);
#else
    const ma_result r = ma_decoder_init_file(path.c_str(), &cfg, &dec);
#endif
    if (r != MA_SUCCESS) {
        error = "could not read " + path + " (wav, mp3 or flac files work)";
        return false;
    }
    const int fs = (int)dec.outputSampleRate;
    const ma_uint64 max_frames = (ma_uint64)(kClipMaxS * fs);
    std::vector<float> s;
    s.reserve((std::size_t)std::min<ma_uint64>(max_frames, (ma_uint64)fs * 10));
    float buf[4096];
    bool more = false;
    for (;;) {
        ma_uint64 got = 0;
        const ma_uint64 want = std::min<ma_uint64>(4096, max_frames - s.size());
        if (want == 0) {
            ma_uint64 extra = 0;
            more = ma_decoder_read_pcm_frames(&dec, buf, 1, &extra) == MA_SUCCESS && extra > 0;
            break;
        }
        const ma_result rr = ma_decoder_read_pcm_frames(&dec, buf, want, &got);
        s.insert(s.end(), buf, buf + got);
        if (rr != MA_SUCCESS || got < want) break;
    }
    ma_decoder_uninit(&dec);
    if (s.size() < 16 || fs <= 0) {
        error = "no audio found in " + path;
        return false;
    }
    out.s = std::move(s);
    out.fs = fs;
    const std::size_t slash = path.find_last_of("/\\");
    out.name = slash == std::string::npos ? path : path.substr(slash + 1);
    if (truncated) *truncated = more;
    return true;
}

#ifdef _WIN32
bool open_file_dialog(void* owner, std::string& path, int kind) {
    wchar_t file[2048] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = (HWND)owner;
    ofn.lpstrFilter = kind == 3 ? L"3D files (stl)\0*.stl\0All files\0*.*\0"
                      : kind == 4 ? L"Films (gif, mp4, mov)\0*.gif;*.mp4;*.mov;*.m4v\0All files\0*.*\0"
                      : kind == 2 ? L"Pictures\0*.png;*.jpg;*.jpeg;*.jfif;*.webp;*.gif;*.bmp;*.tif;*.tiff;*.heic;*.heif;*.avif;*.tga;*.psd;*.pgm;*.ppm;*.pnm\0All files\0*.*\0"
                              : L"Audio files (wav, mp3, flac)\0*.wav;*.mp3;*.flac\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = 2048;
    ofn.lpstrTitle = kind == 3 ? L"Choose a 3D file to hear" : kind == 4 ? L"Choose a film to hear" : kind == 2 ? L"Choose a picture to hear" : L"Choose a sound to use as the effect";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return false;
    path = narrow(file);
    return true;
}
#elif !defined(__APPLE__)
bool open_file_dialog(void*, std::string&, int) { return false; }
#endif  // macOS: audio_clip_mac.mm

}  // namespace kcui
