#define _GNU_SOURCE
/* Pinned multi-arm benchmark harness: upstream/native C vs rattle-base vs rattle-opt */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "zlib.h"
#include "chromium_zlib_rattle.h"

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static uint32_t wrap_c_adler(uint32_t a, const uint8_t *b, size_t n) {
    return (uint32_t)adler32_z(a, b, n);
}

static double bench_adler(uint32_t (*fn)(uint32_t, const uint8_t *, size_t),
                          const uint8_t *buf, size_t len, int iters, uint32_t *out) {
    double times[25];
    volatile uint32_t sink = 1;
    for (int w = 0; w < 5; w++) {
        uint32_t a = 1;
        for (int i = 0; i < iters; i++) a = fn(a, buf, len);
        sink ^= a;
    }
    for (int r = 0; r < 25; r++) {
        double t0 = now_ns();
        uint32_t a = 1;
        for (int i = 0; i < iters; i++) a = fn(a, buf, len);
        double t1 = now_ns();
        sink ^= a;
        times[r] = (t1 - t0) / iters;
    }
    qsort(times, 25, sizeof(double), cmp_double);
    *out = fn(1, buf, len) ^ (sink & 0);
    return times[12];
}

static double bench_slide(void (*fn)(uint16_t *, size_t, uint16_t),
                          const uint16_t *orig, uint16_t *work, size_t n, uint16_t wsize, int iters) {
    double times[25];
    for (int w = 0; w < 5; w++) {
        memcpy(work, orig, n * sizeof(uint16_t));
        for (int i = 0; i < iters; i++) fn(work, n, wsize);
    }
    for (int r = 0; r < 25; r++) {
        memcpy(work, orig, n * sizeof(uint16_t));
        double t0 = now_ns();
        for (int i = 0; i < iters; i++) fn(work, n, wsize);
        double t1 = now_ns();
        times[r] = (t1 - t0) / iters;
    }
    qsort(times, 25, sizeof(double), cmp_double);
    return times[12];
}

int main(int argc, char **argv) {
    const char *label = (argc > 1) ? argv[1] : "c";
    adler32_z(0, Z_NULL, 0);

    size_t max_len = 1048576;
    uint8_t *buf = (uint8_t *)malloc(max_len + 64);
    uint32_t x = 0x12345678U;
    for (size_t i = 0; i < max_len + 64; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        buf[i] = (uint8_t)x;
    }

    const size_t sizes[] = {32, 256, 4096, 16384, 65536, 1048576};
    const int iters[]    = {50000, 10000, 2000, 500, 200, 20};
    printf("[%s] %-8s | %12s | %12s | %12s | parity\n",
           label, "Size", "C (GB/s)", "r-base(GB/s)", "r-opt(GB/s)");
    for (size_t s = 0; s < sizeof(sizes)/sizeof(sizes[0]); s++) {
        size_t len = sizes[s];
        uint32_t rc, rb, ro;
        double tc = bench_adler(wrap_c_adler, buf, len, iters[s], &rc);
        double tb = bench_adler(chromium_zlib_rattle_adler32_base, buf, len, iters[s], &rb);
        double to = bench_adler(chromium_zlib_rattle_adler32_opt, buf, len, iters[s], &ro);
        printf("[%s] %8zu | %6.2f (%6.1fns) | %6.2f (%6.1fns) | %6.2f (%6.1fns) | %s\n",
               label, len, len/tc, tc, len/tb, tb, len/to, to,
               (rc == rb && rb == ro) ? "OK" : "FAIL");
    }

    size_t sn = 32768;
    uint16_t *orig = (uint16_t *)aligned_alloc(64, sn * sizeof(uint16_t));
    uint16_t *work = (uint16_t *)aligned_alloc(64, sn * sizeof(uint16_t));
    for (size_t i = 0; i < sn; i++) orig[i] = (uint16_t)(i * 37);
    double sb = bench_slide(chromium_zlib_rattle_slide_hash_base, orig, work, sn, 32768, 1000);
    double so = bench_slide(chromium_zlib_rattle_slide_hash_opt,  orig, work, sn, 32768, 1000);
    printf("[%s] slide_hash 32K u16 (64KB): rattle-base=%.1fns rattle-opt=%.1fns (%.2fx)\n",
           label, sb, so, sb / so);

    free(orig); free(work); free(buf);
    return 0;
}
