#define _GNU_SOURCE
/*
 * Isolated Pinned CPU-0 slide_hash microbenchmark (65536 x uint16_t = 128 KiB:
 * head[32768] + prev[32768], matching default deflate windowBits=15 / memLevel=8).
 * Includes each branch's unmodified deflate.c directly to benchmark its exact
 * static slide_hash(deflate_state *s) under both OFF and ON SIMD configurations.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "deflate.c"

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

static void slide_hash_scalar_ref(Posf *table, uInt n, uInt wsize) {
    for (uInt i = 0; i < n; i++) {
        uInt m = table[i];
        table[i] = (Pos)(m >= wsize ? m - wsize : 0);
    }
}

int main(int argc, char **argv) {
    const char *label = (argc > 1) ? argv[1] : "slide";
#if defined(DEFLATE_SLIDE_HASH_SSE2) || defined(DEFLATE_SLIDE_HASH_NEON)
    cpu_check_features();
#endif

    const uInt wsize = 32768;
    const uInt h_sz  = 32768;
    Posf *head_src = (Posf *)aligned_alloc(64, h_sz * sizeof(Pos));
    Posf *prev_src = (Posf *)aligned_alloc(64, wsize * sizeof(Pos));
    Posf *head_buf = (Posf *)aligned_alloc(64, h_sz * sizeof(Pos));
    Posf *prev_buf = (Posf *)aligned_alloc(64, wsize * sizeof(Pos));
    Posf *head_ref = (Posf *)aligned_alloc(64, h_sz * sizeof(Pos));
    Posf *prev_ref = (Posf *)aligned_alloc(64, wsize * sizeof(Pos));
    assert(head_src && prev_src && head_buf && prev_buf && head_ref && prev_ref);

    for (uInt i = 0; i < h_sz; i++)  head_src[i] = (Pos)((i * 40503U) & 0xFFFFU);
    for (uInt i = 0; i < wsize; i++) prev_src[i] = (Pos)(((i + 7U) * 40503U) & 0xFFFFU);

    deflate_state s;
    memset(&s, 0, sizeof(s));
    s.w_size    = wsize;
    s.hash_size = h_sz;
    s.head      = head_buf;
    s.prev      = prev_buf;

    /* Parity check vs scalar reference */
    memcpy(head_buf, head_src, h_sz * sizeof(Pos));
    memcpy(prev_buf, prev_src, wsize * sizeof(Pos));
    memcpy(head_ref, head_src, h_sz * sizeof(Pos));
    memcpy(prev_ref, prev_src, wsize * sizeof(Pos));
    slide_hash_scalar_ref(head_ref, h_sz, wsize);
    slide_hash_scalar_ref(prev_ref, wsize, wsize);

    slide_hash(&s);
    assert(memcmp(head_buf, head_ref, h_sz * sizeof(Pos)) == 0);
    assert(memcmp(prev_buf, prev_ref, wsize * sizeof(Pos)) == 0);

    const int iters = 2000;
    double times[15];
    volatile Pos sink = 0;

    for (int w = 0; w < 3; w++) {
        memcpy(head_buf, head_src, h_sz * sizeof(Pos));
        memcpy(prev_buf, prev_src, wsize * sizeof(Pos));
        for (int i = 0; i < iters; i++) {
            slide_hash(&s);
        }
        sink ^= head_buf[0] ^ prev_buf[0];
    }

    for (int r = 0; r < 15; r++) {
        memcpy(head_buf, head_src, h_sz * sizeof(Pos));
        memcpy(prev_buf, prev_src, wsize * sizeof(Pos));
        double t0 = now_ns();
        for (int i = 0; i < iters; i++) {
            slide_hash(&s);
        }
        times[r] = (now_ns() - t0) / iters;
        sink ^= head_buf[0] ^ prev_buf[0];
    }

    double ns = median_ns(times, 15);
    double arr_bytes = (double)(h_sz + wsize) * (double)sizeof(Pos); /* 131072 B = 128 KiB */
    printf("SLIDE_128K [%s] %.1f ns | %.2f GB/s arr (%.2f GB/s R+W) | sink=%u\n",
           label, ns, arr_bytes / ns, (2.0 * arr_bytes) / ns, (unsigned)sink);

    free(head_src); free(prev_src); free(head_buf); free(prev_buf);
    free(head_ref); free(prev_ref);
    return 0;
}
