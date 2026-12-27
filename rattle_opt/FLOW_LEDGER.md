# Flow Ledger — `mechanize-work/chromium-zlib`

- **Base upstream commit:** `73248c8` (`[zlib][build] Fix zlib_symbols_visible on windows`)
- **Host CPU:** AMD Ryzen 9 7900X3D 12-Core Processor (x86-64, SSE2/SSSE3/SSE4.2/PCLMUL/AVX2/AVX-512)
- **Host Compilers & Tools:** GCC 16.2.1 (`20260810`), Clang 23.1.5, Zig 0.17.1, QEMU `qemu-aarch64-static` 11.1.3, Bazel 9.3.1, Rattle (`$RATTLE_DSP=/home/offlineartisan/rattle`)

---

## Step 1: Target Sheet, Oracle & Shipped Baseline

- **License Audit:** Root `LICENSE` is Zlib; Chromium-added SIMD/CPU files (`adler32_simd.*`, `cpu_features.*`, `slide_hash_simd.h`, `chromeconf.h`) are BSD-3-Clause. Fully permissive; zero copyleft boundaries.
- **Jev proof match:** Ran `jev_proof_match.py match adler32.c`; script errored (`failed to locate body for pub fn load_f64x4` in `dsp_core/src/lib.rt`). Inspected `$RATTLE_DSP/proofs/dsp_core/src/lib.rt` directly: contains float DSP, Morton codes, xorshift64, and `load_u32x8`/`store_u32x8`; no Adler-32 or saturating-u16 `slide_hash` kernels exist in `dsp_core`.
- **Frozen Oracle (`rattle_opt/oracle/oracle_golden.json`):**
  - Contract: **Regime A (Exact integer / 0 LSB drift)**.
  - 256 Adler-32 cases (lengths `0, 1, 15, 16, 31, 32, 63, 64, 127, 128, 5551, 5552, 5553, 5554, 11104, 65536, 1048576` × patterns `zero, ff, prng, ramp` × seeds `0x00000001, 0x00000000, 0xFFF0FFF0, 0x12345678`):
    - SHA-256: `8eac2de953c3864d...` (verified 0-bit diff across Python reference, upstream CMake `OFF`, and upstream CMake `ON`).
  - 310 unaligned Adler-32 cases (offsets `+1..+31` × lengths `1, 15, 31, 32, 63, 64, 127, 128, 5552, 5553`, seed `0xFFF0FFF0`):
    - SHA-256: `61c9990ca001788d...` (verified 0-bit diff across Python reference, upstream `OFF`, and upstream `ON`).
  - 3 `slide_hash` tables (`(256, 256)`, `(1024, 2048)`, `(32768, 32768)` with edge values `0, 1, wsize-1, wsize, wsize+1, 65535` + PRNG):
    - SHA-256: `1f4472f5aede6838...`.
- **Upstream Defects Found:** None (0/566 Adler-32 cases differ from exact RFC 1950 integer reference).

### Initial Shipped Baseline (Pinned CPU-0, 25 rounds after 5 warmups)

- **Adler-32 (`adler32_z`):**
  - GCC 16.2.1 `-O3` Default (`ENABLE_SIMD_OPTIMIZATIONS=OFF`): `2.84 GB/s` (32B), `3.35 GB/s` (64B), `4.14 GB/s` (256B), `4.47 GB/s` (4KB), `4.40 GB/s` (16KB), `4.27 GB/s` (64KB), `4.23 GB/s` (1MB).
  - GCC 16.2.1 `-O3` SIMD (`ENABLE_SIMD_OPTIMIZATIONS=ON`, SSSE3): `2.81 GB/s` (32B), `10.28 GB/s` (64B), `26.11 GB/s` (256B), `39.14 GB/s` (4KB), `40.18 GB/s` (16KB), `38.77 GB/s` (64KB), `35.50 GB/s` (1MB).
  - Clang 23.1.5 `-O3` Default (`ENABLE_SIMD_OPTIMIZATIONS=OFF`): `3.30 GB/s` (32B), `3.86 GB/s` (64B), `4.54 GB/s` (256B), `4.74 GB/s` (4KB), `4.90 GB/s` (16KB), `4.95 GB/s` (64KB), `4.94 GB/s` (1MB).
  - Clang 23.1.5 `-O3` SIMD (`ENABLE_SIMD_OPTIMIZATIONS=ON`, SSSE3): `3.21 GB/s` (32B), `10.63 GB/s` (64B), `25.43 GB/s` (256B), `39.10 GB/s` (4KB), `39.74 GB/s` (16KB), `39.09 GB/s` (64KB), `40.65 GB/s` (1MB).
- **`slide_hash` (32768 + 32768 `uint16_t` = 128 KB):**
  - GCC 16.2.1 `-O3`: scalar backward loop `6742.5 ns`, SSE2 SIMD `1824.6 ns`.
  - Clang 23.1.5 `-O3`: scalar backward loop `2766.7 ns`, SSE2 SIMD `1735.7 ns`.

---

## Step 2 & 3: Rattle Proofs (`rattle-base`, `rattle-opt`)
*(To be recorded after Bazel proof verification)*

## Step 4: Native C Backport & Multi-Target Verification
*(To be recorded after clean topic branch verification)*
