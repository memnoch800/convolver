"""Convert ordinary images into 256 x 256 k-space as BART .cfl/.hdr pairs.

Same steps as the app's image loader (desktop/shared/image_io.cpp):
greyscale -> fit into 256 x 256 (letterboxed, or cropped to fill with
--crop) -> centred 2-D FFT, S = fftshift(fft2(ifftshift(rho))), so k = 0
sits at (128, 128), the app's convention. The app's reconstruction gives the
input back to 8-bit rounding. A photo has no phase, so its k-space is
conjugate-symmetric, S(-k) = S*(k), unlike scanner data.

--spectrogram skips the FFT: the fitted brightness itself is written (real,
0..1), for the app's spectrogram mapping (x = time, y = pitch, top = high).

    python tools/image_to_cfl.py photo.jpg out_name            ->  out_name.cfl, out_name.hdr
    python tools/image_to_cfl.py --crop a.png b.jpg c.bmp      ->  a.cfl/.hdr, b.cfl/.hdr, c.cfl/.hdr
    python tools/image_to_cfl.py --spectrogram photo.jpg out_name
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

N = 256


def axis_weights(length, n, s, o):
    """Matrix W (n x length): target t covers source [(t-o)/s, (t+1-o)/s)."""
    w = np.zeros((n, length))
    for t in range(n):
        a, b = (t - o) / s, (t + 1 - o) / s
        for i in range(max(0, int(np.floor(a))), min(length, int(np.ceil(b)))):
            ov = min(b, i + 1) - max(a, i)
            if ov > 0:
                w[t, i] = ov * s
    return w


def fit(img, crop):
    """Area-weighted fit of a 2-D array into N x N (letterbox or crop)."""
    h, w = img.shape
    s = N / min(w, h) if crop else N / max(w, h)
    wx = axis_weights(w, N, s, 0.5 * (N - w * s))
    wy = axis_weights(h, N, s, 0.5 * (N - h * s))
    return (wy @ img @ wx.T).astype(np.float32)


def convert(src, out, crop, spectrogram):
    im = Image.open(src).convert("L")
    rho = fit(np.asarray(im, np.float64) / 255.0, crop)
    if spectrogram:
        k = rho.astype(np.complex64)
    else:
        k = np.fft.fftshift(np.fft.fft2(np.fft.ifftshift(rho))).astype(np.complex64)
    with open(out + ".hdr", "w") as f:
        f.write("# Dimensions\n%d %d 1 1 1\n" % (N, N))
    k.tofile(out + ".cfl")  # row-major (y, x): x (readout) varies fastest, as BART expects
    print("wrote", out + ".cfl", out + ".hdr")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("images", nargs="+", help="input image(s); with one image an output name may follow")
    ap.add_argument("--crop", action="store_true", help="crop to fill the square instead of letterboxing")
    ap.add_argument("--spectrogram", action="store_true", help="write brightness directly (no FFT)")
    a = ap.parse_args()
    names = a.images
    exts = (".png", ".jpg", ".jpeg", ".bmp", ".gif", ".tif", ".tiff", ".webp")
    if len(names) == 2 and not names[1].lower().endswith(exts):
        convert(names[0], names[1], a.crop, a.spectrogram)
        return
    for n in names:  # batch: output next to each input
        convert(n, os.path.splitext(n)[0], a.crop, a.spectrogram)


if __name__ == "__main__":
    sys.exit(main())
