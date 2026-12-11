# Roadmap: next update (v0.3)

Everything below goes into **one update**. The build order matters
because later items depend on earlier ones; work top to bottom, keep the
tests green after each section, and finish with one Windows build of both
the app and the plugin.

Feedback that started this: painting more than a few dots, even with the
smallest brush, just sounds like reverb. Cause: in the raster mappings
adjacent cells are $1/f_s = 20.8\ \mu s$ apart along a row and $256/f_s =
5.33$ ms apart down a column, so a short stroke puts dozens of echoes in a
few milliseconds; the loaded background (phantom/knee) is itself a dense
impulse response; and conjugate symmetry doubles every painted cell.

## Where things live

| File | Role |
|---|---|
| `core/kspace_ir.{h,cpp}` | Canvas → impulse response mappings (`raster_ir`, `sonified_ir`, `additive_ir`, `shape_ir`) |
| `desktop/shared/painter.{h,cpp}` | Canvas, brush, undo, views, mapping/brush/canvas panels, IR worker, state blob |
| `desktop/main.cpp` | Standalone app (GLFW) |
| `plugin/kc_plugin.{h,cpp}` | VST3 processor/controller |
| `plugin/kc_editor.{h,cpp}` | VST3 editor (Win32 + WGL + ImGui) |
| `tests/test_core.cpp`, `tests/run_plugin_host_test.sh` | Core tests; native plugin host test |
| `cmake/windows-zig.cmake` | Windows cross-build (`pip install ziglang`) |

Build: `cmake -B build-native -G Ninja -DKC_BUILD_DESKTOP=OFF && ninja -C build-native && ./build-native/test_core`;
Windows: `cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake && ninja -C build-win`.

## 1. Bug fixes

1. **VST3 editor resizing has bad proportions.** `KspaceEditor::draw` gives
   the panel a fixed 360 px and `Painter::draw_views` sizes both squares
   from `min((w-12)/2, h-200)`, so wide or tall windows leave large empty
   areas. Lay out from the window size: the two views share the left area
   and stay square, the impulse-response plot takes the remaining height
   (min 80 px), the right panel scales between 300 and 420 px. Offer the
   host a fixed aspect via `checkSizeConstraint` only if free resizing
   still looks wrong. Same layout code in the standalone app.
2. **Ctrl+Z does nothing inside the DAW.** The host takes the keystroke
   before the child window sees it. Fix both ways:
   - implement `IPlugView::onKeyDown` / `onKeyUp` (VST3 forwards keys
     there) and route Ctrl+Z / Ctrl+Y to the painter;
   - add on-screen **Undo** and **Redo** buttons above the canvas (redo is
     new: keep a redo stack, cleared by any new edit).
3. **Brush strength depends on how long the mouse is held.** `paint_at`
   applies `brush_strength` every frame. Make a stroke apply at most the
   set strength to each cell once per stroke (track a per-stroke coverage
   mask), independent of frame rate and hold time.
4. **Hard-edged brush option** (no Gaussian falloff).
5. **Conjugate symmetry off by default** (keep the checkbox).

## 2. Core control changes

1. **Cell spacing for raster and sonified mappings.** New parameter
   `samples_per_cell` (1 to 0.1 s worth), with an option to sync to tempo:
   one cell = 1/4, 1/8, 1/16, 1/32 note or triplets at a BPM (plugin: host
   tempo from `ProcessContext::tempo`; app: BPM field). Cell $(k_x, k_y)$
   at raster index $n = 256\,r(k_y) + k_x$ becomes an impulse at
   $t = n \cdot \Delta$, where $\Delta$ is the spacing. Cap the response at
   the existing $2^{19}$ samples and show "canvas covers X s, last Y s cut"
   when the cap bites. Keep spacing 1 as today's behaviour exactly.
   Add a **cells per row** choice (16, 32, 64, 128, 256) so a coarse grid
   with wide spacing reads as a step sequencer. Tests: one painted cell at
   $(k_x, k_y)$ lands at $n\Delta$; spacing 1 equals the current raster.
2. **Paint layer over a background.** Split the canvas into a background
   (loaded k-space or phantom) and a paint layer. The impulse response is
   built from $S = b \cdot S_\text{background} + S_\text{paint}$ with a
   **Background level** slider $b \in [0, 1]$ and a **Painted only** toggle
   ($b = 0$). Erase acts on the paint layer by default, with an option to
   erase the background too. Both layers go in undo and in the saved
   state (bump the state blob version to 2 and keep reading version 1).
3. **Zoom and pan** on the canvas: mouse wheel zooms about the cursor (1×
   to 16×), middle-drag or space+drag pans, a **Fit** button resets. Grid
   lines appear from 4× zoom. **Pencil tool**: one cell, exact level,
   no falloff, click to place, click again on the same cell to remove.
4. **Spectrogram grids.** Row labels (Hz, or note names when snapping to
   semitones), column lines quantized to beats at the current BPM, and an
   option to snap brush strokes to those beats.
5. **Echo list.** A table of painted events from the paint layer
   (raster/sonified: time in ms and beats, level in dB; spectrogram: time,
   pitch, level). Editing a row moves or changes that cell; deleting a row
   erases it. Limit the table to the 500 strongest events.

## 3. Brushes

All brushes paint into the paint layer and respect zoom, hard/soft edge,
and per-stroke strength.

1. **Spatter.** Random dots inside the brush radius. Controls: density
   (dots per stroke step), dot size, level jitter (dB), seed. Raster:
   sparse random echoes; spectrogram: granular texture.
2. **Fading line.** Level falls by a set dB per cell along the stroke
   direction. With cell spacing $\Delta$ and per-step gain $g$ it draws
   $h(t) = \sum_n g^n\,\delta(t - n\Delta)$, a feedback-delay echo train.
3. **Harmonic brush** (spectrogram mode). One click paints the rows for
   $f_0, 2f_0, 3f_0, \dots$ up to the top row, with roll-off
   $a_k = k^{-p}$ ($p$ adjustable, default 1). Odd-harmonics-only option.
4. **Chord / scale brush** (spectrogram mode). Paints a chosen set of
   intervals above the clicked pitch: major, minor, sus2, sus4, dominant
   7th, major 7th, minor 7th, power chord, octaves, or a custom list of
   semitones.
5. **Comb brush.** Parallel lines with adjustable count and spacing (in
   cells). Raster: regular echo pattern; spectrogram: evenly spaced pitch
   rows.
6. **Image stamp.** Uses an image (see section 4) as the brush: its
   brightness sets level, scaled to the brush size.

## 4. Image to k-space converter

Load PNG/JPEG/BMP (stb_image, single header, public domain) in the app and
the plugin, and as `tools/image_to_cfl.py` for batch use. Steps (as used
for the red river hog example): greyscale → fit into 256×256, letterboxed
or cropped (option) → centred 2-D FFT,
$S = \mathcal{F}\{\rho\}$ shifted so $k = 0$ sits at (128, 128) → load as
the background layer, or as a stamp brush, or save as `.cfl`. Option to
load the image directly into **spectrogram** mode instead (brightness as
magnitude, no FFT), so pictures become audible as spectrograms. Note in
the UI that a photo has no phase, so its k-space is conjugate-symmetric.

## 5. Build-system and release hygiene

1. Add a Windows version resource (product name, version 0.3.0, author)
   and an application manifest to the `.exe` and the `.vst3`; this reduces
   but does not remove antivirus heuristic flags.
2. Bump `KC_VERSION` in `plugin/kc_factory.cpp` to 0.3.0.
3. Update `README.md` (new controls, brushes, converter, test results).
4. Deliver one zip: `KspaceConvolver/` with the `.exe`, the
   `K-space Convolver.vst3` folder, and `README.txt` (as in v0.2). Do not
   commit binaries to the repository.

## Tests to add

- Cell spacing: single-cell positions; spacing 1 == current raster.
- Paint layer: $b = 0$ gives only painted cells; $b = 1$ with an empty paint
  layer equals the background.
- Per-stroke strength: holding the mouse still for N frames changes a cell
  once.
- Harmonic brush: painted rows sit at $k f_0$ within one row.
- Chord brush: row frequencies match the interval ratios $2^{s/12}$.
- Image converter: reconstruct(converted image) matches the input to 8-bit
  rounding (as checked by hand for the hog image).
- State: version-1 blobs still load; version-2 round trip is exact.
- Plugin host test still passes.
