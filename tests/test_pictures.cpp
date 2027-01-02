// Every kind of picture people drop on the window, against the same scene:
// formats, transparency, camera rotation, wrong names, damage.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "image_io.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)

static std::string bytes(const std::string& p) {
    std::ifstream f(std::filesystem::u8path(p), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
    const std::string dir = std::string(argc > 1 ? argv[1] : "tests/data") + "/pictures/";
    const std::string raw = bytes(dir + "scene.raw");
    CHECK(raw.size() == 32 * 24, "the reference (%zu bytes)", raw.size());
    if (fails) return 1;
    std::vector<float> scene, box(32 * 24), faint;
    for (char c : raw) scene.push_back((float)(unsigned char)c / 255.0f);
    for (float v : scene) faint.push_back(v * 255.0f / 230.0f);
    std::vector<float> ink(box);
    for (int y = 3; y <= 9; ++y)
        for (int x = 3; x <= 12; ++x) box[(size_t)(y * 32 + x)] = 230 / 255.0f, ink[(size_t)(y * 32 + x)] = 1.0f;

    auto same = [&](const std::string& file, const std::vector<float>& want, float tol) {
        std::vector<float> px;
        int w = 0, h = 0;
        std::string err;
        const bool ok = kcui::load_image_grey(dir + file, px, w, h, err);
        CHECK(ok && w == 32 && h == 24, "%s: %d x %d %s", file.c_str(), w, h, err.c_str());
        if (!ok || px.size() != want.size()) return;
        double sum = 0.0;
        for (size_t i = 0; i < px.size(); ++i) sum += std::fabs(px[i] - want[i]);
        CHECK(sum / (double)px.size() < tol, "%s: %.4f off on average", file.c_str(), sum / (double)px.size());
    };
    for (const char* f : {"rgb.png", "grey.png", "grey16.png", "scene.bmp", "scene.tga", "scene.ppm", "scene.webp", "moving.gif",
                          "moving.webp", "really_webp.jpg", "palette.png"})
        same(f, scene, 0.003f);
    for (const char* f : {"progressive.jpg", "cmyk.jpg"}) same(f, scene, 0.02f);
    for (int o = 1; o <= 8; ++o) same("turned" + std::to_string(o) + ".jpg", scene, 0.02f);
    same("faint16.png", faint, 0.003f);
    same("clear.png", box, 0.003f);
    same("clear.webp", box, 0.003f);
    same("ink.png", ink, 0.003f);

    auto refused = [&](const std::string& path, const char* why) {
        std::vector<float> px;
        int w = 1, h = 1;
        std::string err;
        CHECK(!kcui::load_image_grey(path, px, w, h, err) && px.empty() && w == 0 && h == 0, "%s refused", path.c_str());
        CHECK(err.find(why) != std::string::npos, "%s: \"%s\"", path.c_str(), err.c_str());
    };
#if defined(_WIN32) || defined(__APPLE__)
    same("scene.tiff", scene, 0.02f);
#else
    refused(dir + "scene.tiff", "save it as PNG");
#endif
    refused(dir + "cut.png", "damaged");
    refused(dir + "cut.webp", "damaged");
    refused(dir + "empty.png", "empty");
    refused(dir + "drawing.svg", "export it as PNG");
    refused(dir + "nothing.png", "Cannot open");
    refused(dir + "scene.raw", "not a picture");

    // Names outside ASCII, and damaged bytes, which may fail but not crash.
    const auto tmp = std::filesystem::temp_directory_path();
    const std::string odd = (tmp / std::filesystem::u8path("kc b\xc3\xafld.png")).u8string();
    std::ofstream(std::filesystem::u8path(odd), std::ios::binary) << bytes(dir + "rgb.png");
    {
        std::vector<float> px;
        int w, h;
        std::string err;
        CHECK(kcui::load_image_grey(odd, px, w, h, err), "a name with accents: %s", err.c_str());
    }
    std::mt19937 g(5);
    for (const char* f : {"rgb.png", "turned6.jpg", "moving.gif", "moving.webp", "clear.webp", "scene.bmp", "scene.tga", "scene.ppm"}) {
        const std::string good = bytes(dir + f);
        for (int k = 0; k < 150; ++k) {
            std::string b = good;
            for (int c = 0; c < 1 + k % 4; ++c) b[g() % b.size()] = (char)g();
            if (k % 5 == 0) b.resize(g() % b.size());
            std::ofstream(std::filesystem::u8path(odd), std::ios::binary | std::ios::trunc) << b;
            std::vector<float> px;
            int w = 0, h = 0;
            std::string err;
            const bool ok = kcui::load_image_grey(odd, px, w, h, err);
            CHECK(ok ? px.size() == (size_t)w * h : !err.empty(), "%s, damage %d", f, k);
            for (float v : px)
                if (!(v >= 0.0f && v <= 1.001f)) { CHECK(false, "%s, damage %d: value %g", f, k, v); break; }
        }
    }
    std::error_code ec;
    std::filesystem::remove(std::filesystem::u8path(odd), ec);
    for (const char* n : {"a.PNG", "b.jpeg", "c.webp", "d.HEIC", "e.tif"}) CHECK(kcui::is_image_file(n), "%s is a picture", n);
    for (const char* n : {"a.wav", "b.cfl", "c.hdr", "png"}) CHECK(!kcui::is_image_file(n), "%s is none", n);
    std::printf(fails ? "%d FAILED\n" : "PICTURES PASSED\n", fails);
    return fails != 0;
}
