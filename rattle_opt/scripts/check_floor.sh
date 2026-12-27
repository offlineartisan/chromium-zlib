#!/usr/bin/env bash
# End-to-end reproducible verification script for mechanize-work/chromium-zlib
# Hardware Performance Floor study (`perf/adler32-slide-hash-opt-floor` + `rattle-opt`).
# Runs Rattle 0-axiom AVX-512 & AVX2 proofs, objdump & ud2 audits, Rattle + native C
# planted-bug checks, C FFI parity, CMake OFF/ON/AVX512 builds (GCC & Clang),
# zlib_bench --check (27 combos), frozen SHA-256 oracle, ASan+UBSan across all 4
# runtime fallback tiers, stack-frame & binary-size/nm audits, ARM64 QEMU + WASM32
# cross-arch checks, and strict branch/rattle boundary guards.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RATTLE_OPT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_DIR="$(cd "$RATTLE_OPT_DIR/.." && pwd)"
RATTLE_DSP="${RATTLE_DSP:-/home/offlineartisan/rattle}"
DISK_CACHE="${RATTLE_BAZEL_DISK_CACHE:-$HOME/.cache/rattle-bazel-disk-cache}"
FLOOR_BRANCH="${FLOOR_BRANCH:-perf/adler32-slide-hash-opt-floor}"
PR_BRANCH="${PR_BRANCH:-perf/adler32-slide-hash-opt}"
EXPECTED_PR_SHA="cb74c535e9815d90613deba7d8f0ffe9bb82d5a1"
SCRATCH_DIR="$HOME/scratch/chromium-zlib-floor-check-$$"

cleanup() {
    rm -rf "$SCRATCH_DIR"
    for f in "$RATTLE_OPT_DIR/opt_avx512/src/lib.rt" "$RATTLE_OPT_DIR/opt_avx512_adler/src/lib.rt"; do
        if [[ -f "$f.pbak" ]]; then
            mv "$f.pbak" "$f"
        fi
    done
}
trap cleanup EXIT

mkdir -p "$SCRATCH_DIR" "$RATTLE_OPT_DIR/build"

echo "=== [1/9] Rattle 0-axiom proofs (AVX2 + AVX-512 asm fn) & verdict builds ==="
(
    cd "$RATTLE_OPT_DIR"
    bazel test --nocache_test_results --disk_cache="$DISK_CACHE" \
        @rattle_dsp_proofs//dsp_core:dsp_core_test \
        //base/... //opt/... //opt_avx512/... //opt_avx512_adler/...
    bazel build --disk_cache="$DISK_CACHE" \
        //:chromium_zlib_bridge //:libchromium_zlib_rattle.so //bench_avx512:bench_avx512
)
SO="$RATTLE_OPT_DIR/bazel-bin/libchromium_zlib_rattle.so"
BIN512="$RATTLE_OPT_DIR/bazel-bin/bench_avx512/bench_avx512"
cp -f "$SO" "$RATTLE_OPT_DIR/build/libchromium_zlib_rattle.so"

echo "=== [2/9] dup_scan & objdump audit (0 ud2 + real ZMM instructions) ==="
python3 "$RATTLE_DSP/docs/dsp/tools/dup_scan.py" --min 2 --extra "$RATTLE_OPT_DIR"
UD2_SO="$(objdump -d "$SO" | awk '/<.*(adler32|slide_hash).*>/,/^$/' | grep -c '\bud2\b' || true)"
echo "ud2 count in libchromium_zlib_rattle.so kernels: $UD2_SO"
[[ "$UD2_SO" -eq 0 ]] || { echo "FAIL: ud2 in .so" >&2; exit 1; }

for fn in \
    "chromium_zlib_opt_avx512::slide_hash_avx512::asm-code" \
    "chromium_zlib_opt_avx512_adler::adler32_vnni_batch256::asm-code" \
    "chromium_zlib_opt_avx512_adler::adler32_avx512_vnni"; do
    cnt="$(objdump -d "$BIN512" | awk -v f="<$fn>:" '$0 ~ f{p=1} p{print} p && /^$/{exit}' | grep -c '\bud2\b' || true)"
    echo "ud2 count in $fn: $cnt"
    [[ "$cnt" -eq 0 ]] || { echo "FAIL: ud2 in $fn" >&2; exit 1; }
done
VPSUB_CNT="$(objdump -d "$BIN512" | awk '/<chromium_zlib_opt_avx512::slide_hash_avx512::asm-code>:/,/^$/' | grep -c 'vpsubusw.*%zmm' || true)"
VPDP_CNT="$(objdump -d "$BIN512" | awk '/<chromium_zlib_opt_avx512_adler::adler32_vnni_batch256::asm-code>:/,/^$/' | grep -c 'vpdpbusd.*%zmm' || true)"
echo "Emitted AVX-512 instructions: vpsubusw_zmm=$VPSUB_CNT vpdpbusd_zmm=$VPDP_CNT"
[[ "$VPSUB_CNT" -ge 5 && "$VPDP_CNT" -ge 8 ]] || { echo "FAIL: missing ZMM instructions" >&2; exit 1; }

echo "=== [3/9] Planted-bug rejection checks (Rattle AVX-512 + Native C Floor) ==="
SLIDE_RT="$RATTLE_OPT_DIR/opt_avx512/src/lib.rt"
cp "$SLIDE_RT" "$SLIDE_RT.pbak"
sed -i 's/add r10 (imm 256)/add r10 (imm 192)/' "$SLIDE_RT"
if (cd "$RATTLE_OPT_DIR" && bazel test --disk_cache="$DISK_CACHE" //opt_avx512/... >/dev/null 2>&1); then
    echo "FAIL: Rattle planted bug 1 (slide_hash_avx512 step 256->192) not rejected" >&2; exit 1
fi
mv "$SLIDE_RT.pbak" "$SLIDE_RT"
echo "PASS: Rattle rejected planted bug 1 (slide_hash_avx512 step 256->192)"

ADLER_RT="$RATTLE_OPT_DIR/opt_avx512_adler/src/lib.rt"
cp "$ADLER_RT" "$ADLER_RT.pbak"
sed -i 's/vpslld zmm10 zmm10 6/vpslld zmm10 zmm10 5/' "$ADLER_RT"
if (cd "$RATTLE_OPT_DIR" && bazel test --disk_cache="$DISK_CACHE" //opt_avx512_adler/... >/dev/null 2>&1); then
    echo "FAIL: Rattle planted bug 2 (adler32_vnni_batch256 vpslld 6->5) not rejected" >&2; exit 1
fi
mv "$ADLER_RT.pbak" "$ADLER_RT"
echo "PASS: Rattle rejected planted bug 2 (adler32_vnni_batch256 vpslld 6->5)"
(cd "$RATTLE_OPT_DIR" && bazel test --disk_cache="$DISK_CACHE" //opt_avx512/... //opt_avx512_adler/... >/dev/null)

echo "=== [4/9] Extract upstream/main and $FLOOR_BRANCH + Direct C FFI parity ==="
mkdir -p "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/pb_src"
git -C "$REPO_DIR" archive upstream/main | tar -x -C "$SCRATCH_DIR/base_src"
git -C "$REPO_DIR" archive "$FLOOR_BRANCH" | tar -x -C "$SCRATCH_DIR/cand_src"
C="$SCRATCH_DIR/cand_src"

gcc -O3 -std=c11 -Wall -Wextra -I"$C" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$C/adler32.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_off"
"$SCRATCH_DIR/ffi_off"

gcc -O3 -std=c11 -Wall -Wextra -DNO_DIVIDE -I"$C" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$C/adler32.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_nodiv"
"$SCRATCH_DIR/ffi_nodiv"

gcc -O3 -std=c11 -Wall -Wextra -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -pthread \
    -I"$C" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$C/adler32.c" "$C/adler32_simd.c" "$C/cpu_features.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_on"
"$SCRATCH_DIR/ffi_on"

clang -O3 -std=c11 -Wall -Wextra -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -mssse3 -pthread \
    -I"$C" -I"$RATTLE_OPT_DIR/include" \
    "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$C/adler32.c" "$C/adler32_simd.c" "$C/cpu_features.c" \
    -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
    -o "$SCRATCH_DIR/ffi_clang_gn"
"$SCRATCH_DIR/ffi_clang_gn"

# Native C planted-bug checks on isolated scratch copy
run_c_pb_adler() {
    local desc="$1" mode="$2" file="$3" pat="$4"
    rm -rf "$SCRATCH_DIR/pb_src" && mkdir -p "$SCRATCH_DIR/pb_src"
    cp -a "$C/." "$SCRATCH_DIR/pb_src/"
    sed -i "$pat" "$SCRATCH_DIR/pb_src/$file"
    if cmp -s "$C/$file" "$SCRATCH_DIR/pb_src/$file"; then
        echo "FAIL: planted bug sed pattern did not match in $file ($desc)" >&2; exit 1
    fi
    if [[ "$mode" == "OFF" ]]; then
        gcc -O3 -std=c11 -I"$SCRATCH_DIR/pb_src" -I"$RATTLE_OPT_DIR/include" \
            "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/pb_src/adler32.c" \
            -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
            -o "$SCRATCH_DIR/pb_bin"
    else
        gcc -O3 -std=c11 -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -pthread \
            -I"$SCRATCH_DIR/pb_src" -I"$RATTLE_OPT_DIR/include" \
            "$RATTLE_OPT_DIR/c_harness/test_rattle_ffi.c" "$SCRATCH_DIR/pb_src/adler32.c" \
            "$SCRATCH_DIR/pb_src/adler32_simd.c" "$SCRATCH_DIR/pb_src/cpu_features.c" \
            -L"$RATTLE_OPT_DIR/build" -Wl,-rpath,"$RATTLE_OPT_DIR/build" -lchromium_zlib_rattle \
            -o "$SCRATCH_DIR/pb_bin"
    fi
    if "$SCRATCH_DIR/pb_bin" >/dev/null 2>&1; then
        echo "FAIL: Native C planted bug ($desc) was not caught!" >&2; exit 1
    fi
    echo "PASS: Native C planted bug caught ($desc)"
}

run_c_pb_adler "adler32.c 2x SWAR weight 32->31" OFF adler32.c 's/32UL \* (unsigned long)(ev0 & 0xffffU)/31UL * (unsigned long)(ev0 \& 0xffffU)/'
run_c_pb_adler "adler32_simd.c VNNI w64 weight 0x40->0x3f" ON adler32_simd.c 's/0x3d3e3f40/0x3d3e3f3f/'

# Planted bug on slide_hash_avx512 (_mm512_subs_epu16 -> _mm512_sub_epi16)
rm -rf "$SCRATCH_DIR/pb_src" && mkdir -p "$SCRATCH_DIR/pb_src"
cp -a "$C/." "$SCRATCH_DIR/pb_src/"
sed -i 's/_mm512_subs_epu16/_mm512_sub_epi16/g' "$SCRATCH_DIR/pb_src/slide_hash_simd.h"
if cmp -s "$C/slide_hash_simd.h" "$SCRATCH_DIR/pb_src/slide_hash_simd.h"; then
    echo "FAIL: planted bug sed pattern did not match in slide_hash_simd.h" >&2; exit 1
fi
gcc -O3 -DDEFLATE_SLIDE_HASH_SSE2 -DX86_NOT_WINDOWS -DADLER32_SIMD_SSSE3 -msse4.2 -mpclmul -pthread \
    -I"$SCRATCH_DIR/pb_src" "$RATTLE_OPT_DIR/bench_roofline/bench_slide_c.c" \
    "$SCRATCH_DIR/pb_src/cpu_features.c" "$SCRATCH_DIR/pb_src/adler32.c" \
    "$SCRATCH_DIR/pb_src/adler32_simd.c" "$SCRATCH_DIR/pb_src/crc32.c" \
    "$SCRATCH_DIR/pb_src/trees.c" "$SCRATCH_DIR/pb_src/zutil.c" \
    -o "$SCRATCH_DIR/pb_slide"
if ( "$SCRATCH_DIR/pb_slide" pb ) >/dev/null 2>&1; then
    echo "FAIL: Native C planted bug (slide_hash_avx512 subs->sub) was not caught!" >&2; exit 1
fi
echo "PASS: Native C planted bug caught (slide_hash_avx512 _mm512_subs_epu16 -> _mm512_sub_epi16)"

echo "=== [5/9] CMake OFF/ON/AVX512 builds (GCC & Clang) + zlib_bench --check + Python oracle ==="
build_cmake() {
    local src="$1" out="$2" cc="$3" cxx="$4" simd="$5" avx512="$6"
    rm -rf "$SCRATCH_DIR/cmake_src"
    mkdir -p "$SCRATCH_DIR/cmake_src"
    cp -a "$src/." "$SCRATCH_DIR/cmake_src/"
    CC="$cc" CXX="$cxx" cmake -S "$SCRATCH_DIR/cmake_src" -B "$out" \
        -DCMAKE_BUILD_TYPE=Release \
        -DENABLE_SIMD_OPTIMIZATIONS="$simd" \
        -DENABLE_SIMD_AVX512="$avx512" >/dev/null
    cmake --build "$out" -j >/dev/null
}

build_cmake "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/b_gcc_off" gcc   g++     OFF OFF
build_cmake "$SCRATCH_DIR/base_src" "$SCRATCH_DIR/b_gcc_on"  gcc   g++     ON  OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_gcc_off" gcc   g++     OFF OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_gcc_on"  gcc   g++     ON  OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_gcc_512" gcc   g++     ON  ON
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_clg_off" clang clang++ OFF OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_clg_on"  clang clang++ ON  OFF
build_cmake "$SCRATCH_DIR/cand_src" "$SCRATCH_DIR/c_clg_512" clang clang++ ON  ON

"$C/contrib/bench/check.sh" "$SCRATCH_DIR/b_gcc_off/zlib_bench" "$C/deflate.c" > "$SCRATCH_DIR/chk_b_off.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_gcc_off/zlib_bench" "$C/deflate.c" > "$SCRATCH_DIR/chk_c_off.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_clg_off/zlib_bench" "$C/deflate.c" > "$SCRATCH_DIR/chk_clg_off.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/b_gcc_on/zlib_bench"  "$C/deflate.c" > "$SCRATCH_DIR/chk_b_on.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_gcc_on/zlib_bench"  "$C/deflate.c" > "$SCRATCH_DIR/chk_c_on.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_clg_on/zlib_bench"  "$C/deflate.c" > "$SCRATCH_DIR/chk_clg_on.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_gcc_512/zlib_bench" "$C/deflate.c" > "$SCRATCH_DIR/chk_c_512.txt"
"$C/contrib/bench/check.sh" "$SCRATCH_DIR/c_clg_512/zlib_bench" "$C/deflate.c" > "$SCRATCH_DIR/chk_clg_512.txt"
diff -u "$SCRATCH_DIR/chk_b_off.txt" "$SCRATCH_DIR/chk_c_off.txt"
diff -u "$SCRATCH_DIR/chk_b_off.txt" "$SCRATCH_DIR/chk_clg_off.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_c_on.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_clg_on.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_c_512.txt"
diff -u "$SCRATCH_DIR/chk_b_on.txt"  "$SCRATCH_DIR/chk_clg_512.txt"
echo "PASS: zlib_bench --check (27/27 combos) bit-identical across GCC & Clang (OFF, ON, AVX512)"

python3 "$RATTLE_OPT_DIR/oracle/generate_oracle.py" "$SCRATCH_DIR/c_gcc_off/libz.so" "$SCRATCH_DIR/c_gcc_on/libz.so" "$SCRATCH_DIR/o_gcc.json"
python3 "$RATTLE_OPT_DIR/oracle/generate_oracle.py" "$SCRATCH_DIR/c_clg_off/libz.so" "$SCRATCH_DIR/c_clg_on/libz.so" "$SCRATCH_DIR/o_clg.json"
diff -u "$RATTLE_OPT_DIR/oracle/oracle_golden.json" "$SCRATCH_DIR/o_gcc.json"
diff -u "$RATTLE_OPT_DIR/oracle/oracle_golden.json" "$SCRATCH_DIR/o_clg.json"
echo "PASS: Frozen SHA-256 oracle matches 0-bit diff on GCC & Clang"

echo "=== [6/9] ASan+UBSan across ALL 4 runtime fallback tiers + 200KB roundtrip ==="
cat << 'EOF' > "$SCRATCH_DIR/test_san_tiers.c"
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

static void run_tier(const char *tag) {
    const size_t lens[] = {
        0, 1, 2, 15, 16, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257,
        511, 512, 513, 1024, 4080, 5504, 5552, 5553, 11104, 65535, 65536, 65537, 131327
    };
    const uint32_t seeds[] = {1U, 0U, 0xFFF0FFF0U, 0xFFFFFFFFU};
    uint8_t *rnd = (uint8_t *)malloc(131400);
    uint8_t *ff  = (uint8_t *)malloc(131400);
    assert(rnd && ff);
    uint32_t x = 0xCAFEBABEU;
    for (size_t i = 0; i < 131400; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; rnd[i] = (uint8_t)x; }
    memset(ff, 0xFF, 131400);

    for (size_t li = 0; li < sizeof(lens)/sizeof(lens[0]); li++) {
        for (size_t si = 0; si < sizeof(seeds)/sizeof(seeds[0]); si++) {
            size_t off = (li + si) & 63U;
            assert((uint32_t)adler32_z(seeds[si], rnd + off, lens[li]) == ref_adler(seeds[si], rnd + off, lens[li]));
            assert((uint32_t)adler32_z(seeds[si], ff + off, lens[li])  == ref_adler(seeds[si], ff + off, lens[li]));
        }
    }
    const size_t N = 204800;
    uint8_t *src = (uint8_t *)malloc(N), *cmp = (uint8_t *)malloc(N + 8192), *out = (uint8_t *)malloc(N);
    for (size_t i = 0; i < N; i++) src[i] = (uint8_t)((i % 97 < 40) ? (i % 13) : rnd[i % 65536]);
    uLongf clen = (uLongf)(N + 8192), olen = (uLongf)N;
    assert(compress2(cmp, &clen, src, (uLong)N, 6) == Z_OK);
    assert(uncompress(out, &olen, cmp, clen) == Z_OK && olen == N && memcmp(src, out, N) == 0);
    free(src); free(cmp); free(out); free(rnd); free(ff);
    printf("PASS ASan+UBSan tier: %s\n", tag);
}

int main(void) {
    assert(adler32_z(0, Z_NULL, 0) == 1UL);
#if defined(ADLER32_SIMD_SSSE3)
    int sv_vnni = x86_cpu_enable_avx512_vnni;
    int sv_bw   = x86_cpu_enable_avx512_bw;
    int sv_avx2 = x86_cpu_enable_avx2;
    run_tier("AVX512_VNNI");
    x86_cpu_enable_avx512_vnni = 0;
    run_tier("AVX512_BW_FALLBACK");
    x86_cpu_enable_avx512_bw = 0;
    run_tier("AVX2_FALLBACK");
    x86_cpu_enable_avx2 = 0;
    run_tier("SSSE3_SSE2_FALLBACK");
    x86_cpu_enable_avx512_vnni = sv_vnni;
    x86_cpu_enable_avx512_bw   = sv_bw;
    x86_cpu_enable_avx2        = sv_avx2;
#else
    run_tier("SCALAR_SWAR_OFF");
#endif
    return 0;
}
EOF

gcc -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra \
    -I"$C" "$SCRATCH_DIR/test_san_tiers.c" \
    "$C/adler32.c" "$C/compress.c" "$C/crc32.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/san_off"
"$SCRATCH_DIR/san_off"

gcc -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra \
    -DINFLATE_CHUNK_SIMD_SSE2 -DADLER32_SIMD_SSSE3 -DINFLATE_CHUNK_READ_64LE \
    -DDEFLATE_CHUNK_WRITE_64LE -DCRC32_SIMD_SSE42_PCLMUL -DDEFLATE_SLIDE_HASH_SSE2 \
    -DX86_NOT_WINDOWS -msse4.2 -mpclmul -pthread \
    -I"$C" "$SCRATCH_DIR/test_san_tiers.c" \
    "$C/adler32.c" "$C/adler32_simd.c" "$C/compress.c" "$C/cpu_features.c" \
    "$C/crc32.c" "$C/crc32_simd.c" "$C/crc_folding.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/contrib/optimizations/inffast_chunk.c" \
    "$C/contrib/optimizations/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/san_on"
"$SCRATCH_DIR/san_on"

echo "=== [7/9] Stack-frame audit (-fstack-usage), binary size & nm -u audit ==="
mkdir -p "$SCRATCH_DIR/su"
gcc -O3 -I"$C" -fstack-usage -c "$C/adler32.c" -o "$SCRATCH_DIR/su/adler32_off.o"
gcc -O3 -I"$C" -DADLER32_SIMD_SSSE3 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -fstack-usage -c "$C/adler32_simd.c" -o "$SCRATCH_DIR/su/adler32_simd.o"
gcc -O3 -I"$C" -DDEFLATE_SLIDE_HASH_SSE2 -DX86_NOT_WINDOWS -msse4.2 -mpclmul -fstack-usage -c "$C/deflate.c" -o "$SCRATCH_DIR/su/deflate_on.o"
grep -E "adler32|slide_hash" "$SCRATCH_DIR/su"/*.su || true
awk '$2 > 4096 { print "FAIL stack > 4KB:", $0; exit 1 }' "$SCRATCH_DIR/su"/*.su
echo "PASS: All stack frames <= 4096 B"

echo "--- Binary size (libz.a) ---"
size -t "$SCRATCH_DIR/b_gcc_off/libz.a" | tail -n 1
size -t "$SCRATCH_DIR/c_gcc_off/libz.a" | tail -n 1
size -t "$SCRATCH_DIR/b_gcc_on/libz.a"  | tail -n 1
size -t "$SCRATCH_DIR/c_gcc_on/libz.a"  | tail -n 1
size -t "$SCRATCH_DIR/c_clg_on/libz.a"  | tail -n 1
echo "--- External undefined symbols diff (libz.so: upstream ON vs floor ON) ---"
diff -u <(nm -u "$SCRATCH_DIR/b_gcc_on/libz.so" | awk '{print $NF}' | sort -u) \
        <(nm -u "$SCRATCH_DIR/c_gcc_on/libz.so" | awk '{print $NF}' | sort -u)
echo "PASS: Zero new external undefined symbols in libz.so"

echo "=== [8/9] Cross-arch ARM64 QEMU (OFF + NEON) & WASM32-WASI compile check ==="
zig cc -target aarch64-linux-musl -O3 -I"$C" "$SCRATCH_DIR/test_san_tiers.c" \
    "$C/adler32.c" "$C/compress.c" "$C/crc32.c" "$C/deflate.c" \
    "$C/infback.c" "$C/inffast.c" "$C/inflate.c" "$C/inftrees.c" \
    "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/arm64_off"
qemu-aarch64-static "$SCRATCH_DIR/arm64_off"

zig cc -target aarch64-linux-musl -O3 -DADLER32_SIMD_NEON -DDEFLATE_SLIDE_HASH_NEON -DARMV8_OS_LINUX -pthread \
    -I"$C" "$SCRATCH_DIR/test_san_tiers.c" \
    "$C/adler32.c" "$C/adler32_simd.c" "$C/compress.c" "$C/cpu_features.c" \
    "$C/crc32.c" "$C/deflate.c" "$C/infback.c" "$C/inffast.c" "$C/inflate.c" \
    "$C/inftrees.c" "$C/trees.c" "$C/uncompr.c" "$C/zutil.c" -o "$SCRATCH_DIR/arm64_neon"
qemu-aarch64-static "$SCRATCH_DIR/arm64_neon"

zig cc -target wasm32-wasi -O3 -I"$C" -c "$C/adler32.c" -o "$SCRATCH_DIR/adler32.wasm.o"
zig cc -target wasm32-wasi -O3 -I"$C" -c "$C/deflate.c" -o "$SCRATCH_DIR/deflate.wasm.o"
echo "PASS: ARM64 QEMU (OFF + NEON) & WASM32-WASI compile check"

echo "=== [9/9] Branch isolation, PR preservation & rattle repo boundary guards ==="
if git -C "$REPO_DIR" diff --name-only "upstream/main...$FLOOR_BRANCH" | grep -q '^rattle_opt/'; then
    echo "FAIL: rattle_opt/ files leaked into $FLOOR_BRANCH!" >&2; exit 1
fi
ACTUAL_PR_SHA="$(git -C "$REPO_DIR" rev-parse "$PR_BRANCH")"
if [[ "$ACTUAL_PR_SHA" != "$EXPECTED_PR_SHA" ]]; then
    echo "FAIL: $PR_BRANCH moved ($ACTUAL_PR_SHA != $EXPECTED_PR_SHA)" >&2; exit 1
fi
if [[ -n "$(git -C "$RATTLE_DSP" status --porcelain -- proofs/ 2>/dev/null || true)" ]]; then
    echo "FAIL: $RATTLE_DSP/proofs/ has unexpected modifications!" >&2; exit 1
fi
echo "PASS: Zero rattle_opt/ leakage on $FLOOR_BRANCH, $PR_BRANCH untouched @ ${ACTUAL_PR_SHA:0:7}, $RATTLE_DSP/proofs/ untouched"
echo "=== ALL 9 FLOOR GATES PASSED (exit 0) ==="
