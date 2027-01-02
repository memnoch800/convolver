# How the effects work

This is a guide to the maths behind K-space Convolver, for anyone who wants to
know what each control does to the signal, or who wants to change the code.
It starts with plain convolution and works up to the effects rack (0.13): time-varying
filters, nonlinear models, the spectral painter, swept-sine capture, feedback
and the MRI artefacts.

Source files are named so you can follow along:

| Topic | Where |
|---|---|
| Convolution engines | `core/zl_convolver.*`, `core/live_ir.*`, `core/instant_live.*` |
| Effects rack (audio thread) | `core/fx.h`, `core/fx.cpp` |
| Rack editing, presets, frames, kernels, capture | `desktop/shared/fx_model.*` |
| MRI artefacts | `desktop/shared/canvas_model.cpp` (`apply_artefacts`) |
| Rack window | `desktop/shared/rack_ui.cpp` |

---

## 1. Three classes of system

Most audio effects fit into one of three families. Which one an effect belongs
to tells you which tools can model it.

**Linear time-invariant (LTI).** Doubling the input doubles the output, and the
system acts the same at every moment. One impulse response `h` describes it
completely:

    y[n] = sum_k h[k] x[n-k]        (convolution, y = h * x)

EQs, reverbs, cabinets and the k-space canvas are LTI. Before 0.13 this was the
whole program: draw or load an `h`, then convolve with it.

**Linear time-varying (LTV).** The system is still linear, but the response
changes over time: `y[n] = sum_k h_n[k] x[n-k]`. Chorus, flanger, phaser,
vibrato, auto-wah and Doppler all belong here. An LTV system has no single
impulse response. Instead it has one for every moment, so you need an extra
time axis: a list of frames, a modulated parameter, or a spectrogram mask.

**Nonlinear.** Doubling the input does not double the output. Distortion,
compression and saturation belong here. A nonlinear system with finite memory
can be written as a **Volterra series**:

    y[n] = sum_i h1[i] x[n-i]
         + sum_i sum_j h2[i,j] x[n-i] x[n-j]
         + sum_i sum_j sum_k h3[i,j,k] x[n-i] x[n-j] x[n-k] + ...

The first term is ordinary convolution. The second-order kernel `h2` is a 2-D
matrix, which is a picture. The third-order kernel is a cube, and so on. Full
Volterra kernels cost too much beyond order 2, so in practice we use
structured special cases:

* **Static nonlinearity** (waveshaper): `y = f(x)`, with no memory.
* **Hammerstein**: a static nonlinearity followed by a filter.
* **Wiener**: a filter followed by a static nonlinearity.
* **Generalized Hammerstein**: several powers (or Chebyshev polynomials) of
  the input, each through its own filter, summed. This is the model that a
  swept sine can measure (section 6).

The rack lets you combine all three families in any order: an LTI response,
LTV stages and nonlinear stages in one chain, with modulation and feedback
around them.

---

## 2. The rack

`kc::FxRack` (core/fx.h) is a chain of up to 8 stages. Each stage has:

* **On**: when off, the stage is skipped.
* **Mix** from 0 to 1: `out = dry + mix * (wet - dry)`. Stages that add latency
  delay their dry signal by the same amount, so mixing stays phase-aligned.
* Up to 10 parameters, stored normalized (0..1) and turned into plain units by
  `fx_to_plain`. Scales can be linear, logarithmic, integer, switch or choice.

The **Response** stage is the host's own convolver (canvas, file or live
response). Only one is allowed, and you can move it anywhere in the chain.
That is how you get *fuzz into canvas* versus *canvas into fuzz*, which sound
very different because nonlinear stages do not commute with filters.

Audio is processed in **sub-blocks of 32 samples**. Modulation is updated once
per sub-block, with parameters glided inside it where it matters (delay times,
morph weights), and 32 samples is also the shortest feedback delay.

When the chain is only an enabled Response stage at mix 1 with feedback off,
the rack takes a **trivial path** that calls the convolver directly, so
existing presets cost nothing extra.

Settings travel from the UI to the audio thread through a **triple buffer**
(`FxMailbox`). The UI writes its own copy and swaps it into the middle slot,
and the audio thread swaps the middle slot in when it is newer. No locks and
no allocation are involved. Memory for every stage pool is reserved once, in
`init()`, as `core/` requires for the future bare-metal pedal.

**Latency.** Only Spectral stages add latency: one FFT frame (256 to 2048
samples) each. The rack reports the sum to the host. The plugin reports it to
the DAW, so plugin delay compensation lines the plugin up with other tracks,
and it delays its own dry signal to match. Every other stage runs with zero
latency.

---

## 3. Stage by stage

### 3.1 Shaper: drawn transfer curve with anti-aliasing

`u = drive * x + bias`, then `y = C(u)`, where `C` is the curve you draw: 257
points on x in [-1, 1], linearly interpolated, and held flat outside that
range. The output is scaled by Output, and a 10 Hz one-pole high-pass removes
the DC that bias and asymmetric curves create.

**Why it aliases, and how that is reduced.** A static nonlinearity creates
harmonics with no upper limit. Harmonics above Nyquist fold back as inharmonic
tones. The Shaper uses **first-order antiderivative anti-aliasing (ADAA)**.
Instead of sampling `C(u[n])`, it outputs the average of `C` over the segment
between consecutive inputs:

    y[n] = (F(u[n]) - F(u[n-1])) / (u[n] - u[n-1]),     F' = C

`F` is the exact integral of the piecewise-linear curve, precomputed as a table
whenever the curve changes. When `u[n] ≈ u[n-1]` (within 1e-4) it falls back to
`C` at the midpoint. ADAA acts like a box filter applied before sampling, which
cuts aliasing a lot (roughly 10 to 20 dB, depending on the curve) for half a
sample of delay. For very bright curves, oversampling would do better still.
That is future work.

The curve presets (Soft tanh, Hard clip, Fold, Rectify, Tube, Chebyshev 3, and
others) are only starting points. Drag on the curve to draw, or use the right
mouse button to straighten a section.

Chebyshev 3 is worth knowing about: `T3(x) = 4x³ − 3x` turns a full-scale sine
into exactly its third harmonic. The Harmonic stage is built on this idea.

### 3.2 Motion: modulated delay (chorus, flanger, vibrato, Doppler)

Motion is an LTV system: a delay line read at a moving position.

    d_v(t) = Delay + Depth * (0.5 + 0.5 * sin(2π (Rate t + v * Spread / Voices)))

There are up to 4 voices with LFO phases spread evenly by Spread, and the
voices are averaged. Fractional positions use **4-point Hermite interpolation**
(cubic, smooth, and cheap). Feedback (−0.95 to 0.95) sends the output back into
the line. Negative values give the hollow, odd-harmonic flanger sound.
Delay and depth changes glide over each block, so moving them does not click.

| Effect | Delay | Depth | Voices | Feedback |
|---|---|---|---|---|
| Chorus | 10 to 25 ms | 2 to 5 ms | 2 to 4 | 0 |
| Flanger | 0.5 to 3 ms | 1 to 3 ms | 1 | ±0.5 to 0.9 |
| Vibrato | 3 to 6 ms | 1 to 3 ms, mix 1 | 1 | 0 |

Why it sounds the way it does: a delay that changes at rate `d'(t)` shifts
pitch by the factor `1 − d'(t)` (Doppler). Mixing the result with the dry
signal gives a comb filter whose notches move. Those moving notches are the
flanger sweep.

### 3.3 Filter: resonant state-variable filter

This is a **topology-preserving transform (TPT) state-variable filter**
(Zavalishin). It is a trapezoidal discretisation of the analogue SVF, so
cutoff and resonance can be modulated at audio rate without the instability or
zipper noise of a direct-form biquad. One structure gives low-pass, band-pass,
high-pass, notch and peak outputs at the same time. The gain map is

    g = tan(π fc / fs),   Q = 0.5 · 40^resonance  (0.5 .. 20),   k = 1/Q

(The peak type uses k = 1/(Q·A) with A = 10^(gain/40).) Cutoff and k are
ramped across each block.

Combine it with an envelope follower for an auto-wah, or with an LFO for a
swept filter.

### 3.4 Spectral: the STFT painter

Spectral works in the short-time Fourier domain (a spectrogram). Each frame:

1. Take N input samples (N = 256, 512, 1024 or 2048), apply a Hann window, and
   FFT. Frames advance by **hop = N/4**, so they overlap by 75%.
2. Change the bins (see below).
3. Inverse FFT, apply the Hann window again, and overlap-add. Hann² at 75%
   overlap sums to a constant 1.5, so the output is divided by 1.5.

The latency is N samples. With nothing changed, the output is the input
delayed by exactly N (the plugin host test checks this to −120 dB).

**The gain map.** The map is a 32 × 48 grid of gains in dB: 32 time columns by
48 log-spaced bands from 20 Hz to 20 kHz. You paint it in the rack window.
Map position (0..1) selects the column, interpolated between columns. Map
length makes the position run through the map once every so many beats,
synchronised to the host tempo. Set it to 0 to use the position as a static
control. Each FFT bin gets its gain by interpolating between the bands next to
it, and Map depth scales the dB values. Painting the map is painting a
time-varying filter: rhythmic gates, sweeping formants, spectral stutters.
The **From canvas** button copies the k-space picture into the map.

**Freeze** blends each bin's magnitude and true frequency toward a stored
snapshot, while the phase keeps advancing at the frozen frequency. At 1 it
gives an endless, stationary drone of one moment of sound.

**Smear** is a per-bin peak hold with decay:
`|X| ← max(|X|, s·|X|prev + (1 − s)·|X|)`. Transients smear into pads.

**Scramble** adds a random phase step (up to ±π · scramble) to every bin on
every frame, so the phases random-walk. At 1 they are effectively noise, so any sound turns into a "diffuse" version of its spectrum
(like a reverb tail without a direct sound).

**Shift** (±24 semitones) is a **phase vocoder**. For each bin it measures the
true frequency from the phase advance between frames (the expected advance is
`2π k hop / N`, and the deviation, wrapped to ±π, gives the frequency offset).
It moves the bin's energy to `k · 2^(st/12)` and builds new phases from the
moved frequencies. Larger N sounds smoother on tones and smears transients;
smaller N does the reverse.

**Cross** is cross-synthesis with the sidechain. The input's spectrum is
multiplied by `(E_side / E_in)^cross`, where E is a spectral envelope smoothed
over about a third of an octave. At 1 the input takes on the sidechain's
spectral shape. This is the classic vocoder/"talking synth" effect, but at the
resolution of the FFT rather than a filter bank.

### 3.5 Morph: frames, a time-varying response

Morph holds up to **8 responses (frames)**, each running in its own
zero-latency convolver. Position (0..1, modulatable) picks a point along the
loaded frames, and the output is a crossfade of the two frames on either side:

    y = (1 − f) · (h_a * x) + f · (h_b * x)

Because convolution is linear, crossfading outputs is exactly the same as
convolving with the crossfaded response `(1 − f)h_a + f·h_b`. That makes Morph
a proper LTV filter, and the position moves without clicks. Glide smooths the
position (a one-pole with the given time constant), and weights are ramped
linearly within each 32-sample sub-block.

Ways to fill the frames (Frames tab):

* **Strip the canvas** into 8 views of the same picture: a growing k-space
  circle (dark to bright), row or column bands, background level, or phase
  rotation. Sweeping the position then sweeps through the picture.
* **Now**: take the current response as a frame.
* **File**: any WAV (cut to 2 s, with the tail trimmed and faded).
* **Capture**: frames 1 to 4 can hold a measured device (section 6).

**Fast frame changes** (rack window, Frames tab; also for Harmonic) sets how
soon a new or changed frame is fully heard while playing. On (the default):
about 25 to 30 ms. Off: about 75 ms in the plugin, at most about 160 ms in
the app, for about a third of the CPU. The start of the new response is
heard at once either way, and moving the position is not affected.

Morph costs as much as the number of frames loaded, since all of them run all
the time so that crossfades are instant.

### 3.6 Harmonic: generalized Hammerstein with Chebyshev branches

    u = clamp(drive · x, −1, 1)
    y = out · [ w1 · (h1 * T1(u)) + DCblock( Σ_{n=2..4} w_n · (h_n * (T_n(u) − T_n(0))) ) ]

`T_n` are Chebyshev polynomials: T1 = u, T2 = 2u² − 1, T3 = 4u³ − 3u,
T4 = 8u⁴ − 8u² + 1. They are used because `T_n(cos θ) = cos(nθ)`: a full-scale
sine through `T_n` gives **only** the n-th harmonic. So each branch is one
harmonic order, and its filter `h_n` sets that harmonic's frequency response.
Subtracting `T_n(0)` and the 10 Hz high-pass remove the DC that even orders
create.

With no responses loaded, each branch passes its polynomial straight through,
and the weights 1st to 4th work as a harmonic exciter or a tube-like
"add 2nd and 3rd" control. With responses loaded (from frames
`First frame … First frame + 3`), the stage becomes a **measured model** of a
real nonlinear device: a swept-sine capture (section 6) produces exactly these
`h_n`.

### 3.7 Kernel: second-order Volterra from a picture

The second-order term `y = Σ_i Σ_j K[i,j] x[n − i·s] x[n − j·s]` would cost
n² multiplies per sample for an n × n kernel. Because `K` can be taken as
symmetric, it has an eigen-decomposition `K = Σ_r λ_r v_r v_rᵀ`, so

    y = Σ_r λ_r (v_r * x)²

The picture turns into **a few FIR filters whose outputs are squared and
weighted**. With rank R and size n the cost is R·n per sample instead of n².
The host computes the decomposition once when the picture changes
(`fx_kernel_from_matrix`, Jacobi eigen-solver, keeping the R largest |λ|,
normalized so Σ|λ| = 1). Spacing `s` stretches the taps, so a 16 × 16 picture
can cover 16·s samples of memory. A 10 Hz high-pass removes the DC that
squaring produces.

What the picture means:

* **Diagonal** `K = I`: `y = Σ x[n − i s]²`, a smoothed power. This is an
  envelope-like, octave-up rectifier.
* **Off-diagonal** entries multiply the signal by delayed copies of itself.
  These give intermodulation sum and difference tones whose strength depends on
  frequency: the "texture" of a nonlinearity.
* **Smooth bump**: a low-pass power, a soft bloom of distortion.
* **Checker**: alternating signs, so energy goes to high-frequency difference
  tones.
* **Zero mean** (default on) removes the matrix mean, which removes most of the
  DC and low thump.

**From canvas** reconstructs the k-space picture, averages it down to n × n,
and uses that as K, so the image you see in the canvas is literally the
distortion kernel. (Only the symmetric part `(K + Kᵀ)/2` matters, because
`x_i x_j = x_j x_i`.)

### 3.8 Feedback loop

The chain's output is delayed, low-passed (Damping), high-passed (Low cut), and
saturated, then added to the chain's input:

    v = HP(LP(out[n − D]))
    in' = in + amount · tanh(g·v) / g,     g = 1 + 9·drive

**Stability.** Without saturation, the loop is stable when the gain around it
is below 1 at every frequency (amount times the chain's gain). Amount goes up
to 1.1 on purpose: above 1 the loop **self-oscillates**, and tanh limits the
level, so it settles into a bounded, evolving drone instead of blowing up. The
host test runs amount 1.03 and checks that the output stays finite
(peak ≈ 4.7, i.e. about +13 dBFS, so turn your monitors down for the "Self-oscillating space" preset).
Because the Response stage sits inside the loop, a reverb in a feedback loop
gives infinite-sustain shimmer and cathedral effects, and a Spectral shift
inside the loop gives the classic shimmer, rising an octave on every pass.

The shortest delay is one sub-block (32 samples) and the longest is 2 s.

### 3.9 Self-convolution ("Own output")

Live source 2 (*Own output*) uses the plugin's own recent output as the live
response that the input is convolved with. It is a feedback loop through the
**response** rather than the signal: the sound shapes the filter that shapes
the sound. Expect it to develop and collapse in unpredictable ways. Lower the
live level and use the crossfade to tame it.

### 3.10 Talkbox: a mouth, or a voice

Drive (tanh, levelled so that the loudness stays) makes harmonics, then one of
two things shapes them. Everything runs without latency.

**Resonances** (Cross = 0). Four parallel band-pass filters (TPT state-variable,
peak gain 1) sit where the resonances of a mouth sit. Position runs through
five shapes, ah, eh, ee, oh, oo, with frequencies interpolated on a log scale
and levels in dB. Neighbouring filters have opposite signs, so that they do not
cancel between their peaks. Resonance sets their width, 250 down to 35 Hz, and
Shift moves all of them: a smaller or a larger mouth.

**The sidechain** (Cross = 1) is a channel vocoder: 16 bands from 120 Hz to
7 kHz, each two band-passes deep. The level of each band in the sidechain
(3 ms attack, 25 ms release) sets the level of the same band in the driven
sound. Spectral's Cross does the same with finer detail, but one frame late.

Nothing here is a special control: Position, Resonance, Shift and Cross mean
what they mean on Morph, Filter and Spectral.

---

## 4. Modulation

* **2 LFOs**: sine, triangle, saw up/down, square, sample-and-hold and drift
  (smoothed random). Free rate in Hz, or tempo-synced (one cycle every N
  beats). **Offset** (−1..1) is added to the wave: 0 swings both ways around
  the knob, +1 only upwards (0..2), −1 only downwards (−2..0).
* **2 envelope followers**: on the input, the sidechain or the output, with
  attack, release and sensitivity. The envelope reaches 1 at `−gain_db` dBFS.
* **4 macros**: plain 0..1 knobs. They can be MIDI-mapped (mapping preset
  "Effects rack: macros and feedback", CC 20 to 23).
* **8 routing slots**: source → (stage, parameter), with an amount of −1..1 of
  that parameter's range. Several slots on one parameter add up. A stage's Mix
  and the feedback loop's parameters can be targets too. Each slot also has an
  offset of −1..1: it adds `amount · source + offset`.
* **From / To**: the same two numbers in the knob's own units (Hz, ms, dB):
  where this cable alone takes the knob at the source's lowest and highest
  value. Click the plug at a driven knob to set them; drag (Alt: finer) or
  Ctrl+click to type. To below From inverts the movement. Both move along when
  the knob or the LFO's Offset is turned.

* **Steps**: up to 16 levels (−1..1), one after the other, each a number of
  beats long. While the song plays the position comes from the host's song
  position, so a loop or a jump stays in time. Glide slides to the next level
  during the last part of a step.
* **Restart on notes** (per LFO): a MIDI note, or an attack in the input, starts
  the wave again. An attack is a peak level more than twice its recent average
  (80 ms), at most every 60 ms.
* **Smooth** (per cable): a one-pole low-pass on what the cable carries.

Modulation is applied to the normalized value (so a log-scaled cutoff sweeps
musically) and updated every 32 samples. When stages are moved, routing slots
follow their stage.

---

## 4b. Stereo, scenes, automation, limiter

**Stereo** runs a second convolver and a second rack (`core/stereo_rack.h`).
The right rack copies LFO phases, envelopes and the step position from the left
one before every block, and both listen to the same mono envelope input, so the
image never wanders. **Width** adds a short diffuse echo `d` of the reverb (a
7 ms delay and three all-passes) with opposite signs on the two sides:

    y_left = (x − w d) / √(1 + w²),     y_right = (x + w d) / √(1 + w²)

In the sum of both sides `d` cancels, so a mono speaker plays the plain sound.
The Chorus pedal also turns its sweep by up to a quarter round on the right.
Switching on: the right side is filled in the background, plays 0.4 s unheard,
and then fades in. Instant live mode and mono outputs run in mono.

**Scenes** (`core/fx_scenes.h`) hold all knobs, lamps and cables, but not curves,
maps, frames or the order of the pedals. Between two scenes knobs move in their
normalized values, and a pedal that is off in one of them fades by its mix.

**Automation.** `fx_auto_get / fx_auto_set` number 109 knobs. The audio thread
applies the host's points at once (`FxRack::automate`, one value per 256
samples, gliding in between), which also holds in an offline render. Each value
carries a number; the window's settings carry the number they have seen, so an
older copy from the window can never undo newer automation.

**The limiter** is a shared gain that drops at once at a peak and recovers with
a 50 ms time constant. Below full scale it does not touch the sound.

---

## 5. MRI artefacts as effects

The canvas is a k-space picture: the 2-D Fourier transform of an image. The
real artefacts of MRI scanners are all things that happen to k-space during
acquisition, so they can be simulated exactly and applied to the canvas before
the response is built. Rows are phase-encode lines (as on a scanner), and the
centre of the grid is k = 0. In audio terms, each one turns the response into
a recognisable "damaged" version of itself.

| Artefact | What happens in k-space | In the picture | In the sound |
|---|---|---|---|
| **Motion** | each phase-encode row gets a random phase and shift (the patient moved between lines) | ghost copies smeared along the phase direction | the response gets a diffuse, noisy smear: grainier, more chaotic tails |
| **Ghost (N/2)** | every odd row is phase-rotated (EPI odd/even mismatch); −1..1 | a second copy shifted by half the field of view | a doubled response with a fixed offset: comb-like colour and pre-echo |
| **Undersample** | only every R-th row is kept (R = 1..8), the rest are zeroed | R overlapping copies (aliasing / wrap-around) | periodic structure, strong comb filtering at FOV/R |
| **Partial Fourier** | the first rows (up to half) are zeroed | blur along one axis, phase errors | loss of detail; the response becomes smoother and less symmetric |
| **Gibbs** | everything outside a circle is zeroed (truncation) | ringing next to edges | ringing and pre-ringing around sharp features: a "zingy" edge |
| **Off-resonance** | quadratic phase across k-space (a field inhomogeneity, chirp) | blur and distortion | dispersion: frequencies arrive at different times, a chirpy, springy sound |
| **Spike** | one random k-space point gets a large value (an RF spike) | herringbone stripes over the image | a pure tone (or narrow band) burned into the response |

Seed picks the random rows and spike position, so a result can be repeated.
The artefacts are part of the canvas state, so they are saved in presets and
can be undone.

---

## 6. Capturing an effect with a swept sine

The Capture tab measures a real device (pedal, amp, plugin, or even a room
with a speaker driven hard) as a Harmonic stage. The method is the
**synchronized exponential swept sine** (Farina 2000; Novak et al. 2010/2015).

### 6.1 The sweep

    x(t) = A sin(2π f1 L (e^{t/L} − 1)),     L = round(f1 T / ln(f2/f1)) / f1

It sweeps exponentially from f1 to f2 (default 20 Hz to 20 kHz) over about T
seconds (default 8 s), at amplitude A (default 0.5), with lead-in and tail
silence. Rounding `f1 L` to a whole number "synchronizes" the sweep: at every
moment where the sweep's instantaneous frequency is m times an earlier
frequency, the phases line up exactly. That is what makes the harmonic
responses come out with correct phases.

### 6.2 Deconvolution

Record the device's output `y`, then divide in the frequency domain by the
sweep:

    H(f) = Y(f) X*(f) / (|X(f)|² + ε)

In the resulting impulse response, the linear response sits at time 0, and the
m-th harmonic response appears **earlier**, at `−L ln m`. An exponential sweep
reaches frequency m·f at a fixed time `L ln m` before it reaches f, so each
harmonic order separates into its own time slot. Each slot is cut out with a
window (0.9 of the gap to the next one, with fades) and Fourier transformed.

### 6.3 From harmonics to the Hammerstein branches

The m-th slot gives `H_m`, the response of the m-th harmonic. For a
Chebyshev-branch Hammerstein model driven at amplitude A, the branch filters
satisfy `G_m = H_m / (A · j^{m−1})`. The `j^{m−1}` is the phase that a sine
picks up through `T_m` (`T_m(sin φ) = ±cos/sin(mφ)`), and the analysis removes
it. The Harmonic stage is then set to `drive = 1/A`, so that a full-scale input
reaches the curve at the same level as the sweep did.

This is exact (to numerical precision) for Chebyshev-branch Hammerstein
devices, and a good approximation for many real devices at the captured level.
The tests build an analytic Hammerstein device and compare: harmonic responses
match to within about 8% up to 4 kHz, and a 700 Hz tone through the captured
model matches the device to 1.4%.

### 6.4 Practical details

* **Band window.** The deconvolution is only meaningful between f1 and f2.
  Outside the sweep band the analysis applies a window. The low edge is a
  zero-phase raised cosine from 0 to 2·f1. The high edge, from f2 to Nyquist, is
  made minimum-phase so its ringing stays causal. This costs some phase
  accuracy above roughly 6 kHz (5 to 10% error), which is why the tests check up
  to 4 kHz.
* **Aliasing.** A digital device that aliases puts energy at non-harmonic
  frequencies, which shows up as noise in the slots. Run digital plugins
  oversampled while capturing.
* **Find the start** aligns to the first peak (1 ms before it) instead of
  trusting the lead-in. Use it when the recording's start does not match the
  file's (interface latency, manual trimming).
* **Level.** The model is only valid near the captured amplitude. Hammerstein
  models cannot represent level-dependent changes in shape (a compressor, an amp
  that changes character with drive). To cover those, capture at several levels
  into different frames and morph between them, or modulate First frame from an
  envelope follower.
* **Higher orders.** The stage uses orders 1 to 4. Orders 5 and above are
  measured but not used. They matter for hard clipping.

### 6.5 Workflow

1. **Save sweep** writes a 32-bit float WAV (default `~/Documents/kc_sweep.wav`).
2. Play it through the device and record the output at the same sample rate.
   Do not normalize or trim, unless you then enable Find the start.
3. **Choose recording** (or drop the file on the window). The analysis fills 4
   frames, starting at Into frames, with the harmonic responses, and adds or
   updates a Harmonic stage.
4. Every part of the result is still editable: weights, drive, the frames
   themselves (swap in a canvas frame for the 2nd harmonic, for example).

### 6.6 Beyond Volterra: neural capture (future work)

Devices with long nonlinear memory (compressors, fuzz with sag, tape) need
models that a few kernels cannot express. The standard modern answer is a
small recurrent network (an LSTM or GRU with 16 to 40 units) or a WaveNet-style
dilated convolution net, trained on paired dry/wet audio. Those models are
"black boxes", not editable pictures, so they do not fit the program's idea
that every model is something you can see and draw. A possible route is to
train a network in an offline tool and run it as a rack stage (a GRU-16 costs a
few thousand multiplies per sample, which a Pi Zero 2 W could just about run on
one core). This is not implemented.

---

## 7. Putting it together: preset recipes

All 18 rack presets are made of the parts above. A few to study:

| Preset | Chain | Idea |
|---|---|---|
| Fuzz into the canvas | Shaper (Soft tanh, +24 dB) → Response | distort first, then filter: a cab sim |
| Canvas into the fuzz | Response → Shaper (Hard clip, +18 dB) | filter first, then distort: the response sets which notes break up |
| Auto-wah | Filter (band-pass) with Env 1 → cutoff | LTV filter driven by playing dynamics |
| Rhythmic spectral gate | Response → Spectral (512), painted map, 1 beat long | painted time-frequency gating |
| Shimmer loop | Response → Spectral (+12 st, mix 0.5), feedback 0.6 / 180 ms | pitch-shift inside a feedback loop |
| Self-oscillating space | Response, feedback 1.03 / 90 ms, drive 0.6 | stable chaos: the loop is unstable and tanh bounds it |
| Morph sweep | Response → Morph, LFO 2 (triangle, 4 beats) → position | the canvas as an LTV filter |
| Harmonic exciter | Response → Harmonic (weights 1, 0.4, 0.25, 0.12) | Chebyshev orders 2 to 4 added to the response |
| Volterra grit | Response → Kernel (smooth bump, +6 dB, mix 0.5) | 2nd-order texture |
| Cross-synthesis | Response → Spectral, cross = 1 (needs a sidechain) | the input speaks with the sidechain's spectrum |

---

## 8. Constraints for the future pedal

Everything in `core/` follows the same rules, so the rack can move to the
bare-metal Raspberry Pi Zero 2 W pedal later:

* All memory is reserved in `init()` (`FxRack::bytes_needed` gives the size).
  Nothing is allocated after that.
* No locks, threads, exceptions or OS calls. The mailbox is a lock-free triple
  buffer.
* FFT sizes are fixed (256 to 2048), and all FFT plans are made in `init()`.
* Kernel eigen-decomposition, capture analysis and frame preparation are
  host-side work in `desktop/shared/fx_model.cpp`. On the pedal they would run
  offline or on a spare core.

## References

* A. Farina, "Simultaneous measurement of impulse response and distortion with a swept-sine technique", AES 108th Convention, 2000.
* A. Novák, L. Simon, F. Kadlec, P. Lotton, "Nonlinear system identification using exponential swept-sine signal", IEEE Trans. Instrum. Meas. 59(8), 2010; A. Novák, L. Simon, P. Lotton, "Synchronized swept-sine: theory, application, and implementation", JAES 63(10), 2015.
* J. Parker, V. Zavalishin, E. Le Bivic, "Reducing the aliasing of nonlinear waveshaping using continuous-time convolution", DAFx 2016 (ADAA).
* V. Zavalishin, *The Art of VA Filter Design*, 2012 (TPT SVF).
* M. Dolson, "The phase vocoder: a tutorial", Computer Music Journal 10(4), 1986.
* M. Schetzen, *The Volterra and Wiener Theories of Nonlinear Systems*, 1980.
* M. A. Bernstein, K. F. King, X. J. Zhou, *Handbook of MRI Pulse Sequences*, 2004 (k-space artefacts).
