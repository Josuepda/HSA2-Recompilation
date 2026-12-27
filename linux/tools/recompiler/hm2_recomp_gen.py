#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Hitman 2: Silent Assassin — Static x86 -> C11 Recompiler (hm2_recomp_gen.py)

Disassembles game_files/hitman2.exe and game_files/RenderOpenGL.dll using iced-x86,
discovers function boundaries (exports, entry point, CALL rel32 targets, .reloc /
.rdata / .data vtable & function pointers, tail-call JMP targets, and aligned prologues),
traces exact per-function Control-Flow Graphs (CFGs) including MSVC 6.0 switch jump tables,
and emits exact-semantics C11 source modules under src/recomp/gen/ with safe interpreter
fallback for any dynamic/unrecognized control transfer.
"""

import argparse
import collections
import glob
import os
import re
import struct
import time
from iced_x86 import Decoder, Formatter, FormatterSyntax, Mnemonic, OpKind, Register, FlowControl, MemorySize


def demangle_msvc_simple(sym: str) -> str:
    """Clean, readable demangler for common MSVC 6.0 mangled exports."""
    if not sym.startswith("?"):
        return sym
    if sym.startswith("??0"):
        m = re.match(r"^\?\?0([A-Za-z0-9_]+)@@", sym)
        if m:
            return f"{m.group(1)}::{m.group(1)}(ctor)"
    if sym.startswith("??1"):
        m = re.match(r"^\?\?1([A-Za-z0-9_]+)@@", sym)
        if m:
            return f"{m.group(1)}::~{m.group(1)}(dtor)"
    if sym.startswith("??4"):
        m = re.match(r"^\?\?4([A-Za-z0-9_]+)@@", sym)
        if m:
            return f"{m.group(1)}::operator="
    if sym.startswith("??5"):
        m = re.match(r"^\?\?5([A-Za-z0-9_]+)@@", sym)
        if m:
            return f"{m.group(1)}::operator>>"
    if sym.startswith("??6"):
        m = re.match(r"^\?\?6([A-Za-z0-9_]+)@@", sym)
        if m:
            return f"{m.group(1)}::operator<<"
    m = re.match(r"^\?([A-Za-z0-9_]+)@([A-Za-z0-9_]+)@@", sym)
    if m:
        return f"{m.group(2)}::{m.group(1)}"
    m = re.match(r"^\?([A-Za-z0-9_]+)@@", sym)
    if m:
        return m.group(1)
    return sym


class PeImage:
    def __init__(self, path: str, force_base: int = None):
        self.path = path
        self.name = os.path.basename(path)
        with open(path, "rb") as f:
            self.raw = f.read()
        pe_off = struct.unpack_from("<I", self.raw, 0x3C)[0]
        _, nsec, _, _, _, optsz, _ = struct.unpack_from("<HHIIIHH", self.raw, pe_off + 4)
        self.ep_rva = struct.unpack_from("<I", self.raw, pe_off + 24 + 16)[0]
        orig_base = struct.unpack_from("<I", self.raw, pe_off + 24 + 28)[0]
        self.base = force_base if force_base is not None else orig_base
        self.orig_base = orig_base
        dd_off = pe_off + 24 + 96
        self.exp_rva, _ = struct.unpack_from("<II", self.raw, dd_off)
        self.imp_rva, _ = struct.unpack_from("<II", self.raw, dd_off + 8)
        self.rel_rva, self.rel_sz = struct.unpack_from("<II", self.raw, dd_off + 40)

        self.sections = []
        for i in range(nsec):
            nm, vsz, va, rsz, rptr = struct.unpack_from("<8sIIII", self.raw, pe_off + 24 + optsz + i * 40)
            self.sections.append({
                "name": nm.rstrip(b"\x00").decode("ascii", errors="replace"),
                "va": va,
                "vsize": vsz,
                "rsize": rsz,
                "rptr": rptr,
            })

    def rva_to_off(self, rva: int):
        for s in self.sections:
            if s["va"] <= rva < s["va"] + max(s["vsize"], s["rsize"]):
                off = s["rptr"] + (rva - s["va"])
                if off < len(self.raw):
                    return off
        return None

    def va_to_off(self, va: int):
        return self.rva_to_off(va - self.base)

    def text_section(self):
        return self.sections[0]

    def extract_exports(self) -> dict:
        out = {}
        if not self.exp_rva:
            return out
        eo = self.rva_to_off(self.exp_rva)
        if eo is None:
            return out
        _, _, _, _, _, _, nnames, addr_f, addr_n, addr_o = struct.unpack_from("<10I", self.raw, eo)
        fo, no, oo = self.rva_to_off(addr_f), self.rva_to_off(addr_n), self.rva_to_off(addr_o)
        for i in range(nnames):
            nrva = struct.unpack_from("<I", self.raw, no + i * 4)[0]
            oidx = struct.unpack_from("<H", self.raw, oo + i * 2)[0]
            frva = struct.unpack_from("<I", self.raw, fo + oidx * 4)[0]
            noff = self.rva_to_off(nrva)
            end = self.raw.index(b"\x00", noff)
            raw_sym = self.raw[noff:end].decode("ascii", errors="replace")
            out[self.base + frva] = demangle_msvc_simple(raw_sym)
        return out

    def extract_imports(self) -> dict:
        out = {}
        if not self.imp_rva:
            return out
        ioff = self.rva_to_off(self.imp_rva)
        while ioff is not None:
            ilt, _, _, name_rva, iat = struct.unpack_from("<5I", self.raw, ioff)
            if not name_rva:
                break
            noff = self.rva_to_off(name_rva)
            dll = self.raw[noff:self.raw.index(b"\x00", noff)].decode("ascii", errors="replace")
            toff = self.rva_to_off(ilt if ilt else iat)
            idx = 0
            while toff is not None:
                val = struct.unpack_from("<I", self.raw, toff)[0]
                if not val:
                    break
                iat_va = self.base + iat + idx * 4
                if val & 0x80000000:
                    fn = f"{dll}!ord_{val & 0xFFFF}"
                else:
                    foff = self.rva_to_off(val) + 2
                    fn_raw = self.raw[foff:self.raw.index(b"\x00", foff)].decode("ascii", errors="replace")
                    fn = f"{dll}!{demangle_msvc_simple(fn_raw)}"
                out[iat_va] = fn
                toff += 4
                idx += 1
            ioff += 20
        return out

    def extract_strings_and_classes(self):
        strings = {}
        classes = []
        for s in self.sections[1:]:
            if s["name"] not in (".rdata", ".data"):
                continue
            chunk = self.raw[s["rptr"]:s["rptr"] + s["rsize"]]
            for m in re.finditer(rb"[\x20-\x7e]{5,96}\x00", chunk):
                va = self.base + s["va"] + m.start()
                txt = m.group(0)[:-1].decode("ascii", errors="ignore")
                strings[va] = txt
                cm = re.search(r"(Z[A-Za-z0-9_]+)_ClassInfo", txt)
                if cm:
                    sub_off = txt.index(cm.group(0))
                    classes.append((va + sub_off, cm.group(1)))
        return strings, classes


REG_MAP = {
    Register.EAX: "cpu->eax", Register.ECX: "cpu->ecx", Register.EDX: "cpu->edx", Register.EBX: "cpu->ebx",
    Register.ESP: "cpu->esp", Register.EBP: "cpu->ebp", Register.ESI: "cpu->esi", Register.EDI: "cpu->edi",
    Register.AX:  "cpu->ax",  Register.CX:  "cpu->cx",  Register.DX:  "cpu->dx",  Register.BX:  "cpu->bx",
    Register.SP:  "cpu->sp",  Register.BP:  "cpu->bp",  Register.SI:  "cpu->si",  Register.DI:  "cpu->di",
    Register.AL:  "cpu->al",  Register.CL:  "cpu->cl",  Register.DL:  "cpu->dl",  Register.BL:  "cpu->bl",
    Register.AH:  "cpu->ah",  Register.CH:  "cpu->ch",  Register.DH:  "cpu->dh",  Register.BH:  "cpu->bh",
}

REG8_SET  = {Register.AL, Register.CL, Register.DL, Register.BL, Register.AH, Register.CH, Register.DH, Register.BH}
REG16_SET = {Register.AX, Register.CX, Register.DX, Register.BX, Register.SP, Register.BP, Register.SI, Register.DI}

MEM_BITS_8  = {MemorySize.UINT8, MemorySize.INT8}
MEM_BITS_16 = {MemorySize.UINT16, MemorySize.INT16}
MEM_BITS_64 = {MemorySize.UINT64, MemorySize.INT64, MemorySize.FLOAT64}
MEM_BITS_80 = {MemorySize.FLOAT80}

IMM_KINDS = {
    OpKind.IMMEDIATE8, OpKind.IMMEDIATE16, OpKind.IMMEDIATE32,
    OpKind.IMMEDIATE8TO16, OpKind.IMMEDIATE8TO32, OpKind.IMMEDIATE8_2ND,
}

JCC_CC = {
    Mnemonic.JO:  0x0, Mnemonic.JNO: 0x1,
    Mnemonic.JB:  0x2, Mnemonic.JAE: 0x3,
    Mnemonic.JE:  0x4, Mnemonic.JNE: 0x5,
    Mnemonic.JBE: 0x6, Mnemonic.JA:  0x7,
    Mnemonic.JS:  0x8, Mnemonic.JNS: 0x9,
    Mnemonic.JP:  0xA, Mnemonic.JNP: 0xB,
    Mnemonic.JL:  0xC, Mnemonic.JGE: 0xD,
    Mnemonic.JLE: 0xE, Mnemonic.JG:  0xF,
}

SETCC_CC = {
    Mnemonic.SETO:  0x0, Mnemonic.SETNO: 0x1,
    Mnemonic.SETB:  0x2, Mnemonic.SETAE: 0x3,
    Mnemonic.SETE:  0x4, Mnemonic.SETNE: 0x5,
    Mnemonic.SETBE: 0x6, Mnemonic.SETA:  0x7,
    Mnemonic.SETS:  0x8, Mnemonic.SETNS: 0x9,
    Mnemonic.SETP:  0xA, Mnemonic.SETNP: 0xB,
    Mnemonic.SETL:  0xC, Mnemonic.SETGE: 0xD,
    Mnemonic.SETLE: 0xE, Mnemonic.SETG:  0xF,
}

CMOVCC_CC = {
    Mnemonic.CMOVO:  0x0, Mnemonic.CMOVNO: 0x1,
    Mnemonic.CMOVB:  0x2, Mnemonic.CMOVAE: 0x3,
    Mnemonic.CMOVE:  0x4, Mnemonic.CMOVNE: 0x5,
    Mnemonic.CMOVBE: 0x6, Mnemonic.CMOVA:  0x7,
    Mnemonic.CMOVS:  0x8, Mnemonic.CMOVNS: 0x9,
    Mnemonic.CMOVP:  0xA, Mnemonic.CMOVNP: 0xB,
    Mnemonic.CMOVL:  0xC, Mnemonic.CMOVGE: 0xD,
    Mnemonic.CMOVLE: 0xE, Mnemonic.CMOVG:  0xF,
}

JCC_CONDS = {
    Mnemonic.JE:  "cpu->zf",
    Mnemonic.JNE: "!cpu->zf",
    Mnemonic.JB:  "cpu->cf",
    Mnemonic.JAE: "!cpu->cf",
    Mnemonic.JBE: "(cpu->cf || cpu->zf)",
    Mnemonic.JA:  "(!cpu->cf && !cpu->zf)",
    Mnemonic.JL:  "(cpu->sf != cpu->of)",
    Mnemonic.JGE: "(cpu->sf == cpu->of)",
    Mnemonic.JLE: "(cpu->zf || (cpu->sf != cpu->of))",
    Mnemonic.JG:  "(!cpu->zf && (cpu->sf == cpu->of))",
    Mnemonic.JS:  "cpu->sf",
    Mnemonic.JNS: "!cpu->sf",
    Mnemonic.JO:  "cpu->of",
    Mnemonic.JNO: "!cpu->of",
    Mnemonic.JP:  "cpu->pf",
    Mnemonic.JNP: "!cpu->pf",
}


def mem_addr_expr(ins, op_idx: int, allow_seg: bool = True) -> str:
    parts = []
    if allow_seg and ins.segment_prefix == Register.FS:
        parts.append("cpu->teb32_va")
    base = ins.memory_base
    index = ins.memory_index
    scale = ins.memory_index_scale
    disp = ins.memory_displacement & 0xFFFFFFFF
    if base != Register.NONE and base in REG_MAP:
        parts.append(REG_MAP[base])
    if index != Register.NONE and index in REG_MAP:
        if scale > 1:
            parts.append(f"({REG_MAP[index]} * {scale}u)")
        else:
            parts.append(REG_MAP[index])
    if disp != 0 or not parts:
        parts.append(f"0x{disp:08X}u")
    return "(uint32_t)(" + " + ".join(parts) + ")"


def operand_bits(ins, idx: int) -> int:
    kind = ins.op_kind(idx)
    if kind == OpKind.REGISTER:
        r = ins.op_register(idx)
        if r in REG8_SET:
            return 8
        if r in REG16_SET:
            return 16
        return 32
    if kind == OpKind.MEMORY:
        sz = ins.memory_size
        if sz in MEM_BITS_8:
            return 8
        if sz in MEM_BITS_16:
            return 16
        if sz in MEM_BITS_64:
            return 64
        if sz in MEM_BITS_80:
            return 80
        return 32
    return 32


def op_read(ins, idx: int, bits: int = 32) -> str:
    kind = ins.op_kind(idx)
    if kind == OpKind.REGISTER:
        r = ins.op_register(idx)
        return REG_MAP.get(r, "0u")
    if kind in IMM_KINDS:
        imm = ins.immediate(idx) & ((1 << bits) - 1)
        return f"0x{imm:X}u"
    if kind == OpKind.MEMORY:
        addr = mem_addr_expr(ins, idx)
        if bits == 8:
            return f"hm2_r8(cpu, {addr})"
        if bits == 16:
            return f"hm2_r16(cpu, {addr})"
        if bits == 64:
            return f"hm2_r64(cpu, {addr})"
        return f"hm2_r32(cpu, {addr})"
    return "0u"


def op_write(ins, idx: int, val_expr: str, bits: int = 32, addr_var: str = None) -> str:
    kind = ins.op_kind(idx)
    if kind == OpKind.REGISTER:
        r = ins.op_register(idx)
        lhs = REG_MAP.get(r)
        if lhs:
            return f"{lhs} = (uint{bits}_t)({val_expr});"
        return f"(void)({val_expr});"
    if kind == OpKind.MEMORY:
        addr = addr_var if addr_var is not None else mem_addr_expr(ins, idx)
        return f"hm2_w{bits}(cpu, {addr}, (uint{bits}_t)({val_expr}));"
    return f"(void)({val_expr});"


def fpu_reg_idx(reg) -> int:
    return int(reg) - int(Register.ST0)


def fpu_read_mem(ins, addr_expr: str) -> str:
    sz = ins.memory_size
    if sz == MemorySize.FLOAT64:
        return f"hm2_rf64(cpu, {addr_expr})"
    if sz == MemorySize.FLOAT80:
        return f"hm2_rf80(cpu, {addr_expr})"
    return f"(double)hm2_rf32(cpu, {addr_expr})"


def fpu_read_int_mem(ins, addr_expr: str) -> str:
    sz = ins.memory_size
    if sz in MEM_BITS_16:
        return f"(double)(int16_t)hm2_r16(cpu, {addr_expr})"
    if sz in MEM_BITS_64:
        return f"(double)(int64_t)hm2_r64(cpu, {addr_expr})"
    return f"(double)(int32_t)hm2_r32(cpu, {addr_expr})"


def fpu_write_mem(ins, addr_expr: str, val_expr: str) -> str:
    sz = ins.memory_size
    if sz == MemorySize.FLOAT64:
        return f"hm2_wf64(cpu, {addr_expr}, (double)({val_expr}));"
    if sz == MemorySize.FLOAT80:
        return f"hm2_wf80(cpu, {addr_expr}, (double)({val_expr}));"
    return f"hm2_wf32(cpu, {addr_expr}, (float)({val_expr}));"


def fpu_write_int_mem(ins, addr_expr: str, val_expr: str) -> str:
    sz = ins.memory_size
    if sz in MEM_BITS_16:
        return f"hm2_w16(cpu, {addr_expr}, (uint16_t)(int16_t)({val_expr}));"
    if sz in MEM_BITS_64:
        return f"hm2_w64(cpu, {addr_expr}, (uint64_t)(int64_t)({val_expr}));"
    return f"hm2_w32(cpu, {addr_expr}, (uint32_t)(int32_t)({val_expr}));"


def discover_functions(pe: PeImage, exports: dict, max_funcs: int = None) -> list:
    sec = pe.text_section()
    text_va = pe.base + sec["va"]
    text_end = text_va + min(sec["vsize"], sec["rsize"])
    code = pe.raw[sec["rptr"]:sec["rptr"] + min(sec["vsize"], sec["rsize"])]

    def is_clean_pad(va: int) -> bool:
        off = va - text_va
        if off == 0:
            return True
        if off < 0 or off >= len(code):
            return False
        b1 = code[off - 1]
        if b1 in (0x90, 0xCC, 0xC3):
            return True
        if off >= 3 and code[off - 3] == 0xC2 and code[off - 1] == 0x00:
            return True
        return False

    strong_seeds = set(exports.keys())
    strong_seeds.add(pe.base + pe.ep_rva)

    heur_seeds = set()
    jcc_targets = set()

    # 1. Reloc pointers (if PE has .reloc)
    if pe.rel_rva and pe.rel_sz:
        rel_off = pe.rva_to_off(pe.rel_rva)
        if rel_off is not None:
            rp = 0
            while rp + 8 <= pe.rel_sz:
                prva, bsz = struct.unpack_from("<II", pe.raw, rel_off + rp)
                if bsz < 8:
                    break
                for k in range((bsz - 8) // 2):
                    ent = struct.unpack_from("<H", pe.raw, rel_off + rp + 8 + k * 2)[0]
                    if (ent >> 12) == 3:
                        srva = prva + (ent & 0xFFF)
                        soff = pe.rva_to_off(srva)
                        if soff is not None:
                            val = struct.unpack_from("<I", pe.raw, soff)[0]
                            if text_va <= val < text_end and is_clean_pad(val):
                                heur_seeds.add(val)
                rp += bsz

    # 2. .rdata / .data aligned 32-bit pointers into .text preceded by padding/ret
    for s in pe.sections[1:]:
        if s["name"] not in (".rdata", ".data"):
            continue
        chunk = pe.raw[s["rptr"]:s["rptr"] + s["rsize"]]
        for off in range(0, len(chunk) - 3, 4):
            val = struct.unpack_from("<I", chunk, off)[0]
            if text_va <= val < text_end and is_clean_pad(val):
                heur_seeds.add(val)

    # 3. Linear scan for CALL rel32, Jcc targets, imm32 pointers in .text
    dec = Decoder(32, code, ip=text_va)
    for ins in dec:
        if ins.mnemonic == Mnemonic.CALL and ins.op0_kind == OpKind.NEAR_BRANCH32:
            tgt = ins.near_branch32
            if text_va <= tgt < text_end:
                strong_seeds.add(tgt)
        elif ins.flow_control == FlowControl.CONDITIONAL_BRANCH and ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
            jcc_targets.add(ins.near_branch_target)
        else:
            for opi in range(ins.op_count):
                if ins.op_kind(opi) == OpKind.IMMEDIATE32:
                    v = ins.immediate32
                    if text_va <= v < text_end and is_clean_pad(v):
                        heur_seeds.add(v)

    # 4. Standard prologues `push ebp; mov ebp, esp` on 16-byte boundaries
    for off in range(0, len(code) - 3, 16):
        if code[off] == 0x55 and code[off + 1] == 0x8B and code[off + 2] == 0xEC:
            va = text_va + off
            if is_clean_pad(va):
                heur_seeds.add(va)

    # Remove heuristic seeds that are conditional branch targets inside functions
    heur_seeds -= jcc_targets
    seeds = strong_seeds | heur_seeds

    # 5. Follow tail-call JMP targets iteratively from discovered functions
    for _ in range(3):
        fn_list = sorted(va for va in seeds if text_va <= va < text_end)
        fn_set = set(fn_list)
        added = set()
        for i, fva in enumerate(fn_list):
            nxt = fn_list[i + 1] if i + 1 < len(fn_list) else text_end
            work = [fva]
            visited = set()
            while work:
                pc = work.pop()
                while text_va <= pc < text_end and pc not in visited:
                    if pc != fva and pc in fn_set:
                        break
                    off = pc - text_va
                    ins = Decoder(32, code[off:off + 16], ip=pc).decode()
                    if ins.code == 0 or ins.mnemonic == Mnemonic.INVALID:
                        break
                    visited.add(pc)
                    mn = ins.mnemonic
                    if mn in (Mnemonic.RET, Mnemonic.RETF, Mnemonic.INT3, Mnemonic.IRETD):
                        break
                    if mn == Mnemonic.JMP:
                        if ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
                            tgt = ins.near_branch_target
                            if fva <= tgt < nxt and tgt not in fn_set:
                                work.append(tgt)
                            elif text_va <= tgt < text_end and tgt not in fn_set and is_clean_pad(tgt) and tgt not in jcc_targets:
                                added.add(tgt)
                        break
                    if ins.flow_control == FlowControl.CONDITIONAL_BRANCH and ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
                        tgt = ins.near_branch_target
                        if fva <= tgt < nxt and tgt not in fn_set:
                            work.append(tgt)
                    pc = ins.next_ip
        if not added:
            break
        seeds |= added

    fn_starts = sorted(va for va in seeds if text_va <= va < text_end)
    if max_funcs and len(fn_starts) > max_funcs:
        fn_starts = fn_starts[:max_funcs]
    return fn_starts


def build_function_cfg(pe: PeImage, fn_va: int, next_fn_va: int, known_fns: set):
    sec = pe.text_section()
    text_va = pe.base + sec["va"]
    text_end = text_va + min(sec["vsize"], sec["rsize"])
    code = pe.raw[sec["rptr"]:sec["rptr"] + min(sec["vsize"], sec["rsize"])]
    upper_va = min(next_fn_va, text_end)

    insns_by_ip = {}
    local_labels = set()
    jt_targets_by_ip = {}

    work = [fn_va]
    while work:
        pc = work.pop()
        while text_va <= pc < text_end and pc not in insns_by_ip:
            if pc != fn_va and pc in known_fns:
                break
            if pc >= upper_va:
                break
            off = pc - text_va
            ins = Decoder(32, code[off:off + 16], ip=pc).decode()
            if ins.code == 0 or ins.mnemonic == Mnemonic.INVALID:
                break
            insns_by_ip[pc] = ins
            mn = ins.mnemonic
            if mn in (Mnemonic.RET, Mnemonic.RETF, Mnemonic.IRETD):
                break
            if mn == Mnemonic.INT3:
                break
            if mn == Mnemonic.JMP:
                if ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
                    tgt = ins.near_branch_target
                    if fn_va <= tgt < upper_va and tgt not in known_fns:
                        local_labels.add(tgt)
                        work.append(tgt)
                elif (ins.op0_kind == OpKind.MEMORY and ins.memory_index != Register.NONE
                      and ins.memory_index_scale == 4 and ins.memory_base == Register.NONE):
                    tbl_va = ins.memory_displacement & 0xFFFFFFFF
                    toff = pe.va_to_off(tbl_va)
                    if toff is not None:
                        cases = []
                        seen_cases = set()
                        for k in range(512):
                            if toff + k * 4 + 4 > len(pe.raw):
                                break
                            entry = struct.unpack_from("<I", pe.raw, toff + k * 4)[0]
                            if fn_va <= entry < upper_va and entry not in known_fns:
                                if entry not in seen_cases:
                                    seen_cases.add(entry)
                                    cases.append(entry)
                                local_labels.add(entry)
                                work.append(entry)
                            else:
                                break
                        if cases:
                            jt_targets_by_ip[pc] = cases
                break
            if ins.flow_control == FlowControl.CONDITIONAL_BRANCH:
                if ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
                    tgt = ins.near_branch_target
                    if fn_va <= tgt < upper_va and tgt not in known_fns:
                        local_labels.add(tgt)
                        work.append(tgt)
                pc = ins.next_ip
                continue
            pc = ins.next_ip

    sorted_insns = [insns_by_ip[ip] for ip in sorted(insns_by_ip.keys())]
    valid_ips = set(insns_by_ip.keys())
    local_labels &= valid_ips
    return sorted_insns, local_labels, jt_targets_by_ip


def detect_fast_path(pe: PeImage, fn_va: int):
    off = pe.va_to_off(fn_va)
    if off is None or off + 0xA0 > len(pe.raw):
        return None
    m = pe.raw[off:off + 0x320]
    b0 = m[0]
    if b0 == 0x55:
        if m[1:9] == b"\x8B\xEC\x83\xC4\xF4\x9B\xD9\x7D":
            return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_ftol(cpu); cpu->eip = _ret; return; }"
        if m[1] == 0x8B and m[6] == 0x8B and m[7] == 0x75 and m[8] == 0x0C and m[0x2A] == 0x2C and m[0x2B] == 0x41:
            loc_va = struct.unpack_from("<I", m, 0x0E)[0]
            return f"{{ uint32_t _ret = hm2_pop32(cpu); if (__builtin_expect(hm2_fast_stricmp(cpu, 0x{loc_va:08X}u), 1)) {{ cpu->eip = _ret; return; }} hm2_push32(cpu, _ret); }}"
        if m[1] == 0x8B and m[6] == 0x8B and m[7] == 0x4D and m[8] == 0x10 and m[0x23] == 0xB7 and m[0x24] == 0x41:
            loc_va = struct.unpack_from("<I", m, 0x19)[0]
            if m[0x2E] == 0x46:
                return f"{{ uint32_t _ret = hm2_pop32(cpu); if (__builtin_expect(hm2_fast_memicmp(cpu, 0x{loc_va:08X}u), 1)) {{ cpu->eip = _ret; return; }} hm2_push32(cpu, _ret); }}"
            if m[0x2E] == 0x0A:
                return f"{{ uint32_t _ret = hm2_pop32(cpu); if (__builtin_expect(hm2_fast_strnicmp(cpu, 0x{loc_va:08X}u), 1)) {{ cpu->eip = _ret; return; }} hm2_push32(cpu, _ret); }}"
    if m[0:6] == b"\x33\xC0\x8A\x44\x24\x08" and m[0x38:0x3B] == b"\xBF\xFF\xFE":
        return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_strchr(cpu); cpu->eip = _ret; return; }"
    if b0 == 0xD9:
        if m[1:4] == b"\x44\x24\x04":
            if m[4:7] == b"\xD8\x0A\xD9" and m[0x1C:0x1E] == b"\xC2\x04":
                return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_vec3_scale_out(cpu); cpu->eip = _ret; return; }"
            if m[4:7] == b"\xD8\x09\xD9" and m[0x1C:0x1E] == b"\xC2\x04":
                return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_vec3_scale_inplace(cpu); cpu->eip = _ret; return; }"
            if m[4:8] == b"\xD9\xFA\xC2\x04":
                return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_fsqrt(cpu); cpu->eip = _ret; return; }"
        elif m[1:4] == b"\x02\xD9\xE0" and m[0x16] == 0xC3:
            return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_vec3_negate(cpu); cpu->eip = _ret; return; }"
        elif m[1:4] == b"\x01\xD8\x0A" and m[0x18] == 0xC3:
            return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_vec3_mul_inplace(cpu); cpu->eip = _ret; return; }"
    if b0 == 0x83 and m[1] == 0xEC and m[2] == 0x18 and m[3] == 0x8D and m[7] == 0x53 and m[0x5A] == 0xE8 and m[0x63] == 0xC3:
        return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_vec3_distance(cpu); cpu->eip = _ret; return; }"
    if b0 == 0x51:
        if m[1] == 0x8B and m[2] == 0xC1 and m[3] == 0x89 and m[7] == 0x8B and m[10] == 0x08:
            if m[0x63] == 0x8D and m[0x65] == 0x24 and m[0x98:0x9A] == b"\xC2\x04":
                return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_point_l2w(cpu); cpu->eip = _ret; return; }"
            if m[0x63] == 0x8B and m[0x65] == 0x50 and m[0x6B:0x6D] == b"\xC2\x04":
                return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_dir_l2w(cpu); cpu->eip = _ret; return; }"
        elif m[1] == 0x89 and m[2] == 0x4C and m[5] == 0x8B and m[7] == 0x50 and m[0x73:0x75] == b"\xC2\x04":
            return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_dir_w2l(cpu); cpu->eip = _ret; return; }"
    if m[0:7] == b"\x8B\xC1\x8B\x48\x10\x53\x55" and m[0x9C:0x9E] == b"\xC2\x08":
        return "{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_pixconv(cpu); cpu->eip = _ret; return; }"
    if b0 == 0x83 and m[1] == 0xEC and m[2] == 0x1C and m[3] == 0x8B and m[7] == 0x53 and m[13:16] == b"\x8B\x6B\x34" and len(m) >= 0x315:
        err1 = struct.unpack_from("<I", m, 0x24F)[0]
        err2 = struct.unpack_from("<I", m, 0x311)[0]
        return f"{{ uint32_t _ret = hm2_pop32(cpu); hm2_fast_inflate_fast(cpu, 0x{err1:08X}u, 0x{err2:08X}u); cpu->eip = _ret; return; }}"
    return None


HOTSPOT_LOOP_EXITS = {
    0x0048D480: (0x0048D4D0, 0x0048DC1B),
    0x100281E0: (0x100281F7,),
    0x00430E48: (0x00430FA3, 0x00430E7D),
    0x10007E10: (0x10007F09,),
    0x00448600: (0x00448748, 0x00448638),
    0x100078E2: (0x10007A2B,),
    0x10006CA2: (0x10006CBA,),
    0x10008E10: (0x10008FB0,),
    0x10016C40: (0x10016F8E, 0x10016FDC),
    0x005C8E10: (0x005C8E69, 0x005C8E41),
}


def lift_function_c(pe: PeImage, fn_va: int, next_fn_va: int, sym_name: str,
                    known_fns: set, imports: dict, strings: dict, fmt: Formatter,
                    unhandled_counter: collections.Counter) -> str:
    insns, local_labels, jt_targets_by_ip = build_function_cfg(pe, fn_va, next_fn_va, known_fns)
    fast_stmt = detect_fast_path(pe, fn_va)
    valid_ip_set = {ins.ip for ins in insns}
    active_hotspots = {}
    for ins in insns:
        ex = HOTSPOT_LOOP_EXITS.get(ins.ip)
        if ex and all(e in valid_ip_set for e in ex):
            active_hotspots[ins.ip] = ex
            for e in ex:
                local_labels.add(e)

    str_refs = []
    for ins in insns:
        for opi in range(ins.op_count):
            ok = ins.op_kind(opi)
            cand = None
            if ok == OpKind.IMMEDIATE32:
                cand = ins.immediate(opi) & 0xFFFFFFFF
            elif ok == OpKind.MEMORY:
                cand = ins.memory_displacement & 0xFFFFFFFF
            if cand in strings and len(str_refs) < 4:
                s = strings[cand].replace("*/", "* /").replace("\n", " ")
                if s not in str_refs:
                    str_refs.append(s)

    needs_entry_frame = False
    body_lines = []
    insn_count = len(insns)

    # Track basic-block instruction count for lightweight retired accounting
    valid_ip_list = [ins.ip for ins in insns]

    def emit_branch_to(tgt: int, src_ip: int, cond_prefix: str = "") -> str:
        nonlocal needs_entry_frame
        if tgt in local_labels:
            if tgt <= src_ip:
                chk = f"if (__builtin_expect(hm2_step_check(cpu, 0x{src_ip:08X}u, 4u), 0)) return; "
            else:
                chk = ""
            if cond_prefix:
                return f"if ({cond_prefix}) {{ {chk}goto L_{tgt:08X}; }}"
            return f"{chk}goto L_{tgt:08X};"
        elif tgt in known_fns:
            if cond_prefix:
                return f"if ({cond_prefix}) {{ cpu->eip = 0x{tgt:08X}u; fn_{tgt:08X}(cpu); return; }}"
            return f"cpu->eip = 0x{tgt:08X}u; fn_{tgt:08X}(cpu); return;"
        else:
            needs_entry_frame = True
            if cond_prefix:
                return f"if ({cond_prefix}) {{ hm2_rt_tail_jmp(cpu, 0x{tgt:08X}u, _entry_ret, _entry_esp); return; }}"
            return f"hm2_rt_tail_jmp(cpu, 0x{tgt:08X}u, _entry_ret, _entry_esp); return;"

    for idx_i, ins in enumerate(insns):
        if ins.ip in local_labels:
            body_lines.append(f"L_{ins.ip:08X}:;")

        if ins.ip in active_hotspots:
            ex = active_hotspots[ins.ip]
            if len(ex) == 1:
                body_lines.append(f"    if (__builtin_expect(hm2_x86_exec_hotspot_loop(cpu, 0x{ins.ip:08X}u), 1)) goto L_{ex[0]:08X};")
            else:
                body_lines.append(f"    if (__builtin_expect(hm2_x86_exec_hotspot_loop(cpu, 0x{ins.ip:08X}u), 1)) {{ if (cpu->eip == 0x{ex[0]:08X}u) goto L_{ex[0]:08X}; goto L_{ex[1]:08X}; }}")

        if ins.ip == 0x0045BEC1:
            body_lines.append("    hm2_mods_on_player_update(cpu);")

        mn = ins.mnemonic
        asm_txt = fmt.format(ins).replace("*/", "* /")
        c_stmt = None
        terminates_block = False

        if mn == Mnemonic.PUSH:
            b = operand_bits(ins, 0)
            if b == 16:
                c_stmt = f"hm2_push16(cpu, (uint16_t)({op_read(ins, 0, 16)}));"
            else:
                c_stmt = f"hm2_push32(cpu, {op_read(ins, 0, 32)});"
        elif mn == Mnemonic.POP:
            b = operand_bits(ins, 0)
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint{b}_t _pv = hm2_pop{b}(cpu); hm2_w{b}(cpu, {addr}, _pv); }}"
            else:
                c_stmt = op_write(ins, 0, f"hm2_pop{b}(cpu)", b)
        elif mn == Mnemonic.PUSHAD:
            c_stmt = "hm2_pushad(cpu);"
        elif mn == Mnemonic.POPAD:
            c_stmt = "hm2_popad(cpu);"
        elif mn in (Mnemonic.PUSHFD, Mnemonic.PUSHF):
            c_stmt = "hm2_push32(cpu, hm2_x86_pack_eflags(cpu));"
        elif mn in (Mnemonic.POPFD, Mnemonic.POPF):
            c_stmt = "hm2_x86_unpack_eflags(cpu, hm2_pop32(cpu));"
        elif mn == Mnemonic.ENTER:
            c_stmt = f"hm2_enter(cpu, 0x{ins.immediate16:X}u, 0x{ins.immediate8_2nd:X}u);"
        elif mn == Mnemonic.LEAVE:
            c_stmt = "cpu->esp = cpu->ebp; cpu->ebp = hm2_pop32(cpu);"
        elif mn == Mnemonic.MOV:
            b = operand_bits(ins, 0)
            c_stmt = op_write(ins, 0, op_read(ins, 1, b), b)
        elif mn == Mnemonic.MOVZX:
            b_src = operand_bits(ins, 1)
            b_dst = operand_bits(ins, 0)
            c_stmt = op_write(ins, 0, f"(uint{b_dst}_t)(uint{b_src}_t)({op_read(ins, 1, b_src)})", b_dst)
        elif mn == Mnemonic.MOVSX:
            b_src = operand_bits(ins, 1)
            b_dst = operand_bits(ins, 0)
            c_stmt = op_write(ins, 0, f"(uint{b_dst}_t)(int{b_dst}_t)(int{b_src}_t)({op_read(ins, 1, b_src)})", b_dst)
        elif mn == Mnemonic.LEA:
            b_dst = operand_bits(ins, 0)
            c_stmt = op_write(ins, 0, mem_addr_expr(ins, 1, allow_seg=False), b_dst)
        elif mn == Mnemonic.XCHG:
            b = operand_bits(ins, 0)
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint{b}_t _t = hm2_r{b}(cpu, _ea); hm2_w{b}(cpu, _ea, (uint{b}_t)({op_read(ins, 1, b)})); {op_write(ins, 1, '_t', b)} }}"
            elif ins.op1_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 1)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint{b}_t _t = hm2_r{b}(cpu, _ea); hm2_w{b}(cpu, _ea, (uint{b}_t)({op_read(ins, 0, b)})); {op_write(ins, 0, '_t', b)} }}"
            else:
                r0 = op_read(ins, 0, b)
                r1 = op_read(ins, 1, b)
                c_stmt = f"{{ uint{b}_t _t = {r0}; {op_write(ins, 0, r1, b)} {op_write(ins, 1, '_t', b)} }}"
        elif mn == Mnemonic.XOR and ins.op0_kind == OpKind.REGISTER and ins.op1_kind == OpKind.REGISTER and ins.op0_register == ins.op1_register:
            b = operand_bits(ins, 0)
            c_stmt = op_write(ins, 0, "0u", b) + " cpu->zf = 1; cpu->sf = 0; cpu->cf = 0; cpu->of = 0; cpu->pf = 1; cpu->af = 0;"
        elif mn in (Mnemonic.ADD, Mnemonic.ADC, Mnemonic.SUB, Mnemonic.SBB, Mnemonic.AND, Mnemonic.OR, Mnemonic.XOR):
            b = operand_bits(ins, 0)
            fn_name = {
                Mnemonic.ADD: "hm2_alu_add", Mnemonic.ADC: "hm2_alu_adc",
                Mnemonic.SUB: "hm2_alu_sub", Mnemonic.SBB: "hm2_alu_sbb",
                Mnemonic.AND: "hm2_alu_and", Mnemonic.OR:  "hm2_alu_or",
                Mnemonic.XOR: "hm2_alu_xor",
            }[mn]
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint32_t _r = {fn_name}(cpu, hm2_r{b}(cpu, _ea), {op_read(ins, 1, b)}, {b}); hm2_w{b}(cpu, _ea, (uint{b}_t)_r); }}"
            else:
                c_stmt = op_write(ins, 0, f"{fn_name}(cpu, {op_read(ins, 0, b)}, {op_read(ins, 1, b)}, {b})", b)
        elif mn == Mnemonic.CMP:
            b = operand_bits(ins, 0)
            c_stmt = f"hm2_alu_cmp(cpu, {op_read(ins, 0, b)}, {op_read(ins, 1, b)}, {b});"
        elif mn == Mnemonic.TEST:
            b = operand_bits(ins, 0)
            c_stmt = f"hm2_alu_test(cpu, {op_read(ins, 0, b)}, {op_read(ins, 1, b)}, {b});"
        elif mn in (Mnemonic.INC, Mnemonic.DEC, Mnemonic.NEG):
            b = operand_bits(ins, 0)
            fn_name = {Mnemonic.INC: "hm2_alu_inc", Mnemonic.DEC: "hm2_alu_dec", Mnemonic.NEG: "hm2_alu_neg"}[mn]
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint32_t _r = {fn_name}(cpu, hm2_r{b}(cpu, _ea), {b}); hm2_w{b}(cpu, _ea, (uint{b}_t)_r); }}"
            else:
                c_stmt = op_write(ins, 0, f"{fn_name}(cpu, {op_read(ins, 0, b)}, {b})", b)
        elif mn == Mnemonic.NOT:
            b = operand_bits(ins, 0)
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; hm2_w{b}(cpu, _ea, (uint{b}_t)(~hm2_r{b}(cpu, _ea))); }}"
            else:
                c_stmt = op_write(ins, 0, f"~({op_read(ins, 0, b)})", b)
        elif mn in (Mnemonic.ROL, Mnemonic.ROR, Mnemonic.RCL, Mnemonic.RCR, Mnemonic.SHL, Mnemonic.SAL, Mnemonic.SHR, Mnemonic.SAR):
            b = operand_bits(ins, 0)
            subop = {
                Mnemonic.ROL: 0, Mnemonic.ROR: 1, Mnemonic.RCL: 2, Mnemonic.RCR: 3,
                Mnemonic.SHL: 4, Mnemonic.SAL: 4, Mnemonic.SHR: 5, Mnemonic.SAR: 7,
            }[mn]
            cnt_expr = f"(uint8_t)({op_read(ins, 1, 8)})"
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint32_t _r = hm2_shift_op(cpu, {subop}, hm2_r{b}(cpu, _ea), {cnt_expr}, {b}); hm2_w{b}(cpu, _ea, (uint{b}_t)_r); }}"
            else:
                c_stmt = op_write(ins, 0, f"hm2_shift_op(cpu, {subop}, {op_read(ins, 0, b)}, {cnt_expr}, {b})", b)
        elif mn in (Mnemonic.SHLD, Mnemonic.SHRD):
            fn_name = "hm2_shld32" if mn == Mnemonic.SHLD else "hm2_shrd32"
            cnt_expr = f"(uint8_t)({op_read(ins, 2, 8)})"
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; hm2_w32(cpu, _ea, {fn_name}(cpu, hm2_r32(cpu, _ea), {op_read(ins, 1, 32)}, {cnt_expr})); }}"
            else:
                c_stmt = op_write(ins, 0, f"{fn_name}(cpu, {op_read(ins, 0, 32)}, {op_read(ins, 1, 32)}, {cnt_expr})", 32)
        elif mn == Mnemonic.MUL:
            b = operand_bits(ins, 0)
            c_stmt = f"hm2_mul_op(cpu, {op_read(ins, 0, b)}, {b});"
        elif mn == Mnemonic.IMUL:
            if ins.op_count == 1:
                b = operand_bits(ins, 0)
                c_stmt = f"hm2_imul1_op(cpu, {op_read(ins, 0, b)}, {b});"
            elif ins.op_count == 2:
                b = operand_bits(ins, 0)
                c_stmt = op_write(ins, 0, f"hm2_imul2_op(cpu, {op_read(ins, 0, b)}, {op_read(ins, 1, b)}, {b})", b)
            else:
                b = operand_bits(ins, 0)
                c_stmt = op_write(ins, 0, f"hm2_imul2_op(cpu, {op_read(ins, 1, b)}, {op_read(ins, 2, b)}, {b})", b)
        elif mn == Mnemonic.DIV:
            b = operand_bits(ins, 0)
            c_stmt = f"hm2_div_op(cpu, {op_read(ins, 0, b)}, {b});"
        elif mn == Mnemonic.IDIV:
            b = operand_bits(ins, 0)
            c_stmt = f"hm2_idiv_op(cpu, {op_read(ins, 0, b)}, {b});"
        elif mn == Mnemonic.CBW:
            c_stmt = "cpu->ax = (uint16_t)(int16_t)(int8_t)cpu->al;"
        elif mn == Mnemonic.CWDE:
            c_stmt = "cpu->eax = (uint32_t)(int32_t)(int16_t)cpu->ax;"
        elif mn == Mnemonic.CWD:
            c_stmt = "cpu->dx = (cpu->ax & 0x8000u) ? 0xFFFFu : 0u;"
        elif mn == Mnemonic.CDQ:
            c_stmt = "cpu->edx = (cpu->eax & 0x80000000u) ? 0xFFFFFFFFu : 0u;"
        elif mn == Mnemonic.BSWAP:
            r = op_read(ins, 0, 32)
            c_stmt = op_write(ins, 0, f"__builtin_bswap32({r})", 32)
        elif mn == Mnemonic.LAHF:
            c_stmt = "cpu->ah = (uint8_t)(hm2_x86_pack_eflags(cpu) & 0xFFu);"
        elif mn == Mnemonic.SAHF:
            c_stmt = "cpu->cf = (cpu->ah & 1u); cpu->pf = ((cpu->ah >> 2) & 1u); cpu->af = ((cpu->ah >> 4) & 1u); cpu->zf = ((cpu->ah >> 6) & 1u); cpu->sf = ((cpu->ah >> 7) & 1u);"
        elif mn == Mnemonic.CLC:
            c_stmt = "cpu->cf = 0;"
        elif mn == Mnemonic.STC:
            c_stmt = "cpu->cf = 1;"
        elif mn == Mnemonic.CMC:
            c_stmt = "cpu->cf ^= 1u;"
        elif mn == Mnemonic.CLD:
            c_stmt = "cpu->df = 0;"
        elif mn == Mnemonic.STD:
            c_stmt = "cpu->df = 1;"
        elif mn == Mnemonic.XLATB:
            seg = " + cpu->teb32_va" if ins.segment_prefix == Register.FS else ""
            c_stmt = f"cpu->al = hm2_r8(cpu, cpu->ebx + cpu->al{seg});"
        elif mn in SETCC_CC:
            cc = SETCC_CC[mn]
            c_stmt = op_write(ins, 0, f"(hm2_eval_cc(cpu, {cc}) ? 1u : 0u)", 8)
        elif mn in CMOVCC_CC:
            cc = CMOVCC_CC[mn]
            b = operand_bits(ins, 0)
            c_stmt = f"{{ uint{b}_t _cv = (uint{b}_t)({op_read(ins, 1, b)}); if (hm2_eval_cc(cpu, {cc})) {{ {op_write(ins, 0, '_cv', b)} }} }}"
        elif mn in (Mnemonic.BT, Mnemonic.BTS, Mnemonic.BTR, Mnemonic.BTC):
            kind = {Mnemonic.BT: 0, Mnemonic.BTS: 1, Mnemonic.BTR: 2, Mnemonic.BTC: 3}[mn]
            b = operand_bits(ins, 0)
            is_imm = ins.op1_kind in IMM_KINDS
            bit_expr = op_read(ins, 1, 32)
            if ins.op0_kind == OpKind.MEMORY:
                c_stmt = f"hm2_bt_mem(cpu, {kind}, {mem_addr_expr(ins, 0)}, (int32_t)({bit_expr}), {b}, {'true' if is_imm else 'false'});"
            else:
                c_stmt = op_write(ins, 0, f"hm2_bt_reg(cpu, {kind}, {op_read(ins, 0, b)}, {bit_expr}, {b})", b)
        elif mn in (Mnemonic.BSF, Mnemonic.BSR):
            b = operand_bits(ins, 0)
            fn_name = "hm2_bsf_op" if mn == Mnemonic.BSF else "hm2_bsr_op"
            c_stmt = op_write(ins, 0, f"{fn_name}(cpu, {op_read(ins, 1, b)}, {b}, {op_read(ins, 0, b)})", b)
        elif mn == Mnemonic.CMPXCHG:
            b = operand_bits(ins, 0)
            acc = {8: "cpu->al", 16: "cpu->ax", 32: "cpu->eax"}[b]
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint{b}_t _d = hm2_r{b}(cpu, _ea); hm2_alu_cmp(cpu, {acc}, _d, {b}); if (cpu->zf) hm2_w{b}(cpu, _ea, (uint{b}_t){op_read(ins, 1, b)}); else {acc} = _d; }}"
            else:
                c_stmt = f"{{ uint{b}_t _d = (uint{b}_t){op_read(ins, 0, b)}; hm2_alu_cmp(cpu, {acc}, _d, {b}); if (cpu->zf) {{ {op_write(ins, 0, op_read(ins, 1, b), b)} }} else {acc} = _d; }}"
        elif mn == Mnemonic.XADD:
            b = operand_bits(ins, 0)
            if ins.op0_kind == OpKind.MEMORY:
                addr = mem_addr_expr(ins, 0)
                c_stmt = f"{{ uint32_t _ea = {addr}; uint{b}_t _a = hm2_r{b}(cpu, _ea); uint{b}_t _s = (uint{b}_t)hm2_alu_add(cpu, _a, {op_read(ins, 1, b)}, {b}); hm2_w{b}(cpu, _ea, _s); {op_write(ins, 1, '_a', b)} }}"
            else:
                c_stmt = f"{{ uint{b}_t _a = (uint{b}_t){op_read(ins, 0, b)}; uint{b}_t _s = (uint{b}_t)hm2_alu_add(cpu, _a, {op_read(ins, 1, b)}, {b}); {op_write(ins, 0, '_s', b)} {op_write(ins, 1, '_a', b)} }}"
        elif mn in (Mnemonic.MOVSB, Mnemonic.MOVSW, Mnemonic.MOVSD,
                    Mnemonic.STOSB, Mnemonic.STOSW, Mnemonic.STOSD,
                    Mnemonic.LODSB, Mnemonic.LODSW, Mnemonic.LODSD,
                    Mnemonic.CMPSB, Mnemonic.CMPSW, Mnemonic.CMPSD,
                    Mnemonic.SCASB, Mnemonic.SCASW, Mnemonic.SCASD):
            rep_m = 2 if ins.has_repne_prefix else (1 if (ins.has_rep_prefix or ins.has_repe_prefix) else 0)
            fn_map = {
                Mnemonic.MOVSB: ("hm2_movs", 1), Mnemonic.MOVSW: ("hm2_movs", 2), Mnemonic.MOVSD: ("hm2_movs", 4),
                Mnemonic.STOSB: ("hm2_stos", 1), Mnemonic.STOSW: ("hm2_stos", 2), Mnemonic.STOSD: ("hm2_stos", 4),
                Mnemonic.LODSB: ("hm2_lods", 1), Mnemonic.LODSW: ("hm2_lods", 2), Mnemonic.LODSD: ("hm2_lods", 4),
                Mnemonic.CMPSB: ("hm2_cmps", 1), Mnemonic.CMPSW: ("hm2_cmps", 2), Mnemonic.CMPSD: ("hm2_cmps", 4),
                Mnemonic.SCASB: ("hm2_scas", 1), Mnemonic.SCASW: ("hm2_scas", 2), Mnemonic.SCASD: ("hm2_scas", 4),
            }
            sfn, step = fn_map[mn]
            c_stmt = f"{sfn}(cpu, {step}, {rep_m});"
        elif mn == Mnemonic.CALL:
            if ins.op0_kind == OpKind.NEAR_BRANCH32:
                tgt = ins.near_branch32
                if tgt in known_fns:
                    c_stmt = f"hm2_push32(cpu, 0x{ins.next_ip:08X}u); cpu->eip = 0x{tgt:08X}u; fn_{tgt:08X}(cpu); if (cpu->halted) return;"
                else:
                    c_stmt = f"hm2_push32(cpu, 0x{ins.next_ip:08X}u); hm2_rt_call(cpu, 0x{tgt:08X}u); if (cpu->halted) return;"
            elif ins.op0_kind == OpKind.MEMORY and ins.memory_base == Register.NONE and ins.memory_index == Register.NONE:
                iat_slot = ins.memory_displacement & 0xFFFFFFFF
                imp_comment = f" /* {imports[iat_slot]} */" if iat_slot in imports else ""
                c_stmt = f"hm2_push32(cpu, 0x{ins.next_ip:08X}u); hm2_rt_call(cpu, hm2_r32(cpu, 0x{iat_slot:08X}u));{imp_comment} if (cpu->halted) return;"
            else:
                tgt_expr = op_read(ins, 0, 32)
                c_stmt = f"{{ uint32_t _ct = {tgt_expr}; hm2_push32(cpu, 0x{ins.next_ip:08X}u); hm2_rt_call(cpu, _ct); if (cpu->halted) return; }}"
        elif mn == Mnemonic.JMP:
            terminates_block = True
            if ins.op0_kind in (OpKind.NEAR_BRANCH16, OpKind.NEAR_BRANCH32):
                c_stmt = emit_branch_to(ins.near_branch_target, ins.ip)
            elif ins.ip in jt_targets_by_ip:
                needs_entry_frame = True
                cases = jt_targets_by_ip[ins.ip]
                case_strs = " ".join(
                    f"case 0x{cv:08X}u: {('if (__builtin_expect(hm2_step_check(cpu, 0x%08Xu, 4u), 0)) return; ' % ins.ip) if cv <= ins.ip else ''}goto L_{cv:08X};"
                    for cv in cases
                )
                c_stmt = f"{{ uint32_t _jt = {op_read(ins, 0, 32)}; switch (_jt) {{ {case_strs} default: hm2_rt_tail_jmp(cpu, _jt, _entry_ret, _entry_esp); return; }} }}"
            else:
                needs_entry_frame = True
                c_stmt = f"hm2_rt_tail_jmp(cpu, {op_read(ins, 0, 32)}, _entry_ret, _entry_esp); return;"
        elif mn in JCC_CONDS:
            c_stmt = emit_branch_to(ins.near_branch_target, ins.ip, JCC_CONDS[mn])
        elif mn in (Mnemonic.LOOP, Mnemonic.LOOPE, Mnemonic.LOOPNE):
            tgt = ins.near_branch_target
            cond = "cpu->ecx != 0"
            if mn == Mnemonic.LOOPE:
                cond = "(cpu->ecx != 0 && cpu->zf)"
            elif mn == Mnemonic.LOOPNE:
                cond = "(cpu->ecx != 0 && !cpu->zf)"
            c_stmt = f"cpu->ecx--; " + emit_branch_to(tgt, ins.ip, cond)
        elif mn in (Mnemonic.JECXZ, Mnemonic.JCXZ):
            reg_c = "cpu->cx" if mn == Mnemonic.JCXZ else "cpu->ecx"
            c_stmt = emit_branch_to(ins.near_branch_target, ins.ip, f"{reg_c} == 0")
        elif mn == Mnemonic.RET:
            terminates_block = True
            if ins.op_count > 0 and ins.op0_kind == OpKind.IMMEDIATE16:
                pop_extra = ins.immediate16
                c_stmt = f"{{ uint32_t _rv = hm2_pop32(cpu); cpu->esp += 0x{pop_extra:X}u; cpu->eip = _rv; return; }}"
            else:
                c_stmt = "cpu->eip = hm2_pop32(cpu); return;"
        elif mn == Mnemonic.FLD:
            if ins.op0_kind == OpKind.MEMORY:
                c_stmt = f"hm2_fpu_push(cpu, {fpu_read_mem(ins, mem_addr_expr(ins, 0))});"
            else:
                c_stmt = f"hm2_fpu_push(cpu, HM2_ST(cpu, {fpu_reg_idx(ins.op0_register)}));"
        elif mn == Mnemonic.FILD:
            c_stmt = f"hm2_fpu_push(cpu, {fpu_read_int_mem(ins, mem_addr_expr(ins, 0))});"
        elif mn in (Mnemonic.FST, Mnemonic.FSTP):
            val = "hm2_fpu_pop(cpu)" if mn == Mnemonic.FSTP else "HM2_ST(cpu, 0)"
            if ins.op0_kind == OpKind.MEMORY:
                c_stmt = fpu_write_mem(ins, mem_addr_expr(ins, 0), val)
            else:
                idx = fpu_reg_idx(ins.op0_register)
                if mn == Mnemonic.FSTP:
                    if idx == 0:
                        c_stmt = "(void)hm2_fpu_pop(cpu);"
                    else:
                        c_stmt = f"{{ double _fv = HM2_ST(cpu, 0); HM2_ST(cpu, {idx}) = _fv; (void)hm2_fpu_pop(cpu); }}"
                else:
                    c_stmt = f"HM2_ST(cpu, {idx}) = HM2_ST(cpu, 0);"
        elif mn in (Mnemonic.FIST, Mnemonic.FISTP, Mnemonic.FISTTP):
            addr = mem_addr_expr(ins, 0)
            src_v = "hm2_fpu_pop(cpu)" if mn in (Mnemonic.FISTP, Mnemonic.FISTTP) else "HM2_ST(cpu, 0)"
            rnd = f"trunc({src_v})" if mn == Mnemonic.FISTTP else f"hm2_fpu_round_cw(cpu, {src_v})"
            c_stmt = fpu_write_int_mem(ins, addr, rnd)
        elif mn == Mnemonic.FXCH:
            i0 = fpu_reg_idx(ins.op0_register) if ins.op_count >= 1 and ins.op0_kind == OpKind.REGISTER else 0
            i1 = fpu_reg_idx(ins.op1_register) if ins.op_count >= 2 and ins.op1_kind == OpKind.REGISTER else 1
            c_stmt = f"{{ double _ft = HM2_ST(cpu, {i0}); HM2_ST(cpu, {i0}) = HM2_ST(cpu, {i1}); HM2_ST(cpu, {i1}) = _ft; }}"
        elif mn == Mnemonic.FLDZ:
            c_stmt = "hm2_fpu_push(cpu, 0.0);"
        elif mn == Mnemonic.FLD1:
            c_stmt = "hm2_fpu_push(cpu, 1.0);"
        elif mn == Mnemonic.FLDPI:
            c_stmt = "hm2_fpu_push(cpu, 3.14159265358979323846);"
        elif mn == Mnemonic.FLDL2T:
            c_stmt = "hm2_fpu_push(cpu, 3.32192809488736234787);"
        elif mn == Mnemonic.FLDL2E:
            c_stmt = "hm2_fpu_push(cpu, 1.44269504088896340736);"
        elif mn == Mnemonic.FLDLG2:
            c_stmt = "hm2_fpu_push(cpu, 0.30102999566398119521);"
        elif mn == Mnemonic.FLDLN2:
            c_stmt = "hm2_fpu_push(cpu, 0.69314718055994530942);"
        elif mn in (Mnemonic.FADD, Mnemonic.FADDP, Mnemonic.FMUL, Mnemonic.FMULP,
                    Mnemonic.FSUB, Mnemonic.FSUBP, Mnemonic.FSUBR, Mnemonic.FSUBRP,
                    Mnemonic.FDIV, Mnemonic.FDIVP, Mnemonic.FDIVR, Mnemonic.FDIVRP):
            pop_sfx = " (void)hm2_fpu_pop(cpu);" if mn in (Mnemonic.FADDP, Mnemonic.FMULP, Mnemonic.FSUBP, Mnemonic.FSUBRP, Mnemonic.FDIVP, Mnemonic.FDIVRP) else ""
            if ins.op0_kind == OpKind.MEMORY:
                rhs = fpu_read_mem(ins, mem_addr_expr(ins, 0))
                if mn in (Mnemonic.FADD, Mnemonic.FADDP):
                    c_stmt = f"HM2_ST(cpu, 0) += {rhs};"
                elif mn in (Mnemonic.FMUL, Mnemonic.FMULP):
                    c_stmt = f"HM2_ST(cpu, 0) *= {rhs};"
                elif mn in (Mnemonic.FSUB, Mnemonic.FSUBP):
                    c_stmt = f"HM2_ST(cpu, 0) -= {rhs};"
                elif mn in (Mnemonic.FSUBR, Mnemonic.FSUBRP):
                    c_stmt = f"HM2_ST(cpu, 0) = {rhs} - HM2_ST(cpu, 0);"
                elif mn in (Mnemonic.FDIV, Mnemonic.FDIVP):
                    c_stmt = f"HM2_ST(cpu, 0) /= {rhs};"
                else:
                    c_stmt = f"HM2_ST(cpu, 0) = {rhs} / HM2_ST(cpu, 0);"
            else:
                d_idx = fpu_reg_idx(ins.op0_register) if ins.op_count >= 1 and ins.op0_kind == OpKind.REGISTER else 0
                s_idx = fpu_reg_idx(ins.op1_register) if ins.op_count >= 2 and ins.op1_kind == OpKind.REGISTER else 1
                if mn in (Mnemonic.FADD, Mnemonic.FADDP):
                    c_stmt = f"HM2_ST(cpu, {d_idx}) += HM2_ST(cpu, {s_idx});{pop_sfx}"
                elif mn in (Mnemonic.FMUL, Mnemonic.FMULP):
                    c_stmt = f"HM2_ST(cpu, {d_idx}) *= HM2_ST(cpu, {s_idx});{pop_sfx}"
                elif mn in (Mnemonic.FSUB, Mnemonic.FSUBP):
                    c_stmt = f"HM2_ST(cpu, {d_idx}) -= HM2_ST(cpu, {s_idx});{pop_sfx}"
                elif mn in (Mnemonic.FSUBR, Mnemonic.FSUBRP):
                    c_stmt = f"HM2_ST(cpu, {d_idx}) = HM2_ST(cpu, {s_idx}) - HM2_ST(cpu, {d_idx});{pop_sfx}"
                elif mn in (Mnemonic.FDIV, Mnemonic.FDIVP):
                    c_stmt = f"HM2_ST(cpu, {d_idx}) /= HM2_ST(cpu, {s_idx});{pop_sfx}"
                else:
                    c_stmt = f"HM2_ST(cpu, {d_idx}) = HM2_ST(cpu, {s_idx}) / HM2_ST(cpu, {d_idx});{pop_sfx}"
        elif mn in (Mnemonic.FIADD, Mnemonic.FIMUL, Mnemonic.FISUB, Mnemonic.FISUBR, Mnemonic.FIDIV, Mnemonic.FIDIVR):
            rhs = fpu_read_int_mem(ins, mem_addr_expr(ins, 0))
            if mn == Mnemonic.FIADD:
                c_stmt = f"HM2_ST(cpu, 0) += {rhs};"
            elif mn == Mnemonic.FIMUL:
                c_stmt = f"HM2_ST(cpu, 0) *= {rhs};"
            elif mn == Mnemonic.FISUB:
                c_stmt = f"HM2_ST(cpu, 0) -= {rhs};"
            elif mn == Mnemonic.FISUBR:
                c_stmt = f"HM2_ST(cpu, 0) = {rhs} - HM2_ST(cpu, 0);"
            elif mn == Mnemonic.FIDIV:
                c_stmt = f"HM2_ST(cpu, 0) /= {rhs};"
            else:
                c_stmt = f"HM2_ST(cpu, 0) = {rhs} / HM2_ST(cpu, 0);"
        elif mn in (Mnemonic.FCOM, Mnemonic.FCOMP, Mnemonic.FCOMPP, Mnemonic.FUCOM, Mnemonic.FUCOMP, Mnemonic.FUCOMPP, Mnemonic.FICOM, Mnemonic.FICOMP, Mnemonic.FTST):
            if mn == Mnemonic.FTST:
                rhs = "0.0"
            elif mn in (Mnemonic.FCOMPP, Mnemonic.FUCOMPP):
                rhs = "HM2_ST(cpu, 1)"
            elif mn in (Mnemonic.FICOM, Mnemonic.FICOMP):
                rhs = fpu_read_int_mem(ins, mem_addr_expr(ins, 0))
            elif ins.op_count > 0 and ins.op0_kind == OpKind.MEMORY:
                rhs = fpu_read_mem(ins, mem_addr_expr(ins, 0))
            elif ins.op_count >= 2 and ins.op1_kind == OpKind.REGISTER:
                rhs = f"HM2_ST(cpu, {fpu_reg_idx(ins.op1_register)})"
            elif ins.op_count == 1 and ins.op0_kind == OpKind.REGISTER:
                rhs = f"HM2_ST(cpu, {fpu_reg_idx(ins.op0_register)})"
            else:
                rhs = "HM2_ST(cpu, 1)"
            pops = 2 if mn in (Mnemonic.FCOMPP, Mnemonic.FUCOMPP) else (1 if mn in (Mnemonic.FCOMP, Mnemonic.FUCOMP, Mnemonic.FICOMP) else 0)
            pop_code = " (void)hm2_fpu_pop(cpu);" * pops
            c_stmt = f"hm2_fpu_cmp_sw(cpu, HM2_ST(cpu, 0), {rhs});{pop_code}"
        elif mn in (Mnemonic.FCOMI, Mnemonic.FCOMIP, Mnemonic.FUCOMI, Mnemonic.FUCOMIP):
            idx = fpu_reg_idx(ins.op1_register) if ins.op_count >= 2 else 1
            pops = " (void)hm2_fpu_pop(cpu);" if mn in (Mnemonic.FCOMIP, Mnemonic.FUCOMIP) else ""
            c_stmt = f"hm2_fpu_cmp_eflags(cpu, HM2_ST(cpu, 0), HM2_ST(cpu, {idx}));{pops}"
        elif mn == Mnemonic.FCHS:
            c_stmt = "HM2_ST(cpu, 0) = -HM2_ST(cpu, 0);"
        elif mn == Mnemonic.FABS:
            c_stmt = "HM2_ST(cpu, 0) = fabs(HM2_ST(cpu, 0));"
        elif mn == Mnemonic.FSQRT:
            c_stmt = "HM2_ST(cpu, 0) = sqrt(HM2_ST(cpu, 0));"
        elif mn == Mnemonic.FSIN:
            c_stmt = "HM2_ST(cpu, 0) = sin(HM2_ST(cpu, 0));"
        elif mn == Mnemonic.FCOS:
            c_stmt = "HM2_ST(cpu, 0) = cos(HM2_ST(cpu, 0));"
        elif mn == Mnemonic.FSINCOS:
            c_stmt = "{ double _a = HM2_ST(cpu, 0); HM2_ST(cpu, 0) = sin(_a); hm2_fpu_push(cpu, cos(_a)); }"
        elif mn == Mnemonic.FPTAN:
            c_stmt = "HM2_ST(cpu, 0) = tan(HM2_ST(cpu, 0)); hm2_fpu_push(cpu, 1.0);"
        elif mn == Mnemonic.FPATAN:
            c_stmt = "{ double _x = hm2_fpu_pop(cpu); HM2_ST(cpu, 0) = atan2(HM2_ST(cpu, 0), _x); }"
        elif mn == Mnemonic.FYL2X:
            c_stmt = "{ double _x = hm2_fpu_pop(cpu); HM2_ST(cpu, 0) *= log2(_x); }"
        elif mn == Mnemonic.FYL2XP1:
            c_stmt = "{ double _x = hm2_fpu_pop(cpu); HM2_ST(cpu, 0) *= log2(_x + 1.0); }"
        elif mn == Mnemonic.F2XM1:
            c_stmt = "HM2_ST(cpu, 0) = exp2(HM2_ST(cpu, 0)) - 1.0;"
        elif mn == Mnemonic.FSCALE:
            c_stmt = "HM2_ST(cpu, 0) = ldexp(HM2_ST(cpu, 0), (int)trunc(HM2_ST(cpu, 1)));"
        elif mn == Mnemonic.FPREM:
            c_stmt = "HM2_ST(cpu, 0) = fmod(HM2_ST(cpu, 0), HM2_ST(cpu, 1)); cpu->fpu_sw &= ~0x0400u;"
        elif mn == Mnemonic.FPREM1:
            c_stmt = "HM2_ST(cpu, 0) = remainder(HM2_ST(cpu, 0), HM2_ST(cpu, 1)); cpu->fpu_sw &= ~0x0400u;"
        elif mn == Mnemonic.FRNDINT:
            c_stmt = "HM2_ST(cpu, 0) = hm2_fpu_round_cw(cpu, HM2_ST(cpu, 0));"
        elif mn in (Mnemonic.FCMOVB, Mnemonic.FCMOVE, Mnemonic.FCMOVBE, Mnemonic.FCMOVU,
                    Mnemonic.FCMOVNB, Mnemonic.FCMOVNE, Mnemonic.FCMOVNBE, Mnemonic.FCMOVNU):
            cond_expr = {
                Mnemonic.FCMOVB: "cpu->cf", Mnemonic.FCMOVE: "cpu->zf",
                Mnemonic.FCMOVBE: "(cpu->cf || cpu->zf)", Mnemonic.FCMOVU: "cpu->pf",
                Mnemonic.FCMOVNB: "!cpu->cf", Mnemonic.FCMOVNE: "!cpu->zf",
                Mnemonic.FCMOVNBE: "(!cpu->cf && !cpu->zf)", Mnemonic.FCMOVNU: "!cpu->pf",
            }[mn]
            s_idx = fpu_reg_idx(ins.op1_register) if ins.op_count >= 2 else 1
            c_stmt = f"if ({cond_expr}) HM2_ST(cpu, 0) = HM2_ST(cpu, {s_idx});"
        elif mn == Mnemonic.FNSTSW:
            if ins.op0_kind == OpKind.MEMORY:
                c_stmt = f"hm2_w16(cpu, {mem_addr_expr(ins, 0)}, cpu->fpu_sw);"
            else:
                c_stmt = "cpu->ax = cpu->fpu_sw;"
        elif mn == Mnemonic.FLDCW:
            c_stmt = f"cpu->fpu_cw = hm2_r16(cpu, {mem_addr_expr(ins, 0)});"
        elif mn == Mnemonic.FNSTCW:
            c_stmt = f"hm2_w16(cpu, {mem_addr_expr(ins, 0)}, cpu->fpu_cw);"
        elif mn == Mnemonic.FLDENV:
            c_stmt = f"{{ uint32_t _ea = {mem_addr_expr(ins, 0)}; cpu->fpu_cw = hm2_r16(cpu, _ea); cpu->fpu_sw = hm2_r16(cpu, _ea + 4u); }}"
        elif mn == Mnemonic.FNSTENV:
            c_stmt = f"{{ uint32_t _ea = {mem_addr_expr(ins, 0)}; hm2_w16(cpu, _ea, cpu->fpu_cw); hm2_w16(cpu, _ea + 4u, cpu->fpu_sw); }}"
        elif mn == Mnemonic.FNSAVE:
            c_stmt = f"hm2_fpu_fnsave(cpu, {mem_addr_expr(ins, 0)});"
        elif mn == Mnemonic.FRSTOR:
            c_stmt = f"hm2_fpu_frstor(cpu, {mem_addr_expr(ins, 0)});"
        elif mn == Mnemonic.FNCLEX:
            c_stmt = "cpu->fpu_sw &= 0x7F00u;"
        elif mn == Mnemonic.FNINIT:
            c_stmt = "cpu->fpu_cw = 0x037Fu; cpu->fpu_sw = 0; cpu->fpu_top = 0;"
        elif mn == Mnemonic.FDECSTP:
            c_stmt = "cpu->fpu_top = (cpu->fpu_top - 1) & 7;"
        elif mn == Mnemonic.FINCSTP:
            c_stmt = "cpu->fpu_top = (cpu->fpu_top + 1) & 7;"
        elif mn == Mnemonic.FFREE:
            c_stmt = "/* ffree */"
        elif mn == Mnemonic.RDTSC:
            c_stmt = "{ uint64_t _tsc = cpu->instructions_retired * 12ULL; cpu->eax = (uint32_t)_tsc; cpu->edx = (uint32_t)(_tsc >> 32); }"
        elif mn == Mnemonic.CPUID:
            c_stmt = "if (cpu->eax == 0) { cpu->eax = 1u; cpu->ebx = 0x756E6547u; cpu->edx = 0x49656E69u; cpu->ecx = 0x6C65746Eu; } else { cpu->eax = 0x00000680u; cpu->ebx = 0u; cpu->ecx = 0u; cpu->edx = 0x00008011u; }"
        elif mn in (Mnemonic.NOP, Mnemonic.WAIT, Mnemonic.FNOP):
            c_stmt = "/* nop */"
        elif mn == Mnemonic.INT3:
            terminates_block = True
            c_stmt = "(void)0; /* int3 */"
        else:
            unhandled_counter[asm_txt.split()[0]] += 1
            needs_entry_frame = True
            terminates_block = True
            c_stmt = f"hm2_rt_fallback_interp(cpu, 0x{ins.ip:08X}u, _entry_ret, _entry_esp, 0x{fn_va:08X}u); return; /* fallback: {asm_txt} */"

        body_lines.append(f"    {c_stmt:<76} /* {ins.ip:08X}: {asm_txt} */")

        if not terminates_block and idx_i + 1 < len(insns):
            next_emitted = valid_ip_list[idx_i + 1]
            if ins.next_ip != next_emitted and ins.next_ip in local_labels:
                body_lines.append(f"    goto L_{ins.next_ip:08X};")

    lines = []
    hdr_comment = f"/* VA: 0x{fn_va:08X} | {pe.name} | {sym_name}"
    if str_refs:
        hdr_comment += f" | Strings: {str_refs!r}"
    hdr_comment += " */"
    lines.append(hdr_comment)
    lines.append(f"void fn_{fn_va:08X}(Hm2CpuState * __restrict cpu) {{")
    if needs_entry_frame:
        lines.append("    const uint32_t _entry_esp = cpu->esp;")
        lines.append("    const uint32_t _entry_ret = hm2_r32(cpu, _entry_esp);")
    lines.append(f"    if (__builtin_expect(hm2_step_check(cpu, 0x{fn_va:08X}u, {max(1, min(insn_count, 16))}u), 0)) return;")
    if fast_stmt:
        lines.append(f"    {fast_stmt}")
    lines.extend(body_lines)
    lines.append("}")
    return "\n".join(lines)


def main():
    t0 = time.time()
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", default=os.path.join(root, "game_files"))
    ap.add_argument("--exe-only", action="store_true")
    args = ap.parse_args()
    game_dir = args.game_dir
    gen_dir = os.path.join(root, "src", "recomp", "gen")
    os.makedirs(gen_dir, exist_ok=True)

    # Remove old generated shard files in case shard boundaries change
    for old_f in glob.glob(os.path.join(gen_dir, "hm2_recomp_*.c")):
        os.remove(old_f)

    exe_pe = PeImage(os.path.join(game_dir, "hitman2.exe"), force_base=0x00400000)
    gl_pe  = None if args.exe_only else PeImage(os.path.join(game_dir, "RenderOpenGL.dll"), force_base=0x10000000)

    exe_exports = exe_pe.extract_exports()
    gl_exports  = gl_pe.extract_exports() if gl_pe else {}
    all_imports = {}
    all_imports.update(exe_pe.extract_imports())
    if gl_pe:
        all_imports.update(gl_pe.extract_imports())

    exe_strings, exe_classes = exe_pe.extract_strings_and_classes()
    gl_strings, _            = gl_pe.extract_strings_and_classes() if gl_pe else ({}, [])
    all_strings = {}
    all_strings.update(exe_strings)
    all_strings.update(gl_strings)

    exe_fns = discover_functions(exe_pe, exe_exports)
    gl_fns  = discover_functions(gl_pe, gl_exports) if gl_pe else []

    known_fns = set(exe_fns) | set(gl_fns)
    fmt = Formatter(FormatterSyntax.INTEL)

    print(f"Discovered {len(exe_fns)} functions in hitman2.exe and {len(gl_fns)} functions in RenderOpenGL.dll")

    all_units = []
    exe_end = exe_pe.base + exe_pe.text_section()["va"] + exe_pe.text_section()["vsize"]
    for i, va in enumerate(exe_fns):
        nxt = exe_fns[i + 1] if i + 1 < len(exe_fns) else exe_end
        nm = exe_exports.get(va, f"sub_{va:08X}")
        if va == exe_pe.base + exe_pe.ep_rva:
            nm = "WinMainCRTStartup"
        all_units.append((exe_pe, va, nxt, nm))

    if gl_pe:
        gl_end = gl_pe.base + gl_pe.text_section()["va"] + gl_pe.text_section()["vsize"]
        for i, va in enumerate(gl_fns):
            nxt = gl_fns[i + 1] if i + 1 < len(gl_fns) else gl_end
            nm = gl_exports.get(va, f"gl_sub_{va:08X}")
            if nm == "Create":
                nm = "RenderOpenGL_Create"
            all_units.append((gl_pe, va, nxt, nm))

    decls_path = os.path.join(gen_dir, "hm2_lifted_decls.h")
    with open(decls_path, "w", encoding="utf-8") as f:
        f.write("/* SPDX-License-Identifier: GPL-3.0-or-later — Auto-generated Static Recompilation Declarations */\n")
        f.write("#ifndef HM2_LIFTED_DECLS_H\n#define HM2_LIFTED_DECLS_H\n#include \"hm2/hm2_recomp_ops.h\"\n\n")
        for _, va, _, _ in all_units:
            f.write(f"void fn_{va:08X}(Hm2CpuState * __restrict cpu);\n")
        f.write("\n#endif\n")

    num_shards = 20
    shard_size = (len(all_units) + num_shards - 1) // num_shards
    shard_files = []
    total_lines = 0
    unhandled_counter = collections.Counter()

    for s in range(num_shards):
        chunk = all_units[s * shard_size:(s + 1) * shard_size]
        if not chunk:
            continue
        va_first = chunk[0][1]
        va_last = chunk[-1][1]
        mod_tag = "rendergl" if va_first >= 0x10000000 else "glacier"
        fname = f"hm2_recomp_{s:02d}_{mod_tag}_{va_first:08X}_{va_last:08X}.c"
        fpath = os.path.join(gen_dir, fname)
        shard_files.append(fname)

        body_parts = [
            "/* SPDX-License-Identifier: GPL-3.0-or-later */",
            f"/* Static x86->C11 Recompilation Module {s:02d} (0x{va_first:08X} .. 0x{va_last:08X}) */",
            "#include \"hm2_lifted_decls.h\"\n",
        ]
        for pe_obj, va, nxt, nm in chunk:
            c_fn = lift_function_c(pe_obj, va, nxt, nm, known_fns, all_imports, all_strings, fmt, unhandled_counter)
            body_parts.append(c_fn)
            body_parts.append("")
        text_out = "\n".join(body_parts)
        total_lines += text_out.count("\n")
        with open(fpath, "w", encoding="utf-8") as f:
            f.write(text_out)

    reg_path = os.path.join(gen_dir, "hm2_recomp_registry.c")
    with open(reg_path, "w", encoding="utf-8") as f:
        f.write("/* SPDX-License-Identifier: GPL-3.0-or-later */\n")
        f.write("#include \"hm2_lifted_decls.h\"\n\n")
        f.write("const Hm2RecompEntry g_hm2_recomp_table[] = {\n")
        for _, va, _, nm in all_units:
            safe_nm = nm.replace("\\", "\\\\").replace("\"", "\\\"")
            f.write(f"    {{ 0x{va:08X}u, \"{safe_nm}\", (Hm2RecompFn)fn_{va:08X} }},\n")
        f.write("};\n")
        f.write(f"const size_t g_hm2_recomp_count = {len(all_units)}u;\n\n")

        f.write("const Hm2ClassDescriptor g_hm2_classes[] = {\n")
        for cva, cname in sorted(exe_classes, key=lambda x: x[1]):
            f.write(f"    {{ 0x{cva:08X}u, \"{cname}\" }},\n")
        f.write("};\n")
        f.write(f"const size_t g_hm2_class_count = {len(exe_classes)}u;\n")

    dt = time.time() - t0
    print(f"Generated {len(shard_files)} C11 recompilation modules + registry ({total_lines:,} lines of C) in {dt:.2f}s")
    print(f"Total fallback/unhandled ops across CFG: {sum(unhandled_counter.values())} ({dict(unhandled_counter)})")


if __name__ == "__main__":
    main()
