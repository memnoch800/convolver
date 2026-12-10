# baremetal/

Placeholder for the Raspberry Pi Zero 2 W (BCM2710A1, quad Cortex-A53) port:

- boot, EL2 -> EL1, MMU and caches on
- I2S slave driver (PCM1808 master clocks the bus)
- per-core polling loops calling `core/` with partition ranges:
  core 0 `push_input` + head partitions + `finish`, cores 1-3 tail ranges
- NEON FFT backend behind `core/fft.h`

The `core/` sources are written to compile unchanged with `aarch64-none-elf-g++`
plus a minimal libm (sinf/cosf/expf/sqrtf/powf/log10f); not yet tried.
