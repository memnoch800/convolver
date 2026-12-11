# kspace-convolver

Paint on MRI k-space and hear it as a convolution reverb, live.

The repository has two halves:

| Folder | What it is | Runs on |
|---|---|---|
| `core/` | Portable DSP: FFT, partitioned convolver, click-free impulse-response swap, k-space → impulse-response mappings | Desktop now; bare-metal Raspberry Pi Zero 2 W later |
| `desktop/` | The painting app: GLFW + Dear ImGui window, miniaudio (WASAPI) audio; `desktop/shared/` holds the canvas model (layers, brushes, undo, state, no UI) and the painter UI used by the app and the plugin | Windows (also builds on Linux/macOS) |
| `plugin/` | VST3 effect (VST 3 SDK, MIT): the same painter in the plugin window, convolution in the host's audio thread | Windows |
| `tests/` | Checks the core against direct convolution and reference DFTs; the canvas model (layers, brushes, state) | Any host |
| `tools/` | Helper scripts: example k-space download, image to `.cfl` converter | Python 3 |
| `res/` | Version number, Windows version resources and manifests | |
| `third_party/` | Dear ImGui, GLFW, miniaudio, stb_image, VST 3 SDK subset (vendored, see their licences) | |

## Running the app (Windows)

Download the release zip, unpack it and run `kspace_convolver.exe`;
nothing to install. Windows 10 or later. (The files carry a version
resource and manifest; a new, unsigned program can still trigger an
antivirus or SmartScreen warning.)

1. **Audio:** pick the input device (your interface) and output device,
   choose the input channel your guitar is on, press **Start audio**. Tick
   *WASAPI exclusive mode* for lower latency if the interface allows it.
   No interface? Choose **File input** and drop a `.wav`/`.mp3`/`.flac` on
   the window; it loops.
2. **Paint:** left-drag on the k-space canvas to paint, right-drag to
   erase. **Undo** / **Redo** sit above the canvas (also Ctrl+Z, Ctrl+Y or
   Ctrl+Shift+Z). Mouse wheel zooms about the cursor (1x to 16x),
   middle-drag or Space+drag pans, **Fit** resets; grid lines appear from
   4x. A stroke moves each cell towards the paint level by at most the
   **Strength**, once per stroke, however long you hold the button. The
   middle view shows the image those k-space samples encode. Every edit
   crossfades into the running convolution over 50 ms.
3. **Layers:** the canvas is a *background* (phantom, loaded k-space or
   picture) plus a *paint layer*. The impulse response is built from
   $S = b\,S_\text{background} + S_\text{paint}$: **Background level** sets
   $b$, **Painted only** sets $b = 0$, so a few painted cells are heard as
   a few echoes instead of a dense reverb. Erasing removes paint; tick
   *Erase background too* to erase the background as well. Painted cells
   show amber, the background teal.
4. **Mapping** (how the canvas becomes an impulse response):
   - *Raster, linear / centric*: readout lines laid end to end in MRI
     acquisition order (real part). One painted cell is one echo; hover to
     see its delay in ms and beats.
   - *Spectrogram (additive)*: x is time, y is pitch on a log scale (low at
     the bottom). Horizontal strokes become sustained tones. Rows are
     labelled in Hz, or with note names when *Snap rows to semitones* is
     on; beat and bar lines follow the tempo, and *Snap strokes to beats*
     quantises strokes to them.
   - *Sonified (clip 5)*: the complex raster with its magnitude companded
     ($|s|^{\gamma}$), stretched by an integer factor with a windowed-sinc
     interpolator, and moved onto a carrier:
     $y[n] = \mathrm{Re}\{\tilde s[n]\, e^{j 2\pi f_c n / f_s}\}$.
     *Match clip 5* sets $\gamma = 0.35$, stretch 4, $f_c = 5.6$ kHz.
5. **Cell spacing and grid** (raster and sonified): neighbouring cells are
   normally $1/f_s = 20.8\ \mu s$ apart, so a short stroke is dozens of
   echoes within milliseconds. **Cell spacing** $\Delta$ (1 sample to 0.1 s,
   or *Sync spacing to tempo*: 1/4 to 1/32 notes, straight or triplet, at
   the BPM field or the host's tempo) puts cell $(k_x, k_y)$, raster index
   $n = C\,r(k_y) + k_x$, at $t = n\,\Delta$. **Cells per row** $C$ (16, 32,
   64, 128, 256) makes the grid coarser: each cell is the mean of a block
   of canvas cells. A 16 x 16 grid at 1/16 notes is a step sequencer, one
   bar per row. The panel shows how long the canvas is and how much the
   $2^{19}$-sample cap cuts. Spacing 1 with 256 cells per row is the plain
   raster of v0.2.
6. **Brushes** (all paint into the paint layer, with a hard or soft edge):
   - *Round*: radius, strength, level.
   - *Pencil*: one cell of the cell grid at exactly the paint level (phase
     0, so one clean impulse); click a painted cell to remove it.
   - *Spatter*: random dots in the radius (dots per step, dot size, level
     jitter, seed): sparse random echoes, or granular texture in the
     spectrogram.
   - *Fading line*: one cell per cell crossed, each $g$ dB quieter: with
     spacing $\Delta$, $h(t) = \sum_n g^n \delta(t - n\Delta)$, a
     feedback-delay echo train.
   - *Harmonic* (spectrogram): one click paints $f_0, 2f_0, 3f_0, \dots$ up
     to the top row with roll-off $a_k = k^{-p}$; odd-only option.
   - *Chord / scale* (spectrogram): major, minor, sus2, sus4, dominant 7th,
     major 7th, minor 7th, power chord, octaves, or your own semitones.
   - *Comb*: parallel lines with a count and spacing: a regular echo
     pattern in the raster, evenly spaced pitch rows in the spectrogram.
   - *Image stamp*: a picture as the brush; brightness sets the level.
   Harmonic, chord and comb preview where they will paint.
7. **Echo list:** a table of the paint layer's events (the 500 strongest):
   time in ms and beats, pitch in the spectrogram, level in dB. Type a new
   value and press Enter to move or rescale a cell; **x** erases it.
8. **Image to k-space:** load a PNG, JPEG or BMP (or drop it on the
   window). It is made greyscale, fitted into 256 x 256 (letterboxed or
   cropped), and its centred 2-D FFT $S = \mathcal{F}\{\rho\}$ becomes the
   background, the stamp brush, or a `.cfl` file. *As spectrogram* skips
   the FFT and uses brightness as magnitude, so the picture is heard as a
   spectrogram. A photo has no phase, so its k-space is
   conjugate-symmetric and every echo has a mirror twin.
   `python tools/image_to_cfl.py photo.jpg` does the same in batch.
9. **Files:** load real k-space (`.cfl`/`.hdr`, BART format; drag and drop
   works) as the background, save the canvas as `.cfl`, export the impulse
   response as `.wav` for use in any convolution plug-in.

Conjugate symmetry (mirroring every painted cell to keep the image real) is
off by default, so a painted cell is one echo, not two.

Real scanner data: `python tools/fetch_knee.py` downloads a fully sampled
knee scan (mridata.org, via mikgroup/espirit-python) into `data/`. The app
starts with a synthetic Shepp-Logan phantom, which needs no download.

## VST3 plugin (Windows)

1. Copy the whole `K-space Convolver.vst3` folder (from the zip) into
   `C:\Program Files\Common Files\VST3\`.
2. In Reaper: Options → Preferences → Plug-ins → VST → **Re-scan**, then add
   *K-space Convolver* to a track's FX chain.
3. The window is the same painter as the app, and resizes freely. **Wet**,
   **Dry**, **Output** and **Bypass** are host parameters, so they
   automate; the canvas (both layers) and mapping settings are saved with
   the project, and projects saved with v0.2 still load. Ctrl+Z / Ctrl+Y
   work even when the host keeps keystrokes (they arrive through
   `IPlugView::onKeyDown`), and the Undo / Redo buttons always do.
   Tempo-synced cell spacing follows the host tempo.

Notes: stereo or mono in and out (the convolution runs on the mono sum; dry
keeps its stereo image). Latency is 127 samples and is reported to the host,
which compensates for it. File paths typed in the plugin are relative to the
host's working folder, so use full paths or drag `.cfl` files onto the
window.

## Building

Native (Linux/macOS, needs X11 or Cocoa dev headers for the app):

    cmake -B build -G Ninja && cmake --build build
    ./build/test_core && ./build/test_painter
    sh tests/run_plugin_host_test.sh

(Tests only: add `-DKC_BUILD_DESKTOP=OFF`. On Linux without Wayland
headers add `-DGLFW_BUILD_WAYLAND=OFF`.)

Windows `.exe` from Linux/macOS with zig as the cross-compiler:

    pip install ziglang
    cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake
    cmake --build build-win

This builds `kspace_convolver.exe` and the plugin bundle
`build-win/bundle/K-space Convolver.vst3`, both with a version resource
(0.3.0) and an application manifest (zig's resource compiler).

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

    RealFft vs naive DFT                 rel err <= 1.4e-07
    PartitionedConvolver vs direct       rel err <= 3.4e-07  (5 cases)
    Partition split across 3 accumulators  max diff 1.5e-05
    IrSwitcher before / during / after   rel err <= 2.2e-07
    Raster echo position                 exact
    Cell spacing: single cells at n D    exact (D = 7, 2.5, 333.3, 1500, 6000;
                                         16, 64, 256 cells per row)
    Cell spacing 1 vs v0.2 raster        identical (linear and centric)
    Sonified with spacing vs raster      identical; burst peak at round(nD) x stretch
    Image -> k-space -> image            0 of 65 536 pixels off after 8-bit rounding
    Shepp-Logan reconstruction           interior 0.197 (expected 0.2)
    Additive pitch                       616.7 Hz vs 616.4 Hz expected
    Sonified = raster (gamma=1, x1, 0 Hz)  exact
    Sonified stretch x4 vs analytic      max err 4.5e-06
    Sonified carrier vs analytic         max err 2.8e-08
    Sonified vs clip-5 Python pipeline   correlation 0.99988 (full knee; v0.2
                                         check, not re-run: the D = 1 path is unchanged)

    Per-stroke strength: 1 vs 200 frames identical (soft and hard edge)
    Hard edge: 81 cells in radius 5      all at the paint level
    Layout 900x600 .. 3000x1800          panel 300..420 px, views fill the area
    Paint layer: b = 0                   only the painted cells (2 impulses)
    Paint layer: b = 1, no paint         equals the background
    Step sequencer (16 cells, 1/16, 120 BPM)  impulses at 0, 24000, 48000, 72000
    Echo list edits                      move, rescale, delete as typed
    State: v1 blob                       loads into the background, same params
    State: v2 round trip                 identical (533 kB with paint)
    Harmonic brush                       rows within 0.48 row of k f0, levels k^-p
    Chord brush (all 10 sets)            intervals within 0.14 semitone; exact when snapped
    Fading line                          8 echoes at n D, error vs g^n 2.8e-08
    Comb / spatter / stamp               spacing exact; bounds; levels within 2e-06 dB
    Image via BMP + stb, letterbox, crop 0 pixels off; geometry exact

    Plugin process() vs direct conv      rel err 4.1e-07 (latency 127 compensated)
    Plugin host tempo                    93 BPM seen; synced step rebuilt at 140 BPM
    Plugin getState/setState round trip  identical (527 kB)
    Cost per 2.67 ms block, B = 128      65 536 taps ~30 us (1 %)
                                         262 144 taps ~160 us (6 %)
                                         524 288 taps ~370 us (14 %)

## Licences

Code in `core/`, `desktop/`, `plugin/`, `res/`, `tests/`, `tools/`: yours to licence.
The VST 3 SDK subset in `third_party/vst3sdk` is MIT-licensed (Steinberg). Vendored
libraries keep their own licences (`third_party/*/LICENSE*`; stb_image is
public domain or MIT, see the end of `third_party/stb/stb_image.h`). The knee data
is not included in the repository; the fetch script downloads it from its
public source.
