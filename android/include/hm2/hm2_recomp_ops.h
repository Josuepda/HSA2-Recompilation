/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_RECOMP_OPS_H
#define HM2_RECOMP_OPS_H

#include "hm2_recomp_rt.h"
#include <math.h>
#include <string.h>

/* ============================================================================
 * Exact x86 Flag, ALU, Shift/Rotate, Mul/Div, String & x87 Helpers for Lifted C11
 * ============================================================================ */

static inline void hm2_set_szp(Hm2CpuState *c, uint32_t res, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t r = res & mask;
    c->zf = (r == 0);
    c->sf = (uint8_t)((r >> (bits - 1)) & 1u);
    c->pf = (uint8_t)(__builtin_parity((uint8_t)r) ^ 1u);
}

static inline bool hm2_eval_cc(const Hm2CpuState *c, int cc) {
    uint32_t sf_of = (uint32_t)(c->sf ^ c->of);
    uint32_t mask = ((uint32_t)c->of << 0)
                  | ((uint32_t)c->cf << 1)
                  | ((uint32_t)c->zf << 2)
                  | ((uint32_t)(c->cf | c->zf) << 3)
                  | ((uint32_t)c->sf << 4)
                  | ((uint32_t)c->pf << 5)
                  | (sf_of << 6)
                  | ((uint32_t)(c->zf | sf_of) << 7);
    return (((mask >> ((cc >> 1) & 7)) ^ (uint32_t)cc) & 1u) != 0;
}

static inline uint32_t hm2_alu_add(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask; b &= mask;
    uint64_t r64 = (uint64_t)a + (uint64_t)b;
    uint32_t res = (uint32_t)r64 & mask;
    c->cf = (r64 > mask);
    c->af = (((a ^ b ^ res) & 0x10u) != 0);
    c->of = (((~(a ^ b) & (a ^ res)) & sign) != 0);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_adc(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask; b &= mask;
    uint64_t r64 = (uint64_t)a + (uint64_t)b + (c->cf ? 1ULL : 0ULL);
    uint32_t res = (uint32_t)r64 & mask;
    c->cf = (r64 > mask);
    c->af = (((a ^ b ^ res) & 0x10u) != 0);
    c->of = (((~(a ^ b) & (a ^ res)) & sign) != 0);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_sub(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask; b &= mask;
    uint32_t res = (a - b) & mask;
    c->cf = (a < b);
    c->af = (((a ^ b ^ res) & 0x10u) != 0);
    c->of = ((((a ^ b) & (a ^ res)) & sign) != 0);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_sbb(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask; b &= mask;
    uint64_t sub = (uint64_t)b + (c->cf ? 1ULL : 0ULL);
    uint32_t res = (uint32_t)((uint64_t)a - sub) & mask;
    c->cf = ((uint64_t)a < sub);
    c->af = (((a ^ b ^ res) & 0x10u) != 0);
    c->of = ((((a ^ b) & (a ^ res)) & sign) != 0);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline void hm2_alu_cmp(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    (void)hm2_alu_sub(c, a, b, bits);
}

static inline uint32_t hm2_alu_and(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t res = (a & b) & mask;
    c->cf = 0; c->of = 0; c->af = 0;
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_or(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t res = (a | b) & mask;
    c->cf = 0; c->of = 0; c->af = 0;
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_xor(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t res = (a ^ b) & mask;
    c->cf = 0; c->of = 0; c->af = 0;
    hm2_set_szp(c, res, bits);
    return res;
}

static inline void hm2_alu_test(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    (void)hm2_alu_and(c, a, b, bits);
}

static inline uint32_t hm2_alu_inc(Hm2CpuState *c, uint32_t a, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask;
    uint32_t res = (a + 1u) & mask;
    c->af = (((a ^ 1u ^ res) & 0x10u) != 0);
    c->of = (res == sign);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_dec(Hm2CpuState *c, uint32_t a, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask;
    uint32_t res = (a - 1u) & mask;
    c->af = (((a ^ 1u ^ res) & 0x10u) != 0);
    c->of = (a == sign);
    hm2_set_szp(c, res, bits);
    return res;
}

static inline uint32_t hm2_alu_neg(Hm2CpuState *c, uint32_t a, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask;
    uint32_t res = (0u - a) & mask;
    c->cf = (a != 0);
    c->af = ((a & 0x0Fu) != 0);
    c->of = (a == sign);
    hm2_set_szp(c, res, bits);
    return res;
}

/* subop: 0=ROL, 1=ROR, 2=RCL, 3=RCR, 4=SHL, 5=SHR, 7=SAR */
static inline uint32_t hm2_shift_op(Hm2CpuState *c, int subop, uint32_t val, uint8_t cnt, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    cnt &= 31u;
    if (cnt == 0) return val & mask;
    uint32_t v = val & mask;
    uint32_t res = v;

    switch (subop & 7) {
        case 0: { /* ROL */
            uint8_t cmod = (uint8_t)(cnt % bits);
            res = cmod ? (((v << cmod) | (v >> (bits - cmod))) & mask) : v;
            c->cf = (uint8_t)(res & 1u);
            if (cnt == 1) c->of = (uint8_t)(((res >> (bits - 1)) & 1u) ^ c->cf);
            return res;
        }
        case 1: { /* ROR */
            uint8_t cmod = (uint8_t)(cnt % bits);
            res = cmod ? (((v >> cmod) | (v << (bits - cmod))) & mask) : v;
            c->cf = (uint8_t)((res >> (bits - 1)) & 1u);
            if (cnt == 1) c->of = (uint8_t)(c->cf ^ ((res >> (bits - 2)) & 1u));
            return res;
        }
        case 2: { /* RCL */
            for (uint8_t i = 0; i < cnt; ++i) {
                uint8_t ncf = (uint8_t)((res >> (bits - 1)) & 1u);
                res = ((res << 1) | c->cf) & mask;
                c->cf = ncf;
            }
            if (cnt == 1) c->of = (uint8_t)(((res >> (bits - 1)) & 1u) ^ c->cf);
            return res;
        }
        case 3: { /* RCR */
            for (uint8_t i = 0; i < cnt; ++i) {
                uint8_t ncf = (uint8_t)(res & 1u);
                res = ((res >> 1) | ((uint32_t)c->cf << (bits - 1))) & mask;
                c->cf = ncf;
            }
            if (cnt == 1) c->of = (uint8_t)(((res >> (bits - 1)) ^ (res >> (bits - 2))) & 1u);
            return res;
        }
        case 4: /* SHL / SAL */
        case 6:
            c->cf = (cnt <= bits) ? (uint8_t)((v >> (bits - cnt)) & 1u) : 0u;
            res = (cnt < 32) ? ((v << cnt) & mask) : 0u;
            if (cnt == 1) c->of = (uint8_t)(((res >> (bits - 1)) & 1u) ^ c->cf);
            hm2_set_szp(c, res, bits);
            return res;
        case 5: /* SHR */
            c->cf = (cnt <= bits) ? (uint8_t)((v >> (cnt - 1)) & 1u) : 0u;
            res = (cnt < 32) ? ((v >> cnt) & mask) : 0u;
            if (cnt == 1) c->of = (uint8_t)((v >> (bits - 1)) & 1u);
            hm2_set_szp(c, res, bits);
            return res;
        default: { /* SAR */
            int32_t sv = (bits == 8) ? (int8_t)v : ((bits == 16) ? (int16_t)v : (int32_t)v);
            c->cf = (uint8_t)(((uint32_t)(sv >> (cnt - 1))) & 1u);
            res = ((uint32_t)(sv >> cnt)) & mask;
            if (cnt == 1) c->of = 0;
            hm2_set_szp(c, res, bits);
            return res;
        }
    }
}

static inline uint32_t hm2_shld32(Hm2CpuState *c, uint32_t dst, uint32_t src, uint8_t cnt) {
    cnt &= 31u;
    if (cnt == 0) return dst;
    c->cf = (uint8_t)((dst >> (32 - cnt)) & 1u);
    uint32_t res = (dst << cnt) | (src >> (32 - cnt));
    hm2_set_szp(c, res, 32);
    return res;
}

static inline uint32_t hm2_shrd32(Hm2CpuState *c, uint32_t dst, uint32_t src, uint8_t cnt) {
    cnt &= 31u;
    if (cnt == 0) return dst;
    c->cf = (uint8_t)((dst >> (cnt - 1)) & 1u);
    uint32_t res = (dst >> cnt) | (src << (32 - cnt));
    hm2_set_szp(c, res, 32);
    return res;
}

static inline void hm2_mul_op(Hm2CpuState *c, uint32_t v, int bits) {
    if (bits == 8) {
        uint16_t p = (uint16_t)c->al * (uint16_t)(uint8_t)v;
        c->ax = p;
        c->cf = c->of = ((p >> 8) != 0);
    } else if (bits == 16) {
        uint32_t p = (uint32_t)c->ax * (uint32_t)(uint16_t)v;
        c->ax = (uint16_t)p;
        c->dx = (uint16_t)(p >> 16);
        c->cf = c->of = (c->dx != 0);
    } else {
        uint64_t p = (uint64_t)c->eax * (uint64_t)v;
        c->eax = (uint32_t)p;
        c->edx = (uint32_t)(p >> 32);
        c->cf = c->of = (c->edx != 0);
    }
}

static inline void hm2_imul1_op(Hm2CpuState *c, uint32_t v, int bits) {
    if (bits == 8) {
        int16_t p = (int16_t)(int8_t)c->al * (int16_t)(int8_t)v;
        c->ax = (uint16_t)p;
        c->cf = c->of = (p < -128 || p > 127);
    } else if (bits == 16) {
        int32_t p = (int32_t)(int16_t)c->ax * (int32_t)(int16_t)v;
        c->ax = (uint16_t)p;
        c->dx = (uint16_t)((uint32_t)p >> 16);
        c->cf = c->of = (p < -32768 || p > 32767);
    } else {
        int64_t p = (int64_t)(int32_t)c->eax * (int64_t)(int32_t)v;
        c->eax = (uint32_t)p;
        c->edx = (uint32_t)((uint64_t)p >> 32);
        c->cf = c->of = (p < INT32_MIN || p > INT32_MAX);
    }
}

static inline uint32_t hm2_imul2_op(Hm2CpuState *c, uint32_t a, uint32_t b, int bits) {
    if (bits == 16) {
        int32_t p = (int32_t)(int16_t)a * (int32_t)(int16_t)b;
        c->cf = c->of = (p < -32768 || p > 32767);
        return (uint16_t)p;
    } else {
        int64_t p = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
        c->cf = c->of = (p < INT32_MIN || p > INT32_MAX);
        return (uint32_t)p;
    }
}

static inline void hm2_div_op(Hm2CpuState *c, uint32_t v, int bits) {
    if (v == 0) return;
    if (bits == 8) {
        uint16_t num = c->ax;
        uint8_t d = (uint8_t)v;
        if (!d) return;
        c->al = (uint8_t)(num / d);
        c->ah = (uint8_t)(num % d);
    } else if (bits == 16) {
        uint32_t num = ((uint32_t)c->dx << 16) | c->ax;
        uint16_t d = (uint16_t)v;
        if (!d) return;
        c->ax = (uint16_t)(num / d);
        c->dx = (uint16_t)(num % d);
    } else {
        uint64_t num = ((uint64_t)c->edx << 32) | c->eax;
        c->eax = (uint32_t)(num / v);
        c->edx = (uint32_t)(num % v);
    }
}

static inline void hm2_idiv_op(Hm2CpuState *c, uint32_t v, int bits) {
    if (bits == 8) {
        int8_t den = (int8_t)v;
        if (den == 0) return;
        int16_t num = (int16_t)c->ax;
        c->al = (uint8_t)(int8_t)(num / den);
        c->ah = (uint8_t)(int8_t)(num % den);
    } else if (bits == 16) {
        int16_t den = (int16_t)v;
        if (den == 0) return;
        int32_t num = (int32_t)(((uint32_t)c->dx << 16) | c->ax);
        c->ax = (uint16_t)(int16_t)(num / den);
        c->dx = (uint16_t)(int16_t)(num % den);
    } else {
        int32_t den = (int32_t)v;
        if (den == 0) return;
        int64_t num = (int64_t)(((uint64_t)c->edx << 32) | c->eax);
        c->eax = (uint32_t)(int32_t)(num / den);
        c->edx = (uint32_t)(int32_t)(num % den);
    }
}

static inline uint32_t hm2_bsf_op(Hm2CpuState *c, uint32_t v, int bits, uint32_t old_dst) {
    uint32_t mask = (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    v &= mask;
    if (v == 0) { c->zf = 1; return old_dst; }
    c->zf = 0;
    return (uint32_t)__builtin_ctz(v);
}

static inline uint32_t hm2_bsr_op(Hm2CpuState *c, uint32_t v, int bits, uint32_t old_dst) {
    uint32_t mask = (bits == 16) ? 0xFFFFu : 0xFFFFFFFFu;
    v &= mask;
    if (v == 0) { c->zf = 1; return old_dst; }
    c->zf = 0;
    return (uint32_t)(31 - __builtin_clz(v));
}

/* kind: 0=BT, 1=BTS, 2=BTR, 3=BTC */
static inline uint32_t hm2_bt_reg(Hm2CpuState *c, int kind, uint32_t val, uint32_t bit, int bits) {
    uint32_t m = 1u << (bit & (uint32_t)(bits - 1));
    c->cf = (val & m) != 0;
    if (kind == 1) return val | m;
    if (kind == 2) return val & ~m;
    if (kind == 3) return val ^ m;
    return val;
}

static inline void hm2_bt_mem(Hm2CpuState *c, int kind, uint32_t ea, int32_t bit, int bits, bool is_imm) {
    uint32_t addr = ea;
    uint32_t bidx = (uint32_t)bit;
    if (!is_imm) {
        if (bits == 16) { addr += (uint32_t)((bit >> 4) * 2); bidx &= 15u; }
        else            { addr += (uint32_t)((bit >> 5) * 4); bidx &= 31u; }
    } else {
        bidx &= (uint32_t)(bits - 1);
    }
    if (bits == 16) {
        uint16_t v = hm2_r16(c, addr);
        uint16_t m = (uint16_t)(1u << bidx);
        c->cf = (v & m) != 0;
        if (kind == 1) hm2_w16(c, addr, v | m);
        else if (kind == 2) hm2_w16(c, addr, (uint16_t)(v & ~m));
        else if (kind == 3) hm2_w16(c, addr, v ^ m);
    } else {
        uint32_t v = hm2_r32(c, addr);
        uint32_t m = 1u << bidx;
        c->cf = (v & m) != 0;
        if (kind == 1) hm2_w32(c, addr, v | m);
        else if (kind == 2) hm2_w32(c, addr, v & ~m);
        else if (kind == 3) hm2_w32(c, addr, v ^ m);
    }
}

static inline void hm2_movs(Hm2CpuState *c, int step, int rep_mode) {
    int dir = c->df ? -step : step;
    if (rep_mode == 0) {
        if (step == 1)      hm2_w8(c, c->edi, hm2_r8(c, c->esi));
        else if (step == 2) hm2_w16(c, c->edi, hm2_r16(c, c->esi));
        else                hm2_w32(c, c->edi, hm2_r32(c, c->esi));
        c->esi += (uint32_t)dir;
        c->edi += (uint32_t)dir;
    } else if (!c->df && c->ecx > 0) {
        size_t nbytes = (size_t)c->ecx * (size_t)step;
        uint8_t *dst_p = c->mem_base + c->edi;
        const uint8_t *src_p = c->mem_base + c->esi;
        if ((uintptr_t)(dst_p - src_p) >= nbytes && (uintptr_t)(src_p - dst_p) >= nbytes) {
            memcpy(dst_p, src_p, nbytes);
            c->esi += (uint32_t)nbytes;
            c->edi += (uint32_t)nbytes;
            c->ecx = 0;
        } else {
            while (c->ecx != 0) {
                if (step == 1)      hm2_w8(c, c->edi, hm2_r8(c, c->esi));
                else if (step == 2) hm2_w16(c, c->edi, hm2_r16(c, c->esi));
                else                hm2_w32(c, c->edi, hm2_r32(c, c->esi));
                c->esi += (uint32_t)step;
                c->edi += (uint32_t)step;
                c->ecx--;
            }
        }
    } else {
        while (c->ecx != 0) {
            if (step == 1)      hm2_w8(c, c->edi, hm2_r8(c, c->esi));
            else if (step == 2) hm2_w16(c, c->edi, hm2_r16(c, c->esi));
            else                hm2_w32(c, c->edi, hm2_r32(c, c->esi));
            c->esi += (uint32_t)dir;
            c->edi += (uint32_t)dir;
            c->ecx--;
        }
    }
}

static inline void hm2_stos(Hm2CpuState *c, int step, int rep_mode) {
    int dir = c->df ? -step : step;
    uint32_t cnt = (rep_mode != 0) ? c->ecx : 1u;
    if (!c->df && step == 1 && cnt > 0) {
        memset(c->mem_base + c->edi, c->al, cnt);
        c->edi += cnt;
    } else if (!c->df && step == 4 && cnt > 0 && c->eax == 0) {
        size_t nb = (size_t)cnt * 4;
        memset(c->mem_base + c->edi, 0, nb);
        c->edi += (uint32_t)nb;
    } else {
        while (cnt != 0) {
            if (step == 1)      hm2_w8(c, c->edi, c->al);
            else if (step == 2) hm2_w16(c, c->edi, c->ax);
            else                hm2_w32(c, c->edi, c->eax);
            c->edi += (uint32_t)dir;
            cnt--;
        }
    }
    if (rep_mode != 0) c->ecx = 0;
}

static inline void hm2_lods(Hm2CpuState *c, int step, int rep_mode) {
    int dir = c->df ? -step : step;
    uint32_t cnt = (rep_mode != 0) ? c->ecx : 1u;
    while (cnt != 0) {
        if (step == 1)      c->al  = hm2_r8(c, c->esi);
        else if (step == 2) c->ax  = hm2_r16(c, c->esi);
        else                c->eax = hm2_r32(c, c->esi);
        c->esi += (uint32_t)dir;
        cnt--;
    }
    if (rep_mode != 0) c->ecx = 0;
}

static inline void hm2_cmps(Hm2CpuState *c, int step, int rep_mode) {
    int bits = step * 8;
    int dir  = c->df ? -step : step;
    if (rep_mode == 0) {
        uint32_t a = (step == 1) ? hm2_r8(c, c->esi) : ((step == 2) ? hm2_r16(c, c->esi) : hm2_r32(c, c->esi));
        uint32_t b = (step == 1) ? hm2_r8(c, c->edi) : ((step == 2) ? hm2_r16(c, c->edi) : hm2_r32(c, c->edi));
        hm2_alu_cmp(c, a, b, bits);
        c->esi += (uint32_t)dir;
        c->edi += (uint32_t)dir;
    } else {
        while (c->ecx != 0) {
            uint32_t a = (step == 1) ? hm2_r8(c, c->esi) : ((step == 2) ? hm2_r16(c, c->esi) : hm2_r32(c, c->esi));
            uint32_t b = (step == 1) ? hm2_r8(c, c->edi) : ((step == 2) ? hm2_r16(c, c->edi) : hm2_r32(c, c->edi));
            hm2_alu_cmp(c, a, b, bits);
            c->esi += (uint32_t)dir;
            c->edi += (uint32_t)dir;
            c->ecx--;
            if (rep_mode == 1 && !c->zf) break;
            if (rep_mode == 2 &&  c->zf) break;
        }
    }
}

static inline void hm2_scas(Hm2CpuState *c, int step, int rep_mode) {
    int bits = step * 8;
    int dir  = c->df ? -step : step;
    uint32_t acc = (step == 1) ? c->al : ((step == 2) ? c->ax : c->eax);
    if (rep_mode == 0) {
        uint32_t b = (step == 1) ? hm2_r8(c, c->edi) : ((step == 2) ? hm2_r16(c, c->edi) : hm2_r32(c, c->edi));
        hm2_alu_cmp(c, acc, b, bits);
        c->edi += (uint32_t)dir;
    } else {
        while (c->ecx != 0) {
            uint32_t b = (step == 1) ? hm2_r8(c, c->edi) : ((step == 2) ? hm2_r16(c, c->edi) : hm2_r32(c, c->edi));
            hm2_alu_cmp(c, acc, b, bits);
            c->edi += (uint32_t)dir;
            c->ecx--;
            if (rep_mode == 1 && !c->zf) break;
            if (rep_mode == 2 &&  c->zf) break;
        }
    }
}

static inline double hm2_fpu_round_cw(const Hm2CpuState *c, double x) {
    switch ((c->fpu_cw >> 10) & 3u) {
        case 0: return nearbyint(x);
        case 1: return floor(x);
        case 2: return ceil(x);
        default: return trunc(x);
    }
}

static inline void hm2_fpu_cmp_sw(Hm2CpuState *c, double a, double b) {
    c->fpu_sw &= ~0x4700u;
    if (isnan(a) || isnan(b)) {
        c->fpu_sw |= 0x4500u;
    } else if (a == b) {
        c->fpu_sw |= 0x4000u;
    } else if (a < b) {
        c->fpu_sw |= 0x0100u;
    }
}

static inline void hm2_fpu_cmp_eflags(Hm2CpuState *c, double a, double b) {
    c->of = c->sf = c->af = 0;
    if (isnan(a) || isnan(b)) {
        c->zf = c->pf = c->cf = 1;
    } else if (a == b) {
        c->zf = 1; c->pf = 0; c->cf = 0;
    } else if (a < b) {
        c->zf = 0; c->pf = 0; c->cf = 1;
    } else {
        c->zf = 0; c->pf = 0; c->cf = 0;
    }
}

static inline double hm2_rf80(Hm2CpuState *c, uint32_t ea) {
    uint64_t mant = hm2_r64(c, ea);
    uint16_t se   = hm2_r16(c, ea + 8);
    int sign = (se >> 15) & 1;
    int exp  = se & 0x7FFF;
    if (exp == 0 && mant == 0) return sign ? -0.0 : 0.0;
    if (exp == 0x7FFF) return sign ? -INFINITY : INFINITY;
    double v = ldexp((double)mant, exp - 16383 - 63);
    return sign ? -v : v;
}

static inline void hm2_wf80(Hm2CpuState *c, uint32_t ea, double val) {
    if (val == 0.0) {
        hm2_w64(c, ea, 0);
        hm2_w16(c, ea + 8, signbit(val) ? 0x8000u : 0u);
        return;
    }
    int sign = signbit(val) ? 1 : 0;
    double av = fabs(val);
    if (isinf(av) || isnan(av)) {
        hm2_w64(c, ea, 0x8000000000000000ULL);
        hm2_w16(c, ea + 8, (uint16_t)((sign << 15) | 0x7FFFu));
        return;
    }
    int e = 0;
    double frac = frexp(av, &e);
    uint64_t mant = (uint64_t)ldexp(frac, 64);
    uint16_t biased = (uint16_t)((e - 1) + 16383);
    hm2_w64(c, ea, mant);
    hm2_w16(c, ea + 8, (uint16_t)((sign << 15) | (biased & 0x7FFFu)));
}

static inline void hm2_fpu_fnsave(Hm2CpuState *c, uint32_t ea) {
    hm2_w32(c, ea + 0,  c->fpu_cw);
    hm2_w32(c, ea + 4,  c->fpu_sw);
    hm2_w32(c, ea + 8,  0u);
    hm2_w32(c, ea + 12, 0u);
    hm2_w32(c, ea + 16, 0u);
    hm2_w32(c, ea + 20, 0u);
    hm2_w32(c, ea + 24, 0u);
    for (int i = 0; i < 8; ++i) {
        hm2_wf80(c, ea + 28u + (uint32_t)i * 10u, HM2_ST(c, i));
    }
    c->fpu_cw = 0x037Fu;
    c->fpu_sw = 0;
    c->fpu_top = 0;
}

static inline void hm2_fpu_frstor(Hm2CpuState *c, uint32_t ea) {
    c->fpu_cw  = hm2_r16(c, ea + 0);
    c->fpu_sw  = hm2_r16(c, ea + 4);
    c->fpu_top = (c->fpu_sw >> 11) & 7;
    for (int i = 0; i < 8; ++i) {
        HM2_ST(c, i) = hm2_rf80(c, ea + 28u + (uint32_t)i * 10u);
    }
}

static inline void hm2_pushad(Hm2CpuState *c) {
    uint32_t tmp = c->esp;
    hm2_push32(c, c->eax); hm2_push32(c, c->ecx); hm2_push32(c, c->edx); hm2_push32(c, c->ebx);
    hm2_push32(c, tmp);    hm2_push32(c, c->ebp); hm2_push32(c, c->esi); hm2_push32(c, c->edi);
}

static inline void hm2_popad(Hm2CpuState *c) {
    c->edi = hm2_pop32(c); c->esi = hm2_pop32(c); c->ebp = hm2_pop32(c); (void)hm2_pop32(c);
    c->ebx = hm2_pop32(c); c->edx = hm2_pop32(c); c->ecx = hm2_pop32(c); c->eax = hm2_pop32(c);
}

static inline void hm2_enter(Hm2CpuState *c, uint16_t alloc_sz, uint8_t level) {
    (void)level;
    hm2_push32(c, c->ebp);
    c->ebp = c->esp;
    c->esp -= alloc_sz;
}

extern bool g_hm2_prof_active;
void hm2_prof_tick(uint32_t va, uint64_t retired);

static inline bool hm2_step_check(Hm2CpuState *c, uint32_t va, uint64_t add_insns) {
    if (__builtin_expect(c->halted, 0)) return true;
    uint64_t b = c->step_budget;
    if (__builtin_expect(b != 0, 0)) {
        uint64_t ret = (c->instructions_retired += add_insns);
        if (ret >= b) { c->eip = va; c->halted = true; return true; }
        if (g_hm2_prof_active) hm2_prof_tick(va, ret);
    }
    return false;
}

/* ============================================================================
 * Shared Native C11 Fast-Paths for Hot CRT & Glacier Math Routines
 * Contract: at entry, cpu->esp points directly to stack arg0 (return VA already popped).
 * ============================================================================ */
static inline void hm2_fast_ftol(Hm2CpuState * __restrict cpu) {
    int64_t iv = (int64_t)trunc(hm2_fpu_pop(cpu));
    cpu->eax = (uint32_t)(uint64_t)iv;
    cpu->edx = (uint32_t)((uint64_t)iv >> 32);
}

static inline bool hm2_fast_stricmp(Hm2CpuState * __restrict cpu, uint32_t loc_va) {
    const uint8_t * __restrict const mem = cpu->mem_base;
    if (hm2_r32(cpu, loc_va + 8u) != 0u) return false;
    uint32_t p1 = hm2_r32(cpu, cpu->esp + 0u);
    uint32_t p2 = hm2_r32(cpu, cpu->esp + 4u);
    if (__builtin_expect(p1 >= (uint32_t)(HM2_ARENA_SIZE - 256u) || p2 >= (uint32_t)(HM2_ARENA_SIZE - 256u), 0)) return false;
    const uint8_t *s1 = mem + p1;
    const uint8_t *s2 = mem + p2;
    for (;;) {
        uint8_t c1 = *s1++;
        uint8_t c2 = *s2++;
        if (c1 == c2) {
            if (c1 == 0u) { cpu->eax = 0u; return true; }
            continue;
        }
        if ((uint8_t)(c1 - 0x41u) < 26u) c1 += 0x20u;
        if ((uint8_t)(c2 - 0x41u) < 26u) c2 += 0x20u;
        if (c1 != c2) {
            cpu->eax = (c1 < c2) ? 0xFFFFFFFFu : 1u;
            return true;
        }
        if (c1 == 0u) { cpu->eax = 0u; return true; }
    }
}

static inline bool hm2_fast_memicmp(Hm2CpuState * __restrict cpu, uint32_t loc_va) {
    const uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t cnt = hm2_r32(cpu, cpu->esp + 8u);
    if (cnt == 0u) { cpu->eax = 0u; return true; }
    if (hm2_r32(cpu, loc_va + 8u) != 0u) return false;
    uint32_t p1 = hm2_r32(cpu, cpu->esp + 0u);
    uint32_t p2 = hm2_r32(cpu, cpu->esp + 4u);
    if (__builtin_expect((size_t)p1 + cnt >= (size_t)HM2_ARENA_SIZE || (size_t)p2 + cnt >= (size_t)HM2_ARENA_SIZE, 0)) return false;
    const uint8_t *s1 = mem + p1;
    const uint8_t *s2 = mem + p2;
    do {
        uint8_t c1 = *s1++;
        uint8_t c2 = *s2++;
        if (c1 == c2) continue;
        if ((uint8_t)(c1 - 0x41u) < 26u) c1 += 0x20u;
        if ((uint8_t)(c2 - 0x41u) < 26u) c2 += 0x20u;
        if (c1 != c2) {
            cpu->eax = (c1 < c2) ? 0xFFFFFFFFu : 1u;
            return true;
        }
    } while (--cnt != 0u);
    cpu->eax = 0u;
    return true;
}

static inline bool hm2_fast_strnicmp(Hm2CpuState * __restrict cpu, uint32_t loc_va) {
    const uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t cnt = hm2_r32(cpu, cpu->esp + 8u);
    if (cnt == 0u) { cpu->eax = 0u; return true; }
    if (hm2_r32(cpu, loc_va + 8u) != 0u) return false;
    uint32_t p1 = hm2_r32(cpu, cpu->esp + 0u);
    uint32_t p2 = hm2_r32(cpu, cpu->esp + 4u);
    if (__builtin_expect(p1 >= (uint32_t)(HM2_ARENA_SIZE - 256u) || p2 >= (uint32_t)(HM2_ARENA_SIZE - 256u), 0)) return false;
    const uint8_t *s1 = mem + p1;
    const uint8_t *s2 = mem + p2;
    do {
        uint8_t c1 = *s1++;
        uint8_t c2 = *s2++;
        if (c1 == 0u || c2 == 0u) {
            if (c1 == c2) { cpu->eax = 0u; return true; }
            cpu->eax = (c1 < c2) ? 0xFFFFFFFFu : 1u;
            return true;
        }
        if (c1 == c2) continue;
        if ((uint8_t)(c1 - 0x41u) < 26u) c1 += 0x20u;
        if ((uint8_t)(c2 - 0x41u) < 26u) c2 += 0x20u;
        if (c1 != c2) {
            cpu->eax = (c1 < c2) ? 0xFFFFFFFFu : 1u;
            return true;
        }
    } while (--cnt != 0u);
    cpu->eax = 0u;
    return true;
}

static inline void hm2_fast_strchr(Hm2CpuState * __restrict cpu) {
    const uint8_t * __restrict const mem = cpu->mem_base;
    uint64_t p = (uint64_t)hm2_r32(cpu, cpu->esp + 0u);
    uint8_t ch = hm2_r8(cpu, cpu->esp + 4u);
    while (p < HM2_ARENA_SIZE) {
        uint8_t c = mem[p];
        if (c == ch) { cpu->eax = (uint32_t)p; return; }
        if (c == 0u) { cpu->eax = 0u; return; }
        p++;
    }
    cpu->eax = 0u;
}

static inline void hm2_fast_vec3_scale_out(Hm2CpuState * __restrict cpu) {
    float s = hm2_rf32(cpu, cpu->esp);
    uint32_t src_va = cpu->edx, dst_va = cpu->ecx;
    float x = hm2_rf32(cpu, src_va) * s, y = hm2_rf32(cpu, src_va + 4u) * s, z = hm2_rf32(cpu, src_va + 8u) * s;
    hm2_wf32(cpu, dst_va, x); hm2_wf32(cpu, dst_va + 4u, y); hm2_wf32(cpu, dst_va + 8u, z);
    cpu->esp += 4u;
}

static inline void hm2_fast_vec3_scale_inplace(Hm2CpuState * __restrict cpu) {
    float s = hm2_rf32(cpu, cpu->esp);
    uint32_t dst_va = cpu->ecx;
    hm2_wf32(cpu, dst_va,      hm2_rf32(cpu, dst_va)      * s);
    hm2_wf32(cpu, dst_va + 4u, hm2_rf32(cpu, dst_va + 4u) * s);
    hm2_wf32(cpu, dst_va + 8u, hm2_rf32(cpu, dst_va + 8u) * s);
    cpu->esp += 4u;
}

static inline void hm2_fast_fsqrt(Hm2CpuState * __restrict cpu) {
    float x = hm2_rf32(cpu, cpu->esp);
    hm2_fpu_push(cpu, sqrt((double)x));
    cpu->esp += 4u;
}

static inline void hm2_fast_vec3_negate(Hm2CpuState * __restrict cpu) {
    uint32_t src_va = cpu->edx, dst_va = cpu->ecx;
    float x = -hm2_rf32(cpu, src_va), y = -hm2_rf32(cpu, src_va + 4u), z = -hm2_rf32(cpu, src_va + 8u);
    hm2_wf32(cpu, dst_va, x); hm2_wf32(cpu, dst_va + 4u, y); hm2_wf32(cpu, dst_va + 8u, z);
}

static inline void hm2_fast_vec3_mul_inplace(Hm2CpuState * __restrict cpu) {
    uint32_t src_va = cpu->edx, dst_va = cpu->ecx;
    hm2_wf32(cpu, dst_va,      hm2_rf32(cpu, dst_va)      * hm2_rf32(cpu, src_va));
    hm2_wf32(cpu, dst_va + 4u, hm2_rf32(cpu, dst_va + 4u) * hm2_rf32(cpu, src_va + 4u));
    hm2_wf32(cpu, dst_va + 8u, hm2_rf32(cpu, dst_va + 8u) * hm2_rf32(cpu, src_va + 8u));
}

static inline void hm2_fast_vec3_distance(Hm2CpuState * __restrict cpu) {
    uint32_t a_va = cpu->ecx, b_va = cpu->edx;
    float dx = hm2_rf32(cpu, a_va)      - hm2_rf32(cpu, b_va);
    float dy = hm2_rf32(cpu, a_va + 4u) - hm2_rf32(cpu, b_va + 4u);
    float dz = hm2_rf32(cpu, a_va + 8u) - hm2_rf32(cpu, b_va + 8u);
    hm2_fpu_push(cpu, sqrt((double)(dx * dx + dy * dy + dz * dz)));
}

void hm2_fast_point_l2w(Hm2CpuState * __restrict cpu);
void hm2_fast_dir_l2w(Hm2CpuState * __restrict cpu);
void hm2_fast_dir_w2l(Hm2CpuState * __restrict cpu);
void hm2_fast_pixconv(Hm2CpuState * __restrict cpu);
void hm2_fast_inflate_fast(Hm2CpuState * __restrict cpu, uint32_t err1_ptr_va, uint32_t err2_ptr_va);
bool hm2_x86_exec_hotspot_loop(Hm2CpuState * __restrict cpu, uint32_t ip);

#endif /* HM2_RECOMP_OPS_H */
