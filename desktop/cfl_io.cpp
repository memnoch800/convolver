#include "cfl_io.h"

#include <cstdio>
#include <fstream>
#include <sstream>

#include "miniaudio.h"

static std::string strip_ext(const std::string& p) {
    if (p.size() > 4) {
        std::string e = p.substr(p.size() - 4);
        if (e == ".cfl" || e == ".hdr" || e == ".CFL" || e == ".HDR") return p.substr(0, p.size() - 4);
    }
    return p;
}

bool load_cfl(const std::string& path, int coil, int nx, int ny, std::vector<float>& re,
              std::vector<float>& im, CflInfo& info, std::string& error) {
    const std::string base = strip_ext(path);
    std::ifstream hdr(base + ".hdr");
    if (!hdr) {
        error = "cannot open " + base + ".hdr";
        return false;
    }
    std::string line;
    info = CflInfo();
    while (std::getline(hdr, line)) {
        if (line.rfind("# Dimensions", 0) == 0) {
            std::getline(hdr, line);
            std::istringstream ss(line);
            long d;
            while (ss >> d) info.dims.push_back(d);
            break;
        }
    }
    if (info.dims.empty()) {
        error = "no '# Dimensions' line in the .hdr";
        return false;
    }
    while (info.dims.size() < 4) info.dims.push_back(1);
    // Readout and phase encode: the first two of dims 0..2 with size > 1.
    for (int d = 0; d < 3; ++d) {
        if (info.dims[d] > 1) {
            if (info.readout_dim < 0) info.readout_dim = d;
            else if (info.pe_dim < 0) info.pe_dim = d;
        }
    }
    if (info.readout_dim < 0 || info.pe_dim < 0) {
        error = "need at least two spatial dimensions";
        return false;
    }
    info.coil_dim = 3;
    info.coils = info.dims[3];
    if (coil < 0 || coil >= info.coils) coil = 0;

    std::size_t total = 1;
    for (long d : info.dims) total *= (std::size_t)d;
    std::ifstream cfl(base + ".cfl", std::ios::binary);
    if (!cfl) {
        error = "cannot open " + base + ".cfl";
        return false;
    }
    std::vector<float> raw(total * 2);
    cfl.read(reinterpret_cast<char*>(raw.data()), (std::streamsize)(raw.size() * sizeof(float)));
    if ((std::size_t)cfl.gcount() != raw.size() * sizeof(float)) {
        error = "the .cfl is shorter than its .hdr says";
        return false;
    }
    // Column-major strides.
    std::vector<std::size_t> stride(info.dims.size(), 1);
    for (std::size_t d = 1; d < info.dims.size(); ++d) stride[d] = stride[d - 1] * info.dims[d - 1];

    const long sx = info.dims[info.readout_dim], sy = info.dims[info.pe_dim];
    re.assign((std::size_t)nx * ny, 0.0f);
    im.assign((std::size_t)nx * ny, 0.0f);
    for (int y = 0; y < ny; ++y) {
        const long srcy = y - ny / 2 + sy / 2;
        if (srcy < 0 || srcy >= sy) continue;
        for (int x = 0; x < nx; ++x) {
            const long srcx = x - nx / 2 + sx / 2;
            if (srcx < 0 || srcx >= sx) continue;
            const std::size_t idx = srcx * stride[info.readout_dim] + srcy * stride[info.pe_dim] +
                                    (std::size_t)coil * stride[3];
            re[(std::size_t)y * nx + x] = raw[2 * idx];
            im[(std::size_t)y * nx + x] = raw[2 * idx + 1];
        }
    }
    return true;
}

bool save_cfl(const std::string& path, int nx, int ny, const std::vector<float>& re,
              const std::vector<float>& im, std::string& error) {
    const std::string base = strip_ext(path);
    std::ofstream hdr(base + ".hdr");
    if (!hdr) {
        error = "cannot write " + base + ".hdr";
        return false;
    }
    hdr << "# Dimensions\n" << nx << " " << ny << " 1 1 1\n";
    std::ofstream cfl(base + ".cfl", std::ios::binary);
    if (!cfl) {
        error = "cannot write " + base + ".cfl";
        return false;
    }
    for (std::size_t i = 0; i < re.size(); ++i) {
        cfl.write(reinterpret_cast<const char*>(&re[i]), sizeof(float));
        cfl.write(reinterpret_cast<const char*>(&im[i]), sizeof(float));
    }
    return true;
}

bool save_wav_mono(const std::string& path, const float* x, int n, int fs, std::string& error) {
    ma_encoder_config cfg = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, 1, (ma_uint32)fs);
    ma_encoder enc;
    if (ma_encoder_init_file(path.c_str(), &cfg, &enc) != MA_SUCCESS) {
        error = "cannot write " + path;
        return false;
    }
    ma_uint64 written = 0;
    ma_encoder_write_pcm_frames(&enc, x, (ma_uint64)n, &written);
    ma_encoder_uninit(&enc);
    return true;
}
