# kspace-convolver

Paint on MRI k-space and hear it as a convolution reverb, live.

The repository has two halves:

| Folder | What it is | Runs on |
|---|---|---|
| `core/` | Portable DSP: FFT, zero-latency non-uniform partitioned convolver, click-free impulse-response swap, k-space → impulse-response mappings | Desktop now; bare-metal Raspberry Pi Zero 2 W later |
| `desktop/` | The painting app: GLFW + Dear ImGui window, miniaudio (WASAPI) audio; `desktop/shared/` holds the painter UI used by the app and the plugin | Windows (also builds on Linux/macOS) |
| `plugin/` | VST3 effect (VST 3 SDK, MIT): the same painter in the plugin window, convolution in the host's audio thread | Windows |
| `tests/` | Core checks against direct convolution and reference DFTs; canvas-model, plugin-host and Windows load tests | Any host |
| `tools/` | Helper scripts (example k-space download, image → `.cfl` converter, sound demo) | Python 3 |
| `third_party/` | Dear ImGui, GLFW, miniaudio, stb_image, stb_image_write, libwebp (decoder), Barlow (typeface), VST 3 SDK subset (vendored, see their licences) | |

## Running the app (Windows)

The ready-built Windows binaries are in the repository under
`release/KspaceConvolver/` (`kspace_convolver.exe`, the
`K-space Convolver.vst3` folder and `README.txt`). Run
`kspace_convolver.exe`; nothing to install. Windows 10 or later.

1. **Audio:** pick the input device (your interface) and output device,
   choose the input channel your guitar is on, press **Start audio**. Tick
   *WASAPI exclusive mode* for lower latency if the interface allows it.
   No interface? Choose **File input** and drop a `.wav`/`.mp3`/`.flac` on
   the window; it loops.
2. **Paint:** left-drag on the k-space canvas to paint, right-drag to
   erase. **Undo** / **Redo** sit above the canvas (also Ctrl+Z, Ctrl+Y or
   Ctrl+Shift+Z). Each stroke gives every cell at most the set *Strength*,
   once, however long the button is held. Every edit crossfades into the
   running convolution over 15 ms.
   - **Zoom and pan:** mouse wheel zooms about the cursor (1× to 16×),
     middle-drag or space+drag pans, **Fit** resets. Cell grid lines appear
     from 4×.
   - **Pencil:** one cell at exactly the paint level (phase 0, so the echo
     has exactly that level); click a painted cell again to remove it.
   - **Layers:** the canvas is a *background* (phantom, loaded k-space or
     image) plus a *paint layer*. The response is built from
     $S = b\,S_\text{background} + S_\text{paint}$: **Background level** sets
     $b$, **Painted only** sets $b = 0$, so only what you paint is heard.
     Brushes paint into the paint layer; erase removes paint, and also the
     background if *Erase background too* is ticked.
   - *Conjugate symmetry* (off by default) mirrors every edit to
     $S(-k) = S^*(k)$, which keeps the image real but doubles every echo.
3. **Mapping** (how the canvas becomes an impulse response):
   - *Raster, linear / centric*: readout lines laid end to end in MRI
     acquisition order (real part). One painted cell is one echo; hover to
     see its delay.
   - *Spectrogram (additive)*: x is time, y is pitch on a log scale (low at
     the bottom). Horizontal strokes become sustained tones, so this mode
     gives tuned, non-noisy reverbs. Rows are labelled in Hz, or with note
     names when *Snap rows to semitones* is on; vertical lines mark the
     beat grid at the tempo, and *Snap strokes to the grid* makes a stroke
     fill whole grid cells, like a piano roll.
   - *Sonified (clip 5)*: the complex raster with its magnitude companded
     ($|s|^{\gamma}$), stretched by an integer factor with a windowed-sinc
     interpolator, and moved onto a carrier:
     $y[n] = \mathrm{Re}\{\tilde s[n]\, e^{j 2\pi f_c n / f_s}\}$.
     *Match clip 5* sets $\gamma = 0.35$, stretch 4, $f_c = 5.6$ kHz.
4. **Cell spacing** (raster and sonified): cell $(k_x, k_y)$ at raster
   index $n = C\,r(k_y) + k_x$ becomes an impulse at $t = n\,\Delta$.
   - *Samples per cell* $\Delta$ from 1 (one sample, the original dense
     behaviour) to 0.1 s, or **Tempo**: one cell = 1/4, 1/8, 1/16 or 1/32
     note (or triplet) at the BPM field; the plugin follows the host tempo.
   - *Cells per row* $C$ = 16, 32, 64, 128 or 256: a coarse grid (each
     coarse cell is the mean of its block of the canvas). With $C = 16$ and
     1/16 notes each row is one bar, so the canvas reads as a step
     sequencer. The pencil places whole coarse cells.
   - The response is capped at $2^{19}$ samples (10.9 s at 48 kHz) and by
     *Max length*; the panel shows "canvas covers X s, last Y s cut" when
     the cap bites. In the sonified mapping cells are
     $\max(\Delta, \text{stretch})$ samples apart; wider spacings turn each
     cell into a short grain on the carrier.
5. **Brushes** (all paint into the paint layer, respect zoom, hard or soft
   edge, and the once-per-stroke strength):
   - *Round*: the plain brush.
   - *Spatter*: random dots inside the radius (density per stroke step, dot
     size, level jitter in dB, seed). Raster: sparse random echoes;
     spectrogram: granular texture.
   - *Fading line*: the level falls by a set number of dB per cell along
     the stroke. Along a row with spacing $\Delta$ and per-cell gain $g$ it
     draws $h(t) = \sum_n g^n\,\delta(t - n\Delta)$, a feedback-delay echo
     train.
   - *Harmonic* (spectrogram): one click paints $f_0, 2f_0, 3f_0, \dots$ up
     to the top row with roll-off $a_k = k^{-p}$; odd-harmonics option.
   - *Chord / scale* (spectrogram): major, minor, sus2, sus4, dominant 7th,
     major 7th, minor 7th, power chord, octaves, or your own list of
     semitones above the clicked pitch.
   - *Comb*: parallel copies (count and spacing in cells, along y or x).
     Raster: a regular echo pattern; spectrogram: evenly spaced pitch rows.
   - *Image stamp*: an image as the brush, its brightness setting the
     level, scaled to the brush size.
6. **Echo list:** a table of the 500 strongest events in the paint layer
   (raster/sonified: time in ms and beats, level in dB; spectrogram: time,
   pitch, level). Type a new time, pitch or level and press Enter to move
   or change that cell; **x** deletes it.
7. **Files:** load real k-space (`.cfl`/`.hdr`, BART format; drag and drop
   works) into the background, save the canvas as `.cfl`, export the
   impulse response as `.wav` for use in any convolution plug-in.
8. **Images** (*Open picture...* or drag and drop; PNG, JPEG, WebP, GIF, BMP, TGA, PSD, PNM, and TIFF, HEIC and AVIF
   through Windows or macOS; animations give their first frame): greyscale → fit into
   256 × 256, letterboxed or cropped → centred 2-D FFT
   $S = \mathcal{F}\{\rho\}$ with $k = 0$ at (128, 128) → the background
   layer. *As spectrogram* skips the FFT and uses the brightness as the
   spectrogram (pictures become audible as sound); *As stamp* makes it the
   stamp brush; *To .cfl* saves its k-space. A photo has no phase, so its
   k-space is conjugate-symmetric. For batch conversion:
   `python tools/image_to_cfl.py [--crop] [--spectrogram] a.png b.jpg ...`.

### The sound panel and the pedalboard

Everything is on one screen: the canvas (or the file, or the live sound) on
the left, and on the right **The sound**: its name, four knobs (Mix, Length,
Pre-delay, Tone), a built-in guitar chord and drum hit to try it with, A / B
to compare two versions, and the path from input to output. Below it are the
MIDI keyboard and the settings of the canvas. *Guides* writes on the canvas
where the sound starts and ends. *Length* is the time
to fall by 60 dB (it sets *Decay*, which is the 1/e time: Length = 6.9 x
Decay); *Tone* tilts the response up to 9 dB either way around 900 Hz. New
instances start with dry 100 % and effect 70 % (Mix 35 %); on a send track
turn Mix to 100 %.

**Effects** is a pedalboard: pedals in a row (drag to reorder, + to add,
the lamp switches them off), a feedback cable from *Loop out* to *Loop in*,
and cables from LFOs, envelopes and macros to any knob. The audio path is
always one line; up to 8 pedals and 8 modulation cables. Click the plug at a
driven knob to set how far its cable moves it, *From* and *To*, in Hz, ms or dB;
each LFO has an *Offset* to swing only up or only down. The stages have
musical names now:

| Pedal | Name in docs/EFFECTS.md |
|---|---|
| Reverb | Response |
| Distortion | Shaper |
| Chorus | Motion |
| Spectrum | Spectral |
| Amp model | Harmonic |
| Grit | Kernel |
| Echo | new: a delay with repeats, by time or note length |
| Talkbox | the same: mouth-shaped resonances, or the sidechain's voice |

Since 0.15, above the board:

* **Scenes 1-4** remember all knobs, lamps and cables. Click an empty one to
  store, a stored one to glide there (the time is beside it), right-click to
  store again. *blend* goes through them by hand, from your DAW (*Scene*) or
  from MIDI.
* **Stereo** gives left and right their own reverb and pedals, *width* spreads
  them; about twice the CPU. **Limiter** holds the output at 0 dB. Both are on
  in new instances and off in projects from before 0.15.
* **Steps** (beside the LFOs) is a pattern in time with the song. LFOs can
  *Restart on notes*, and every cable has a *Smooth* time.

To let a voice speak through a guitar: board *Talk through a mic*, with the mic
on the sidechain.

*Basics only* hides the less common pedals and the detailed pages (modulation list,
Morph sounds = frames, Copy a pedal = capture, Grit shape = kernel,
Glitches = MRI artefacts).

### Presets and the library

The preset bar at the top left of the window loads library presets
directly (arrows step through them). The **Presets** button next to it
opens one window with the library and your own presets in a searchable
list. Every load is one undo step that also brings back the settings, the
rack and the MIDI mapping.

- **Library**: ready-made canvases that behave like familiar effects.
  Double-click one, or select it and press *Load* (live and MIDI settings
  are kept).

  | Group | Presets | How it is made |
  |---|---|---|
  | Reverb | Small room, Concert hall | Complex noise in every cell (raster) with an exponential *Decay* |
  | Reverb | Dark plate | 256 sine partials (spectrogram); highs die faster than lows |
  | Reverb | MRI phantom | The Shepp-Logan phantom, the starting canvas |
  | Echo | Slapback (100 ms), Tempo delay (1/8, 6 repeats), Rhythmic gate (1/16) | Pencil cells on a 16-per-row grid; cell 0 is the direct sound |
  | Filter | Low-pass, High-pass, Telephone, Wah heel / middle / toe, Amp cabinet | A short (0.12 s) spectrogram: brightness per row = gain at that frequency |
  | Special | Comb / flanger (3 ms), Resonator (A minor) | Two taps 3 ms apart; only the rows of A, C and E ring |

  Convolution is linear and time-invariant, so it cannot **distort** or
  **move**. *Amp cabinet (overdrive tone)* is the tone of a guitar speaker
  cabinet: put a drive pedal or plug-in before it for real overdrive. The
  wah presets are the pedal at three fixed positions; for a moving wah,
  switch between them (a MIDI pad or knob can do it), or use live mode.

  The filter presets are partials of the spectrogram mapping: where the log
  spaced rows sit closer than a 20 ms envelope can resolve they are thinned,
  each kept partial is weighted by the square root of the gap it covers
  (flat response for gain 1), and the envelope has a short smooth attack
  so the stop bands stay clean (30 dB or more, see Test results).

- **My presets**: *Save* writes everything (settings, both layers, the
  rack with its frames, an audio clip) with a name, category and notes to
  `<name>.kcpreset` in `%APPDATA%\K-space Convolver\Presets` on Windows
  (`~/.config/kspace-convolver/presets` elsewhere). Checkboxes choose what
  a load takes: canvas, settings, rack, MIDI mapping. Deleted presets move
  to the subfolder `Deleted`; *Undo delete* brings the last one back. The
  plugin and the app share the folder.

- **Share as text**: *Copy current sound* puts one line starting `KSC2:`
  on the clipboard, to paste into a chat, an issue or an e-mail. The
  receiver copies the message, presses *Paste*, sees what is in it, and
  presses *Load text* or *Add to my presets*. Words, quotes, line breaks or
  code marks around the line do no harm; a cut or changed text is refused
  and says so. Left out, with a warning: an audio clip, rack frames, and a
  background from an image or `.cfl` file (unless *Include image
  background* is on); the receiver keeps their own. Typical sizes: 1.4 to
  1.6 thousand characters for a library preset, about 4 thousand with a
  brush stroke. A longer text can be sent as a `.txt` file: dropping it, or
  a `.kcpreset` file, on the window works too. Texts from before
  (`KSC1:`) still load.

### MIDI control (any instrument)

Any MIDI keyboard, pad controller or knob box can drive the convolver.
The **MIDI keyboard** section on the right shows which keyboard is connected,
lights the keys that arrive, and has keys to click without a keyboard. The
list next to the on / off button chooses what the keys do:

- *Play notes through the effect* (the default): each key plays a built-in
  plucked string through the canvas and the pedals; sustain holds it.
- *Paint notes on the canvas*: one mark per key. On a full background such as
  Concert hall a mark is about 40 dB below the rest: switch on *Paint only* to hear it.
- *Tune the canvas to the key* and *Freeze the live sound* change how other
  sound is treated and make none themselves.

In the app the keyboard is on from the start; in the plug-in it is off until
you switch it on. *Knobs and mapping...* opens a window with three parts:

- **Presets and sharing.** Load a mapping preset, rename it, and *Copy as
  text* / *Paste* a mapping as one `KSM1:` line (a few hundred characters)
  to send to someone. The mapping is also saved in the plug-in state, in
  `.kcpreset` files and in `KSC2:` preset texts.
- **Bindings**, one row each: *On*, *Source* (a key range, one note or pad,
  a CC, pitch bend, aftertouch, velocity, program change, transport Start /
  Stop / Record), the number or key range (C3 = 60), the MIDI channel (any
  or 1-16), the *Action* (grouped: keys, holds, live, edit, steps, presets,
  mix, canvas, brush), its *Range* (value at the bottom and the top of the
  control; exponential for times and spacing) or the root key, and
  *Invert*. A row lights up and its bar shows the value when its control
  moves. *Learn* (or *+ Learn a new control*) takes the next control you
  move as the row's source; a key becomes a note button unless the action
  is a keys action. Rows can be moved up and deleted.
- **MIDI monitor**: every message that arrives, with or without MIDI
  control on, and what it did (`unmapped` in orange when no row took it).
  If your instrument shows nothing here the MIDI is not reaching the
  plug-in or app; if it shows `unmapped`, learn that control.

Mapping presets:

| Preset | What it does |
|---|---|
| Keyboard: paint the canvas (default) | Keys paint notes or steps (velocity = level), pitch bend flicks the step cursor, CC 1 = background level, CC 7 = wet, sustain = tie, Start / Stop = cursor to start / undo |
| Keyboard: play another instrument (live) | Keys grab and freeze the sidechain at a pitch (C3 = as heard), velocity = wet, bend +-2 semitones, CC 1 = window, CC 7 = dry, sustain = freeze, Start / Stop = live on / off |
| KeyStep 37: image / canvas | The v0.5 KeyStep canvas setup (table below) |
| KeyStep 37: another instrument (live) | The v0.5 KeyStep live setup (table below) |
| Pad controller (notes 36-43) | Undo, redo, grab, live on/off, cursor to start, erase mode, previous / next library preset |
| Keyboard: play the canvas as a synth | Keys set the pitch the canvas rings at (below), CC 1 = change smoothing 15-300 ms, CC 7 = wet, CC 74 = decay |
| Empty | Start from nothing and learn |

**Playing the canvas as a synth.** With the Echoes or Texture mapping
each canvas row is one cycle of a repeating pattern, so the response rings
at a pitch set by *Step gap* and the steps per row; any sound with enough
level played through it comes out at that pitch, with the image's tone.
The keys action *play the canvas at the key's pitch* sets the step gap so
a row lasts exactly one cycle of the key's note (A4 = 440 Hz, plus the
row's transpose). Fewer steps per row reach higher: above the highest key
(shown under the mapping, 3000 Hz at 16 steps and 48 kHz) notes play an
octave lower. Raise *Smoothing* (canvas screen, also a MIDI value action)
so note changes glide instead of click: every change of the response
blends in over that time, 15 ms by default, up to 500 ms; a change that
comes during a blend waits for it to finish.

The Arturia KeyStep 37 presets:

| Control | Another instrument (live) | Image / canvas |
|---|---|---|
| Keys | Hold: grab the sidechain now and freeze it; the key's pitch plays the snapshot faster or slower (C3 = as heard) | Spectrogram: paint the note at the step cursor (held keys stack into chords, the next key moves on a step). Raster: key = step (C2 = step 0), toggles an echo |
| Velocity | Wet | Note / echo level |
| Aftertouch | Edge fade 0-50 ms | Dry |
| Pitch strip | Bend the snapshot +-2 semitones | Flick up / down: step cursor +-1 |
| Mod strip (CC 1) | Window 10 ms-2 s | Background level |
| Knob 1 (CC 74) | Update 10 ms-2 s | Decay 0-10 s |
| Knob 2 (CC 71) | Crossfade 3 ms-1 s | Pre-delay 0-500 ms |
| Knob 3 (CC 76) | Silence gate -100..-10 dB | Spectrogram duration, or cell spacing / note value |
| Knob 4 (CC 77) | Dry | Wet |
| Sustain pedal (CC 64) | Freeze while down | Tie: hold the step cursor |
| Play | Live mode on | Step cursor to the start |
| Stop | Live mode off (canvas back) | Undo |
| Rec | Grab and latch the freeze | Erase mode on / off |

The knob CCs are the KeyStep's usual defaults, but they can be changed in
Arturia's MIDI Control Center: if a knob shows up in the monitor with
another CC, press *Learn* on its row and turn it. Arpeggiator and sequencer
notes arrive as ordinary notes. With a keys-paint row, *Step grid* (raster)
sets the canvas up as 16 steps per row at 1/16 notes and *Snap notes to
semitones* (spectrogram) lines the notes up. Projects saved by 0.5 with
KeyStep 37 mode open with the matching KeyStep preset, learned knobs kept.

- Plugin: it has a MIDI input. In Ableton, make a MIDI track with the
  instrument as input, *Monitor* on *In* (or arm it), and set *MIDI To* to
  the plug-in's track and *K-space Convolver*. VST3 delivers CCs,
  aftertouch and pitch bend through 130 hidden parameters (*MIDI CC n*)
  mapped with `IMidiMapping`; notes arrive as events. Start / Stop /
  Record follow the host's transport (transport buttons usually drive the
  host). MIDI is applied while the window is closed too.
- App (Windows): the first key starts the audio if it is off. A KeyStep, else the first device, is opened automatically,
  also when it is plugged in later; the list in the MIDI keyboard section
  changes it. Windows gives a MIDI input to one program at a time, so close
  other programs that use it. `midi_check.exe` lists the inputs and prints what
  arrives. Start / Stop are MIDI Start /
  Stop; Record (MMC) is not read by the app.

### Live impulse response (sidechain)

Convolve the input with a second sound while both play: open *Live impulse
response (sidechain)* and tick *Use the sidechain as the impulse response*.
At most every *Update* ms the last *Window* ms of the second sound (up to
2 s) are copied, given raised-cosine edges (*Edge fade*), scaled to unit
energy and loaded through the same convolver as canvas edits, which
crossfades from the previous snapshot over *Crossfade* ms. The default
fade is equal-power ($\cos/\sin$), so the level holds steady between
unrelated snapshots; a linear fade dips by 3 dB half-way. A new snapshot
waits for the running fade, so updates come at most every
Crossfade + one block. When the window's RMS is below the *Silence gate*,
the last response is held, or the output is muted. The canvas response
comes back when live mode is turned off.

Sources: in the plugin, the **Sidechain** auxiliary input bus (mono or
stereo, averaged) or the **right input channel** (the left one is then the
main sound); in the app, another channel of the input device or the audio
file (the main sound then comes from the device).

No latency is added (see *Latency* below). What lags is the response: it
reflects the second sound up to Update + Crossfade late (defaults 30 and
15 ms since 0.8), and the part of a snapshot beyond 1024 samples (21 ms)
starts its crossfade up to about 1500 samples (32 ms) later, so a new
snapshot can follow about every 40 ms. A MIDI **grab** takes the window
ending at the moment the message arrived (the plugin: the event's sample;
the app: its arrival), not when the worker gets to it.
**Instant mode (plugin, since 0.11).** Tick *Instant (follows within
~1 ms)* in the live panel. The audio thread itself then takes a snapshot
every *Snapshots* blocks (2, 4, 8 or 16 blocks of 32 samples: 1.3 to
11 ms at 48 kHz) and loads it into a convolver whose partitions are all
32 samples, so the whole new response is in one block later, with a
linear crossfade across the interval (no worker, no queue). A change in
the sidechain reaches the output in about 1 ms (plugin host test: 0.2 ms
from a click on the sidechain; normal live mode 25-36 ms). Window, edge
fade, silence gate, normalisation, grab and freeze work as before; Update
and Crossfade are not used, and pitch (snapshot playback rate) is not
applied in instant mode. It costs more CPU, growing with the window
(plugin, guitar DI with a drum sidechain, 64-sample host buffers, Ryzen 5
7600X; time in `process()` over the buffer's duration): 50 ms window about
3 % on average (worst 0.1 % of buffers 15 %), 0.5 s 5 % (18 %), 2 s 11 %
(31 %). Consecutive snapshots are the same window moved on by whole
partitions, so each load transforms only the new and edge-faded
partitions and reuses the rest of the previous snapshot's spectra. The snapshot is the window
in time order, so the newest sidechain sound is at the end of the
response: with a sustained main sound the whole change is heard at once,
with short main notes the new part arrives as their tail.
Normal mode keeps the cheap staged convolver and the crossfade settings.

Real scanner data: `python tools/fetch_knee.py` downloads a fully sampled
knee scan (mridata.org, via mikgroup/espirit-python) into `data/`. *Random sound* on
the Edit sound page makes a random phantom ("Random sound #N", a head
outline with 5-12 random features), which
needs no download. The seed is saved with presets and projects, so a
random scan you like comes back exactly.

### Audio file mode

*Audio file* (top bar) uses a recording instead of the canvas: choose a
`.wav`, `.mp3` or `.flac` (or drag one onto the window) and your input is
convolved with it. The file is mixed to mono and resampled to the session
rate; the first 30 s are kept. *Start* (or a click on the waveform) and
*Length* pick the part that is used (up to the convolver's 2^19 samples,
about 10.9 s at 48 kHz), *Decay* fades it out, *Pre-delay* adds a gap and
*Reverse* plays it backwards. The result is scaled to unit energy like the
canvas responses. A short sound (a clap, a snare, a speaker-cabinet
impulse response) works like a room or a cabinet; a longer clip smears the
input into its rhythm and tone. The audio is stored in the project and in
saved presets (16-bit; shareable text presets leave it out).

### Shape mode (0.16)

Geometry as the response: 15 shapes (cube, torus, sphere, Möbius strip and Klein bottle
in 2 to 8 dimensions, 24-cell and 600-cell, hyperbolic space, a fractal drum, a
quasicrystal, knots, the Lorenz attractor, the zeta zeros and the primes), your own
`.stl` files, and films (`.gif`; `.mp4` and `.mov` on Windows and macOS). *Ring / Room*
goes from "the shape is struck" to "you are inside it". Grab the drawing to turn it, let
*Speed* turn it, and make it step or jump with *Motion*, in time with the song with
*Sync*. *Harmony* listens to your chords: the
strike stays the shape's own, and its notes bend into yours (or into a scale you choose); *Bloom*
brings them in one after the other. *Strike* makes every note you play hit the
shape like a mallet, drums too, and holds the ring at the loudness of your playing. Right-click a knob to plug in an LFO, envelope, macro or the step sequencer; *Keys*
tunes it from a MIDI keyboard. All 18 knobs can be automated by the host. *Starting
points* has ready-made settings. The mathematics, and what is exact in it:
[docs/SHAPES.md](docs/SHAPES.md).

### Effects rack (0.13)

*Rack* (top bar) opens a chain of up to 8 stages around the convolution:
**Response** (the canvas / file / live response, placed anywhere in the
chain), **Shaper** (drawn transfer curve, anti-aliased), **Motion**
(chorus / flanger / vibrato), **Filter** (resonant SVF), **Spectral**
(paint a time-frequency gain map; freeze, smear, scramble, pitch shift,
cross-synthesis with the sidechain), **Morph** (8 response frames with a
moving crossfade), **Harmonic** (Chebyshev Hammerstein model, which can be
measured from a real device with a swept sine) and **Kernel** (a picture
used as a 2nd-order Volterra kernel). There are 2 LFOs, 2 envelope
followers, 4 MIDI-mappable macros and 8 routing slots, plus a feedback loop
that can go above unity (bounded by saturation). The Paint screen's canvas
also gains MRI artefacts (motion, N/2 ghost, undersampling, partial
Fourier, Gibbs, off-resonance, spike). Live source "Own output" convolves
the input with the plugin's own recent output.
Only Spectral stages add latency (one FFT frame each), and the plugin
reports it to the host. With the default chain the rack costs nothing.
**[docs/EFFECTS.md](docs/EFFECTS.md) explains the maths of every stage,
the artefacts and the swept-sine capture.**

## VST3 plugin (Windows)

1. Copy the whole `K-space Convolver.vst3` folder (from the zip) into
   `C:\Program Files\Common Files\VST3\`.
2. In Reaper: Options → Preferences → Plug-ins → VST → **Re-scan**, then add
   *K-space Convolver* to a track's FX chain.
3. The window has three screens, picked at the top: **Painted canvas**
   (paint the picture that becomes the echo or reverb, with the main
   settings as knobs beside it), **Audio file** (any recording becomes the
   room, see below) and **Live sidechain** (another track becomes the
   room: Instant, Freeze and Grab buttons, plus a few knobs).
   **Advanced** opens a side panel with every technical setting. Knobs
   drag up and down (Shift for fine steps), take the mouse wheel and reset
   on double-click. The window resizes freely down to 900 x 600. The
   bottom strip holds the in/out meters and **Dry**, **Effect** (wet),
   **Output** and **Bypass**, which are host parameters, so they
   automate; the canvas (both layers) and mapping settings are saved with
   the project (state version 6; projects saved since v0.2 still load).
4. Ctrl+Z / Ctrl+Y work even when the host keeps the keyboard (the plugin
   handles VST3 `onKeyDown`); the Undo/Redo buttons always do.

Automation: besides those four, the host sees 108 parameters of the
pedalboard: *Macro 1-4*, *Scene*, *Stereo width*, *Feedback ...*, and for each
of the eight places on the board *on*, *mix* and *knob 1-10*. They belong to
the place, not the pedal: after moving a pedal, its automation stays where it
was. The value the host shows names the knob.

Notes: stereo or mono in and out (with *Stereo* off, and in instant live mode,
the effects run on the mono sum; dry keeps its stereo image). A second input bus, *Sidechain*, feeds live mode
(in Reaper: send the second track to channels 3/4 of this track and connect
the plug-in's input pins 3/4). The plug-in has no latency (reported as 0):
playing through it live adds only the host's own buffers. Since 0.11 the
plug-in's first partition is 32 samples (was 64), so a canvas edit or a
live snapshot starts sounding up to one 32-sample block sooner. CPU: about
0.5 % of one core for a 0.5 s response, 1.4-1.8 % for 2-11 s (64-sample
host buffers, this machine), and almost nothing while the input is silent and the tail
has died away (output then flagged silent to the host). Tempo-synced cell spacing follows the host tempo
(*Follow host tempo*), also while the plugin window is closed. File paths
typed in the plugin are relative to the host's working folder, so use full
paths or drag files onto the window.

About antivirus warnings: the release binaries are cross-compiled with
zig/clang and are not code-signed. Since v0.3 both carry a version resource
(product name, version, author) and a manifest, which reduces, but does not
remove, heuristic "Wacatac"-style false positives. Building from source
with MSVC (below) avoids most of them.

## Building

Native (Linux/macOS, needs X11 or Cocoa dev headers for the app):

    cmake -B build -G Ninja && cmake --build build
    ctest --test-dir build -j4 --output-on-failure     # everything, about a minute

Without X11 headers, add `-DKC_BUILD_APP=OFF -DCMAKE_CXX_FLAGS=-I$PWD/tests/stubs`.
Every pull request runs these tests on Linux (also with the address, undefined
and thread sanitizers) and on Windows (`.github/workflows/tests.yml`). Before a
release, also play the built plugin in REAPER, which needs a copy of it:

    REAPER_DIR=/path/to/reaper sh tests/reaper/run.sh

Core and model only (no GUI libraries needed):

    cmake -B build-native -G Ninja -DKC_BUILD_DESKTOP=OFF && ninja -C build-native

Windows `.exe` and `.vst3` from Linux/macOS with zig as the cross-compiler:

    pip install ziglang
    cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake
    cmake --build build-win
    sh tests/run_win_load_test.sh          # optional: builds a .vst3 load test (runs it under Wine if present)
    sh packaging/make_zip.sh build-win     # dist/KspaceConvolver-<version>.zip and release/KspaceConvolver/

On Windows with Visual Studio, plain
`cmake -B build && cmake --build build --config Release` works (MinGW too).

Layout: `desktop/shared/canvas_model.*` holds the canvas, brushes, undo,
echo list and state without any GUI (tested by `tests/test_model.cpp`);
`desktop/shared/painter.*` draws it with Dear ImGui for both the app and the
plugin; `desktop/shared/image_io.*` loads pictures (stb_image, libwebp, and the system's
decoders; tested by `tests/test_pictures.cpp`); `desktop/shared/shape*.cpp` is the
shape source (`tests/test_shape.cpp`, `tests/plugin_shape_test.cpp`); `desktop/shared/widgets.h` and
`style.h` hold the look: every colour is named there.

## Core design (why it is shaped this way)

The core follows bare-metal rules so the same files build for the Pi:

- **No allocation after `init()`.** Everything comes from an `Arena` over
  caller-owned memory.
- **No exceptions, RTTI, threads or file I/O** in `core/`.
- **Zero latency, non-uniform partitions** (`ZlConvolver`, used by the
  app and the plugin). The impulse response is cut into stages
  (block $B = 64$ in the app and plugin, growth $G = 8$):

  | Stage | Taps | Computed |
  |---|---|---|
  | head | $[0, B)$ | direct-form FIR, sample by sample |
  | sync | $[B, 2BG)$ | partitions of $B$, every block |
  | async 1 | $[2BG, 2BG^2)$ | partitions of $L = BG$ |
  | async 2 | $[2BG^2, \text{end})$ | partitions of $L = BG^2$ (largest 8192) |

  The largest stage is a trade-off. Stopping at async 1 ($L = 512$ to the
  end) brings a whole new response in within about 40 ms (instead of
  ~250 ms) but costs more CPU on long responses. The plugin (`ZlDual`,
  since 0.9) keeps one convolver of each kind: responses up to 2.5 s (all
  live snapshots) use the fast one, longer ones the cheap one. Both run
  on the same input, so a response moving between them crossfades with
  its full history; the idle one holds an empty response and costs only
  its forward FFTs. The app still uses the 512 layout alone.
- **Silence costs almost nothing.** A silent input window has a zero
  spectrum: no forward FFT, and partitions that would multiply it are
  skipped; once the whole response has passed, no FFTs or multiply-adds
  run at all (about 0.5 µs per 64 samples). This is exact, so nothing
  resets and there is no glitch when sound returns. The plugin reports
  silent output channels to the host and ignores input channels the host
  marks silent.

  An FFT stage is one partition late by construction, and each stage
  starts at a tap where that lateness is hidden: the sync stage (one block
  late) at tap $B$, an async stage of block $L$ at tap $2L$. So the output
  has no latency, and an async stage has $L$ samples of slack: its work
  for each block of $L$ input samples is cut into $R = L/B$ units (forward
  FFT, $R-2$ slices of frequency bins, inverse FFT) and spread over the
  next $R$ audio blocks, one unit per block, so the load stays even.
  Per sample this costs about $B + 2G + \text{length}/L_\text{last}$
  complex multiply-adds instead of $\text{length}/B$: 18 times less CPU
  at 524 288 taps (see Test results).
- **Multi-core, without threads in the core.** Async units are claimed
  with atomics (`help()`): any other core or thread can run them ahead of
  time, and the audio path runs whatever is still due. Bin slices of one
  unit's job never overlap, so several cores share one accumulator. On the
  Pi this is the plan for cores 1-3; the desktop builds do not use helpers,
  because a helper thread pre-empted by the OS mid-unit would stall the
  audio thread (and the whole job takes under 1 % of a core anyway).
  `tests/test_core.cpp` runs a helper thread (and writer + audio + helper
  under ThreadSanitizer) and checks the output is unchanged.
- **Impulse-response swaps are click-free.** Both convolvers keep one
  frequency-domain delay line per stage and two impulse-response banks;
  the writer fills the inactive bank, the audio path crossfades, using
  only `std::atomic` (lock-free on x86-64 and AArch64). In `ZlConvolver`
  each stage crossfades as soon as its output for the new bank exists: the
  head and sync stage at the next block, an async stage within $2R$ blocks
  (its jobs started after the load compute both banks). The start of a new
  response is heard at once; its late tail follows within $2L$ samples.
- **Vectorisation.** The spectral multiply-adds (`core/spectral_mac.cpp`)
  have a portable version, written alias-free (`__restrict`) so compilers
  vectorise it for SSE (x86-64 baseline) and NEON (AArch64), and on x86-64
  an AVX2 + FMA version chosen at run time when the CPU and OS support it
  (one binary for every x86-64 CPU; no special compiler flags). For short
  spectra (live instant mode, 33 bins) it keeps the accumulators in
  registers across all partitions, and during a crossfade both banks share
  one pass over the input spectra. The head FIR is a sum of shifted copies
  the compiler vectorises.
- **FFT:** `RealFft` runs on pffft (`third_party/pffft`, SSE on x86-64,
  NEON on AArch64, so the Pi gets it too), 4-6 times faster than the
  portable radix-2 code, which stays for sizes below 32 and as the test
  reference. pffft is patched to set up in arena memory, and built with
  `PFFFT_NO_MALLOC` it needs only `cosf` / `sinf` from libm.
- `IrSwitcher` (uniform partitions, one block of latency) is kept as the
  simple reference; `PartitionedConvolver` splits by partition ranges
  (`accumulate`) or bin ranges (`accumulate_bins`).

Uniformly partitioned overlap-save, block size $B$, FFT size $2B$,
$P = \lceil L/B \rceil$ partitions, per block:

$$Y_t = \sum_{p=0}^{P-1} X_{t-p}\, H_p, \qquad y_t = \text{last } B \text{ samples of } \mathrm{IFFT}_{2B}(Y_t).$$

Each `ZlConvolver` FFT stage is this with its own $B$ (= $L$), applied to
its slice of taps and delayed by the slice's start.

## Latency

The convolution adds **no latency** in the app and the plugin (since 0.7;
before, 127 samples). What remains is the audio interface or host buffer:
in the app *Device period* (64 samples = 1.3 ms at 48 kHz, each way), in
a DAW its buffer size. The plugin reports 0 to the host.

Since 0.8:

- **Measure it.** In the app's Audio panel, *Measure latency (loopback)*
  sends 8 clicks to the output and listens on the input (connect an
  output to the input with a cable, or hold a mic to the speaker; turn the
  speakers down). It shows the median round trip: converters, driver,
  buffers and this app. The status line shows the period the driver
  actually gave (out and in), which can be larger than the one asked for.
- **Windows shared mode** asks for WASAPI's low-latency path (pro-audio
  stream category, no Windows resampling, so IAudioClient3 can give
  periods below 10 ms; the app runs at the device's own rate). Exclusive
  mode is still the lowest.
- **Denormals** are flushed to zero in the audio callbacks, so a decaying
  tail costs no more CPU than a loud one (no late blocks).
- **Edits are heard sooner.** Every canvas change is sent to the worker at
  once (was at most every 120 ms; the worker drops stale jobs), the
  crossfade is 15 ms (was 50), spectrogram responses build about 16-19
  times faster (spectrogram phantom 51 → 3 ms, *Dark plate* 443 → 23 ms) and the
  whole new response is in within about 40 ms (was up to 250 ms).
- **Live mode** defaults to Update 30 ms and Crossfade 15 ms (were 100 and
  30), a grab is picked up within 1 ms and is sample-accurate (see *Live
  impulse response*).

## Test results (v0.11)

    RealFft vs naive DFT                 rel err ≤ 1.7e-07
    RealFft pffft vs radix-2, 32-32768   rel err 2.9e-07, round trip 4.8e-07
                                         (aligned and unaligned buffers)
    FFT time per transform, 128 / 1024 / 8192 points
                                         0.44 / 4.6 / 46 µs -> 0.10 / 0.80 / 11 µs
    Plugin (ZlDual) per 64 samples,      24 000 taps    8.0 -> 4.9 µs
      radix-2 -> pffft, back to back     96 000 taps   15.0 -> 14.8 µs (multiply-adds)
                                         262 144 taps  13.6 -> 10.5 µs
                                         524 288 taps  18.4 -> 16.8 µs
      99.9th percentile block            82-114 -> 37-95 µs
    PartitionedConvolver vs direct       rel err ≤ 3.4e-07  (5 cases)
    Partition split across 3 accumulators  max diff 1.5e-05
    IrSwitcher before / during / after   rel err ≤ 2.3e-07
    Raster echo position                 exact
    Cell spacing: one cell at n·Δ        exact (7 layouts/spacings/orders)
    Cell spacing 1 vs plain raster       bit-identical (linear, centric)
    Note lengths (1/16 @ 120, 1/8T)      6000, 8000 samples
    Sonified grain at n·Δ                exact
    Shepp-Logan reconstruction           interior 0.197 (expected 0.2)
    Additive pitch                       616.7 Hz vs 616.4 Hz expected
    Sonified = raster (γ=1, ×1, 0 Hz)    exact
    Sonified stretch ×4 vs analytic      max err 4.5e-06
    Sonified carrier vs analytic         max err 2.8e-08
    Per-stroke strength (500 frames held, re-crossed)  applied once, exact
    Paint layer b = 0 / b = 1            only painted echoes / = background
    State v1 load, v2 round trip         loads (same IR) / byte-identical
    Harmonic brush rows vs k·f0          within 0.48 rows (32 harmonics)
    Chord brush rows vs 2^(s/12)         within 0.5 rows (all 10 presets;
                                         exact when snapping to semitones)
    Fading line echo ratios vs g         max err 2.8e-07
    Image → k-space → reconstruct        0 of 65 536 pixels off at 8 bits
    image_to_cfl.py vs app loader        max rel diff 6e-08
    Plugin process() vs direct conv      rel err 2.5e-07, latency 0 (none to compensate)
    Plugin getState/setState round trip  identical
    Plugin follows host tempo            echo at 16 × 7200 samples (100 BPM)
    Equal-power vs linear crossfade      rel err 3.1e-07 vs reference
    LiveIr snapshots (update 3000)       7 loads in 20 000 samples, exact copy
    LiveIr convolution vs direct         rel err 1.8e-07; gate hold/mute ok
    State v3 round trip, v2 load         byte-identical / live defaults
    Plugin sidechain bus → live IR       8 snapshots in 0.53 s, tail 2400
    Plugin output vs held snapshot       rel err 2.7e-07; mute → 0; off → canvas
    LiveIr playback rate 2, 0.5, 4       max err 2.2e-07 (ramp), force() exact
    KeyStep preset, image / spectrogram  notes at the step cursor, chords stack,
                                         velocity 64 = -5.95 dB, Stop = undo
    KeyStep preset, image / raster       key = step, toggle, erase; echo at 18 000
    KeyStep preset, live                 grab+freeze, rate 2 for C4, bend, pedal,
                                         knobs, play / rec latch / stop
    MIDI monitor, MIDI control off       every message listed, nothing applied
    Pad preset (notes 36-43, ch 10)      undo, redo, erase, next preset; pads
                                         not painted while keys paint
    Learn                                CC, note (as a button), Stop, bend
    Channel filter, invert, exp. range   ok; middle = geometric mean
    Mapping text (KSM1:)                 exact; 185 characters for 4 rows
    Plugin MIDI (event + mapped CCs)     note painted, knobs set decay and wet
    State v6 round trip, v1-v5 load      byte-identical; v4 KeyStep -> preset;
                                         v5 -> instant off
    Library: 16 presets                  each one undo step
    Low-pass / high-pass                 +29.5 / +32.0 dB pass vs stop band
    Telephone                            +30.5 dB vs 70-140 Hz, +33.1 vs 7-11 kHz
    Amp cabinet                          +28.0 dB vs 8-11 kHz, +20.2 vs 35-50 Hz
    Wah peaks                            437 / 1044 / 2261 Hz (450 / 1000 / 2200)
    Slapback, tempo delay, comb          4800 / 12 000 (-4 dB per repeat) / 144 samples
    Resonator A minor                    A4 +61 dB over A#4
    Preset files, settings-only, delete  ok
    Preset text round trip               exact; 24 kB (phantom + strokes),
                                         14 kB (library), damaged text refused
    ZlConvolver vs direct, B 64 / 128    rel err 2.5e-07 / 2.8e-07; impulse out
                                         at sample 0 (host chunks 1-300 samples)
    ZlConvolver staged crossfade         rel err 2.9e-07 vs exact per-stage
                                         reference; tail stages start 13 / 109
                                         blocks later (B = 64)
    Same with a helper thread            identical; helper ran 990 of 1197 units
    Writer + audio + helper threads      50 switches, ThreadSanitizer clean
    Equal-power fade, LiveIr -> ZlConv.  rel err 2.8e-07 / 4.2e-07
    Average cost per 128 samples,        uniform B=128 (127 latency) / zero-latency
    this machine (one core, % of 2.67 ms)  65 536 taps   35 µs (1.3 %) / 14 µs (0.5 %)
                                         262 144 taps  213 µs (8.0 %) / 18 µs (0.7 %)
                                         524 288 taps  441 µs (16.5 %) / 24 µs (0.9 %)
    Worst block, zero-latency            ~185 µs at B=128, ~110 µs at B=64 (the
                                         FFT units of the largest stage)
    Denormal flush (x86 MXCSR / ARM FPCR) 1e-39 * 1 -> 0 inside, restored after
    Spectrogram synthesis, 0.8 vs 0.7    max diff 3e-06 of peak (6 random grids)
    LiveIr force_at()                    waits for the position, window ends
                                         there exactly; too old -> newest
    Loopback measurement (simulated      37 / 517 / 2000 samples measured
    delay line, noise, -10 dB)           exactly, 8 of 8 clicks
    Largest stage 512 (app, plugin)      per 64 samples / response fully in:
      vs 4096 (0.7), B = 64                96 000 taps   0.8 % / 0.6 %, 37 ms / 213 ms
                                         262 144 taps  4.0 % / 0.9 %
                                         524 288 taps  7.1 % / 1.4 %
                                         (switch max 41 ms vs 252 ms)
    Response build time (this machine)   spectrogram phantom 51.4 -> 3.2 ms,
                                         Dark plate 443 -> 23 ms, raster 0.5-0.9 ms
    Silent input (exact, no reset)       gaps of 0-80 000 samples: rel err 2.3e-07;
                                         output exactly 0 after the tail; a load
                                         during silence then sound: 2.4e-07
    Cost per 64 samples, 524 288 taps    sound 23 / 135 µs (stage 4096 / 512),
                                         tail ring-out 10 / 56, silent 0.5 / 0.5
    ZlDual (plugin) switching layouts    12k / 50k / 8k / 59k taps, split 20k:
                                         rel err 2.8e-07 after each; in place exact
    Plugin, ZlDual, B = 64               24 000 taps  0.6 % (change in 37 ms)
                                         96 000 taps  1.4 % (37 ms)
                                         262 144 taps 1.3 % (208 ms)
                                         524 288 taps 1.4 % (208 ms; was 7.1 %)
    Plugin silence flags                 flagged-silent input ignored; output
                                         after the tail 0 and flagged; sound -> 0
    Instant live (core), B 16 / 32 / 64  frozen snapshot vs direct rel err 2-4e-7;
      sidechain click -> output         35 / 46 / 131 samples (0.7 / 1.0 / 2.7 ms)
    Plugin sidechain click -> output     normal 1196-1710 samples (25-36 ms),
      (64-sample host buffers)           instant 11 samples (0.2 ms)
    Instant live cost, B = 32,           window 50 ms   0.6-1.1 %
      per 64 samples (Snapshots 8 / 2)   window 0.5 s   5.6-9.4 %
                                         window 2 s     22-45 % (noisy machine)
    Plugin, ZlDual, B = 32 vs 64         24 000 taps  0.5 % vs 0.3 %
                                         120 000 taps 1.8 % vs 1.3 %
                                         524 288 taps 1.4 % vs 1.1 %

The Windows app and plug-in were also run under Wine with a virtual sound card
and a stand-in MIDI driver (`tests/midi_sim/winmm.c`), and the plug-in in
DawDreamer, a JUCE host: keys, chords, sustain, unplugging, an input held by
another program, and the plug-in window.

Since 0.15 `tests/reaper/run.sh` renders with the Windows plug-in in REAPER
(tried under Wine): sound, stereo, automation of a pedal, saving and reopening,
and the limiter.

Not tested (no sound card, no MIDI hardware): playing live through a device, on
Windows or macOS, the plug-in's sidechain and MIDI routing in a real host, any real MIDI instrument (the
KeyStep 37's knob CCs are an assumption; learn fixes them), the app's
Windows MIDI input, and the clipboard inside a DAW window. The plugin's processing, state and sidechain
path are tested by driving the processor directly (`plugin_host_test`).

## Licences

Code in `core/`, `desktop/`, `plugin/`, `tests/`, `tools/`: yours to licence.
The VST 3 SDK subset in `third_party/vst3sdk` is MIT-licensed (Steinberg).
`third_party/pffft` (FFT) is under the FFTPACK licence (BSD-style; its
notice must ship with binaries, so the release has `LICENSES.txt`).
`third_party/stb/stb_image.h` and `stb_image_write.h` (used only for its zlib
compressor, for preset text) are public domain (or MIT, at your choice). Vendored
libraries keep their own licences (`third_party/*/LICENSE*`). The knee data
is not included in the repository; the fetch script downloads it from its
public source.
