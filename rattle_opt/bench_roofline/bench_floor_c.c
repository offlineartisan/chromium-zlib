#define _GNU_SOURCE
/*
 * Comprehensive Pinned CPU-0 Benchmark & Roofline Audit for chromium-zlib:
 *   - adler32_z across 32 B .. 16 MiB
 *   - crc32_z across 256 B .. 16 MiB
 *   - compress2 (levels 1, 6, 9) and uncompress on 1 MiB realistic source corpus
 *   - Exact breakdown of adler32 / crc32 share in end-to-end deflate & inflate
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "zlib.h"

static inline double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static double median_ns(double *t, int n) {
    qsort(t, (size_t)n, sizeof(double), cmp_double);
    return t[n / 2];
}

static double bench_adler(const uint8_t *buf, size_t len, int iters, uint32_t *out) {
    double times[15];
    volatile uint32_t sink = 1;
    for (int w = 0; w < 3; w++) {
        uint32_t a = 1;
        for (int i = 0; i < iters; i++) a = (uint32_t)adler32_z(a, buf, len);
        sink ^= a;
    }
    for (int r = 0; r < 15; r++) {
        double t0 = now_ns();
        uint32_t a = 1;
        for (int i = 0; i < iters; i++) a = (uint32_t)adler32_z(a, buf, len);
        times[r] = (now_ns() - t0) / iters;
        sink ^= a;
    }
    *out = (uint32_t)adler32_z(1, buf, len) ^ (sink & 0U);
    return median_ns(times, 15);
}

static double bench_crc(const uint8_t *buf, size_t len, int iters, uint32_t *out) {
    double times[15];
    volatile uint32_t sink = 0;
    for (int w = 0; w < 3; w++) {
        uint32_t c = 0;
        for (int i = 0; i < iters; i++) c = (uint32_t)crc32_z(c, buf, len);
        sink ^= c;
    }
    for (int r = 0; r < 15; r++) {
        double t0 = now_ns();
        uint32_t c = 0;
        for (int i = 0; i < iters; i++) c = (uint32_t)crc32_z(c, buf, len);
        times[r] = (now_ns() - t0) / iters;
        sink ^= c;
    }
    *out = (uint32_t)crc32_z(0, buf, len) ^ (sink & 0U);
    return median_ns(times, 15);
}

int main(int argc, char **argv) {
    const char *label = (argc > 1) ? argv[1] : "arm";
    const char *corpus_path = (argc > 2) ? argv[2] : NULL;

    /* Trigger runtime CPU feature detection */
    adler32_z(0, Z_NULL, 0);
    crc32_z(0, Z_NULL, 0);

    const size_t max_len = 16ULL * 1024ULL * 1024ULL;
    uint8_t *buf = (uint8_t *)aligned_alloc(64, max_len + 64);
    assert(buf);
    uint32_t x = 0x12345678U;
    for (size_t i = 0; i < max_len + 64; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        buf[i] = (uint8_t)x;
    }

    const size_t asizes[] = {32, 64, 256, 1024, 4096, 16384, 65536, 262144, 1048576, 16777216};
    const int aiters[]    = {50000, 40000, 20000, 5000, 2000, 500, 200, 50, 20, 5};
    printf("ADLER [%s]", label);
    for (size_t i = 0; i < sizeof(asizes)/sizeof(asizes[0]); i++) {
        uint32_t out = 0;
        double ns = bench_adler(buf, asizes[i], aiters[i], &out);
        printf(" | %zu:%.2f(%.1fns,%08x)", asizes[i], (double)asizes[i] / ns, ns, out);
    }
    printf("\n");

    const size_t csizes[] = {256, 4096, 16384, 65536, 262144, 1048576, 16777216};
    const int citers[]    = {20000, 2000, 500, 200, 50, 20, 5};
    printf("CRC32 [%s]", label);
    for (size_t i = 0; i < sizeof(csizes)/sizeof(csizes[0]); i++) {
        uint32_t out = 0;
        double ns = bench_crc(buf, csizes[i], citers[i], &out);
        printf(" | %zu:%.2f(%.1fns,%08x)", csizes[i], (double)csizes[i] / ns, ns, out);
    }
    printf("\n");

    if (corpus_path) {
        /* Build 1 MiB corpus by repeating the provided source file */
        FILE *f = fopen(corpus_path, "rb");
        assert(f);
        fseek(f, 0, SEEK_END);
        long fsz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
        assert(raw && fread(raw, 1, (size_t)fsz, f) == (size_t)fsz);
        fclose(f);

        const size_t csz = 1048576;
        uint8_t *corpus = (uint8_t *)aligned_alloc(64, csz);
        for (size_t off = 0; off < csz; ) {
            size_t chunk = (csz - off < (size_t)fsz) ? (csz - off) : (size_t)fsz;
            memcpy(corpus + off, raw, chunk);
            off += chunk;
        }
        free(raw);

        uLong bound = compressBound((uLong)csz);
        uint8_t *cmp = (uint8_t *)malloc(bound);
        uint8_t *out = (uint8_t *)malloc(csz);
        assert(cmp && out);

        uint32_t aout = 0, cout = 0;
        double adler_1m_ns = bench_adler(corpus, csz, 20, &aout);
        double crc_1m_ns   = bench_crc(corpus, csz, 20, &cout);

        int levels[] = {1, 6, 9};
        printf("E2E_1M [%s] adler=%.1fus crc=%.1fus", label, adler_1m_ns / 1e3, crc_1m_ns / 1e3);
        for (int li = 0; li < 3; li++) {
            int lvl = levels[li];
            uLongf clen = bound;
            double ct[11], dt[11];
            for (int w = 0; w < 2; w++) {
                clen = bound;
                assert(compress2(cmp, &clen, corpus, (uLong)csz, lvl) == Z_OK);
            }
            for (int r = 0; r < 11; r++) {
                clen = bound;
                double t0 = now_ns();
                assert(compress2(cmp, &clen, corpus, (uLong)csz, lvl) == Z_OK);
                ct[r] = now_ns() - t0;
            }
            for (int w = 0; w < 2; w++) {
                uLongf olen = (uLongf)csz;
                assert(uncompress(out, &olen, cmp, clen) == Z_OK && olen == csz);
            }
            for (int r = 0; r < 11; r++) {
                uLongf olen = (uLongf)csz;
                double t0 = now_ns();
                assert(uncompress(out, &olen, cmp, clen) == Z_OK && olen == csz);
                dt[r] = now_ns() - t0;
            }
            assert(memcmp(corpus, out, csz) == 0);
            double c_ms = median_ns(ct, 11) / 1e6;
            double d_ms = median_ns(dt, 11) / 1e6;
            printf(" | L%d:def=%.2fms(%.1fMB/s,adler=%.2f%%),inf=%.2fms(%.1fMB/s,adler=%.2f%%),sz=%lu",
                   lvl, c_ms, (csz / 1e6) / (c_ms / 1e3), 100.0 * (adler_1m_ns / 1e6) / c_ms,
                   d_ms, (csz / 1e6) / (d_ms / 1e3), 100.0 * (adler_1m_ns / 1e6) / d_ms,
                   (unsigned long)clen);
        }
        printf("\n");
        free(cmp); free(out); free(corpus);
    }

    free(buf);
    return 0;
}
