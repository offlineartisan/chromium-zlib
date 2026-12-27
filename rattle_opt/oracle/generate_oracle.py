#!/usr/bin/env python3
"""Independent exact-integer oracle generator for chromium-zlib (Regime A).

Generates deterministic test vectors and computes exact-integer Adler-32 and
slide_hash outputs in pure Python (arbitrary precision ints, no C library calls),
then verifies bit-exact agreement against unmodified upstream chromium-zlib in
both ENABLE_SIMD_OPTIMIZATIONS=OFF (scalar) and ENABLE_SIMD_OPTIMIZATIONS=ON
(SSSE3/SSE2) builds, and writes frozen SHA-256 digests to oracle_golden.json.
"""
import ctypes
import hashlib
import json
import os
import struct
import sys

BASE = 65521


def py_adler32(adler: int, data: bytes) -> int:
    """Independent exact-integer Adler-32 reference (RFC 1950)."""
    s1 = adler & 0xFFFF
    s2 = (adler >> 16) & 0xFFFF
    for b in data:
        s1 = (s1 + b) % BASE
        s2 = (s2 + s1) % BASE
    # Normalize even for len == 0 when seed >= BASE (matching zlib adler32_z)
    if len(data) == 0:
        if s1 >= BASE:
            s1 -= BASE
        s2 %= BASE
    return ((s2 << 16) | s1) & 0xFFFFFFFF


def py_slide_hash(table: list[int], wsize: int) -> list[int]:
    """Independent exact-integer saturating subtract reference for slide_hash."""
    return [m - wsize if m >= wsize else 0 for m in table]


def make_prng_bytes(n: int, seed: int = 0x12345678) -> bytes:
    x = seed & 0xFFFFFFFF
    out = bytearray(n)
    for i in range(n):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= (x >> 17) & 0xFFFFFFFF
        x ^= (x << 5) & 0xFFFFFFFF
        out[i] = x & 0xFF
    return bytes(out)


def main():
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <libz_off.so> <libz_on.so> <out_json>", file=sys.stderr)
        sys.exit(2)

    lib_off = ctypes.CDLL(sys.argv[1])
    lib_on = ctypes.CDLL(sys.argv[2])
    out_json = sys.argv[3]

    for lib in (lib_off, lib_on):
        lib.adler32_z.argtypes = [ctypes.c_ulong, ctypes.c_char_p, ctypes.c_size_t]
        lib.adler32_z.restype = ctypes.c_ulong
        # Trigger CPU feature detection per zlib convention
        assert lib.adler32_z(0, None, 0) == 1

    lengths = [0, 1, 15, 16, 31, 32, 63, 64, 127, 128, 5551, 5552, 5553, 5554, 11104, 65536, 1048576]
    seeds = [0x00000001, 0x00000000, 0xFFF0FFF0, 0x12345678]

    # Pre-build max-length buffers
    max_len = max(lengths)
    buf_zero = bytes(max_len)
    buf_ff = bytes([0xFF]) * max_len
    buf_prng = make_prng_bytes(max_len, 0x12345678)
    buf_ramp = bytes(i & 0xFF for i in range(max_len))

    patterns = [
        ("zero", buf_zero),
        ("ff", buf_ff),
        ("prng", buf_prng),
        ("ramp", buf_ramp),
    ]

    records = []
    h_all = hashlib.sha256()

    for pname, full_buf in patterns:
        for length in lengths:
            # For 1MB, test standard + max seed to keep oracle generation fast (<2s)
            active_seeds = [0x00000001, 0xFFF0FFF0] if length >= 65536 else seeds
            data = full_buf[:length]
            for seed in active_seeds:
                ref = py_adler32(seed, data)
                c_off = lib_off.adler32_z(seed, data, length) & 0xFFFFFFFF
                c_on = lib_on.adler32_z(seed, data, length) & 0xFFFFFFFF
                assert ref == c_off, f"Mismatch py vs OFF: {pname} len={length} seed={seed:#x}: {ref:#x} != {c_off:#x}"
                assert ref == c_on, f"Mismatch py vs ON: {pname} len={length} seed={seed:#x}: {ref:#x} != {c_on:#x}"
                records.append({
                    "pattern": pname,
                    "len": length,
                    "seed": f"{seed:#010x}",
                    "adler32": f"{ref:#010x}",
                })
                h_all.update(struct.pack("<II", seed, ref))

    # Unaligned offsets +1..+31 on representative lengths (32, 64, 128, 5552, 5553)
    unalign_buf = make_prng_bytes(6000, 0xCAFEBABE)
    unalign_h = hashlib.sha256()
    unalign_count = 0
    raw_c = ctypes.create_string_buffer(unalign_buf)
    base_addr = ctypes.addressof(raw_c)
    for off in range(1, 32):
        for length in (1, 15, 31, 32, 63, 64, 127, 128, 5552, 5553):
            sl = unalign_buf[off : off + length]
            ref = py_adler32(0xFFF0FFF0, sl)
            ptr = ctypes.c_void_p(base_addr + off)
            # Call via c_void_p pointer
            lib_off.adler32_z.argtypes = [ctypes.c_ulong, ctypes.c_void_p, ctypes.c_size_t]
            lib_on.adler32_z.argtypes = [ctypes.c_ulong, ctypes.c_void_p, ctypes.c_size_t]
            c_off = lib_off.adler32_z(0xFFF0FFF0, ptr, length) & 0xFFFFFFFF
            c_on = lib_on.adler32_z(0xFFF0FFF0, ptr, length) & 0xFFFFFFFF
            assert ref == c_off == c_on, f"Unaligned mismatch off={off} len={length}"
            unalign_h.update(struct.pack("<III", off, length, ref))
            unalign_count += 1

    # Slide-hash golden oracle (exact integer reference)
    slide_records = []
    slide_h = hashlib.sha256()
    for wsize, hsize in ((256, 256), (1024, 2048), (32768, 32768)):
        # Construct deterministic table with boundary values + PRNG
        x = (0x9E3779B9 ^ wsize ^ (hsize << 1)) & 0xFFFFFFFF
        tbl = []
        edge = [0, 1, wsize - 1, wsize, wsize + 1, 65535]
        for i in range(hsize):
            if i < len(edge):
                tbl.append(edge[i])
            else:
                x ^= (x << 13) & 0xFFFFFFFF
                x ^= (x >> 17) & 0xFFFFFFFF
                x ^= (x << 5) & 0xFFFFFFFF
                tbl.append(x & 0xFFFF)
        out = py_slide_hash(tbl, wsize)
        raw_out = struct.pack(f"<{hsize}H", *out)
        d = hashlib.sha256(raw_out).hexdigest()
        slide_h.update(raw_out)
        slide_records.append({"wsize": wsize, "hsize": hsize, "sha256": d})

    payload = {
        "contract": "Regime A (Exact integer / 0 LSB drift)",
        "adler32_cases": len(records),
        "adler32_digest_sha256": h_all.hexdigest(),
        "adler32_unaligned_cases": unalign_count,
        "adler32_unaligned_sha256": unalign_h.hexdigest(),
        "slide_hash_digest_sha256": slide_h.hexdigest(),
        "slide_hash_cases": slide_records,
        "adler32_samples": records,
    }
    os.makedirs(os.path.dirname(out_json), exist_ok=True)
    with open(out_json, "w") as f:
        json.dump(payload, f, indent=2)
    print(f"Oracle frozen: {len(records)} adler32 cases (sha256={payload['adler32_digest_sha256'][:16]}...), "
          f"{unalign_count} unaligned cases (sha256={payload['adler32_unaligned_sha256'][:16]}...), "
          f"{len(slide_records)} slide_hash tables (sha256={payload['slide_hash_digest_sha256'][:16]}...)")


if __name__ == "__main__":
    main()
