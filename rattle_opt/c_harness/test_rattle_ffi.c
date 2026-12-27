/* Direct C FFI parity harness: verifies chromium-zlib C functions against
 * proved Rattle kernels (rattle-base and rattle-opt) in libchromium_zlib_rattle.so
 * under Regime A (0-bit difference).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zlib.h"
#include "chromium_zlib_rattle.h"

#define BASE 65521U

static uint32_t ref_adler32_scalar(uint32_t adler, const uint8_t *buf, size_t len) {
    uint32_t s1 = adler & 0xffffU;
    uint32_t s2 = (adler >> 16) & 0xffffU;
    for (size_t i = 0; i < len; i++) {
        s1 = (s1 + buf[i]) % BASE;
        s2 = (s2 + s1) % BASE;
    }
    if (len == 0) {
        s1 %= BASE;
        s2 %= BASE;
    }
    return s1 | (s2 << 16);
}

static void fill_prng(uint8_t *buf, size_t n, uint32_t seed) {
    uint32_t x = seed;
    for (size_t i = 0; i < n; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buf[i] = (uint8_t)x;
    }
}

int main(void) {
    /* Trigger CPU feature detection per zlib convention */
    if (adler32_z(0, Z_NULL, 0) != 1UL) {
        fprintf(stderr, "FAIL: adler32_z(0, NULL, 0) != 1\n");
        return 1;
    }
    if (adler32_z(0x12345678UL, Z_NULL, 10) != 1UL) {
        fprintf(stderr, "FAIL: adler32_z(seed, NULL, 10) != 1\n");
        return 1;
    }

    const size_t lengths[] = {
        0, 1, 15, 16, 31, 32, 63, 64, 127, 128,
        5551, 5552, 5553, 5554, 11104, 65536, 1048576
    };
    const size_t n_lengths = sizeof(lengths) / sizeof(lengths[0]);
    const uint32_t seeds[] = {0x00000001U, 0x00000000U, 0xFFF0FFF0U, 0x12345678U, 0xFFFFFFFFU};
    const size_t n_seeds = sizeof(seeds) / sizeof(seeds[0]);

    const size_t max_len = 1048576;
    uint8_t *bufs[4];
    for (int p = 0; p < 4; p++) {
        bufs[p] = (uint8_t *)malloc(max_len + 64);
        if (!bufs[p]) {
            fprintf(stderr, "OOM\n");
            return 1;
        }
    }
    memset(bufs[0], 0x00, max_len + 64);
    memset(bufs[1], 0xFF, max_len + 64);
    fill_prng(bufs[2], max_len + 64, 0x12345678U);
    for (size_t i = 0; i < max_len + 64; i++) bufs[3][i] = (uint8_t)(i & 0xFF);

    size_t checks = 0;
    for (int p = 0; p < 4; p++) {
        for (size_t li = 0; li < n_lengths; li++) {
            size_t len = lengths[li];
            size_t scount = (len >= 65536) ? 3 : n_seeds;
            for (size_t si = 0; si < scount; si++) {
                uint32_t seed = seeds[si];
                uint32_t c_val = (uint32_t)adler32_z(seed, bufs[p], len);
                uint32_t rb_val = chromium_zlib_rattle_adler32_base(seed, bufs[p], len);
                uint32_t ro_val = chromium_zlib_rattle_adler32_opt(seed, bufs[p], len);
                uint32_t ref_val = ref_adler32_scalar(seed, bufs[p], len);
                if (c_val != ref_val || rb_val != ref_val || ro_val != ref_val) {
                    fprintf(stderr,
                            "FAIL adler32 pat=%d len=%zu seed=0x%08x: c=0x%08x rbase=0x%08x ropt=0x%08x ref=0x%08x\n",
                            p, len, seed, c_val, rb_val, ro_val, ref_val);
                    return 1;
                }
                checks++;
            }
        }
    }

    /* Unaligned offsets +1..+31 across boundary lengths */
    const size_t u_lens[] = {1, 15, 16, 31, 32, 33, 63, 64, 65, 127, 128, 5551, 5552, 5553};
    for (size_t off = 1; off < 32; off++) {
        for (size_t li = 0; li < sizeof(u_lens) / sizeof(u_lens[0]); li++) {
            size_t len = u_lens[li];
            uint32_t seed = 0xFFF0FFF0U;
            uint32_t c_val = (uint32_t)adler32_z(seed, bufs[2] + off, len);
            uint32_t rb_val = chromium_zlib_rattle_adler32_base(seed, bufs[2] + off, len);
            uint32_t ro_val = chromium_zlib_rattle_adler32_opt(seed, bufs[2] + off, len);
            if (c_val != rb_val || c_val != ro_val) {
                fprintf(stderr, "FAIL unaligned off=%zu len=%zu: c=0x%08x rbase=0x%08x ropt=0x%08x\n",
                        off, len, c_val, rb_val, ro_val);
                return 1;
            }
            checks++;
        }
    }

    /* slide_hash parity: Rattle base vs Rattle opt vs exact scalar reference */
    const uint16_t wsizes[] = {256, 1024, 32768};
    const size_t hsizes[] = {256, 2048, 32768};
    size_t slide_checks = 0;
    for (size_t ti = 0; ti < 3; ti++) {
        uint16_t w = wsizes[ti];
        size_t n = hsizes[ti];
        uint16_t *orig = (uint16_t *)malloc(n * sizeof(uint16_t));
        uint16_t *t_base = (uint16_t *)malloc(n * sizeof(uint16_t));
        uint16_t *t_opt = (uint16_t *)malloc(n * sizeof(uint16_t));
        uint32_t x = 0x9E3779B9U ^ w ^ ((uint32_t)n << 1);
        const uint16_t edges[6] = {0, 1, (uint16_t)(w - 1), w, (uint16_t)(w + 1), 65535};
        for (size_t i = 0; i < n; i++) {
            if (i < 6) {
                orig[i] = edges[i];
            } else {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                orig[i] = (uint16_t)(x & 0xFFFFU);
            }
        }
        memcpy(t_base, orig, n * sizeof(uint16_t));
        memcpy(t_opt, orig, n * sizeof(uint16_t));
        chromium_zlib_rattle_slide_hash_base(t_base, n, w);
        chromium_zlib_rattle_slide_hash_opt(t_opt, n, w);
        for (size_t i = 0; i < n; i++) {
            uint16_t ref = (orig[i] >= w) ? (uint16_t)(orig[i] - w) : 0;
            if (t_base[i] != ref || t_opt[i] != ref) {
                fprintf(stderr, "FAIL slide_hash ti=%zu i=%zu: orig=%u w=%u base=%u opt=%u ref=%u\n",
                        ti, i, orig[i], w, t_base[i], t_opt[i], ref);
                return 1;
            }
        }
        free(orig); free(t_base); free(t_opt);
        slide_checks++;
    }

    for (int p = 0; p < 4; p++) free(bufs[p]);
    printf("PASS test_rattle_ffi: %zu adler32 parity checks + %zu slide_hash tables (0 bits diff)\n",
           checks, slide_checks);
    return 0;
}
