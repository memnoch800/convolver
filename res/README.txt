K-space Convolver 0.3.0 for Windows (64-bit, Windows 10 or later)
=================================================================

Paint on MRI k-space and hear it as a convolution reverb, live.
Source, documentation and issues: https://github.com/memnoch800/convolver

What is in this folder
----------------------
  kspace_convolver.exe       the standalone app (no installer needed)
  K-space Convolver.vst3\    the VST3 plug-in (a folder: copy all of it)
  README.txt                 this file

Standalone app
--------------
Run kspace_convolver.exe. Pick your input and output devices and the input
channel, press Start audio (or choose File input and drop a .wav/.mp3/.flac
on the window). Paint on the k-space canvas with the left button, erase
with the right.

VST3 plug-in
------------
1. Copy the whole "K-space Convolver.vst3" folder into
   C:\Program Files\Common Files\VST3\
2. Rescan plug-ins in your DAW (Reaper: Options > Preferences > Plug-ins >
   VST > Re-scan) and add "K-space Convolver" to a track.
Wet, Dry, Output and Bypass automate; the canvas and settings are saved
with the project. Projects saved with 0.2 still load.

New in 0.3
----------
- Painting a few dots no longer just sounds like reverb:
  * Paint layer over the background: "Painted only" or the Background
    level slider lets you hear only what you painted.
  * Cell spacing (1 sample to 0.1 s, or synced to 1/4..1/32 notes at the
    host tempo or a BPM) and Cells per row (16..256): a coarse grid with
    wide spacing is a step sequencer.
  * Conjugate symmetry is off by default (one cell = one echo).
  * Brush strength is applied once per stroke, not once per frame held.
- Undo and Redo buttons above the canvas; Ctrl+Z / Ctrl+Y also work in
  DAWs that keep keystrokes.
- The plug-in window resizes with sensible proportions.
- Zoom (mouse wheel, 1x to 16x), pan (middle-drag or Space+drag), Fit.
- Tools: Round (soft or hard edge), Pencil (one exact cell; click again to
  remove), Spatter, Fading line (echo train), Harmonic, Chord / scale,
  Comb, Image stamp.
- Spectrogram grid: pitch labels (Hz or note names), beat lines, snap to
  beats.
- Echo list: every painted event with its time (ms, beats), pitch and
  level; edit or delete rows.
- Image to k-space: load a PNG/JPEG/BMP as the background (its 2-D FFT),
  as a spectrogram, or as a stamp brush; save its k-space as .cfl.

Antivirus and SmartScreen
-------------------------
Both files carry a version resource and a manifest. They are not code
signed, so Windows SmartScreen or an antivirus may still warn about a new,
unknown program. Choose "More info > Run anyway" if you trust the source,
or build it yourself from the repository.

Licences: see the repository (third-party libraries keep their own
licences: Dear ImGui, GLFW, miniaudio, stb_image, VST 3 SDK subset).
