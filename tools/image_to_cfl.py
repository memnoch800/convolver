"""Convert pictures to k-space (.cfl/.hdr, BART format) for the convolver.

The same steps as the app's "Image to k-space" panel:
  greyscale (Rec. 601 luma, transparent = black)
  -> fit into 256 x 256, letterboxed (default) or cropped (--crop)
  -> centred 2-D FFT, S = fftshift(fft2(ifftshift(rho))), k = 0 at (128, 128)
  -> write NAME.cfl and NAME.hdr, which "Load .cfl" reads as the background.

With --spectrogram the picture is written as it is (brightness as
magnitude, no FFT): load it with the Spectrogram mapping to hear it.

A photo has no phase, so its k-space is conjugate-symmetric,
S(-k) = conj(S(k)): every echo in the raster mappings has a mirror twin.

    pip install numpy pillow
    python tools/image_to_cfl.py photo.jpg [more.png ...] [--crop] [--spectrogram]
                                 [--size 256] [--out DIR] [--check]

--check reconstructs each result (|IFFT2|) and reports how many pixels
are off the fitted picture by half an 8-bit step or more (expected: 0).
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image


def load_grey(path):
    """Brightness 0..1, Rec. 601 luma times alpha (as the app does)."""
    rgba = np.asarray(Image.open(path).convert("RGBA"), dtype=np.float64)
    y = (0.299 * rgba[..., 0] + 0.587 * rgba[..., 1] + 0.114 * rgba[..., 2]) / 255.0
    return y * (rgba[..., 3] / 255.0)


def axis_weights(length, n, scale):
    """n x length matrix taking one image axis to the fitted axis.

    Output pixel o covers source [s0, s1), s0 = (o - n/2)/scale + length/2.
    Downscaling (scale < 1) averages the covered pixels; upscaling is
    linear interpolation at the footprint centre; outside the picture is
    black. Matches fit_square() in desktop/image_io.cpp.
    """
    w = np.zeros((n, length))
    for o in range(n):
        s0 = (o - n * 0.5) / scale + length * 0.5
        s1 = s0 + 1.0 / scale
        if s1 <= 0 or s0 >= length:
            continue
        if scale >= 1.0:
            c = min(max(0.5 * (s0 + s1) - 0.5, 0.0), length - 1.0)
            i0 = int(c)
            i1 = min(i0 + 1, length - 1)
            f = c - i0
            w[o, i0] += 1.0 - f
            w[o, i1] += f
        else:
            for i in range(max(0, int(np.floor(s0))), min(length, int(np.ceil(s1)))):
                w[o, i] = (min(i + 1.0, s1) - max(float(i), s0)) * scale
    return w


def fit_square(img, n, crop):
    h, w = img.shape
    scale = n / min(w, h) if crop else n / max(w, h)
    return axis_weights(h, n, scale) @ img @ axis_weights(w, n, scale).T


def to_kspace(rho):
    return np.fft.fftshift(np.fft.fft2(np.fft.ifftshift(rho)))


def write_cfl(base, data):
    with open(base + ".hdr", "w") as f:
        f.write("# Dimensions\n%d %d 1 1 1\n" % (data.shape[1], data.shape[0]))
    # Readout (x) fastest: row-major [y, x] is BART's column-major [x, y].
    data.astype(np.complex64).tofile(base + ".cfl")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("images", nargs="+")
    ap.add_argument("--crop", action="store_true", help="fill the square, cutting the longer side")
    ap.add_argument("--spectrogram", action="store_true", help="brightness as magnitude, no FFT")
    ap.add_argument("--size", type=int, default=256)
    ap.add_argument("--out", default=None, help="output folder (default: next to each image)")
    ap.add_argument("--check", action="store_true", help="verify the reconstruction")
    a = ap.parse_args()
    if a.size < 2 or a.size & (a.size - 1):
        sys.exit("--size must be a power of two")
    bad = 0
    for path in a.images:
        rho = fit_square(load_grey(path), a.size, a.crop)
        data = rho.astype(np.complex128) if a.spectrogram else to_kspace(rho)
        stem = os.path.splitext(os.path.basename(path))[0]
        base = os.path.join(a.out or os.path.dirname(os.path.abspath(path)), stem)
        write_cfl(base, data)
        msg = "%s -> %s.cfl/.hdr (%s)" % (path, base, "spectrogram" if a.spectrogram else "k-space")
        if a.check and not a.spectrogram:
            back = np.abs(np.fft.fftshift(np.fft.ifft2(np.fft.ifftshift(data.astype(np.complex64)))))
            err = np.abs(back - rho) * 255.0
            diff = int(np.count_nonzero(err >= 0.5))
            bad += diff
            msg += ", reconstruction: max error %.1e of an 8-bit step, %d of %d pixels off" % (
                err.max(), diff, rho.size)
        print(msg)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
