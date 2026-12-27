#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Phase 0 Static Analyzer for Hitman 2: Silent Assassin (Glacier 1 Engine).
Inspects PE headers, IAT/EAT tables, Z*_ClassInfo reflection metadata, and
validates all scene container formats (.ZIP, .TEX, .PRM, .LOC, .WHD) in read-only mode.
"""

import glob
import hashlib
import json
import os
import re
import struct
import sys
import zipfile


def parse_pe_info(path: str) -> dict:
    with open(path, "rb") as f:
        data = f.read()
    sha256 = hashlib.sha256(data).hexdigest()
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    mach, nsec, ts, _, _, optsz, chars = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    magic, lmaj, lmin = struct.unpack_from("<HBB", data, pe_off + 24)
    ep = struct.unpack_from("<I", data, pe_off + 24 + 16)[0]
    imgbase = struct.unpack_from("<I", data, pe_off + 24 + 28)[0]
    dd_off = pe_off + 24 + 96
    exp_rva, _ = struct.unpack_from("<II", data, dd_off)
    imp_rva, _ = struct.unpack_from("<II", data, dd_off + 8)
    rel_rva, rel_sz = struct.unpack_from("<II", data, dd_off + 40)

    secs = []
    raw_secs = []
    for i in range(nsec):
        name, vsz, va, rsz, rptr = struct.unpack_from("<8sIIII", data, pe_off + 24 + optsz + i * 40)
        raw_secs.append((name, vsz, va, rsz, rptr))
        secs.append({
            "name": name.rstrip(b"\x00").decode("ascii", errors="replace"),
            "va": va,
            "vsize": vsz,
            "raw_size": rsz,
            "raw_ptr": rptr,
        })

    def rva2off(rva: int):
        for _, vsz, va, rsz, rptr in raw_secs:
            if va <= rva < va + max(vsz, rsz):
                return rptr + (rva - va)
        return None

    exports = []
    if exp_rva:
        eo = rva2off(exp_rva)
        if eo is not None:
            _, _, _, _, base, nfuncs, nnames, addr_f, addr_n, addr_o = struct.unpack_from("<10I", data, eo)
            fo = rva2off(addr_f)
            no = rva2off(addr_n)
            oo = rva2off(addr_o)
            for i in range(nnames):
                nrva = struct.unpack_from("<I", data, no + i * 4)[0]
                ord_idx = struct.unpack_from("<H", data, oo + i * 2)[0]
                frva = struct.unpack_from("<I", data, fo + ord_idx * 4)[0]
                noff = rva2off(nrva)
                end = data.index(b"\x00", noff)
                exports.append({
                    "name": data[noff:end].decode("ascii", errors="replace"),
                    "rva": frva,
                    "va": imgbase + frva,
                    "ordinal": base + ord_idx,
                })

    imports = {}
    if imp_rva:
        ioff = rva2off(imp_rva)
        while ioff is not None:
            ilt, _, _, name_rva, iat = struct.unpack_from("<5I", data, ioff)
            if not name_rva:
                break
            noff = rva2off(name_rva)
            dll = data[noff:data.index(b"\x00", noff)].decode("ascii", errors="replace")
            toff = rva2off(ilt if ilt else iat)
            funcs = []
            slot_idx = 0
            while toff is not None:
                val = struct.unpack_from("<I", data, toff)[0]
                if not val:
                    break
                iat_va = imgbase + iat + slot_idx * 4
                if val & 0x80000000:
                    fname = f"ord_{val & 0xFFFF}"
                else:
                    foff = rva2off(val) + 2
                    fname = data[foff:data.index(b"\x00", foff)].decode("ascii", errors="replace")
                funcs.append({"name": fname, "iat_va": iat_va})
                toff += 4
                slot_idx += 1
            imports[dll] = funcs
            ioff += 20

    class_infos = sorted(set(
        m.decode("ascii", errors="ignore")
        for m in re.findall(rb"\bZ[A-Za-z0-9_]+_ClassInfo\b", data)
    ))

    return {
        "file": os.path.basename(path),
        "size": len(data),
        "sha256": sha256,
        "machine": hex(mach),
        "linker": f"{lmaj}.{lmin}",
        "image_base": imgbase,
        "entry_point_rva": ep,
        "entry_point_va": imgbase + ep,
        "has_reloc": bool(rel_rva and rel_sz),
        "sections": secs,
        "exports_count": len(exports),
        "exports": exports,
        "imports": imports,
        "class_infos_count": len(class_infos),
        "class_infos": class_infos,
    }


def scan_assets(game_dir: str) -> dict:
    zips = sorted(glob.glob(os.path.join(game_dir, "Scenes", "**", "*.ZIP"), recursive=True))
    tex_formats = {}
    total_tex = 0
    total_prm_chunks = 0
    total_loc_files = 0
    loc_samples = []
    prm_probe = []

    for zp in zips:
        with zipfile.ZipFile(zp, "r") as z:
            for info in z.infolist():
                up = info.filename.upper()
                if up.endswith(".TEX"):
                    b = z.read(info.filename)
                    if len(b) < 16:
                        continue
                    off1 = struct.unpack_from("<I", b, 0)[0]
                    pos = 0x10
                    while pos < off1 and pos + 36 < len(b):
                        esz = struct.unpack_from("<I", b, pos)[0]
                        if esz <= 36 or pos + esz > len(b):
                            break
                        f1 = b[pos + 4:pos + 8].decode("latin1", errors="replace")
                        f2 = b[pos + 8:pos + 12].decode("latin1", errors="replace")
                        key = f"{f1}/{f2}"
                        h, w, mips = struct.unpack_from("<HHI", b, pos + 16)
                        nend = b.index(b"\x00", pos + 36)
                        nm = b[pos + 36:nend].decode("latin1", errors="replace")
                        p = nend + 1
                        dsz = struct.unpack_from("<I", b, p)[0]
                        if key not in tex_formats:
                            tex_formats[key] = {
                                "count": 0,
                                "sample_name": nm,
                                "sample_w": w,
                                "sample_h": h,
                                "sample_mips": mips,
                                "sample_esz": esz,
                                "sample_dsz": dsz,
                                "sample_rem": (pos + esz) - (p + 4 + dsz),
                                "hdr_hex": b[pos:pos + 36].hex(" "),
                                "tail_hex": b[p + 4 + dsz:min(pos + esz, p + 4 + dsz + 32)].hex(" "),
                            }
                        tex_formats[key]["count"] += 1
                        total_tex += 1
                        pos += esz
                elif up.endswith(".PRM"):
                    b = z.read(info.filename)
                    if len(b) >= 16:
                        poff1, poff2, poff3, pcnt = struct.unpack_from("<4I", b, 0)
                        total_prm_chunks += pcnt
                        if len(prm_probe) < 3 and pcnt > 0 and poff2 + pcnt * 4 <= len(b):
                            offs = sorted(set(struct.unpack_from(f"<{pcnt}I", b, poff2)))
                            chunks_preview = []
                            for o in offs[:6]:
                                chunks_preview.append({
                                    "off": o,
                                    "hex": b[o:o + 48].hex(" "),
                                })
                            prm_probe.append({
                                "file": info.filename,
                                "size": len(b),
                                "poff1": poff1,
                                "poff2": poff2,
                                "pcnt": pcnt,
                                "first_vtx_hex": b[0x10:0x70].hex(" "),
                                "chunks_preview": chunks_preview,
                            })
                elif up.endswith(".LOC"):
                    total_loc_files += 1
                    if len(loc_samples) < 2:
                        b = z.read(info.filename)
                        # Extract readable strings from LOC
                        strs = [m.decode("latin1") for m in re.findall(rb"[\x20-\x7e\xa0-\xff]{4,120}", b)]
                        loc_samples.append({
                            "file": info.filename,
                            "size": len(b),
                            "head_hex": b[:96].hex(" "),
                            "sample_strings": strs[:20],
                        })

    whds = sorted(glob.glob(os.path.join(game_dir, "Scenes", "**", "*.WHD"), recursive=True))
    whd_sample = None
    if whds:
        wb = open(whds[0], "rb").read(256)
        whd_sample = {"file": os.path.basename(whds[0]), "hex": wb[:128].hex(" ")}

    return {
        "scene_zips": len(zips),
        "scene_whds": len(whds),
        "total_textures": total_tex,
        "tex_formats": tex_formats,
        "total_prm_chunks": total_prm_chunks,
        "prm_probe": prm_probe,
        "total_loc_files": total_loc_files,
        "loc_samples": loc_samples,
        "whd_sample": whd_sample,
    }


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    game_dir = os.path.join(root, "game_files")
    out_dir = os.path.join(root, "docs", "analysis")
    os.makedirs(out_dir, exist_ok=True)

    binaries = {}
    for fn in ["hitman2.exe", "RenderD3D.dll", "RenderOpenGL.dll", "xmlparse.dll", "jpegdll.dll", "eax.dll", "p5dll.dll"]:
        p = os.path.join(game_dir, fn)
        if os.path.exists(p):
            binaries[fn] = parse_pe_info(p)

    assets = scan_assets(game_dir)
    report = {"binaries": binaries, "assets": assets}
    out_path = os.path.join(out_dir, "phase0_report.json")
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)

    print(f"Wrote {out_path}")
    print(f"hitman2.exe SHA256: {binaries['hitman2.exe']['sha256']}")
    print(f"hitman2.exe exports: {binaries['hitman2.exe']['exports_count']}, classes: {binaries['hitman2.exe']['class_infos_count']}")
    print(f"Scene ZIPs: {assets['scene_zips']}, Total Textures: {assets['total_textures']}, PRM Chunks: {assets['total_prm_chunks']}, LOC files: {assets['total_loc_files']}")
    for k, v in assets["tex_formats"].items():
        print(f"  TEX {k}: count={v['count']} sample={v['sample_name']} ({v['sample_w']}x{v['sample_h']} mips={v['sample_mips']}) dsz={v['sample_dsz']} rem={v['sample_rem']} tail={v['tail_hex']}")
    if assets["prm_probe"]:
        p0 = assets["prm_probe"][0]
        print(f"PRM Probe ({p0['file']}): size={p0['size']} poff1={hex(p0['poff1'])} poff2={hex(p0['poff2'])} pcnt={p0['pcnt']}")
        for c in p0["chunks_preview"][:4]:
            print(f"  chunk @ {hex(c['off'])}: {c['hex']}")


if __name__ == "__main__":
    main()
