# kd-racon (PointerPol)

`kd-racon` is the Kairyu-DNA Apple Silicon ARM64 and portable Linux/macOS build of upstream [Racon `1.5.0`](https://github.com/lbcb-sci/racon) (pinned baseline commit `a2cfcac281d312a73912a97d6d960404f516c389`, MIT License).

## Key Engineering Improvements Over Stock Racon 1.5.0

1. **Native ARM64 NEON SIMD in SPOA**: Upstream Racon `1.5.0` builds `spoa 4.0.8` without ARM64 SIMD (`spoa_use_simde=OFF`), causing stock builds on Apple Silicon and Linux ARM64 to fall back silently to scalar `SisdAlignmentEngine`. `kd-racon` adds a direct `<arm_neon.h>` 128-bit SIMD implementation in `third_party/spoa` (and portable `-msse4.1` on `x86_64`, zero `-march=native`), achieving exact 0-diff consensus parity against stock Racon with `KD_RACON_FORCE_SISD=1` available for differential verification.
2. **Accelerated Gzip/BGZF and Plain I/O**: Adds optional `libdeflate` streaming BGZF and bounded single-member `.gz` decompression plus 256 KiB plain `fread` and `zlib` fallback (`KD_RACON_FORCE_ZLIB=1`, `-DKD_RACON_USE_LIBDEFLATE=OFF`).
3. **Advisory `--memory-budget <SIZE>` and `--doctor`**: Scales the parser chunk ceiling (stock hardcodes 1 GiB), caps thread concurrency against host physical RAM or Linux cgroup limits, and exposes `--doctor [--json]` to verify active SIMD and `libdeflate` status at runtime.
4. **Offline Reproducible CMake Build**: Bundles the four small MIT dependencies (`spoa 4.0.8`, `bioparser 3.0.15`, `edlib v1.2.7`, `thread_pool 4.0.0`) in `third_party/` with clean CMake `3.16+` configuration and zero compiler warnings.

## Build and Usage

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/bin/kd-racon --doctor
./build/bin/kd-racon -t 4 --memory-budget 4G reads.fastq.gz overlaps.paf.gz draft.fa > polished.fa
```

## License and Attribution

Licensed under the MIT License (`LICENSE`). Upstream Racon and bundled library notices are preserved in `THIRD_PARTY_NOTICES.md`. Please cite Vaser et al., *Genome Research* 2017 (doi:10.1101/gr.214270.116).
