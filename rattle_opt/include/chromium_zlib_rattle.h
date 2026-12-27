/* C ABI header for verified Rattle kernels in libchromium_zlib_rattle.so
 *
 * All kernels are proved total (#![total], proved = True, 0 axioms) on x86_64-linux
 * under Regime A (exact integer arithmetic, 0 LSB drift).
 */

#ifndef CHROMIUM_ZLIB_RATTLE_H_
#define CHROMIUM_ZLIB_RATTLE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compute RFC 1950 Adler-32 checksum over buf_ptr[0..buf_len] starting from seed `adler`.
 * Preconditions:
 *   - buf_ptr must be valid for buf_len bytes (non-NULL even when buf_len == 0).
 *   - buf_len < 2^63.
 * Postcondition:
 *   - Returns exact (s2 << 16) | s1 mod 65521 matching adler32_spec.
 */
uint32_t chromium_zlib_rattle_adler32_base(
    uint32_t adler,
    const uint8_t *buf_ptr,
    size_t buf_len);

uint32_t chromium_zlib_rattle_adler32_opt(
    uint32_t adler,
    const uint8_t *buf_ptr,
    size_t buf_len);

/* Elementwise saturating subtraction: table[i] = table[i] >= wsize ? table[i] - wsize : 0.
 * Preconditions:
 *   - table_ptr must be valid and non-aliasing for table_len uint16_t elements (non-NULL).
 *   - 2 * table_len < 2^63.
 * Postcondition:
 *   - Every element equals saturating_sub(old[i], wsize).
 */
void chromium_zlib_rattle_slide_hash_base(
    uint16_t *table_ptr,
    size_t table_len,
    uint16_t wsize);

void chromium_zlib_rattle_slide_hash_opt(
    uint16_t *table_ptr,
    size_t table_len,
    uint16_t wsize);

#ifdef __cplusplus
}
#endif

#endif /* CHROMIUM_ZLIB_RATTLE_H_ */
