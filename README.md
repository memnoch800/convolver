# kspace-convolver

Paint on MRI k-space and hear it as a convolution reverb, live.

The repository has two halves:

| Folder | What it is | Runs on |
|---|---|---|
| `core/` | Portable DSP: FFT, partitioned convolver, click-free impulse-response swap, k-space → impulse-response mappings | Desktop now; bare-metal Raspberry Pi Zero 2 W later |
| `desktop/` | The painting app: GLFW + Dear ImGui window, miniaudio (WASAPI) audio | Windows (also builds on Linux/macOS) |
| `tests/` | Checks the core against direct convolution and reference DFTs | Any host |
| `tools/` | Helper scripts (example k-space download) | Python 3 |
| `third_party/` | Dear ImGui, GLFW, miniaudio (vendored, see their licences) | |

## Running the app (Windows)

Download `kspace_convolver.exe` from the Releases page and run it; nothing
to install. Windows 10 or later.

1. **Audio:** pick the input device (your interface) and output device,
   choose the input channel your guitar is on, press **Start audio**. Tick
   *WASAPI exclusive mode* for lower latency if the interface allows it.
   No interface? Choose **File input** and drop a `.wav`/`.mp3`/`.flac` on
   the window; it loops.
2. **Paint:** left-drag on the k-space canvas to paint, right-drag to
   erase, Ctrl+Z to undo. The middle panel shows the image those k-space
   samples encode. Every edit crossfades into the running convolution over
   50 ms.
3. **Mapping** (how the canvas becomes an impulse response):
   - *Raster, linear / centric*: readout lines laid end to end in MRI
     acquisition order (real part). One painted cell is one echo; hover to
     see its delay. Each row is 256 samples (5.33 ms at 48 kHz).
   - *Spectrogram (additive)*: x is time, y is pitch on a log scale (low at
     the bottom). Horizontal strokes become sustained tones, so this mode
     gives tuned, non-noisy reverbs. *Snap rows to semitones* tunes them.
4. **Files:** load real k-space (`.cfl`/`.hdr`, BART format; drag and drop
   works), save your canvas as `.cfl`, export the impulse response as
   `.wav` for use in any convolution plug-in.

Real scanner data: `python tools/fetch_knee.py` downloads a fully sampled
knee scan (mridata.org, via mikgroup/espirit-python) into `data/`. The app
starts with a synthetic Shepp-Logan phantom, which needs no download.

## Building

Native (Linux/macOS, needs X11 or Cocoa dev headers for the app):

    cmake -B build -G Ninja && cmake --build build
    ./build/test_core

Windows `.exe` from Linux/macOS with zig as the cross-compiler:

    pip install ziglang
    cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake
    cmake --build build-win

On Windows with Visual Studio or MinGW, plain `cmake -B build && cmake --build build --config Release` works.

## Core design (why it is shaped this way)

The core follows bare-metal rules so the same files build for the Pi:

- **No allocation after `init()`.** Everything comes from an `Arena` over
  caller-owned memory.
- **No exceptions, RTTI, threads or file I/O** in `core/`.
- **Partition ranges are independent.** Per block:

      push_input(in)                       // one core
      accumulate(bank, p0, p1, acc_core)   // any range, any core
      finish(sum of accumulators, out)     // one core

  so the multicore polling design can give the short head partitions to
  one core and the long tail to the others. `tests/test_core.cpp` checks
  that splitting the partitions across three accumulators gives the same
  output as one.
- **Impulse-response swaps are click-free.** `IrSwitcher` keeps one
  frequency-domain delay line and two impulse-response banks; the writer
  fills the inactive bank, the audio path crossfades, using only
  `std::atomic<int>` (lock-free on x86-64 and AArch64).
- **FFT** is a portable radix-2 reference implementation behind a small
  interface, so a NEON backend can replace it on the Pi.

Convolution: uniformly partitioned overlap-save. Block size $B$, FFT size
$2B$, $P = \lceil L/B \rceil$ partitions, and per block

$$Y_t = \sum_{p=0}^{P-1} X_{t-p}\, H_p, \qquad y_t = \text{last } B \text{ samples of } \mathrm{IFFT}_{2B}(Y_t).$$

Latency is one block ($B - 1$ samples in the desktop host).

## Test results (this commit)

    RealFft vs naive DFT                 rel err ≤ 1.4e-07
    PartitionedConvolver vs direct       rel err ≤ 3.4e-07  (5 cases)
    Partition split across 3 accumulators  max diff 1.5e-05
    IrSwitcher before / during / after   rel err ≤ 2.3e-07
    Raster echo position                 exact
    Shepp-Logan reconstruction           interior 0.197 (expected 0.2)
    Additive pitch                       616.7 Hz vs 616.4 Hz expected
    Cost, 65 536-tap IR, B = 128         ~30 µs per 2.67 ms block (1 %)

## Licences

Code in `core/`, `desktop/`, `tests/`, `tools/`: yours to licence. Vendored
libraries keep their own licences (`third_party/*/LICENSE*`). The knee data
is not included in the repository; the fetch script downloads it from its
public source.
