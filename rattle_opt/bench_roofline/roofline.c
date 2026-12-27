#define _GNU_SOURCE
/*
 * Zen 4 (Ryzen 9 7900X3D) Hardware Roofline Microbenchmark
 * Measures:
 *  - Invariant TSC GHz and effective core boost GHz (scalar & AVX-512 active)
 *  - Peak AVX-512 instruction throughputs & port pairing (vmovdqu64, vpdpbusd,
 *    vpsadbw, vpsubusw, vpclmulqdq, combined Adler-32 VNNI kernels)
 *  - Sequential read bandwidth (AVX-512 & AVX2) across 32 B .. 256 MiB
 *    covering L1d (32 KiB), L2 (1 MiB), L3 3D V-Cache (96 MiB), and DRAM
 *  - In-place read+write bandwidth (pure load+store and load+vpsubusw+store)
 */
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static inline double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static inline uint64_t rdtscp_now(void) {
    unsigned int aux;
    return __rdtscp(&aux);
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static double median_ns(double *arr, int n) {
    qsort(arr, (size_t)n, sizeof(double), cmp_double);
    return arr[n / 2];
}

/* 1-cycle-latency dependent ADD chain (scalar clock) */
__attribute__((noinline))
static uint64_t dep_add_chain(uint64_t n) {
    uint64_t x = 1;
    for (uint64_t i = 0; i < n; i++) {
        __asm__ volatile(
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t" "add $1, %0\n\t"
            : "+r"(x)
        );
    }
    return x;
}

/* 1-cycle-latency dependent ADD chain with simultaneous ZMM vpdpbusd (measures ZMM boost clock) */
__attribute__((noinline))
static uint64_t dep_add_chain_avx512(uint64_t n) {
    uint64_t x = 1;
    __asm__ volatile(
        "vpxord %%zmm0, %%zmm0, %%zmm0\n\t"
        "vpxord %%zmm1, %%zmm1, %%zmm1\n\t"
        "vpxord %%zmm2, %%zmm2, %%zmm2\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "add $1, %[x]\n\t" "vpdpbusd %%zmm1, %%zmm2, %%zmm0\n\t"
        "add $1, %[x]\n\t" "add $1, %[x]\n\t" "add $1, %[x]\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [x] "+r"(x), [n] "+r"(n)
        :
        : "zmm0","zmm1","zmm2","cc"
    );
    return x;
}

/* Sequential AVX-512 read (handles 32 B .. 256 MiB) */
__attribute__((noinline))
static uint64_t seq_read_avx512(const uint8_t *buf, size_t len) {
    if (len < 64) {
        __m256i v = _mm256_loadu_si256((const __m256i *)buf);
        return (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(v));
    }
    __m512i a0 = _mm512_setzero_si512();
    __m512i a1 = _mm512_setzero_si512();
    __m512i a2 = _mm512_setzero_si512();
    __m512i a3 = _mm512_setzero_si512();
    size_t i = 0;
    for (; i + 256 <= len; i += 256) {
        a0 = _mm512_xor_si512(a0, _mm512_loadu_si512((const __m512i *)(buf + i + 0)));
        a1 = _mm512_xor_si512(a1, _mm512_loadu_si512((const __m512i *)(buf + i + 64)));
        a2 = _mm512_xor_si512(a2, _mm512_loadu_si512((const __m512i *)(buf + i + 128)));
        a3 = _mm512_xor_si512(a3, _mm512_loadu_si512((const __m512i *)(buf + i + 192)));
    }
    for (; i + 64 <= len; i += 64) {
        a0 = _mm512_xor_si512(a0, _mm512_loadu_si512((const __m512i *)(buf + i)));
    }
    a0 = _mm512_xor_si512(_mm512_xor_si512(a0, a1), _mm512_xor_si512(a2, a3));
    return (uint64_t)_mm_cvtsi128_si64(_mm512_castsi512_si128(a0));
}

/* Sequential AVX2 read (handles 32 B .. 256 MiB) */
__attribute__((noinline))
static uint64_t seq_read_avx2(const uint8_t *buf, size_t len) {
    __m256i a0 = _mm256_setzero_si256();
    __m256i a1 = _mm256_setzero_si256();
    __m256i a2 = _mm256_setzero_si256();
    __m256i a3 = _mm256_setzero_si256();
    size_t i = 0;
    for (; i + 128 <= len; i += 128) {
        a0 = _mm256_xor_si256(a0, _mm256_loadu_si256((const __m256i *)(buf + i + 0)));
        a1 = _mm256_xor_si256(a1, _mm256_loadu_si256((const __m256i *)(buf + i + 32)));
        a2 = _mm256_xor_si256(a2, _mm256_loadu_si256((const __m256i *)(buf + i + 64)));
        a3 = _mm256_xor_si256(a3, _mm256_loadu_si256((const __m256i *)(buf + i + 96)));
    }
    for (; i + 32 <= len; i += 32) {
        a0 = _mm256_xor_si256(a0, _mm256_loadu_si256((const __m256i *)(buf + i)));
    }
    a0 = _mm256_xor_si256(_mm256_xor_si256(a0, a1), _mm256_xor_si256(a2, a3));
    return (uint64_t)_mm_cvtsi128_si64(_mm256_castsi256_si128(a0));
}

/* Pure in-place read+write AVX-512 in inline asm (cannot be elided by compiler) */
__attribute__((noinline))
static void seq_rw_pure_avx512(uint8_t *buf, size_t len) {
    uint8_t *p = buf;
    uint8_t *end = buf + (len & ~(size_t)255);
    __asm__ volatile(
        ".p2align 5\n\t"
        "1:\n\t"
        "cmp %[end], %[p]\n\t"
        "jae 2f\n\t"
        "vmovdqu64 0(%[p]), %%zmm0\n\t"
        "vmovdqu64 64(%[p]), %%zmm1\n\t"
        "vmovdqu64 128(%[p]), %%zmm2\n\t"
        "vmovdqu64 192(%[p]), %%zmm3\n\t"
        "vmovdqu64 %%zmm0, 0(%[p])\n\t"
        "vmovdqu64 %%zmm1, 64(%[p])\n\t"
        "vmovdqu64 %%zmm2, 128(%[p])\n\t"
        "vmovdqu64 %%zmm3, 192(%[p])\n\t"
        "add $256, %[p]\n\t"
        "jmp 1b\n\t"
        "2:\n\t"
        : [p] "+r"(p)
        : [end] "r"(end)
        : "zmm0","zmm1","zmm2","zmm3","memory","cc"
    );
}

/* In-place read + vpsubusw + write AVX-512 (4x unrolled = 256B/iter, models slide_hash) */
__attribute__((noinline))
static void seq_rw_subs_avx512(uint8_t *buf, size_t len, uint16_t wsize) {
    __m512i vw = _mm512_set1_epi16((short)wsize);
    size_t i = 0;
    for (; i + 256 <= len; i += 256) {
        __m512i v0 = _mm512_loadu_si512((const __m512i *)(buf + i + 0));
        __m512i v1 = _mm512_loadu_si512((const __m512i *)(buf + i + 64));
        __m512i v2 = _mm512_loadu_si512((const __m512i *)(buf + i + 128));
        __m512i v3 = _mm512_loadu_si512((const __m512i *)(buf + i + 192));
        v0 = _mm512_subs_epu16(v0, vw);
        v1 = _mm512_subs_epu16(v1, vw);
        v2 = _mm512_subs_epu16(v2, vw);
        v3 = _mm512_subs_epu16(v3, vw);
        _mm512_storeu_si512((__m512i *)(buf + i + 0), v0);
        _mm512_storeu_si512((__m512i *)(buf + i + 64), v1);
        _mm512_storeu_si512((__m512i *)(buf + i + 128), v2);
        _mm512_storeu_si512((__m512i *)(buf + i + 192), v3);
    }
}

/* Peak L1d vmovdqu64 loads (16 ops/iter) */
__attribute__((noinline))
static uint64_t peak_vmovdqu64_l1(const uint8_t *buf, uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        ".p2align 5\n\t"
        "1:\n\t"
        "vmovdqu64 0(%[p]), %%zmm0\n\t"
        "vmovdqu64 64(%[p]), %%zmm1\n\t"
        "vmovdqu64 128(%[p]), %%zmm2\n\t"
        "vmovdqu64 192(%[p]), %%zmm3\n\t"
        "vmovdqu64 256(%[p]), %%zmm4\n\t"
        "vmovdqu64 320(%[p]), %%zmm5\n\t"
        "vmovdqu64 384(%[p]), %%zmm6\n\t"
        "vmovdqu64 448(%[p]), %%zmm7\n\t"
        "vmovdqu64 512(%[p]), %%zmm8\n\t"
        "vmovdqu64 576(%[p]), %%zmm9\n\t"
        "vmovdqu64 640(%[p]), %%zmm10\n\t"
        "vmovdqu64 704(%[p]), %%zmm11\n\t"
        "vmovdqu64 768(%[p]), %%zmm12\n\t"
        "vmovdqu64 832(%[p]), %%zmm13\n\t"
        "vmovdqu64 896(%[p]), %%zmm14\n\t"
        "vmovdqu64 960(%[p]), %%zmm15\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n)
        : [p] "r"(buf)
        : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7",
          "zmm8","zmm9","zmm10","zmm11","zmm12","zmm13","zmm14","zmm15","cc"
    );
    return n;
}

__attribute__((noinline))
static uint64_t peak_vpdpbusd(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm0, %%zmm0, %%zmm0\n\t"
        "vpxord %%zmm1, %%zmm1, %%zmm1\n\t"
        "vpxord %%zmm2, %%zmm2, %%zmm2\n\t"
        "vpxord %%zmm3, %%zmm3, %%zmm3\n\t"
        "vpxord %%zmm4, %%zmm4, %%zmm4\n\t"
        "vpxord %%zmm5, %%zmm5, %%zmm5\n\t"
        "vpxord %%zmm6, %%zmm6, %%zmm6\n\t"
        "vpxord %%zmm7, %%zmm7, %%zmm7\n\t"
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm7\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm7\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7","zmm8","zmm9","cc"
    );
    return n;
}

__attribute__((noinline))
static uint64_t peak_vpsadbw(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm7\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpsadbw %%zmm8, %%zmm9, %%zmm7\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7","zmm8","zmm9","cc"
    );
    return n;
}

__attribute__((noinline))
static uint64_t peak_vpsubusw(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm7\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpsubusw %%zmm8, %%zmm9, %%zmm7\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7","zmm8","zmm9","cc"
    );
    return n;
}

__attribute__((noinline))
static uint64_t peak_vpclmulqdq(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm7\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm0\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm1\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm2\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm3\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpclmulqdq $0x00, %%zmm8, %%zmm9, %%zmm7\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7","zmm8","zmm9","cc"
    );
    return n;
}

/* Pairing check: interleaved vpdpbusd + vpsadbw (8 pairs = 16 ops/iter) */
__attribute__((noinline))
static uint64_t peak_dpbusd_plus_sadbw(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm0, %%zmm0, %%zmm0\n\t"
        "vpxord %%zmm1, %%zmm1, %%zmm1\n\t"
        "vpxord %%zmm2, %%zmm2, %%zmm2\n\t"
        "vpxord %%zmm3, %%zmm3, %%zmm3\n\t"
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm0\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm1\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm2\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm3\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm7\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm0\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm4\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm1\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm5\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm2\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm6\n\t"
        "vpdpbusd %%zmm8, %%zmm9, %%zmm3\n\t" "vpsadbw %%zmm8, %%zmm9, %%zmm7\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7","zmm8","zmm9","cc"
    );
    return n;
}

/* Pairing check: 2x vpdpbusd (for s1 via ones + s2 via weights) + 1 vpaddd per 256B = 9 ops / 256B */
__attribute__((noinline))
static uint64_t peak_adler_dual_dpbusd_alu(uint64_t iters) {
    register uint64_t n = iters;
    __asm__ volatile(
        "vpxord %%zmm0, %%zmm0, %%zmm0\n\t"
        "vpxord %%zmm1, %%zmm1, %%zmm1\n\t"
        "vpxord %%zmm2, %%zmm2, %%zmm2\n\t"
        "vpxord %%zmm3, %%zmm3, %%zmm3\n\t"
        "vpxord %%zmm4, %%zmm4, %%zmm4\n\t"
        "vpxord %%zmm5, %%zmm5, %%zmm5\n\t"
        "vpxord %%zmm6, %%zmm6, %%zmm6\n\t"
        "vpxord %%zmm7, %%zmm7, %%zmm7\n\t"
        "vpxord %%zmm8, %%zmm8, %%zmm8\n\t"
        "vpxord %%zmm9, %%zmm9, %%zmm9\n\t"
        "vpxord %%zmm10, %%zmm10, %%zmm10\n\t"
        "vpxord %%zmm11, %%zmm11, %%zmm11\n\t"
        "vpxord %%zmm12, %%zmm12, %%zmm12\n\t"
        ".p2align 5\n\t"
        "1:\n\t"
        /* 256B/iter: 4x vpdpbusd (s1) + 4x vpdpbusd (s2) + 4x vpaddd (ps) = 12 ops / 256B */
        "vpaddd %%zmm0, %%zmm4, %%zmm4\n\t"
        "vpaddd %%zmm1, %%zmm5, %%zmm5\n\t"
        "vpaddd %%zmm2, %%zmm6, %%zmm6\n\t"
        "vpaddd %%zmm3, %%zmm7, %%zmm7\n\t"
        "vpdpbusd %%zmm11, %%zmm12, %%zmm0\n\t"
        "vpdpbusd %%zmm11, %%zmm12, %%zmm1\n\t"
        "vpdpbusd %%zmm11, %%zmm12, %%zmm2\n\t"
        "vpdpbusd %%zmm11, %%zmm12, %%zmm3\n\t"
        "vpdpbusd %%zmm10, %%zmm12, %%zmm8\n\t"
        "vpdpbusd %%zmm10, %%zmm12, %%zmm9\n\t"
        "vpdpbusd %%zmm10, %%zmm12, %%zmm8\n\t"
        "vpdpbusd %%zmm10, %%zmm12, %%zmm9\n\t"
        "dec %[n]\n\t"
        "jnz 1b\n\t"
        : [n] "+r"(n) : : "zmm0","zmm1","zmm2","zmm3","zmm4","zmm5","zmm6","zmm7",
          "zmm8","zmm9","zmm10","zmm11","zmm12","cc"
    );
    return n;
}

int main(void) {
    volatile uint64_t sink = 0;
    const uint64_t add_iters = 500000;
    for (int w = 0; w < 5; w++) sink ^= dep_add_chain(add_iters);

    double clk_ns[15], clk_zmm_ns[15], tsc_ghz_arr[15];
    for (int r = 0; r < 15; r++) {
        uint64_t c0 = rdtscp_now();
        double t0 = now_ns();
        sink ^= dep_add_chain(add_iters);
        double t1 = now_ns();
        uint64_t c1 = rdtscp_now();
        clk_ns[r] = t1 - t0;
        tsc_ghz_arr[r] = (double)(c1 - c0) / (t1 - t0);
    }
    for (int w = 0; w < 5; w++) sink ^= dep_add_chain_avx512(add_iters);
    for (int r = 0; r < 15; r++) {
        double t0 = now_ns();
        sink ^= dep_add_chain_avx512(add_iters);
        clk_zmm_ns[r] = now_ns() - t0;
    }

    double eff_ghz = (double)(add_iters * 32ULL) / median_ns(clk_ns, 15);
    double zmm_ghz = (double)(add_iters * 32ULL) / median_ns(clk_zmm_ns, 15);
    double tsc_ghz = median_ns(tsc_ghz_arr, 15);
    printf("=== Clock Calibration (Pinned CPU 0: AMD Ryzen 9 7900X3D, CCD0 3D V-Cache) ===\n");
    printf("Invariant TSC frequency : %.3f GHz\n", tsc_ghz);
    printf("Scalar effective boost  : %.3f GHz\n", eff_ghz);
    printf("AVX-512 active boost    : %.3f GHz\n\n", zmm_ghz);

    uint8_t *l1buf = (uint8_t *)aligned_alloc(64, 4096);
    memset(l1buf, 0x5A, 4096);
    const uint64_t p_iters = 200000;
    double times[15];

    printf("=== Peak AVX-512 Execution Throughputs (512-bit ZMM, zmm_ghz=%.3f) ===\n", zmm_ghz);
    printf("%-28s | %10s | %12s | %12s\n", "Kernel", "ops/cycle", "bytes/cycle", "GB/s");

    #define RUN_PEAK(label, fn_call, ops_per_iter, bytes_per_op) do { \
        for (int w = 0; w < 5; w++) sink ^= (fn_call); \
        for (int r = 0; r < 15; r++) { \
            double t0 = now_ns(); \
            sink ^= (fn_call); \
            times[r] = now_ns() - t0; \
        } \
        double ns = median_ns(times, 15); \
        double ops = (double)p_iters * (double)(ops_per_iter); \
        double cyc = ns * zmm_ghz; \
        printf("%-28s | %10.3f | %12.2f | %12.2f\n", \
               label, ops / cyc, (ops * (bytes_per_op)) / cyc, (ops * (bytes_per_op)) / ns); \
    } while (0)

    RUN_PEAK("vmovdqu64 (L1d load)", peak_vmovdqu64_l1(l1buf, p_iters), 16, 64.0);
    RUN_PEAK("vpdpbusd (zmm)", peak_vpdpbusd(p_iters), 16, 64.0);
    RUN_PEAK("vpsadbw (zmm)", peak_vpsadbw(p_iters), 16, 64.0);
    RUN_PEAK("vpsubusw (zmm)", peak_vpsubusw(p_iters), 16, 64.0);
    RUN_PEAK("vpclmulqdq (zmm)", peak_vpclmulqdq(p_iters), 16, 64.0);
    RUN_PEAK("vpdpbusd+vpsadbw (pair=64B)", peak_dpbusd_plus_sadbw(p_iters), 8, 64.0);
    RUN_PEAK("dual-vpdpbusd+vpaddd (256B)", peak_adler_dual_dpbusd_alu(p_iters), 4, 64.0);
    printf("\n");

    const size_t max_sz = 256ULL * 1024ULL * 1024ULL;
    uint8_t *big = (uint8_t *)aligned_alloc(64, max_sz);
    if (!big) { perror("aligned_alloc"); return 1; }
    for (size_t i = 0; i < max_sz; i += 4096) big[i] = (uint8_t)(i >> 12);

    const size_t sizes[] = {
        32, 64, 256, 1024, 4096, 16384, 65536, 131072, 262144, 524288,
        1048576, 4194304, 16777216, 67108864, 268435456
    };
    const char *levels[] = {
        "L1d", "L1d", "L1d", "L1d", "L1d", "L1d", "L2", "L2 (slide)", "L2", "L2",
        "L2/L3", "L3 (3DV)", "L3 (3DV)", "L3 (3DV)", "DRAM"
    };
    const int n_sizes = (int)(sizeof(sizes) / sizeof(sizes[0]));

    printf("=== Memory Hierarchy Roofline (Pinned CPU 0, zmm_ghz=%.3f) ===\n", zmm_ghz);
    printf("%-10s | %-10s | %17s | %8s | %10s | %17s | %17s\n",
           "Size", "Level", "Read512 (GB/s/ns)", "B/cyc", "Read256", "RW512 pure (arr)", "RW512+sub (arr)");

    for (int si = 0; si < n_sizes; si++) {
        size_t sz = sizes[si];
        int iters = (sz <= 1024) ? 50000 :
                    (sz <= 16384) ? 5000 :
                    (sz <= 131072) ? 1000 :
                    (sz <= 1048576) ? 200 :
                    (sz <= 16777216) ? 20 :
                    (sz <= 67108864) ? 5 : 2;
        int rounds = (sz <= 16777216) ? 15 : 7;

        for (int w = 0; w < 3; w++) for (int i = 0; i < iters; i++) sink ^= seq_read_avx512(big, sz);
        for (int r = 0; r < rounds; r++) {
            double t0 = now_ns();
            for (int i = 0; i < iters; i++) sink ^= seq_read_avx512(big, sz);
            times[r] = (now_ns() - t0) / iters;
        }
        double ns_r512 = median_ns(times, rounds);

        for (int w = 0; w < 3; w++) for (int i = 0; i < iters; i++) sink ^= seq_read_avx2(big, sz);
        for (int r = 0; r < rounds; r++) {
            double t0 = now_ns();
            for (int i = 0; i < iters; i++) sink ^= seq_read_avx2(big, sz);
            times[r] = (now_ns() - t0) / iters;
        }
        double ns_r256 = median_ns(times, rounds);

        double ns_rw = 0, ns_rws = 0;
        if (sz >= 256) {
            for (int w = 0; w < 3; w++) for (int i = 0; i < iters; i++) seq_rw_pure_avx512(big, sz);
            for (int r = 0; r < rounds; r++) {
                double t0 = now_ns();
                for (int i = 0; i < iters; i++) seq_rw_pure_avx512(big, sz);
                times[r] = (now_ns() - t0) / iters;
            }
            ns_rw = median_ns(times, rounds);

            for (int w = 0; w < 3; w++) for (int i = 0; i < iters; i++) seq_rw_subs_avx512(big, sz, 32768);
            for (int r = 0; r < rounds; r++) {
                double t0 = now_ns();
                for (int i = 0; i < iters; i++) seq_rw_subs_avx512(big, sz, 32768);
                times[r] = (now_ns() - t0) / iters;
            }
            ns_rws = median_ns(times, rounds);
        }

        double gbs_r512 = (double)sz / ns_r512;
        double bpc_r512 = gbs_r512 / zmm_ghz;
        double gbs_r256 = (double)sz / ns_r256;

        char szbuf[32];
        if (sz >= 1048576) snprintf(szbuf, sizeof(szbuf), "%zu MiB", sz >> 20);
        else if (sz >= 1024) snprintf(szbuf, sizeof(szbuf), "%zu KiB", sz >> 10);
        else snprintf(szbuf, sizeof(szbuf), "%zu B", sz);

        if (sz >= 256) {
            printf("%-10s | %-10s | %7.2f (%7.1fns) | %8.2f | %7.2fGB | %7.2f (%7.1fns) | %7.2f (%7.1fns)\n",
                   szbuf, levels[si], gbs_r512, ns_r512, bpc_r512, gbs_r256,
                   (double)sz / ns_rw, ns_rw, (double)sz / ns_rws, ns_rws);
        } else {
            printf("%-10s | %-10s | %7.2f (%7.1fns) | %8.2f | %7.2fGB | %17s | %17s\n",
                   szbuf, levels[si], gbs_r512, ns_r512, bpc_r512, gbs_r256, "—", "—");
        }
    }

    free(big);
    free(l1buf);
    return (sink == 0xdeadbeefULL) ? 1 : 0;
}
