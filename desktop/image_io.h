// image_io.h - pictures for the image-to-k-space converter and the stamp
// brush: load PNG/JPEG/BMP as greyscale and fit them into the n x n canvas.
#pragma once
#include <string>
#include <vector>

struct GreyImage {
    int w = 0, h = 0;
    std::vector<float> v;  // brightness 0..1, row-major
};

// Greyscale with Rec. 601 luma; transparent pixels count as black.
// On Windows the path is UTF-8.
bool load_image_grey(const std::string& path, GreyImage& out, std::string& error);

// Fit into n x n, centred: letterboxed (the whole picture, black bars) or
// cropped (fills the square, the longer side is cut). Downscaling averages
// the source pixels under each output pixel; upscaling is bilinear.
void fit_square(const GreyImage& in, int n, bool crop, std::vector<float>& out);

bool is_image_path(const std::string& path);
