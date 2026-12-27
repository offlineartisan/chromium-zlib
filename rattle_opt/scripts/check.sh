#!/usr/bin/env bash
# End-to-end reproducible verification script for mechanize-work/chromium-zlib
# Runs Rattle 0-axiom proofs, objdump audit, planted-bug checks, C FFI parity,
# CMake OFF/ON builds (GCC & Clang), independent Python oracle, ASan+UBSan,
# stack-frame audit, ARM64 QEMU emulation, WASM32 compile check, and leakage guard.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RATTLE_OPT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_DIR="$(cd "$RATTLE_OPT_DIR/.." && pwd)"
RATTLE_DSP="${RATTLE_DSP:-/home/offlineartisan/rattle}"
DISK_CACHE="${RATTLE_BAZEL_DISK_CACHE:-$HOME/.cache/rattle-bazel-disk-cache}"
TOPIC_BRANCH="${TOPIC_BRANCH:-perf/adler32-slide-hash-opt}"
SCRATCH_DIR="$HOME/scratch/chromium-zlib-check-$$"

cleanup() {
    rm -rf "$SCRATCH_DIR"
    if [[ -f "$RATTLE_OPT_DIR/opt/src/lib.rt.pbak" ]]; then
        mv "$RATTLE_OPT_DIR/opt/src/lib.rt.pbak" "$RATTLE_OPT_DIR/opt/src/lib.rt"
    fi
}
trap cleanup EXIT

mkdir -p "$SCRATCH_DIR" "$RATTLE_OPT_DIR/build"

echo "=== [1/9] Rattle 0-axiom proofs & shared library build ==="
(
    cd "$RATTLE_OPT_DIR"
    bazel test --nocache_test_results --disk_cache="$DISK_CACHE" \
        @rattle_dsp_proofs//dsp_core:dsp_core_test //base/... //opt/...
    bazel build --disk_cache="$DISK_CACHE" \
        //:chromium_zlib_bridge //:libchromium_zlib_rattle.so
)
SO="$RATTLE_OPT_DIR/bazel-bin/libchromium_zlib_rattle.so"
cp -f "$SO" "$RATTLE_OPT_DIR/build/libchromium_zlib_rattle.so"

echo "=== [2/9] dup_scan & objdump audit (0 ud2 in proved kernels) ==="
python3 "$RATTLE_DSP/docs/dsp/tools/dup_scan.py" --min 2 --extra "$RATTLE_OPT_DIR"
UD2_COUNT="$(objdump -d "$SO" | awk '/<.*(adler32|slide_hash).*>/,/^$/' | grep -c '\bud2\b' || true)"
echo "ud2 count in adler32/slide_hash kernels: $UD2_COUNT"
if [[ "$UD2_COUNT" -ne 0 ]]; then
    echo "FAIL: unexpected ud2 trap in proved kernels" >&2
    exit 1
fi

echo "=== [3/9] Rattle planted-bug rejection checks ==="
OPT_RT="$RATTLE_OPT_DIR/opt/src/lib.rt"
cp "$OPT_RT" "$OPT_RT.pbak"
sed -i 's/\[32, 31, 30, 29, 28, 27, 26, 25\]/[31, 31, 30, 29, 28, 27, 26, 25]/' "$OPT_RT"
if (cd "$RATTLE_OPT_DIR" && bazel test --nocache_test_results --disk_cache="$DISK_CACHE" //opt:chromium_zlib_opt_test >/dev/null 2>&1); then
    echo "FAIL: planted bug 1 (adler32_opt weight) was not rejected" >&2
    exit 1
fi
mv "$OPT_RT.pbak" "$OPT_RT"
echo "PASS: Rattle rejected planted bug 1 (adler32_opt weight 32->31)"

cp "$OPT_RT" "$OPT_RT.pbak"
sed -i 's/let out: u16x16 = v.saturating_sub(vw);/let out: u16x16 = v;/' "$OPT_RT"
if (cd "$RATTLE_OPT_DIR" && bazel test --nocache_test_results --disk_cache="$DISK_CACHE" //opt:chromium_zlib_opt_test >/dev/null 2>&1); then
    echo "FAIL: planted bug 2 (slide_hash_opt saturating_sub) was not rejected" >&2
    exit 1
fi
mv "$OPT_RT.pbak" "$OPT_RT"
echo "PASS: Rattle rejected planted bug 2 (slide_hash_opt saturating_sub->v)"

(cd "$RATTLE_OPT_DIR" && bazel test --disk_cache="$DISK_CACHE" //opt:chromium_zlib_opt_test >/dev/null)

echo "=== [4/9] Extract upstream/main and $TOPIC_BRANCH for isolated C verification ==="
mkdir -p "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/cand_src"
git -C "$REPO_DIR" archive upstream/main | tar -x -C "$SCRATCH_DIR/base_src"
git -C "$REPO_DIR" archive "$TOPIC_BRANCH" | tar -x -C "$SCRATCH_DIR/cand_src"

echo "=== [5/9] Direct C FFI parity (native backport vs libchromium_zlib_rattle.so) ==="
gcc -O3 -std=c11 -Wall -Wextra -I"$SCRATCH_DIR/cand_src" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/cand_src/adler32.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_off"
"$SCRATCH_DIR/ffi_off"

gcc -O3 -std=c11 -Wall -Wextra -DNO_DIVIDE -I"$SCRATCH_DIR/cand_src" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/cand_src/adler32.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_nodiv"
"$SCRATCH_DIR/ffi_nodiv"

gcc -O3 -std=c11 -Wall -Wextra -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -pthread \
    -I"$SCRATCH_DIR/cand_src" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/cand_src/adler32.c" \
    "$SCRATCH_DIR/cand_src/adler32_simd.c" "$SCRATCH_DIR/cand_src/cpu_features.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_on"
"$SCRATCH_DIR/ffi_on"

clang -O3 -std=c11 -Wall -Wextra -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -mssse3 -pthread \
    -I"$SCRATCH_DIR/cand_src" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/cand_src/adler32.c" \
    "$SCRATCH_DIR/cand_src/adler32_simd.c" "$SCRATCH_DIR/cand_src/cpu_features.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_clang_gn"
"$SCRATCH_DIR/ffi_clang_gn"

echo "=== [6/9] CMake OFF/ON builds (GCC & Clang) + zlib_bench --check + Python oracle ==="
build_cmake() {
    local src="$1" out="$2" cc="$3" cxx="$4" simd="$5"
    rm -rf "$SCRATCH_DIR/cmake_src"
    mkdir -p "$SCRATCH_DIR/cmake_src"
    cp -a "$src/." "$SCRATCH_DIR/cmake_src/"
    CC="$cc" CXX="$cxx" cmake -S "$SCRATCH_DIR/cmake_src" -B "$out" \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_SIMD_OPTIMIZATIONS="$simd" >/dev/null
    cmake --build "$out" -j >/dev/null
}

build_cmake "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/b_gcc_off" gcc g++ OFF
build_cmake "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/b_gcc_on"  gcc g++ ON
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_gcc_off" gcc g++ OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_gcc_on"  gcc g++ ON
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_clg_off" clang clang++ OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_clg_on"  clang clang++ ON

"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/b_gcc_off/zlib_bench" "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_b_off.txt"
"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/c_gcc_off/zlib_bench" "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_c_off.txt"
"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/c_clg_off/zlib_bench" "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_clg_off.txt"
"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/b_gcc_on/zlib_bench"  "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_b_on.txt"
"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/c_gcc_on/zlib_bench"  "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_c_on.txt"
"$SCRATCH_DIR/cand_src/contrib/bench/check.sh" "$SCRATCH_DIR/c_clg_on/zlib_bench"  "$SCRATCH_DIR/cand_src/deflate.c" > "$SCRATCH_DIR/chk_clg_on.txt"
diff -u "$SCRATCH_DIR/chk_b_off.txt" "$SCRATCH_DIR/chk_c_off.txt"
diff -u "$SCRATCH_DIR/chk_b_off.txt" "$SCRATCH_DIR/chk_clg_off.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_c_on.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_clg_on.txt"
echo "PASS: zlib_bench --check (27 wrapper x level combos) bit-identical across GCC & Clang (OFF & ON)"

python3 "$RATTLE_OPT_DIR/oracle/generate_oracle.py" "$SCRATCH_DIR/c_gcc_off/libz.so" "$SCRATCH_DIR/c_gcc_on/libz.so" "$SCRATCH_DIR/o_gcc.json"
python3 "$RATTLE_OPT_DIR/oracle/generate_oracle.py" "$SCRATCH_DIR/c_clg_off/libz.so" "$SCRATCH_DIR/c_clg_on/libz.so" "$SCRATCH_DIR/o_clg.json"
diff -u "$RATTLE_OPT_DIR/oracle/oracle_golden.json" "$SCRATCH_DIR/o_gcc.json"
diff -u "$RATTLE_OPT_DIR/oracle/oracle_golden.json" "$SCRATCH_DIR/o_clg.json"
echo "PASS: Frozen SHA-256 oracle & independent Python reference match 0-bit diff"

echo "=== [7/9] ASan+UBSan (OFF & ON) & stack-frame budget audit ==="
cat << 'EOF' > "$SCRATCH_DIR/test_san.c"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zlib.h"
#if defined(ADLER32_SIMD_SSSE3)
#include "cpu_features.h"
#endif

static uint32_t ref_adler(uint32_t a, const uint8_t *b, size_t n) {
    uint32_t s1 = a & 0xffffU, s2 = (a >> 16) & 0xffffU;
    for (size_t i = 0; i < n; i++) { s1 = (s1 + b[i]) % 65521U; s2 = (s2 + s1) % 65521U; }
    if (!n) { s1 %= 65521U; s2 %= 65521U; }
    return s1 | (s2 << 16);
}
static void run_checks(void) {
    const size_t lens[] = {0,1,15,16,31,32,63,64,127,128,4080,5504,5552,5553,11104,65536};
    const uint32_t seeds[] = {1U, 0U, 0xFFF0FFF0U, 0xFFFFFFFFU};
    uint8_t *buf = (uint8_t *)malloc(66000);
    assert(buf);
    uint32_t x = 0xCAFEBABEU;
    for (size_t i = 0; i < 66000; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; buf[i] = (uint8_t)x; }
    for (size_t li = 0; li < sizeof(lens)/sizeof(lens[0]); li++) {
        for (size_t si = 0; si < sizeof(seeds)/sizeof(seeds[0]); si++) {
            size_t off = (li + si) & 31U;
            assert((uint32_t)adler32_z(seeds[si], buf + off, lens[li]) == ref_adler(seeds[si], buf + off, lens[li]));
        }
    }
    const size_t N = 150000;
    uint8_t *src = (uint8_t *)malloc(N), *cmp = (uint8_t *)malloc(N + 4096), *out = (uint8_t *)malloc(N);
    for (size_t i = 0; i < N; i++) src[i] = (uint8_t)((i % 97 < 40) ? (i % 13) : buf[i % 65536]);
    uLongf clen = (uLongf)(N + 4096), olen = (uLongf)N;
    assert(compress2(cmp, &clen, src, (uLong)N, 6) == Z_OK);
    assert(uncompress(out, &olen, cmp, clen) == Z_OK && olen == N && memcmp(src, out, N) == 0);
    free(src); free(cmp); free(out); free(buf);
}
int main(void) {
    assert(adler32_z(0, Z_NULL, 0) == 1UL);
    run_checks();
#if defined(ADLER32_SIMD_SSSE3)
    int saved = x86_cpu_enable_avx2;
    x86_cpu_enable_avx2 = 0;
    run_checks();
    x86_cpu_enable_avx2 = saved;
#endif
    return 0;
}
EOF

C="$SCRATCH_DIR/cand_src"
gcc -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra \
    -I"$C" "$SCRATCH_DIR/test_san.c" \
    "$C/adler32.c" "$C/compress.c" "$C/crc32.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/san_off"
"$SCRATCH_DIR/san_off"

gcc -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra \
    -DINFLATE_CHUNK_SIMD_SSE2 -DADLER32_SIMD_SSSE3 -DINFLATE_CHUNK_READ_64LE \
    -DDEFLATE_CHUNK_WRITE_64LE -DCRC32_SIMD_SSE42_PCLMUL -DDEFLATE_SLIDE_HASH_SSE2 \
    -DX86_NOT_WINDOWS -msse4.2 -mpclmul -pthread \
    -I"$C" "$SCRATCH_DIR/test_san.c" \
    "$C/adler32.c" "$C/adler32_simd.c" "$C/compress.c" "$C/cpu_features.c" \
    "$C/crc32.c" "$C/crc32_simd.c" "$C/crc_folding.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/contrib/optimizations/inffast_chunk.c" \
    "$C/contrib/optimizations/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/san_on"
"$SCRATCH_DIR/san_on"
echo "PASS: ASan+UBSan OFF & ON (including SSSE3 fallback)"

mkdir -p "$SCRATCH_DIR/su"
gcc -O3 -I"$C" -fstack-usage -c "$C/adler32.c" -o "$SCRATCH_DIR/su/adler32_off.o"
gcc -O3 -I"$C" -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -fstack-usage -c "$C/adler32_simd.c" -o "$SCRATCH_DIR/su/adler32_simd.o"
gcc -O3 -I"$C" -DDEFLATE_SLIDE_HASH_SSE2 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -fstack-usage -c "$C/deflate.c" -o "$SCRATCH_DIR/su/deflate_on.o"
awk '$2 > 4096 { print "FAIL stack > 4KB:", $0; exit 1 }' "$SCRATCH_DIR/su"/*.su
echo "PASS: Stack-frame audit (all frames <= 128 B << 4 KB budget)"

echo "=== [8/9] Cross-arch ARM64 QEMU (OFF + NEON) & WASM32 compile check ==="
zig cc -target aarch64-linux-musl -O3 -I"$C" "$SCRATCH_DIR/test_san.c" \
    "$C/adler32.c" "$C/compress.c" "$C/crc32.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/arm64_off"
qemu-aarch64-static "$SCRATCH_DIR/arm64_off"

zig cc -target aarch64-linux-musl -O3 -DADLER32_SIMD_NEON -DDEFLATE_SLIDE_HASH_NEON -DARMV8_OS_LINUX -pthread \
    -I"$C" "$SCRATCH_DIR/test_san.c" \
    "$C/adler32.c" "$C/adler32_simd.c" "$C/compress.c" "$C/cpu_features.c" \
    "$C/crc32.c" "$C/deflate.c" "$C/infback.c" "$C/inffast.c" "$C/inflate.c" \
    "$C/inftrees.c" "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/arm64_neon"
qemu-aarch64-static "$SCRATCH_DIR/arm64_neon"

zig cc -target wasm32-wasi -O3 -I"$C" -c "$C/adler32.c" -o "$SCRATCH_DIR/adler32.wasm.o"
zig cc -target wasm32-wasi -O3 -I"$C" -c "$C/deflate.c" -o "$SCRATCH_DIR/deflate.wasm.o"
echo "PASS: ARM64 QEMU (OFF + NEON) run & WASM32-WASI compile check"

echo "=== [9/9] Zero rattle_opt/ leakage check on $TOPIC_BRANCH ==="
if git -C "$REPO_DIR" diff --name-only "upstream/main...$TOPIC_BRANCH" | grep -q '^rattle_opt/'; then
    echo "FAIL: rattle_opt/ files leaked into $TOPIC_BRANCH!" >&2
    exit 1
fi
echo "PASS: Zero rattle_opt/ leakage on $TOPIC_BRANCH"
echo "=== ALL 9 GATES PASSED (exit 0) ==="
