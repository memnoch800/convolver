#include "image_io.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_WINDOWS_UTF8
#define STBI_FAILURE_USERMSG
#include "stb_image.h"

bool load_image_grey(const std::string& path, GreyImage& out, std::string& error) {
    int w = 0, h = 0, ch = 0;
    unsigned char* px = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!px) {
        const char* why = stbi_failure_reason();
        error = "cannot read " + path + (why ? std::string(" (") + why + ")" : std::string());
        return false;
    }
    out.w = w;
    out.h = h;
    out.v.resize((size_t)w * h);
    for (size_t i = 0; i < out.v.size(); ++i) {
        const unsigned char* p = px + 4 * i;
        const float y = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
        out.v[i] = y * (p[3] / 255.0f);
    }
    stbi_image_free(px);
    return true;
}

void fit_square(const GreyImage& in, int n, bool crop, std::vector<float>& out) {
    out.assign((size_t)n * n, 0.0f);
    if (in.w <= 0 || in.h <= 0) return;
    // Output pixels per source pixel.
    const double scale = crop ? (double)n / std::min(in.w, in.h) : (double)n / std::max(in.w, in.h);
    auto src = [&](int x, int y) { return in.v[(size_t)y * in.w + x]; };
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            // The output pixel's footprint in source coordinates.
            const double sx0 = (x - n * 0.5) / scale + in.w * 0.5, sx1 = sx0 + 1.0 / scale;
            const double sy0 = (y - n * 0.5) / scale + in.h * 0.5, sy1 = sy0 + 1.0 / scale;
            if (sx1 <= 0 || sy1 <= 0 || sx0 >= in.w || sy0 >= in.h) continue;  // letterbox bar
            double v;
            if (scale >= 1.0) {
                // Upscale: bilinear at the footprint centre.
                const double cx = std::clamp(0.5 * (sx0 + sx1) - 0.5, 0.0, in.w - 1.0);
                const double cy = std::clamp(0.5 * (sy0 + sy1) - 0.5, 0.0, in.h - 1.0);
                const int x0 = (int)cx, y0 = (int)cy;
                const int x1 = std::min(x0 + 1, in.w - 1), y1 = std::min(y0 + 1, in.h - 1);
                const double fx = cx - x0, fy = cy - y0;
                v = (1 - fy) * ((1 - fx) * src(x0, y0) + fx * src(x1, y0)) +
                    fy * ((1 - fx) * src(x0, y1) + fx * src(x1, y1));
            } else {
                // Downscale: area average with fractional edge weights.
                double acc = 0.0;
                const int ix0 = std::max(0, (int)std::floor(sx0)), ix1 = std::min(in.w, (int)std::ceil(sx1));
                const int iy0 = std::max(0, (int)std::floor(sy0)), iy1 = std::min(in.h, (int)std::ceil(sy1));
                for (int sy = iy0; sy < iy1; ++sy) {
                    const double wy = std::min(sy + 1.0, sy1) - std::max((double)sy, sy0);
                    for (int sx = ix0; sx < ix1; ++sx) {
                        const double wx = std::min(sx + 1.0, sx1) - std::max((double)sx, sx0);
                        acc += wx * wy * src(sx, sy);
                    }
                }
                // Partly outside the picture: the outside counts as black.
                v = acc * scale * scale;
            }
            out[(size_t)y * n + x] = (float)v;
        }
    }
}

bool is_image_path(const std::string& path) {
    std::string s = path;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    for (const char* e : {".png", ".jpg", ".jpeg", ".bmp"}) {
        const std::string t(e);
        if (s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0) return true;
    }
    return false;
}
