# Flow Ledger — `mechanize-work/chromium-zlib`

- **Base upstream commit:** `73248c8` (`[zlib][build] Fix zlib_symbols_visible on windows`)
- **Clean native C topic branch:** `perf/adler32-slide-hash-opt` (`cb74c535e9815d90613deba7d8f0ffe9bb82d5a1`, 8 files, `+344/-19` lines, zero `rattle_opt/` files)
- **Host CPU:** AMD Ryzen 9 7900X3D 12-Core Processor (x86-64, SSE2/SSSE3/SSE4.2/PCLMUL/AVX2/AVX-512)
- **Host Compilers & Tools:** GCC 16.2.1 (`20260810`), Clang 23.1.5, Zig 0.17.1, QEMU `qemu-aarch64-static` 11.1.3, Bazel 9.3.1, Rattle (`$RATTLE_DSP=/home/offlineartisan/rattle`)

---

## Step 1: Target Sheet, Oracle & Shipped Baseline

- **License Audit:** Root `LICENSE` is Zlib; Chromium-added SIMD/CPU files (`adler32_simd.*`, `cpu_features.*`, `slide_hash_simd.h`, `chromeconf.h`) are BSD-3-Clause. Fully permissive; zero copyleft boundaries.
- **Jev proof match:** Ran `jev_proof_match.py match adler32.c`; script errored (`failed to locate body for pub fn load_f64x4` in `dsp_core/src/lib.rt`). Inspected `$RATTLE_DSP/proofs/dsp_core/src/lib.rt` directly: no Adler-32 or saturating-u16 `slide_hash` kernels exist in `dsp_core`. `dup_scan.py --min 2 --extra rattle_opt` confirmed **0** duplicates of `dsp_core`.
- **Frozen Oracle (`rattle_opt/oracle/oracle_golden.json`):**
  - Contract: **Regime A (Exact integer / 0 LSB drift)**.
  - 256 Adler-32 cases (lengths `0, 1, 15, 16, 31, 32, 63, 64, 127, 128, 5551, 5552, 5553, 5554, 11104, 65536, 1048576` × patterns `zero, ff, prng, ramp` × seeds `0x00000001, 0x00000000, 0xFFF0FFF0, 0x12345678`):
    - SHA-256: `8eac2de953c3864d...` (0-bit diff across independent Python reference, upstream `OFF`, and upstream `ON`).
  - 310 unaligned Adler-32 cases (offsets `+1..+31` × lengths `1, 15, 31, 32, 63, 64, 127, 128, 5552, 5553`, seed `0xFFF0FFF0`):
    - SHA-256: `61c9990ca001788d...` (0-bit diff).
  - 3 `slide_hash` tables (`(256, 256)`, `(1024, 2048)`, `(32768, 32768)` with edge values `0, 1, wsize-1, wsize, wsize+1, 65535` + PRNG):
    - SHA-256: `1f4472f5aede6838...`.
- **Upstream Defects Found:** None (0/566 Adler-32 cases differ from exact RFC 1950 integer reference).

---

## Step 2 & 3: Proved Rattle Kernels (`rattle-base`, `rattle-opt`, C ABI Bridge)

- **Trust Tier:** Tier 1 (Core crates `chromium_zlib_base` and `chromium_zlib_opt` are `#![total]`, `proved = True`, **0 axioms**; thin `extern "C"` bridge `chromium_zlib_bridge` -> `libchromium_zlib_rattle.so` compiled with `o3 = True, whole_program = True`).
- **Proved Crates & Theorems:**
  1. `@rattle_dsp_proofs//dsp_core:dsp_core_test` — PASSED (0 axioms).
  2. `//base:chromium_zlib_base` (`chromium_zlib_base_test`) — PASSED (0 axioms, `#![total]`):
     - `adler32_base(adler, buf)`: proves `NMAX = 5552` deferred-modulo scalar Adler-32 never overflows `u32` and equals exact RFC 1950 `adler32_spec adler buf.now` mod 65521 for every 32-bit seed and byte slice.
     - `slide_hash_base(table, wsize)`: proves elementwise equality to `slide_list wsize table.old` (`m - wsize` saturating at `0`).
  3. `//opt:chromium_zlib_opt` (`chromium_zlib_opt_test`) — PASSED (0 axioms, `#![total]`):
     - `adler32_opt(adler, buf)`: AVX2 `u32x8` 32B/iter column-accumulator SIMD (`vpmovzxbw` + `vpaddd`, batches up to `172` blocks = `5504 <= 5552`), proved mathematically identical to `adler32_spec adler buf.now` mod 65521 with zero overflow and zero runtime bounds checks.
     - `slide_hash_opt(table, wsize)`: AVX2 `u16x16` `saturating_sub` (`vpsubusw`), proved elementwise identical to `slide_list wsize table.old`.
- **Rattle Planted-Bug Rejection:**
  - Planted Bug 1: corrupted `adler32_opt` weight `w0[0]` (`32 -> 31`) -> **REJECTED** (`FAILED TO BUILD`, 2 proof errors). Restored cleanly.
  - Planted Bug 2: corrupted `slide_hash_opt` `v.saturating_sub(vw)` -> `v` -> **REJECTED** (`FAILED TO BUILD`, 1 proof error). Restored cleanly.
- **Disassembly Audit (`objdump -d libchromium_zlib_rattle.so`):**
  - `ud2` trap count in all 4 exported/proved `adler32` and `slide_hash` kernels: **`0`**.
  - `adler32_opt` inner loop: register-resident `%ymm7`..`%ymm14`, `vpmovzxbw` + `vpaddd`, zero inner-loop `%rsp` spills.
  - `slide_hash_opt` inner loop: unrolled AVX2 `vmovups` + `vpsubusw` + `vmovups`, zero spills.
- **Direct C FFI Parity (`rattle_opt/c_harness/test_rattle_ffi.c`):**
  - **758/758** Adler-32 parity checks + **3** `slide_hash` tables (**0 bits diff**) against `chromium-zlib` C code in GCC `OFF`, GCC `-DNO_DIVIDE`, GCC `ON`, and Clang GN-style (`-mssse3`).

---

## Step 4: Native C Backport & Multi-Target Verification

> Note: Rattle proofs cover the x86-64 Linux kernels in `rattle_opt/` only — never the native C backport on `perf/adler32-slide-hash-opt`.

### Optimization Triage
- **Bucket A (Backported to C on `perf/adler32-slide-hash-opt`):**
  1. `adler32.c`: Portable 16-byte SWAR (SIMD Within A Register) scalar fast path for 64-bit little-endian targets (`len >= 32`, `n <= 255` blocks = `4080 <= NMAX`, strict-aliasing/alignment safe via `memcpy`, works with both default `MOD` and `-DNO_DIVIDE`), plus runtime AVX2 dispatch hook (`len >= 32 && x86_cpu_enable_avx2`).
  2. `adler32_simd.c` + `adler32_simd.h`: Runtime-dispatched AVX2 256-bit `adler32_simd_avx2_` (`__attribute__((__target__("avx2")))`, 64B/iter using `_mm256_sad_epu8` + `_mm256_maddubs_epi16` + `_mm256_madd_epi16` with `n <= 86` blocks = `5504 <= NMAX`, plus 32-byte AVX2 vector tail and exact scalar leftover). Requires zero new global `-mavx2` flags in `CMakeLists.txt` or `BUILD.gn`.
  3. `cpu_features.c` + `cpu_features.h` + `chromeconf.h`: Runtime `x86_cpu_enable_avx2` detection checking CPUID leaf 0 `max_leaf >= 7`, leaf 1 `OSXSAVE` + `AVX`, `xgetbv(0)` XMM/YMM OS state bits (`(xcr0 & 0x6) == 0x6`), and leaf 7 subleaf 0 `EBX` bit 5 (`AVX2`), plus `Cr_z_` symbol prefix macros.
  4. `slide_hash_simd.h`: Runtime-dispatched 2x-unrolled AVX2 `slide_hash_avx2` (`__attribute__((__target__("avx2")))`, `_mm256_subs_epu16` processing 32 `uint16_t` = 64B/iter, SSE2 fallback on pre-AVX2 CPUs).
  5. `deflate.c`: Forward indexed scalar `slide_hash` loop enabling GCC/Clang auto-vectorization in `ENABLE_SIMD_OPTIMIZATIONS=OFF` builds.
- **Bucket B (Rattle-only):** Zero-axiom machine-checked functional equivalence and overflow-freedom proofs for the `rattle_opt/` x86-64 kernels.

### Verification Matrix Results
- **CMake `OFF` & `ON` (GCC 16.2.1 & Clang 23.1.5):** All 4 builds succeeded; `contrib/bench/check.sh` (`zlib_bench --check` across `gzip`/`zlib`/`raw` × levels `1..9` = 27 combos on 86 KB `deflate.c`) produced **0-byte diff** vs `upstream/main`.
- **Two References (Compatibility + Accuracy):** 0/566 differing outputs vs frozen `upstream/main` oracle AND 0/566 differing outputs vs independent Python exact-integer reference across GCC & Clang (`OFF` & `ON`), plus 758/758 direct FFI parity checks vs `libchromium_zlib_rattle.so`.
- **Sanitizers & Warnings:** ASan + UBSan (`-fsanitize=address,undefined -Wall -Wextra`) PASSED in BOTH `OFF` and `ON` configs (including runtime SSSE3 fallback with `x86_cpu_enable_avx2 = 0` and 200 KB multi-window `compress2`/`uncompress`). Zero warnings in any touched file.
- **Native Planted-Bug Checks (6/6 CAUGHT — RED then restored GREEN):**
  1. `adler32.c` SWAR weight `16UL -> 15UL`: CAUGHT (`OFF` test RED)
  2. `adler32.c` SWAR tail skipped: CAUGHT (`OFF` test RED)
  3. `adler32_simd.c` AVX2 `tap1` first tap `64 -> 63`: CAUGHT (`ON` test RED)
  4. `adler32_simd.c` AVX2 32B tail weight `32U*s1 -> 31U*s1`: CAUGHT (`ON` test RED)
  5. `slide_hash_simd.h` AVX2 `_mm256_subs_epu16 -> _mm256_sub_epi16`: CAUGHT (`ON` test RED)
  6. `deflate.c` scalar `slide_hash` clamp removed: CAUGHT (`OFF` test RED)
- **Cross-Architecture Status:**
  - `x86_64-linux` (GCC 16.2.1 & Clang 23.1.5, `OFF` & `ON`, `-DNO_DIVIDE`, GN `-mssse3`): **RUN — PASSED**
  - `aarch64-linux-musl` (`zig cc -O3` `OFF` scalar & `NEON` `ADLER32_SIMD_NEON` + `DEFLATE_SLIDE_HASH_NEON`, executed under `qemu-aarch64-static`): **RUN (emulated correctness only, no ARM speed claims) — PASSED**
  - `wasm32-wasi` (`zig cc -O3` on `adler32.c` & `deflate.c`): **COMPILED ONLY — PASSED**
  - Real ARM/macOS hardware: **NOT TESTED** (single-node local sub-agent run).

---

## Pinned CPU-0 Multi-Arm Benchmarks

**Hardware & Method:** AMD Ryzen 9 7900X3D 12-Core Processor, Linux x86-64, pinned via `taskset -c 0`, median of 25 rounds after 5 warmups, CMake `-DCMAKE_BUILD_TYPE=Release` (`-O3`), exact 0-bit parity verified in every row.

### Adler-32 — GCC 16.2.1 (`-O3`, CMake Release)

| Size | Ship-OFF (GB/s) | Back-OFF SWAR (GB/s) | Speedup OFF | Ship-ON SSSE3 (GB/s) | Back-ON AVX2 (GB/s) | Speedup ON | Rattle-base (GB/s) | Rattle-opt (GB/s) | Back-OFF / R-opt |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 32 B | 2.79 | 3.70 | **1.33x** | 2.74 | 7.33 | **2.67x** | 2.18 | 1.80 | 206% |
| 64 B | 3.39 | 5.83 | **1.72x** | 10.55 | 10.67 | **1.01x** | 3.12 | 3.23 | 180% |
| 256 B | 4.02 | 9.67 | **2.41x** | 24.57 | 29.93 | **1.22x** | 4.14 | 8.16 | 119% |
| 4 KB | 4.37 | 13.68 | **3.13x** | 37.70 | 58.98 | **1.56x** | 4.67 | 14.46 | 94.6% |
| 16 KB | 4.40 | 13.87 | **3.15x** | 37.31 | 62.47 | **1.67x** | 4.69 | 15.07 | 92.0% |
| 64 KB | 4.43 | 13.91 | **3.14x** | 34.58 | 55.05 | **1.59x** | 4.70 | 15.51 | 89.7% |
| 1 MB | 4.43 | 13.85 | **3.13x** | 34.22 | 57.52 | **1.68x** | 4.64 | 14.45 | 95.8% |

### Adler-32 — Clang 23.1.5 (`-O3`, CMake Release)

| Size | Ship-OFF (GB/s) | Back-OFF SWAR (GB/s) | Speedup OFF | Ship-ON SSSE3 (GB/s) | Back-ON AVX2 (GB/s) | Speedup ON | Rattle-base (GB/s) | Rattle-opt (GB/s) | Back-OFF / R-opt |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 32 B | 3.21 | 4.03 | **1.25x** | 3.20 | 7.91 | **2.48x** | 2.18 | 1.85 | 218% |
| 64 B | 3.78 | 6.42 | **1.70x** | 10.06 | 13.47 | **1.34x** | 3.07 | 3.39 | 189% |
| 256 B | 4.46 | 11.17 | **2.50x** | 24.97 | 33.51 | **1.34x** | 4.14 | 8.47 | 132% |
| 4 KB | 4.63 | 15.02 | **3.24x** | 36.93 | 69.11 | **1.87x** | 4.61 | 15.11 | 99.4% |
| 16 KB | 4.86 | 14.06 | **2.89x** | 35.31 | 62.96 | **1.78x** | 4.69 | 14.98 | 93.9% |
| 64 KB | 4.92 | 13.72 | **2.79x** | 36.16 | 55.71 | **1.54x** | 4.68 | 14.83 | 92.5% |
| 1 MB | 4.93 | 13.71 | **2.78x** | 31.21 | 50.42 | **1.62x** | 4.68 | 14.59 | 94.0% |

*Small buffers (`< 32B`, GCC `ns/call`): 1B `1.84->1.84ns` (`OFF`) / `2.25->2.06ns` (`ON`); 8B `5.12->5.12ns` / `4.91->4.93ns`; 15B `6.73->6.36ns` / `6.59->6.38ns`; 16B `8.12->6.59ns` / `8.08->6.58ns`; 31B `11.33->9.69ns` / `11.65->9.74ns` (zero regression).*

*Gap attribution (`Back-ON` vs `Rattle-opt`): `Rattle-opt` uses portable `core::simd::u32x8` (`vpmovzxbw` + `vpaddd`), achieving `14.5–15.5 GB/s`, which `Back-OFF` SWAR captures at `90–99%` with zero SIMD intrinsics; `Back-ON` AVX2 reaches `50.4–69.1 GB/s` (`3.5–4.6x` higher than `Rattle-opt`) by using x86-specific `vpsadbw` + `vpmaddubsw` + `vpmaddwd` over 64B/iter without byte-to-u32 widening.*

### `slide_hash` (32768 + 32768 `uint16_t` = 128 KB, pinned CPU-0)

| Compiler | Scalar Ship-OFF | Scalar Back-OFF (fwd) | Speedup OFF | SIMD Ship-ON (SSE2) | SIMD Back-ON (AVX2 2x) | Speedup ON | Rattle-base FFI | Rattle-opt FFI |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| GCC 16.2.1 `-O3` | 6742.5 ns | 2092.5 ns | **3.22x** | 2816.3 ns | 1857.5 ns | **1.52x** | 1391.0 ns | 1095.8 ns |
| Clang 23.1.5 `-O3` | 2766.7 ns | 1755.0 ns | **1.58x** | 2504.8 ns | 1654.4 ns | **1.51x** | 1834.1 ns | 1410.5 ns |

---

## Complete Cost Metrics

| Metric | Baseline (`upstream/main`) | Backport (`perf/adler32-slide-hash-opt`) | Delta |
|---|---:|---:|---:|
| Minimal linked `size` (`text`, `OFF`) | 3,975 B | 4,315 B | `+340 B` |
| Minimal linked `size` (`text`, `ON`) | 5,039 B | 6,499 B | `+1,460 B` |
| New runtime helpers (`nm -u`, `OFF` & `ON`) | — | — | **`0`** |
| Stack frame `adler32_z` (`OFF` / `ON`) | 56 B / 128 B | 56 B / 112 B | `+0 B` / **`-16 B`** |
| Stack frame `adler32_simd_` / `adler32_simd_avx2_` | 8 B / — | 8 B / 32 B | `+0 B` / `32 B` |
| Stack frame `fill_window` (`OFF` / `ON`) | 80 B / 64 B | 64 B / 64 B | **`-16 B`** / `+0 B` |
| Stack frame `slide_hash_avx2` (`ON`) | — | 8 B | `8 B` |
| Maintenance (diff on topic branch) | — | 8 files (`+344 / -19` lines) | Zero build-flag or external-dep changes |

---

## Step 5: Hardware Performance Floor Study (`PERF_FLOOR.md`)

- **Full Report:** See [PERF_FLOOR.md](PERF_FLOOR.md) and reproducible 9-gate script [scripts/check_floor.sh](scripts/check_floor.sh) (`exit 0`).
- **Clean Native C Floor Branch:** `perf/adler32-slide-hash-opt-floor` @ `eb9e5e9` (branched off `cb74c53`, 7 files, `+564/-41`, zero `rattle_opt/` files, zero global `-mavx512*` flags; live PR branch `perf/adler32-slide-hash-opt` remains untouched @ `cb74c53`).
- **Measured Zen 4 Roofline (Pinned CPU 0):**
  - Peak Adler-32 VNNI ALU ceiling (dual `vpdpbusd` + `vpaddd`, 256 B/iter): **`156.18 GB/s`** (`30.65 B/cyc` @ 5.096 GHz).
  - Memory read ceiling: L1d `245.9 GB/s` (16 KiB), L2 `141.7–147.2 GB/s` (64–256 KiB), L2/L3 `127.7 GB/s` (1 MiB), L3 3D V-Cache `115.0 GB/s` (16 MiB), DRAM `44.9–56.9 GB/s` (256 MiB).
  - `slide_hash` 128 KiB L2 in-place R+W + `vpsubusw` ceiling: **`906.3 ns`** (`144.63 GB/s arr` = `289.26 GB/s` total R+W).
- **Achieved Native C Floor (`perf/adler32-slide-hash-opt-floor`):**
  - `adler32` AVX-512 VNNI (runtime-dispatched, Clang / GCC): **`145.66 / 134.62 GB/s`** at 16 KiB (**93.3% / 86.2% of VNNI ALU roof**), **`142.52 / 136.06 GB/s`** at 256 KiB (**96.8% / 92.4% of L2 roof**), **`123.19 / 120.82 GB/s`** at 1 MiB (**96.5% / 94.6% of L2/L3 roof**), **`119.31 / 119.01 GB/s`** at 16 MiB (**~100% of L3 3D V-Cache roof**); AVX-512 BW non-VNNI fallback `70.5–76.1 GB/s`.
  - `adler32` Scalar `OFF` 2× SWAR (`len >= 128`, 1× SWAR for `32..127`): **`14.8–15.2 GB/s`** on both GCC and Clang (zero small-buffer regression).
  - `slide_hash` AVX-512 (runtime-dispatched 4× `vpsubusw`, 128 KiB): **`922.7 ns` (`142.06 GB/s arr`, 98.2% of L2 floor)** on Clang and **`927.4 ns` (`141.33 GB/s arr`, 97.7% of L2 floor)** on GCC.
  - `crc32` (`ENABLE_SIMD_AVX512=ON` VPCLMULQDQ): **`77.1–77.5 GB/s`** (16 KiB, ~99.8% of Zen 4 `vpclmulqdq` compute floor); end-to-end 1 MiB `inflate` reaches **`2.13–2.18 GB/s`** with `adler32` reduced to `1.9–2.5%` of total runtime.
- **New Proved 0-Axiom Rattle AVX-512 `asm fn` Crates (on `rattle-opt`):**
  - `//opt_avx512:chromium_zlib_opt_avx512` (`slide_hash_avx512`, `#![total]`, 0 axioms, `0 ud2`): **`936.1–944.3 ns` (`138.80–140.01 GB/s arr`, 96.0–96.8% of L2 floor)**.
  - `//opt_avx512_adler:chromium_zlib_opt_avx512_adler` (`adler32_vnni_batch256` + `adler32_avx512_vnni`, `#![total]`, 0 axioms, `0 ud2`): **`133.90 GB/s` (16 KiB), `133.77 GB/s` (64 KiB, 94.4% L2 floor), `138.75 GB/s` (256 KiB, 94.2% L2 floor), `114.66 GB/s` (1 MiB), `109.63 GB/s` (16 MiB, 95.3% L3 floor)**.
  - Verified by `//bench_avx512:bench_avx512` (`proved = True`, `o3 = True`, `whole_program = True`, 0 axioms), 5/5 Rattle + native C planted-bug rejections, ASan+UBSan across all 4 runtime fallback tiers, ARM64 QEMU (`OFF` + `NEON`), and WASM32-WASI compile checks.
