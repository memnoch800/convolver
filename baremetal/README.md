# baremetal/

Placeholder for the Raspberry Pi Zero 2 W (BCM2710A1, quad Cortex-A53) port:

- boot, EL2 -> EL1, MMU and caches on
- I2S slave driver (PCM1808 master clocks the bus)
- per-core polling loops around `kc::ZlConvolver` (zero latency):
  core 0 services I2S and calls `process()` (head FIR, sync stage and any
  async unit still due); cores 1-2 loop on `help()` to run the async
  (tail) units ahead of time; core 3 runs the UI / live snapshots
  (`LiveIr::poll`, `try_load`). Units are claimed with atomics only; on
  bare metal a core is never pre-empted, so the audio core's short spin
  for a unit a helper is finishing is bounded. Without helpers, the
  largest stage's FFT units (16 384 points for L = 8192) land on core 0 in
  one block: if that is too slow on a Cortex-A53, pass a smaller
  `max_stage_block` (e.g. 2048) or let the helpers take them.
- `PartitionedConvolver::accumulate` / `accumulate_bins` for other splits
- NEON FFT backend behind `core/fft.h`

The `core/` sources are written to compile unchanged with `aarch64-none-elf-g++`
plus a minimal libm (sinf/cosf/expf/sqrtf/powf/log10f); not yet tried.
