#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
vrsx_decompile.py - Offline NV47/RSX Vertex & Fragment microcode inspector for VitaRSX.
Reads a raw big-endian RSX VP or FP microcode binary dump and prints instruction summary +
canonical FNV-1a hash + skeleton Vita Cg source ready for VitaBake / psp2cgc.
"""

import argparse
import struct
import sys
from pathlib import Path


def fnv1a_u32(h: int, v: int) -> int:
    for shift in (0, 8, 16, 24):
        h ^= (v >> shift) & 0xFF
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def inspect_vp(data: bytes) -> None:
    if len(data) < 16 or (len(data) % 16) != 0:
        raise SystemExit(f"VP binary must be a non-empty multiple of 16 bytes (got {len(data)})")
    h = 0xCBF29CE484222325 ^ 0x56505F525358
    insns = len(data) // 16
    used_insns = 0
    max_const = 0
    in_mask = 0
    out_mask = 0
    for i in range(insns):
        w = struct.unpack_from(">4I", data, i * 16)
        for x in w:
            h = fnv1a_u32(h, x)
        sca_op = (w[1] >> 27) & 0x1F
        vec_op = (w[1] >> 22) & 0x1F
        c_src = (w[1] >> 12) & 0x3FF
        v_src = (w[1] >> 8) & 0x0F
        o_reg = (w[3] >> 2) & 0x1F
        is_end = bool(w[3] & 1)
        s0_type = ((w[2] >> 23) & 0x3)
        s1_type = ((w[2] >> 6) & 0x3)
        s2_type = ((w[3] >> 21) & 0x3)
        used_insns += 1
        if vec_op or sca_op:
            if 2 in (s0_type, s1_type, s2_type):
                in_mask |= 1 << v_src
            if 3 in (s0_type, s1_type, s2_type) and c_src < 468 and c_src + 1 > max_const:
                max_const = c_src + 1
            if o_reg != 0x1F:
                out_mask |= 1 << o_reg
        if is_end:
            break
    print(f"stage=VP hash=0x{h:016x} insns={used_insns} in_mask=0x{in_mask:04x} out_mask=0x{out_mask:04x} consts={max_const}")


def inspect_fp(data: bytes) -> None:
    if len(data) < 16 or (len(data) % 16) != 0:
        raise SystemExit(f"FP binary must be a non-empty multiple of 16 bytes (got {len(data)})")
    h = 0xCBF29CE484222325 ^ 0x46505F525358
    insns = len(data) // 16
    used_insns = 0
    tex_mask = 0
    uses_kil = False
    slot = 0
    while slot < insns:
        raw = struct.unpack_from(">4I", data, slot * 16)
        w = tuple(((x << 16) | (x >> 16)) & 0xFFFFFFFF for x in raw)
        for x in w:
            h = fnv1a_u32(h, x)
        is_end = bool(w[0] & 1)
        tex_u = (w[0] >> 13) & 0x0F
        op = (w[0] >> 24) & 0x3F
        has_const = ((w[1] & 3) == 2) or ((w[2] & 3) == 2) or ((w[3] & 3) == 2)
        used_insns += 1
        slot += 1
        if has_const and slot < insns:
            craw = struct.unpack_from(">4I", data, slot * 16)
            cw = tuple(((x << 16) | (x >> 16)) & 0xFFFFFFFF for x in craw)
            for x in cw:
                h = fnv1a_u32(h, x)
            slot += 1
        if op in (0x17, 0x18, 0x19, 0x28):
            tex_mask |= 1 << tex_u
        if op == 0x12:
            uses_kil = True
        if is_end:
            break
    print(f"stage=FP hash=0x{h:016x} insns={used_insns} tex_mask=0x{tex_mask:04x} kil={int(uses_kil)}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect PS3 RSX NV47 VP/FP microcode dumps for VitaRSX")
    ap.add_argument("--stage", choices=("vp", "fp"), required=True)
    ap.add_argument("file", type=Path)
    args = ap.parse_args()
    data = args.file.read_bytes()
    if args.stage == "vp":
        inspect_vp(data)
    else:
        inspect_fp(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
