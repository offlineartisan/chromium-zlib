# Target Sheet — `mechanize-work/chromium-zlib`

## 1. Repository & Upstream Policy

- **Upstream URL:** `https://github.com/mechanize-work/chromium-zlib.git` (mirror of Chromium `third_party/zlib`, synced to zlib `1.3.1`, commit `73248c8`)
- **Fork URL:** `https://github.com/offlineartisan/chromium-zlib.git`
- **PR Base Branch:** `main` (`upstream/main`, currently `73248c8`)
- **Topic Branch Naming:** `perf/<topic>` (clean native C patch, zero `rattle_opt/` files); Rattle proofs & harnesses live strictly on local branch `rattle-opt` under `rattle_opt/`
- **CI Policy:** No `.github/workflows/` present; local-first verification via CMake (`OFF` and `ON`), compiler warning gates (`-Wall -Wextra`), ASan+UBSan, stack-frame audit, cross-arch emulation, and custom parity/bench harnesses.

### License Audit (Root & Every Touched/Included File)

All root and target files are **permissive** (Zlib License and Chromium BSD-3-Clause). Zero copyleft (GPL/LGPL/AGPL/MPL) files or optional copyleft build flags exist.

| File | License | Copyright / Header Notice |
|---|---|---|
| `LICENSE` (root) | Zlib | Copyright (C) 1995-2022 Jean-loup Gailly and Mark Adler (`README.chromium`: `License: Zlib`) |
| `adler32.c` | Zlib | Copyright (C) 1995-2011, 2016 Mark Adler (see `zlib.h`) |
| `adler32_simd.c` | BSD-3-Clause (Chromium) | Copyright 2017 The Chromium Authors |
| `adler32_simd.h` | BSD-3-Clause (Chromium) | Copyright 2017 The Chromium Authors |
| `cpu_features.c` | BSD-3-Clause (Chromium) | Copyright 2018 The Chromium Authors |
| `cpu_features.h` | BSD-3-Clause (Chromium) | Copyright 2018 The Chromium Authors |
| `slide_hash_simd.h` | BSD-3-Clause (Chromium) | Copyright 2022 The Chromium Authors |
| `deflate.c` | Zlib | Copyright (C) 1995-2024 Jean-loup Gailly and Mark Adler |
| `chromeconf.h` | BSD-3-Clause (Chromium) | Copyright 2017 The Chromium Authors |
| `zlib.h`, `zconf.h`, `zutil.h` | Zlib | Copyright (C) 1995-2024 Jean-loup Gailly and Mark Adler |

### Coding Conventions
- C99/C11 compatible C (`local` = `static`, `ZLIB_INTERNAL` for internal symbols, `ZEXPORT` for exported API).
- Symbol prefixing: Chromium builds include `chromeconf.h` (renaming internal and public symbols with `Cr_z_` prefix); any new internal symbol (`adler32_simd_avx2_`, `x86_cpu_enable_avx2`) must be added to `chromeconf.h`.
- Target-specific SIMD functions use per-function `__attribute__((__target__("...")))` on GCC/Clang (established in commit `caf4afa`: `[zlib] [aosp] Declare the SSSE3 adler32_simd_() as requiring SSSE3`) so global build flags stay x86-64-v1/SSSE3 safe and runtime CPUID/XGETBV gates dispatch.
- CMake out-of-source builds rename `${CMAKE_CURRENT_SOURCE_DIR}/zconf.h` to `zconf.h.included`; build harnesses must copy sources to a scratch directory (`~/scratch/`) to avoid dirtying the working tree.

### Work in Flight
- `gh pr list --repo mechanize-work/chromium-zlib --state all`: `[]` (no open or recent PRs).
- Recent relevant commit: `caf4afa` (`adler32_simd.c`: adds `__attribute__((__target__("ssse3")))` on `adler32_simd_`).

---

## 2. Intended Execution Environments & Build Matrix

| Target / Preset | Hot-Path Backend (`adler32` / `slide_hash`) | Compiler / Arch | Default FP Contraction | Stack Constraints | Verification Method |
|---|---|---|---|---|---|
| CMake Default (`ENABLE_SIMD_OPTIMIZATIONS=OFF`) | Scalar `adler32.c` / Scalar `deflate.c` `slide_hash` | GCC 16.2.1 & Clang 23.1.5 / x86-64 Linux | N/A (integer-only Regime A) | Thread-safe small stack (`< 4 KB`) | Native (x86-64 Linux, GCC + Clang + ASan/UBSan) |
| CMake SIMD (`ENABLE_SIMD_OPTIMIZATIONS=ON`) | x86-64 SIMD `adler32_simd.c` (SSSE3 + new AVX2) / `slide_hash_simd.h` (SSE2 + new AVX2) | GCC 16.2.1 & Clang 23.1.5 / x86-64 Linux (`-msse4.2 -mpclmul`) | N/A (integer-only) | Thread-safe small stack (`< 4 KB`) | Native (x86-64 Linux, GCC + Clang + ASan/UBSan) |
| Chromium GN (`BUILD.gn`, x86/x64) | `ADLER32_SIMD_SSSE3` (`-mssse3`) + `DEFLATE_SLIDE_HASH_SSE2` + runtime AVX2 | Clang / GCC / MSVC on x86-64 | N/A (integer-only) | Chromium worker threads | Verified via CMake SIMD flags matching `BUILD.gn` (`-mssse3` without `-mavx2`) |
| ARM64 Linux / Android / macOS | `ADLER32_SIMD_NEON` / `DEFLATE_SLIDE_HASH_NEON` (and scalar when `CPU_NO_SIMD` / default CMake) | `zig cc -target aarch64-linux-musl -O3` | N/A (integer-only) | Small stack | Emulated correctness (`qemu-aarch64-static`; no ARM speed claims) |
| WebAssembly (`wasm32-wasi`) | Scalar `adler32.c` / Scalar `deflate.c` (`CPU_NO_SIMD`) | `zig cc -target wasm32-wasi -O3` | N/A (integer-only) | Small linear-memory stack | Compiled only (`wasm32-wasi` compile check) |

---

## 3. Configuration Options

| Option / Macro | Default | Effect on Output | Effect on Speed or Memory | Upstream Tests That Build It |
|---|---|---|---|---|
| `ENABLE_SIMD_OPTIMIZATIONS` (CMake) | `OFF` (Default!) | None (bit-exact Regime A) | Enables `adler32_simd.c`, `crc32_simd.c`, `crc_folding.c`, `slide_hash_simd.h`, `contrib/optimizations/inflate.c`, `cpu_features.c` | Both `OFF` (default) and `ON` |
| `ENABLE_SIMD_AVX512` (CMake) | `OFF` | None | Adds `-mvpclmulqdq -mavx512f` for CRC32 AVX-512 | Optional |
| `NO_DIVIDE` (`adler32.c`) | Unset | None (bit-exact `CHOP`/`MOD` mod 65521) | Avoids hardware `%` on targets without fast div | Optional |
| `CPU_NO_SIMD` (`BUILD.gn`) | Unset on x86/ARM | None | Disables all SIMD paths | iOS simulator / non-NEON ARM |
| `FASTEST` (`deflate.c` / `slide_hash_simd.h`) | Unset | Changes deflate compression (skips `prev` table) | Skips `prev` slide in `slide_hash` | Optional |
| `USE_ZLIB_RABIN_KARP_HASH` (CMake) | `OFF` | Bitstream compat with canonical zlib | Disables CRC32 hash in deflate | Optional |
| `BUILD_UNITTESTS` (CMake) | `OFF` | None | Builds `zlib_unittests` (GTest) | Standalone unit tests |

---

## 4. Shipped-Build Impact Truth Table

| File Touched | Executes On | Bypassed By |
|---|---|---|
| `adler32.c` (portable 16-byte SWAR for `len >= 32` + AVX2 dispatch hook) | **Default CMake (`ENABLE_SIMD_OPTIMIZATIONS=OFF`)**, `CPU_NO_SIMD`, `wasm32`, ARM without NEON, and all x86-64 builds for dispatch / small lengths (`< 32B`) | ARM64 NEON (`len >= 64`), RVV (`len >= 32`), x86-64 SIMD (`len >= 32` on AVX2 / `len >= 64` on SSSE3-only) |
| `adler32_simd.c` + `adler32_simd.h` (new `adler32_simd_avx2_` 64B/iter) | **SIMD CMake (`ENABLE_SIMD_OPTIMIZATIONS=ON`)** and **Chromium `BUILD.gn`** on x86-64 CPUs with AVX2 + OSXSAVE (`len >= 32`) | Pre-AVX2 x86 CPUs (fall back to SSSE3 `adler32_simd_`), ARM64 NEON, RVV, `ENABLE_SIMD_OPTIMIZATIONS=OFF` |
| `cpu_features.c` + `cpu_features.h` (runtime `x86_cpu_enable_avx2` via CPUID leaf 1 OSXSAVE + XGETBV(0) + CPUID leaf 7 EBX bit 5) | x86/x64 builds with SIMD enabled (`X86_NOT_WINDOWS` / `X86_WINDOWS`) | Non-x86 builds, `CPU_NO_SIMD`, `ENABLE_SIMD_OPTIMIZATIONS=OFF` |
| `deflate.c` (`slide_hash` forward indexed scalar loop) | **Default CMake (`ENABLE_SIMD_OPTIMIZATIONS=OFF`)**, `CPU_NO_SIMD`, `wasm32` | `DEFLATE_SLIDE_HASH_SSE2`, `DEFLATE_SLIDE_HASH_NEON` |
| `slide_hash_simd.h` (runtime-dispatched `slide_hash_avx2` using `_mm256_subs_epu16`) | **SIMD CMake (`ENABLE_SIMD_OPTIMIZATIONS=ON`)** and **Chromium `BUILD.gn`** on x86-64 CPUs with AVX2 | Pre-AVX2 x86 CPUs (SSE2 fallback), ARM64 NEON, `ENABLE_SIMD_OPTIMIZATIONS=OFF` |
| `chromeconf.h` (`Cr_z_` prefix macros) | Chromium GN / prefixed builds | Unprefixed standalone CMake builds |

---

## 5. Numerical & Cross-Backend API Contract

- **Regime A: Exact Integer / Bit-Exact (`0` LSB drift, `0` bit difference).**
- **Adler-32 specification (RFC 1950):**
  - Prime modulus `BASE = 65521`, deferred-reduction bound `NMAX = 5552`.
  - Input: `adler` (`uint32_t`, split into `s1 = adler & 0xFFFF`, `s2 = (adler >> 16) & 0xFFFF`), byte slice `buf[0..len]`.
  - Recurrence: for each byte `b`, `s1 = (s1 + b) mod 65521`, `s2 = (s2 + s1) mod 65521`. Output: `(s2 << 16) | s1`.
  - Special cases: `buf == NULL` returns `1` (and triggers `cpu_check_features()` when `len == 0` under SIMD); `len == 0` with non-NULL `buf` reduces `(s1, s2)` mod `65521`.
- **`slide_hash` specification:**
  - Input: `u16` tables `head[0..hash_size]` and `prev[0..w_size]` (lengths multiples of 16 elements = 32 bytes when SIMD is enabled), `w_size: u16`.
  - Elementwise saturating subtraction: `out[i] = (in[i] >= w_size) ? (in[i] - w_size) : 0`.
- **Two References:**
  1. **Compatibility reference (Frozen Oracle):** Unmodified upstream `chromium-zlib` (`73248c8`) built in both `ENABLE_SIMD_OPTIMIZATIONS=OFF` and `ON` modes (`rattle_opt/oracle/oracle_golden.json`).
  2. **Accuracy reference (Independent):** Pure Python arbitrary-precision integer reference (`rattle_opt/oracle/generate_oracle.py`), with zero C/zlib calls.

---

## 6. Stack Frame Budget

Measured with `gcc -O3 -fstack-usage` on unmodified upstream (`73248c8`):

| Function | Config | Baseline Stack Frame (bytes) | Budget Limit |
|---|---|---|---|
| `Cr_z_adler32_z` (`adler32.c`) | `ENABLE_SIMD_OPTIMIZATIONS=OFF` | `56` static | `<= 4096` (hard fail `+32 KB`, warn `+8 KB`) |
| `Cr_z_adler32_z` (`adler32.c`) | `ENABLE_SIMD_OPTIMIZATIONS=ON` | `128` static | `<= 4096` |
| `Cr_z_adler32_simd_` (`adler32_simd.c`) | `ENABLE_SIMD_OPTIMIZATIONS=ON` | `8` static | `<= 4096` |
| `fill_window` (inlines `slide_hash`, `deflate.c`) | `ENABLE_SIMD_OPTIMIZATIONS=OFF` | `80` static | `<= 4096` |
| `fill_window` (inlines `slide_hash`, `deflate.c`) | `ENABLE_SIMD_OPTIMIZATIONS=ON` | `64` static | `<= 4096` |

All planned optimizations (`adler32_swar16`, `adler32_simd_avx2_`, forward `slide_hash`, `slide_hash_avx2`) use scalar/vector registers only with zero large stack scratch arrays.

---

## 7. Role of Rattle on Each Target

- **x86-64 Linux (`rattle_opt/`):** Machine-checked `#![total]`, `proved = True`, `0`-axiom Rattle kernels (`base/` scalar specification models and `opt/` AVX2 `u32x8`/`u16x16` SIMD kernels) proving exact mathematical equivalence mod 65521 for `adler32` and exact elementwise saturating subtraction for `slide_hash`, plus direct C FFI oracle/ceiling (`libchromium_zlib_rattle.so`).
- **Native C Backport (`perf/adler32-slide-hash-opt`):** Idiomatic, dependency-free C implementation (SWAR scalar + runtime-dispatched AVX2 intrinsics) verified via direct FFI parity, independent Python reference, native unit/stress tests, ASan+UBSan, GCC+Clang, stack audit, ARM64 QEMU emulation, and WASM compile check. Never described as "formally verified".
