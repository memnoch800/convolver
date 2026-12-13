"""Convert an ordinary image into 256 x 256 k-space as a BART .cfl/.hdr pair.

Greyscale, letterboxed into 256 x 256 (whole frame kept), then a centred 2-D
FFT so k = 0 sits at (128, 128), the app's convention. Verified on a test
photo: the app's own loader and reconstruction gave back the input to within
1 grey level of 255. A photo has no phase, so its k-space is conjugate-
symmetric, S(-k) = S*(k), unlike scanner data.

    python tools/image_to_cfl.py photo.jpg out_name    ->  out_name.cfl, out_name.hdr
"""
import sys
import numpy as np
from PIL import Image

N = 256
src, out = sys.argv[1], sys.argv[2]
im = Image.open(src).convert("L")
w, h = im.size
s = N / max(w, h)
im2 = im.resize((round(w * s), round(h * s)), Image.LANCZOS)
canvas = np.zeros((N, N), np.float32)
ox, oy = (N - im2.size[0]) // 2, (N - im2.size[1]) // 2
canvas[oy:oy + im2.size[1], ox:ox + im2.size[0]] = np.asarray(im2, np.float32) / 255.0
k = np.fft.fftshift(np.fft.fft2(np.fft.ifftshift(canvas))).astype(np.complex64)
with open(out + ".hdr", "w") as f:
    f.write("# Dimensions\n%d %d 1 1 1\n" % (N, N))
k.tofile(out + ".cfl")  # row-major (y, x): x (readout) varies fastest, as BART expects
print("wrote", out + ".cfl", out + ".hdr")
