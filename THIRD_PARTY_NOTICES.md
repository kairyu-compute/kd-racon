# Third-Party Notices

`kd-racon` (internal codename `PointerPol`, part of Kairyu-DNA) is derived from
upstream `lbcb-sci/racon` release `1.5.0` and bundles four small MIT-licensed
C++ libraries used by upstream Racon. All upstream licenses and copyright
notices are preserved verbatim.

## Upstream Core

- **Racon `1.5.0`** (`https://github.com/lbcb-sci/racon`, commit `a2cfcac281d312a73912a97d6d960404f516c389`)
  - License: MIT License (see `LICENSE`)
  - Copyright (c) 2016 Ivan Sovic, Robert Vaser, Mile Sikic
  - Citation: Vaser R, Sovic I, Nagarajan N, Sikic M. Fast and accurate de novo genome assembly from long uncorrected reads. *Genome Research* 27(5):737-746 (2017).

## Bundled Third-Party Sources (`third_party/`)

- **spoa `4.0.8`** (`https://github.com/rvaser/spoa`, commit `464ec7d0bcf3f3f9d4734b943cc237432f6bbfdf`)
  - License: MIT License (see `third_party/spoa/LICENSE`)
  - Copyright (c) 2016 Robert Vaser
  - Modified by Kairyu-DNA to add a native ARM64 NEON (`<arm_neon.h>`) SIMD backend and `KD_RACON_FORCE_SISD=1` fallback switch.
- **bioparser `3.0.15`** (`https://github.com/rvaser/bioparser`, commit `1a7be4f57967a6d7446fb5ec0b9bd33f517f60c1`)
  - License: MIT License (see `third_party/bioparser/LICENSE`)
  - Copyright (c) 2016 Robert Vaser
  - Modified by Kairyu-DNA to add native plain-file buffered reading and optional `libdeflate` BGZF/single-member gzip decompression with `zlib` fallback (`KD_RACON_FORCE_ZLIB=1`).
- **edlib `v1.2.7`** (`https://github.com/martinsos/edlib`, commit `ec2310eda1841ab48c14cd3d866778a4f5eb1491`)
  - License: MIT License (see `third_party/edlib/LICENSE`)
  - Copyright (c) 2014 Martin Sosic
- **thread_pool `4.0.0`** (`https://github.com/rvaser/thread_pool`, commit `6af80b2862dc95d596a645af8d0aedfa2259a62e`)
  - License: MIT License (see `third_party/thread_pool/LICENSE`)
  - Copyright (c) 2017 Robert Vaser

## Dynamically Linked System Libraries

- **libdeflate** (optional, enabled by default when present via `-DKD_RACON_USE_LIBDEFLATE=ON`)
  - License: MIT License (Copyright Eric Biggers)
- **zlib** (`-lz`)
  - License: zlib License (Copyright Jean-loup Gailly, Mark Adler)
- Standard C/C++ and POSIX threading system libraries.
