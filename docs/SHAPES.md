# Shapes: geometry as an impulse response

*Sound from: Shape* turns a geometric object into the response your playing is
convolved with. This page says what is computed, what is exact and what is an
approximation. The code is in `desktop/shared/shape.cpp` (notes, echoes,
rendering), `shape_solve.cpp` (eigenvalues, STL), `shape_film.cpp` (films) and
`shape_ui.cpp` (the screen); `tests/test_shape.cpp` checks the numbers below.

## 1. Two ways to hear a shape

Both come from the wave equation $\partial_t^2 u = c^2 \Delta u$ on the shape,
struck at a point $x$ and heard at a point $y$.

**Ring** is the sum over standing waves. If $\Delta \varphi_m = -\lambda_m \varphi_m$,

$$h(t) = \sum_m \varphi_m(x)\,\varphi_m(y)\, e^{-t/\tau_m} \sin(2\pi f_m t), \qquad
f_m = f_0 \left(\frac{\lambda_m}{\lambda_1}\right)^{(1+s)/2}$$

with $f_0$ = Size and $s$ = Stiffness: 0 is a membrane ($f \propto \sqrt\lambda$), 1 a stiff
plate ($f \propto \lambda$). Time sets the decay of the lowest note, Damping $d$
makes high notes die sooner: $1/\tau_m = (1 + 6 d^2 (f_m/f_0 - 1))/\tau_1$.

**Room** is the sum over paths: one echo per straight line (geodesic) from $x$ to
$y$, reflected or wrapped around, at $t = \ell/c$, with amplitude $\ell^{-(D-1)/2}$. A
side of length 1 takes half a period of Size. Late echoes are too many
to list. They are replaced by random ones with the energy of the last listed ones.

*Ring / Room* blends the two with equal power.

**Turning** moves the listener around the shape. The $\lambda_m$ do not change,
so no pitch moves; every $\varphi_m(y)$ does, so the loudness of every note and the time and
loudness of every echo do. In $D \ge 4$ *Turn* rotates the planes (1,2), (3,4), ... together
and *Twist* (1,3), (2,4), ....

### Harmony and Bloom

The notes of a geometric object are in tune with nothing. *Harmony* $H$ treats them like a bell: the
strike belongs to the object, the tail to the music. Note $m$ at pitch $x_m$ (in semitones) goes to the
allowed note $n$ with the largest $w_{n \bmod 12}\, e^{-(n - x_m)^2 / 4.5}$, where $w_p \in [0, 1]$ is the
weight of pitch class $p$. It starts at $x_m$ and bends there:

$$f_m(t) = f_\text{end} + (f(x_m) - f_\text{end})\, e^{-t / \tau_g}, \qquad
x_\text{end} = n + (0.07 + 0.33\,(1 - H)) \tanh 0.6 (x_m - n) + \text{up to } \pm 0.015$$

with $\tau_g$ from 6 ms ($H = 1$) to about 0.1 to 0.25 s ($H \to 0$). Notes that meet at one pitch stop a little
apart, each on its own side, so they beat in a way that depends on the shape. Every note keeps its own
loudness and decay (highs are lifted a little), and below $H = 1$ also sounds briefly at its untouched pitch:
the strike. At $H = 0$ the response is the exact one of the table below; up to 0.4 the two are blended.

The weights are a scale on a key, or **what you play**: every 60 ms the last third of a second of the
input is analysed (FFT, peaks from 60 Hz to 1.8 kHz, overtones counted less). Notes of a broken chord
stay for about half a second. Noise, drums and silence leave the last chord standing. Because the whole response changes, the tail
of the old chord moves to the new one too. Until something with a clear pitch was heard it is the minor pentatonic scale of the key.

One part of this is arrangement, not geometry: every note also has a place around the shape
(a golden angle from the next), and each ear hears best the notes on its side. Turning sends them round
you, and with Motion up each step picks a few: a pattern.

*Bloom* lets every note swell in at its own pace, so that they arrive one after the other (without Harmony: all together).
The two ears hear the shape from 7 degrees apart.

### Strike

A convolution multiplies spectra: $Y(f) = H(f)\,X(f)$. It can bring out what you play but never add a pitch, and
a response tuned to your notes hides behind them. *Strike* $s$ (not a convolution any more) changes that in
front of and behind it (`FxStriker` in `core/fx.h`):

* An attack is a rise of the input above 1.5 kHz to 2.2 times its energy of the last 45 ms. Each one sends a half-sine pulse of
  0.2 ms (loud) to 0.6 ms (soft) with a little noise into the shape, scaled to the note. The input itself
  still goes in, $1 - 0.85 s$ of it.
* What comes out is held near the loudness of the playing: 70 % of the way in dB, at most 24 dB up; the
  first click is rounded off by a tanh. The loudness of the playing is forgotten with 0.8 s, so tails end.

At 0 the effect is the plain convolution, as in projects from before this knob.

## 2. The shapes

| Shape | Notes (Ring) | Echoes (Room) |
|---|---|---|
| Hypercube, $D$ dimensions | $\lambda = \pi^2 \sum n_i^2$, $\varphi = \prod \cos \pi n_i x_i$ (exact) | mirror images (exact until the late ones) |
| Torus | $\lambda = 4\pi^2 \sum n_i^2$ (exact) | copies of the source (exact) |
| Klein bottle | $\lambda = \pi^2 (n^2 + 4 m^2)$, odd $n$ only with $\sin 2\pi m y$: some notes of its double cover cannot exist (exact) | every other copy flipped (exact) |
| Möbius strip | $\lambda = \pi^2(n^2 + m^2)$, $n + m$ even (exact) | the same, with two edges (exact) |
| Sphere $S^{D-1}$ | $\lambda = l(l + D - 2)$, weights are Gegenbauer polynomials (exact) | refocusing at every half turn round (times exact, loudness simplified) |
| Hyperbolic | a drum of radius 3.2 in the hyperbolic plane (finite elements, lowest note within 3 %) | the Bolza surface: images under its group up to distance 7, then random |
| 24-cell, 600-cell | equal weights joined by equal springs along the edges (exact) | scattering between the corners |
| Fractal drum | Koch snowflake, four refinements (finite differences) | scattering |
| Your 3D file | surface of the mesh, linear finite elements, 120 notes (about 2 % to 9 % sharp) | scattering between its points: not ray tracing |
| Your film | 64 rows = 64 notes, 10 to the octave, seen through a slit at Listen X | pixels in reading order |
| Lorenz attractor | the spectrum of $x(t)$ and $z(t)$ | an echo at every top of $z$ |
| Quasicrystal | peaks of the Fibonacci chain at $a + b\varphi$ | steps $1$ and $1/\varphi$ in Fibonacci order |
| Knot | harmonics, weighted by the motion of the torus knot's curve along the view | scattering between points of the wire |
| Zeta zeros | heights of the zeros on the critical line up to 450 | $\log p^k$ with weight $\log p / p^{k/2}$, the other side of the explicit formula |

*Dimension* takes any value from 2 to 8. For the product shapes a value such as
3.4 means three full sides and a fourth of length 0.4: its notes come down from infinity as it
grows. The sphere uses the formulas for real $D$.

Products are counted without listing them: the sum of all $\varphi(x)\varphi(y)$ with the same
$\lambda$ is a convolution over the dimensions, $O(D\,K^{3/2})$ for $K$ levels. Above 12 times the lowest
note, each 280th of an octave keeps its strongest note with the energy of all.

## 3. Movement

Speed turns the shape (your own 3D files about their upright axis, z); *Sync* ties one turn to a number of beats of the song.
Motion 0 glides, 0.5 makes 16 steps a turn, and above that more and more steps jump to a place
that depends only on the step's number, so a passage repeats the same way.
Right-click a knob to let an LFO, envelope, macro or the step sequencer of the
pedalboard move it. *Keys* tunes Size to the last note played.

While anything moves, the response is computed anew on a worker thread: every 40 ms, or less often
when one takes longer than 8 ms, so that it stays near a fifth of one core. Each new response is crossfaded
into the sound. Consequences:

- fast LFOs (above about 5 Hz) turn into steps;
- the movement follows the clock, not the sample position. A render faster than real time
  hears fewer, larger steps than live playing: render a moving shape in real time.

A shape at rest (Speed 0, Sync off, no cables) is an ordinary fixed response and costs nothing extra.

## 4. Loudness

Rooms have unit energy. A few long notes at unit energy would answer their own
pitch a hundred times louder than anything else, so Ring goes half the way (in
decibels) from there to a resonance gain of at most 4 (6 when tuned). Drums and noise feed a few notes far
less than a melody does: turn Effect up for them.
