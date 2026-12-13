"""Sonify MRI k-space (mridata.org knee, via mikgroup/espirit-python) and use it
as a convolution impulse response on a synthesized (original) guitar riff."""
import sys
import numpy as np
from scipy.io import wavfile
from scipy.signal import fftconvolve, resample_poly
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

SRC = sys.argv[1]          # path prefix of knee.cfl / knee.hdr
OUT = sys.argv[2]          # output directory
FS = 44100
rng = np.random.default_rng(7)


def read_cfl(prefix):
    with open(prefix + ".hdr") as f:
        f.readline()
        dims = [int(d) for d in f.readline().split()]
    data = np.fromfile(prefix + ".cfl", dtype=np.complex64)
    return data.reshape(dims, order="F")


k = read_cfl(SRC)[0, :, :, :, 0]         # (320 readout, 256 phase-encode, 8 coils)
NRO, NPE, NC = k.shape
print("k-space", k.shape)

# ---------- figures: k-space magnitude and reconstructed image ----------
img = np.fft.fftshift(np.fft.ifft2(np.fft.ifftshift(k, axes=(0, 1)), axes=(0, 1)), axes=(0, 1))
rss = np.sqrt(np.sum(np.abs(img) ** 2, axis=2))
fig, ax = plt.subplots(1, 2, figsize=(8, 4.2), dpi=110)
ax[0].imshow(np.log1p(np.abs(k[:, :, 0]) / np.abs(k[:, :, 0]).max() * 1e4), cmap="gray", aspect="auto")
ax[0].set_title("k-space, coil 1 (log |S|)")
ax[1].imshow(rss, cmap="gray", aspect="auto")
ax[1].set_title("Image (inverse 2-D FFT, RSS of 8 coils)")
for a in ax:
    a.axis("off")
fig.tight_layout()
fig.savefig(f"{OUT}/kspace.png", facecolor="white")
plt.close(fig)


def raster(kc, order):
    """Concatenate readout lines in the given phase-encode order (acquisition order)."""
    return np.concatenate([kc[:, p] for p in order])


linear = np.arange(NPE)
c = NPE // 2
centric = [c]
for d in range(1, NPE):
    if c + d < NPE:
        centric.append(c + d)
    if c - d >= 0:
        centric.append(c - d)
centric = np.array(centric[:NPE])


def norm(x, peak=0.89):
    return x / np.max(np.abs(x)) * peak


def fade(x, ms=10):
    n = int(FS * ms / 1000)
    w = np.ones(len(x))
    w[:n] = np.linspace(0, 1, n)
    w[-n:] = np.linspace(1, 0, n)
    return x * (w[:, None] if x.ndim == 2 else w)


# ---------- 1. k-space as sound ----------
# Each readout line is the demodulated echo the scanner's receiver digitized.
# Played in acquisition order, upsampled 4x, and remodulated onto a 5.6 kHz
# carrier (the reverse of the scanner's demodulation), coils 1 and 5 -> L/R.
UP = 4
FC = 5600.0
chans = []
for coil in (0, 4):
    s = raster(k[:, :, coil], linear)
    # compand |s| -> |s|^0.35 (audio analogue of the log display), phase kept
    s = s / np.abs(s).max()
    s = np.exp(1j * np.angle(s)) * np.abs(s) ** 0.35
    s = resample_poly(s.real, UP, 1) + 1j * resample_poly(s.imag, UP, 1)
    t = np.arange(len(s)) / FS
    chans.append(np.real(s * np.exp(2j * np.pi * FC * t)))
son = np.stack(chans, axis=1)
son = fade(norm(son))
wavfile.write(f"{OUT}/1_kspace_sonified.wav", FS, (son * 32767).astype(np.int16))
print("sonified seconds", len(son) / FS)


# ---------- 2. dry riff: Karplus-Strong plucked string, original riff ----------
def ks_pluck(freq, dur, decay=0.996, bright=0.5):
    n = int(FS * dur)
    p = int(round(FS / freq))
    buf = rng.uniform(-1, 1, p)
    # soften excitation (pick position / brightness)
    buf = bright * buf + (1 - bright) * np.convolve(buf, [0.5, 0.5], mode="same")
    out = np.zeros(n)
    for i in range(n):
        out[i] = buf[i % p]
        buf[i % p] = decay * 0.5 * (buf[i % p] + buf[(i + 1) % p])
    return out


def midi(m):
    return 440.0 * 2 ** ((m - 69) / 12)


BPM = 104
beat = 60 / BPM
# (start beat, MIDI note(s), length beats) -- E minor pentatonic riff, original
riff = [
    (0.0, [40, 47], 0.5), (0.5, [40, 47], 0.5), (1.0, [43], 0.5), (1.5, [45], 0.5),
    (2.0, [47], 0.75), (2.75, [45], 0.25), (3.0, [43], 0.5), (3.5, [40], 0.5),
    (4.0, [38, 45], 0.5), (4.5, [38, 45], 0.5), (5.0, [40], 0.5), (5.5, [43], 0.5),
    (6.0, [45], 0.5), (6.5, [47], 0.5), (7.0, [52, 59, 64], 1.5),
]
total = int(FS * (8.5 * beat + 0.5))
dry = np.zeros(total)
for start, notes, length in riff:
    i0 = int(start * beat * FS)
    for m in notes:
        tone = ks_pluck(midi(m), length * beat + 0.35, decay=0.997)
        env = np.ones(len(tone))
        rel = int(0.06 * FS)
        cut = int(length * beat * FS)
        if cut + rel < len(tone):
            env[cut:cut + rel] = np.linspace(1, 0, rel)
            env[cut + rel:] = 0
        seg = tone * env
        dry[i0:i0 + len(seg)] += seg[: total - i0]
# mild overdrive and a gentle cabinet-ish lowpass
dry = np.tanh(2.2 * dry / np.max(np.abs(dry)))
dry = np.convolve(dry, np.ones(6) / 6, mode="same")
dry = fade(norm(dry, 0.8))
wavfile.write(f"{OUT}/2_riff_dry.wav", FS, (dry * 32767).astype(np.int16))
print("riff seconds", len(dry) / FS)


# ---------- 3/4. riff convolved with k-space impulse responses ----------
def kspace_ir(order, coil):
    s = raster(k[:, :, coil], order)
    ir = s.real.astype(np.float64)
    return ir / np.sqrt(np.sum(ir ** 2))


def convolve_stereo(order, wet_gain_db=0.0, dry_mix=0.0):
    outs = []
    for coil in (0, 4):                      # coil 1 -> left, coil 5 -> right
        ir = kspace_ir(order, coil)
        outs.append(fftconvolve(dry, ir))
    wet = np.stack(outs, axis=1)
    wet = wet / np.max(np.abs(wet))
    d = np.zeros_like(wet)
    d[: len(dry), 0] = dry
    d[: len(dry), 1] = dry
    mix = (1 - dry_mix) * wet + dry_mix * d / np.max(np.abs(d))
    return fade(norm(mix))


cen = convolve_stereo(centric)
wavfile.write(f"{OUT}/3_riff_x_kspace_centric.wav", FS, (cen * 32767).astype(np.int16))
lin = convolve_stereo(linear)
wavfile.write(f"{OUT}/4_riff_x_kspace_linear.wav", FS, (lin * 32767).astype(np.int16))

# IR plots
fig, ax = plt.subplots(2, 1, figsize=(8, 4), dpi=110, sharex=True)
for a, order, name in ((ax[0], centric, "Centric order (center line first)"),
                       (ax[1], linear, "Linear order (top to bottom)")):
    ir = kspace_ir(order, 0)
    a.plot(np.arange(len(ir)) / FS * 1000, ir, lw=0.4, color="#335")
    a.set_title(f"Impulse response, coil 1, {name}", fontsize=10)
    a.set_yticks([])
ax[1].set_xlabel("time (ms) at 44.1 kHz")
fig.tight_layout()
fig.savefig(f"{OUT}/irs.png", facecolor="white")
plt.close(fig)
print("IR seconds", NRO * NPE / FS, "line rate Hz", FS / NRO)

# ---------- 5. riff convolved with the clip-1 sonified signal itself ----------
irs = [son[:, 0] / np.sqrt(np.sum(son[:, 0] ** 2)), son[:, 1] / np.sqrt(np.sum(son[:, 1] ** 2))]
w5 = np.stack([fftconvolve(dry, h) for h in irs], axis=1)
w5 = fade(norm(w5))
wavfile.write(f"{OUT}/5_riff_x_clip1.wav", FS, (w5 * 32767).astype(np.int16))
print("clip5 seconds", len(w5) / FS)
