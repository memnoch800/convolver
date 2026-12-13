#include "image_io.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "../../core/kspace_ir.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#if defined(_WIN32)
#define STBI_WINDOWS_UTF8  // UTF-8 paths (drag and drop gives UTF-8)
#endif
#include "stb_image.h"

namespace kcui {

bool load_image_grey(const std::string& path, std::vector<float>& px, int& w, int& h,
                     std::string& error) {
    int comp = 0;
    unsigned char* d = stbi_load(path.c_str(), &w, &h, &comp, 1);
    if (!d) {
        const char* why = stbi_failure_reason();
        error = "cannot load image " + path + (why ? std::string(" (") + why + ")" : std::string());
        return false;
    }
    px.resize((size_t)w * h);
    for (size_t i = 0; i < px.size(); ++i) px[i] = d[i] / 255.0f;
    stbi_image_free(d);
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

bool is_image_file(const std::string& p) {
    std::string s = p;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    for (const char* e : {".png", ".jpg", ".jpeg", ".bmp"}) {
        const std::string t(e);
        if (s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0) return true;
    }
    return false;
}

}  // namespace kcui
