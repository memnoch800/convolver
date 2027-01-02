K-space Convolver 0.16.1
========================

Paint on MRI k-space and hear it as a convolution reverb, live.
Source, documentation and issues: https://github.com/memnoch800/convolver

Contents
--------
  kspace_convolver.exe       standalone app (Windows 10 or later, nothing to install)
  K-space Convolver.vst3\    VST3 effect plugin (the whole folder)
  README.txt                 this file
  LICENSES.txt               licences of the third-party code inside

Standalone app
--------------
Run kspace_convolver.exe. Pick the input and output devices and the input
channel, press Start audio (or choose File input and drop a .wav/.mp3/.flac
on the window). Left-drag on the k-space canvas to paint, right-drag to
erase; Undo / Redo above the canvas (Ctrl+Z, Ctrl+Y).

VST3 plugin
-----------
1. Copy the whole "K-space Convolver.vst3" folder into
   C:\Program Files\Common Files\VST3\
2. Rescan plug-ins in your DAW (Reaper: Options > Preferences > Plug-ins >
   VST > Re-scan) and add "K-space Convolver" to a track.
Wet, Dry, Output, Bypass and every knob of the pedalboard are automatable; the canvas and settings are
saved with the project. Latency: none, unless the effects rack holds Spectral stages (then one
FFT frame per stage, reported to the host).

New in 0.15: stereo, scenes, automation, talkbox
------------------------------------------------
- Stereo: left and right get their own reverb and pedals. Width spreads a
  mono guitar. Costs about twice the CPU. On in new instances; your old
  projects stay as they were until you switch it on (Effects window).
- Limiter: holds the output at 0 dB, so runaway feedback cannot hurt. On
  in new instances.
- Automation: macros, scenes, width, the feedback loop and every pedal's
  on / off, mix and knobs are normal parameters in your DAW. They are named
  by place ("Pedal 2 knob 3"); the value shows what the knob is.
- Scenes: store up to four settings of the board, then glide between them
  with a click, one automatable knob, or a MIDI footswitch.
- Steps: draw a pattern that moves any knob in time with the song. LFOs
  can restart on every note, and each cable has a Smooth setting.
- Talkbox pedal: makes a guitar speak. Move Position with an envelope, an
  LFO or the Steps, or put a mic on the sidechain and turn up Cross.
- New look: the same colours, flatter and softer, with one typeface on every
  system.
- Shape: a new place for the sound to come from, next to Canvas, File and
  Sidechain. Cubes, tori, Klein bottles and more in up to eight dimensions,
  hyperbolic space, fractals, knots, chaos and prime numbers, your own 3D files
  (.stl) and films (.gif, .mp4, .mov) ring like a bell or surround you like a
  room. Grab the drawing to turn it, or let it turn, step and jump with the
  beat. Harmony listens to your chords: the strike stays the shape's own, then
  its notes bend into yours. Bloom brings them in one by one.
  Strike makes every note or drum hit the shape like a mallet. Right-click a knob to plug in an LFO. Render moving shapes in real time.
- Pictures: an Open picture button, and many more formats: WebP, GIF, TIFF,
  TGA, PSD, and HEIC or AVIF where Windows or macOS can read them. Phone
  photos stand upright, see-through parts are silent, and a file that
  cannot be used says why.
- New ready-made boards: Ducking reverb, Talkbox, Talking steps, Talk
  through a mic.
- Fixed: in a fast offline bounce the pedals and LFOs could come in
  seconds late, and differently each time. Now they are there from the
  first sample, and a bounce repeats exactly.
- Damaged projects and broken sound from other plugins no longer crash it
  or leave it silent.

New in 0.14: LFO offset, exact cable ranges
-------------------------------------------
- Each LFO has an Offset (swing only up, or only down). Click the plug at
  a driven knob to set how far its cable moves it, From and To, in Hz,
  ms or dB.
- Fixed: Wet, Dry, Output or Bypass changed from the DAW while no audio
  ran, and saved at once, went back to the old value.

New in 0.13: effects rack
-------------------------
- "Rack" button (top bar): a chain of up to 8 stages around the
  convolution, in any order: Response, Shaper (draw a distortion curve),
  Motion (chorus / flanger / vibrato), Filter, Spectral (paint a
  spectrogram gain map; freeze, smear, scramble, pitch shift,
  cross-synthesis with the sidechain), Morph (8 responses with a moving
  crossfade), Harmonic (measured distortion) and Kernel (a picture as a
  2nd-order distortion kernel). 18 presets to start from.
- Modulation: 2 LFOs (free or tempo-synced), 2 envelope followers, 4
  macros (MIDI mapping preset "Effects rack: macros and feedback",
  CC 20-24), 8 routing slots.
- Feedback loop with delay, damping, drive and low cut; amounts above 1
  self-oscillate and are held back by saturation. Careful with levels.
- Capture: save a sine sweep, play it through a pedal / amp / plugin,
  load the recording, and the device becomes a Harmonic stage.
- MRI artefacts on the canvas (Rack > MRI artefacts): motion, ghost,
  undersampling, partial Fourier, Gibbs ringing, off-resonance, spike.
- Live source "Own output (self-convolution)".
- Spectral stages add latency (256-2048 samples each), reported to the
  DAW; everything else stays at zero latency.
- docs/EFFECTS.md in the repository explains how every effect works.

New in 0.12: new interface, audio-file responses, Mac build
-----------------------------------------------------------
- Two screens, Paint and Live, picked from the top bar; technical
  settings sit behind an Advanced side panel. Hardware-style knobs
  (drag, wheel, double-click to reset), meters, a bottom strip with
  In/Out meters, Dry, Effect, Output and Bypass, and a preset bar that
  loads library presets in one click. Tooltips on every setting.
- Audio file mode: a wav / mp3 / flac recording becomes the impulse
  response (Start, Length, Decay, Pre-delay, Reverse); drop a file on the
  window or use Choose file. Saved with the project.
- MIDI keys can play the canvas at the key's pitch ("Keyboard: play the
  canvas as a synth" mapping preset); a Smoothing knob sets the glide
  between responses (5-500 ms).
- Instant live mode is cheaper (2 s window: about 150 us per 64-sample
  buffer, was 500) and the convolution uses AVX2 + FMA when the CPU has
  it.
- Mac: VST3 and Audio Unit test build (GitHub pre-release "mac-test").

New in 0.11: instant live mode (plug-in)
---------------------------------------
- Live panel > "Instant (follows within ~1 ms)": the plug-in snapshots
  the sidechain every 2-16 blocks of 32 samples on the audio thread and
  switches to it almost at once. A sound on the sidechain reaches the
  output in about 1 ms (normal live mode: 25-36 ms). Costs much more CPU
  with long windows (2 s window: 25-40 % of a core; 0.5 s: 6-9 %).
  Pitch is not applied in instant mode. Off by default.
- The plug-in's convolver block is 32 samples (was 64): canvas edits and
  snapshots start up to 0.7 ms sooner, for a little more CPU.

New in 0.10: faster FFT
-----------------------
A SIMD FFT (pffft) makes the convolution cheaper: about 40 % less CPU
for short responses, 10-25 % for long ones, and the busiest blocks are
up to half as heavy, which helps at small buffer sizes.

New in 0.9: lower CPU in the plug-in
------------------------------------
- Long reverbs (over 2.5 s) cost about 1.4 % of a core again (0.8: up to
  7 %), while short responses and live mode keep their fast changes.
  The tail of a long reverb takes up to about 0.25 s to change after an
  edit (its start changes at once).
- Silence is almost free: once the input is silent and the reverb has
  died away, the plug-in does next to no work and tells the host its
  output is silent.

New in 0.8: faster response to edits, latency measurement
----------------------------------------------------------
- Canvas edits are heard sooner: every change goes to the worker at once,
  the crossfade is 15 ms (was 50), spectrogram responses build about 16x
  faster, and a whole new response is in within about 40 ms (was 250).
- Live mode: Update 30 ms and Crossfade 15 ms by default (were 100 / 30);
  a MIDI grab takes the sound up to the moment of the note, exactly.
- App: "Measure latency (loopback)" in the Audio panel. Connect an output
  to the input (cable) or hold a mic to the speaker, speakers down, press
  it: you get the real round trip in ms. The status line shows the buffer
  the driver actually gave.
- App, Windows shared mode: asks for WASAPI's low-latency path.
- No CPU spikes on quiet reverb tails (denormals flushed).
Very long responses (over 5 s) now cost a few % of a core (was ~1 %;
back to ~1 % in the plug-in since 0.9).

New in 0.7: zero latency
------------------------
The convolution no longer adds any delay (before: 127 samples). Playing
through the plug-in or the app, you hear only your interface's buffer.
Long responses also cost much less CPU (about 1 % of a core for 10 s of
reverb, was 16 %). In the app, "Block size" is now "Device period": the
only latency left. When a response changes, its start is heard at once
and its tail (beyond about 20 ms / 0.17 s) crossfades a little later.

New in 0.6: MIDI control for any instrument
-------------------------------------------
Open "MIDI control" in the right panel, tick "MIDI control on" and press
"Mapping window...".
- Mapping presets: generic keyboard (paint the canvas / play another
  instrument live), Arturia KeyStep 37 (canvas / live, as in 0.5), pad
  controller (notes 36-43), empty.
- Each row binds a source (key range, note/pad, CC, pitch bend,
  aftertouch, velocity, program change, Start/Stop/Record) on any or one
  MIDI channel to an action with a range (min/max, invert). "Learn" takes
  the next control you move. Rows light up when their control moves.
- MIDI monitor: lists every message that arrives (even with MIDI control
  off) and what it did. Nothing listed = the MIDI is not reaching the
  plug-in/app (Ableton: MIDI track input = your instrument, Monitor In,
  MIDI To = the convolver's track, "K-space Convolver"). "unmapped" =
  learn that control.
- "Copy as text" / "Paste" share a mapping as one KSM1:... line. The
  mapping is also saved with presets, preset texts and the project.
- App: MIDI input in the Audio panel (a KeyStep, else the first device,
  opens automatically).
Projects saved with 0.5's KeyStep 37 mode open with the KeyStep preset.

New in 0.5
----------
- Presets (top of the right panel):
  Library - reverbs, echoes, filters (low/high-pass, telephone, wah at
  three positions, amp cabinet tone), comb, chord resonator. Convolution
  cannot distort: the amp cabinet is the overdrive's tone, not its grit.
  My presets - save / load / load settings only, in
  %APPDATA%\K-space Convolver\Presets.
  Share as text - "Copy preset as text" puts one KSC1:... line on the
  clipboard to paste into a chat; "Paste preset" loads one.
- MIDI control (any MIDI instrument): see "New in 0.6" above.

New in 0.4: live impulse response (sidechain)
---------------------------------------------
Convolve the input with a second sound as it plays. Open "Live impulse
response (sidechain)" in the right panel and tick "Use the sidechain as
the impulse response". Every Update ms the last Window ms of the second
sound becomes the impulse response, crossfading (equal-power by default)
from the previous one over Crossfade ms. The canvas comes back when it
is turned off.
- Plugin: route the second sound to the "Sidechain" input bus (in Reaper:
  a track send to channels 3/4 of this track, and enable the plug-in's
  pins 3/4), or choose "Right input": left = main sound, right = second.
- App: the second sound is another channel of the input device
  ("Sidechain channel" in Audio) or the audio file (main from the device).
- Silence gate: when the second sound is quiet, hold the last response or
  mute. Window up to 2 s. Added latency: none; the response changes with
  a delay of up to Update + Crossfade.

New in 0.3
----------
- Resizable layout: square views, the impulse-response plot takes the
  remaining height, the right panel scales with the window.
- Undo and Redo buttons, Ctrl+Z / Ctrl+Y inside the DAW.
- Brush strength applies once per stroke, however long the mouse is held.
  Hard-edge option. Conjugate symmetry is off by default.
- Cell spacing for the raster and sonified mappings: samples per cell
  (1 sample to 0.1 s) or tempo sync (1/4 to 1/32 notes, triplets, host
  tempo in the plugin); cells per row 16 to 256 turns the canvas into a
  step sequencer.
- Paint layer over the background (Background level, Painted only).
- Zoom (mouse wheel) and pan (middle-drag or space+drag), Fit; pencil tool.
- Spectrogram grids: pitch labels, beat lines, snap to the grid.
- Echo list: edit or delete painted events.
- Brushes: spatter, fading line, harmonic, chord/scale, comb, image stamp.
- Images (PNG/JPEG/BMP) as k-space, as a spectrogram, or as a stamp.

Antivirus warnings
------------------
These binaries are cross-compiled with zig/clang and are not code-signed.
They carry a version resource and a manifest, but some antivirus programs
(Windows Defender's machine-learning heuristics, "Wacatac") may still flag
them as a false positive. Building from source with Visual Studio avoids
most of these.

Licences
--------
Program: see the repository. Third-party: Dear ImGui (MIT), GLFW (zlib),
miniaudio (public domain / MIT-0), stb_image and stb_image_write (public domain / MIT),
VST 3 SDK subset (MIT, Steinberg Media Technologies). VST is a trademark of
Steinberg Media Technologies GmbH.
