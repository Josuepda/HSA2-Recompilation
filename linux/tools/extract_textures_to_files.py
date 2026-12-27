#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Offline File-Based Texture Extractor for Hitman 2: Silent Assassin.
Extracts .TEX textures from game_files/Scenes/*.ZIP directly to standard .png files
in user_data/textures_files/ so textures are inspected strictly as files in Explorer
(never through the game Launcher).
"""

import glob
import os
import struct
import sys
import zipfile
from PIL import Image


def rgb565(c: int):
    r = ((c >> 11) & 31) * 255 // 31
    g = ((c >> 5) & 63) * 255 // 63
    b = (c & 31) * 255 // 31
    return (r, g, b)


def decode_dxt1(src: bytes, w: int, h: int) -> bytes:
    out = bytearray(w * h * 4)
    bw, bh = (w + 3) // 4, (h + 3) // 4
    pos = 0
    for by in range(bh):
        for bx in range(bw):
            if pos + 8 > len(src):
                return bytes(out)
            c0, c1, bits = struct.unpack_from("<HHI", src, pos)
            pos += 8
            r0, g0, b0 = rgb565(c0)
            r1, g1, b1 = rgb565(c1)
            pal = [(r0, g0, b0, 255), (r1, g1, b1, 255)]
            if c0 > c1:
                pal.append(((2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3, 255))
                pal.append(((r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3, 255))
            else:
                pal.append(((r0 + r1) // 2, (g0 + g1) // 2, (b0 + b1) // 2, 255))
                pal.append((0, 0, 0, 0))
            for py in range(4):
                y = by * 4 + py
                if y >= h:
                    continue
                for px in range(4):
                    x = bx * 4 + px
                    idx = (bits >> (2 * (py * 4 + px))) & 3
                    if x < w:
                        o = (y * w + x) * 4
                        out[o:o + 4] = bytes(pal[idx])
    return bytes(out)


def decode_dxt3(src: bytes, w: int, h: int) -> bytes:
    out = bytearray(w * h * 4)
    bw, bh = (w + 3) // 4, (h + 3) // 4
    pos = 0
    for by in range(bh):
        for bx in range(bw):
            if pos + 16 > len(src):
                return bytes(out)
            alpha_blk = src[pos:pos + 8]
            c0, c1, bits = struct.unpack_from("<HHI", src, pos + 8)
            pos += 16
            r0, g0, b0 = rgb565(c0)
            r1, g1, b1 = rgb565(c1)
            pal = [
                (r0, g0, b0),
                (r1, g1, b1),
                ((2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3),
                ((r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3),
            ]
            for py in range(4):
                y = by * 4 + py
                if y >= h:
                    continue
                arow = struct.unpack_from("<H", alpha_blk, py * 2)[0]
                for px in range(4):
                    x = bx * 4 + px
                    idx = (bits >> (2 * (py * 4 + px))) & 3
                    a = ((arow >> (px * 4)) & 0xF) * 17
                    if x < w:
                        o = (y * w + x) * 4
                        r, g, b = pal[idx]
                        out[o:o + 4] = bytes((r, g, b, a))
    return bytes(out)


def extract_scene_tex(zip_path: str, out_root: str) -> int:
    count = 0
    scene_stem = os.path.splitext(os.path.basename(zip_path))[0]
    dst_dir = os.path.join(out_root, scene_stem)
    os.makedirs(dst_dir, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as z:
        for nm in z.namelist():
            if not nm.upper().endswith(".TEX"):
                continue
            b = z.read(nm)
            if len(b) < 32:
                continue
            off1 = struct.unpack_from("<I", b, 0)[0]
            pos = 0x10
            while pos + 40 < min(off1, len(b)):
                esz = struct.unpack_from("<I", b, pos)[0]
                if esz <= 40 or pos + esz > len(b):
                    break
                f1 = b[pos + 4:pos + 8]
                h, w, mips = struct.unpack_from("<HHI", b, pos + 16)
                nend = b.index(b"\x00", pos + 36)
                tname = b[pos + 36:nend].decode("latin1", errors="replace")
                safe_name = "".join(c if c.isalnum() or c in "_-" else "_" for c in tname)
                p = nend + 1
                dsz = struct.unpack_from("<I", b, p)[0]
                p += 4
                rgba = None
                if f1 == b"1TXD":
                    rgba = decode_dxt1(b[p:p + dsz], w, h)
                elif f1 == b"3TXD":
                    rgba = decode_dxt3(b[p:p + dsz], w, h)
                elif f1 == b"ABGR":
                    rgba = b[p:p + w * h * 4]
                elif f1 == b"NLAP":
                    pal_pos = p + dsz
                    for _ in range(1, mips):
                        if pal_pos + 4 <= pos + esz:
                            msz = struct.unpack_from("<I", b, pal_pos)[0]
                            pal_pos += 4 + msz
                    pal = [(i, i, i, 255) for i in range(256)]
                    if pal_pos + 4 <= pos + esz:
                        pcnt = min(256, struct.unpack_from("<I", b, pal_pos)[0])
                        pal_pos += 4
                        for c in range(pcnt):
                            if pal_pos + 4 <= pos + esz:
                                pal[c] = tuple(b[pal_pos:pal_pos + 4])
                                pal_pos += 4
                    buf = bytearray(w * h * 4)
                    for i in range(min(w * h, dsz)):
                        buf[i * 4:i * 4 + 4] = bytes(pal[b[p + i]])
                    rgba = bytes(buf)
                if rgba and len(rgba) == w * h * 4:
                    img = Image.frombytes("RGBA", (w, h), rgba)
                    img.save(os.path.join(dst_dir, f"{count:04d}_{safe_name}.png"))
                    count += 1
                pos += esz
    return count


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    game_dir = os.path.join(root, "game_files")
    out_dir = os.path.join(root, "user_data", "textures_files")
    filter_scene = sys.argv[1] if len(sys.argv) > 1 else None
    zips = sorted(glob.glob(os.path.join(game_dir, "Scenes", "**", "*.ZIP"), recursive=True))
    total = 0
    for zp in zips:
        if filter_scene and filter_scene.lower() not in zp.lower():
            continue
        total += extract_scene_tex(zp, out_dir)
    print(f"Extracted {total} PNG texture files to: {out_dir}")


if __name__ == "__main__":
    main()
