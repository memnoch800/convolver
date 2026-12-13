// image_io.h - pictures into the canvas: load (PNG / JPEG / BMP via
// stb_image), fit into the 256 x 256 grid, and convert to k-space.
//
// Image -> k-space (the red river hog recipe): greyscale -> fit into
// 256 x 256 (letterboxed, or cropped to fill) -> centred 2-D FFT,
// S = fftshift(FFT2(ifftshift(rho))), so k = 0 sits at (128, 128).
// A photo has no phase, so its k-space is conjugate-symmetric:
// S(-k) = S*(k).
#pragma once
#include <string>
#include <vector>

namespace kcui {

// Greyscale brightness 0..1, row-major, top row first.
bool load_image_grey(const std::string& path, std::vector<float>& px, int& w, int& h,
                     std::string& error);

// Fit a w x h image into n x n: letterboxed (whole image, black bars) or
// cropped (fills the square, centre kept). Area-weighted resampling.
void fit_image(const std::vector<float>& src, int w, int h, int n, bool crop,
               std::vector<float>& out);

// n x n image -> its centred k-space (n a power of two).
void image_to_kspace(const std::vector<float>& img, int n, std::vector<float>& re,
                     std::vector<float>& im);

// True for file names the image loader takes.
bool is_image_file(const std::string& path);

}  // namespace kcui
