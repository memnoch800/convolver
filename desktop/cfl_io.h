// cfl_io.h - BART .cfl/.hdr k-space files <-> the 256 x 256 canvas grid.
#pragma once
#include <string>
#include <vector>

struct CflInfo {
    std::vector<long> dims;  // as listed in the .hdr
    int readout_dim = -1, pe_dim = -1, coil_dim = -1;
    long coils = 1;
};

// path may name the .cfl, the .hdr, or the common prefix.
// Copies the centred nx-by-ny region of the chosen coil (cropping or
// zero-padding each axis) into re/im (row-major, ny rows of nx).
bool load_cfl(const std::string& path, int coil, int nx, int ny, std::vector<float>& re,
              std::vector<float>& im, CflInfo& info, std::string& error);

bool save_cfl(const std::string& path, int nx, int ny, const std::vector<float>& re,
              const std::vector<float>& im, std::string& error);

bool save_wav_mono(const std::string& path, const float* x, int n, int fs, std::string& error);
