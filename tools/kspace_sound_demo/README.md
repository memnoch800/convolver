# K-space sound demo (the "MRI k-space as sound" page)

`make_audio.py DATA_PREFIX OUT_DIR` regenerates the five clips and figures from
the knee k-space (`python tools/fetch_knee.py` first, then
`python tools/kspace_sound_demo/make_audio.py data/knee out`). `index.html`
is the published page; it loads the `.mp3` and `.png` files beside it.

Clips: 1 k-space sonified (companded |s|^0.35, x4 stretch, 5.6 kHz carrier,
coils 1/5 as L/R); 2 dry synthesized riff (Karplus-Strong, original);
3 riff * raw raster, centric order; 4 riff * raw raster, linear order;
5 riff * clip 1. Clips 3-5 are 100% wet. The app's "Sonified (clip 5)"
mapping reproduces clip 5's impulse response (correlation 0.99988).
