/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_x86_core.c — Complete 32-bit x86 + x87 FPU C11 Execution Engine for Glacier 1
 *
 * Executes x86 user-mode instructions and x87 floating-point operations directly
 * over the 4 GB x64 Arena with exact EFLAGS (CF, PF, AF, ZF, SF, OF, DF) and
 * x87 Status/Control Word semantics, bridging seamlessly to host x64 Win32/GL/DX thunks.
 */

#include "hm2/hm2_recomp_ops.h"
#include <math.h>
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HM2_USE_ASYNCIFY
#include <emscripten/emscripten.h>
static uint32_t g_wasm_yield_cnt = 0;
#endif

static const uint8_t k_parity[256] = {
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1, 0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,
    0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0, 1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1
};

uint32_t hm2_x86_pack_eflags(const Hm2CpuState *c) {
    return 0x00000202u
        | (c->cf ? 0x001u : 0u)
        | (c->pf ? 0x004u : 0u)
        | (c->af ? 0x010u : 0u)
        | (c->zf ? 0x040u : 0u)
        | (c->sf ? 0x080u : 0u)
        | (c->df ? 0x400u : 0u)
        | (c->of ? 0x800u : 0u);
}

void hm2_x86_unpack_eflags(Hm2CpuState *c, uint32_t fl) {
    c->cf = (fl >> 0) & 1u;
    c->pf = (fl >> 2) & 1u;
    c->af = (fl >> 4) & 1u;
    c->zf = (fl >> 6) & 1u;
    c->sf = (fl >> 7) & 1u;
    c->df = (fl >> 10) & 1u;
    c->of = (fl >> 11) & 1u;
}

/* Branchless O(1) register access via contiguous gpr[8] array (zero switch branches!) */
static inline uint32_t *reg32_ptr(Hm2CpuState *c, int r) {
    return &c->gpr[r & 7];
}

static inline uint16_t *reg16_ptr(Hm2CpuState *c, int r) {
    return (uint16_t *)&c->gpr[r & 7];
}

static inline uint8_t *reg8_ptr(Hm2CpuState *c, int r) {
    /* r=0..3 -> AL,CL,DL,BL (byte 0); r=4..7 -> AH,CH,DH,BH (byte 1 of gpr[r-4]) */
    return ((uint8_t *)&c->gpr[r & 3]) + ((r >> 2) & 1);
}

/* 100% branchless condition-code evaluation (zero switch / jump table!) */
static inline bool eval_cc(const Hm2CpuState *c, int cc) {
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

/* Decode ModR/M (+ optional SIB + disp8/disp32). Advances *ip. */
static inline void decode_modrm(Hm2CpuState *c, uint32_t *ip, bool seg_fs,
                                int *out_reg, int *out_mod, int *out_rm, uint32_t *out_ea) {
    const uint8_t * const mem = c->mem_base;
    const uint8_t mrm = mem[(*ip)++];
    const int mod = (mrm >> 6) & 3;
    const int reg = (mrm >> 3) & 7;
    const int rm  = mrm & 7;
    *out_reg = reg;
    *out_mod = mod;
    *out_rm  = rm;
    if (mod == 3) {
        *out_ea = 0;
        return;
    }
    if (__builtin_expect(!seg_fs && rm != 4, 1)) {
        if (mod == 1) {
            int8_t d8 = (int8_t)mem[(*ip)++];
            *out_ea = c->gpr[rm] + (uint32_t)(int32_t)d8;
            return;
        }
        if (mod == 0 && rm != 5) {
            *out_ea = c->gpr[rm];
            return;
        }
    }
    uint32_t ea = 0;
    if (rm == 4) {
        uint8_t sib = mem[(*ip)++];
        int scale = (sib >> 6) & 3;
        int index = (sib >> 3) & 7;
        int base  = sib & 7;
        if (base == 5 && mod == 0) {
            ea = hm2_r32(c, *ip);
            *ip += 4;
        } else {
            ea = c->gpr[base];
        }
        if (index != 4) {
            ea += c->gpr[index] << scale;
        }
    } else if (rm == 5 && mod == 0) {
        ea = hm2_r32(c, *ip);
        *ip += 4;
    } else {
        ea = c->gpr[rm];
    }

    if (mod == 1) {
        int8_t d8 = (int8_t)mem[(*ip)++];
        ea += (uint32_t)(int32_t)d8;
    } else if (mod == 2) {
        uint32_t d32 = hm2_r32(c, *ip);
        *ip += 4;
        ea += d32;
    }
    if (seg_fs) ea += c->teb32_va;
    *out_ea = ea;
}

static inline uint32_t rm_read(Hm2CpuState *c, int mod, int rm, uint32_t ea, int bits) {
    if (mod == 3) {
        if (bits == 8)  return *reg8_ptr(c, rm);
        if (bits == 16) return *reg16_ptr(c, rm);
        return *reg32_ptr(c, rm);
    }
    if (bits == 8)  return hm2_r8(c, ea);
    if (bits == 16) return hm2_r16(c, ea);
    return hm2_r32(c, ea);
}

static inline void rm_write(Hm2CpuState *c, int mod, int rm, uint32_t ea, uint32_t v, int bits) {
    if (mod == 3) {
        if (bits == 8)       *reg8_ptr(c, rm)  = (uint8_t)v;
        else if (bits == 16) *reg16_ptr(c, rm) = (uint16_t)v;
        else                 *reg32_ptr(c, rm) = v;
        return;
    }
    if (bits == 8)       hm2_w8(c, ea, (uint8_t)v);
    else if (bits == 16) hm2_w16(c, ea, (uint16_t)v);
    else                 hm2_w32(c, ea, v);
}

static inline void set_szp(Hm2CpuState *c, uint32_t res, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t r = res & mask;
    c->zf = (r == 0);
    c->sf = (uint8_t)((r >> (bits - 1)) & 1u);
    c->pf = k_parity[r & 0xFFu];
}

static inline uint32_t alu_op(Hm2CpuState *c, int op, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    uint32_t sign = 1u << (bits - 1);
    a &= mask; b &= mask;
    uint64_t r64 = 0;
    uint32_t res = 0;

    switch (op & 7) {
        case 0: /* ADD */
            r64 = (uint64_t)a + (uint64_t)b;
            res = (uint32_t)r64 & mask;
            c->cf = (r64 > mask);
            c->af = (((a ^ b ^ res) & 0x10u) != 0);
            c->of = (((~(a ^ b) & (a ^ res)) & sign) != 0);
            set_szp(c, res, bits);
            return res;
        case 1: /* OR */
            res = (a | b) & mask;
            c->cf = 0; c->of = 0; c->af = 0;
            set_szp(c, res, bits);
            return res;
        case 2: { /* ADC */
            uint64_t cf_in = c->cf ? 1u : 0u;
            r64 = (uint64_t)a + (uint64_t)b + cf_in;
            res = (uint32_t)r64 & mask;
            c->cf = (r64 > mask);
            c->af = (((a ^ b ^ res) & 0x10u) != 0);
            c->of = (((~(a ^ b) & (a ^ res)) & sign) != 0);
            set_szp(c, res, bits);
            return res;
        }
        case 3: { /* SBB */
            uint64_t cf_in = c->cf ? 1u : 0u;
            uint64_t sub = (uint64_t)b + cf_in;
            res = (uint32_t)((uint64_t)a - sub) & mask;
            c->cf = ((uint64_t)a < sub);
            c->af = (((a ^ b ^ res) & 0x10u) != 0);
            c->of = ((((a ^ b) & (a ^ res)) & sign) != 0);
            set_szp(c, res, bits);
            return res;
        }
        case 4: /* AND */
            res = (a & b) & mask;
            c->cf = 0; c->of = 0; c->af = 0;
            set_szp(c, res, bits);
            return res;
        case 5: /* SUB */
        case 7: /* CMP */
            res = (a - b) & mask;
            c->cf = (a < b);
            c->af = (((a ^ b ^ res) & 0x10u) != 0);
            c->of = ((((a ^ b) & (a ^ res)) & sign) != 0);
            set_szp(c, res, bits);
            return (op == 7) ? a : res;
        default: /* XOR */
            res = (a ^ b) & mask;
            c->cf = 0; c->of = 0; c->af = 0;
            set_szp(c, res, bits);
            return res;
    }
}

static inline uint32_t shift_op(Hm2CpuState *c, int subop, uint32_t val, uint8_t cnt, int bits) {
    uint32_t mask = (bits == 8) ? 0xFFu : ((bits == 16) ? 0xFFFFu : 0xFFFFFFFFu);
    cnt &= 31u;
    if (cnt == 0) return val & mask;
    uint32_t v = val & mask;
    uint32_t res = v;

    switch (subop & 7) {
        case 0: { /* ROL */
            uint8_t cmod = cnt % bits;
            res = cmod ? (((v << cmod) | (v >> (bits - cmod))) & mask) : v;
            c->cf = res & 1u;
            if (cnt == 1) c->of = ((res >> (bits - 1)) & 1u) ^ c->cf;
            return res;
        }
        case 1: { /* ROR */
            uint8_t cmod = cnt % bits;
            res = cmod ? (((v >> cmod) | (v << (bits - cmod))) & mask) : v;
            c->cf = (res >> (bits - 1)) & 1u;
            if (cnt == 1) c->of = c->cf ^ ((res >> (bits - 2)) & 1u);
            return res;
        }
        case 2: { /* RCL */
            for (uint8_t i = 0; i < cnt; ++i) {
                uint8_t ncf = (uint8_t)((res >> (bits - 1)) & 1u);
                res = ((res << 1) | c->cf) & mask;
                c->cf = ncf;
            }
            return res;
        }
        case 3: { /* RCR */
            for (uint8_t i = 0; i < cnt; ++i) {
                uint8_t ncf = (uint8_t)(res & 1u);
                res = ((res >> 1) | ((uint32_t)c->cf << (bits - 1))) & mask;
                c->cf = ncf;
            }
            return res;
        }
        case 4: /* SHL / SAL */
        case 6:
            c->cf = (cnt <= bits) ? ((v >> (bits - cnt)) & 1u) : 0u;
            res = (cnt < 32) ? ((v << cnt) & mask) : 0u;
            if (cnt == 1) c->of = ((res >> (bits - 1)) & 1u) ^ c->cf;
            set_szp(c, res, bits);
            return res;
        case 5: /* SHR */
            c->cf = (cnt <= bits) ? ((v >> (cnt - 1)) & 1u) : 0u;
            res = (cnt < 32) ? ((v >> cnt) & mask) : 0u;
            if (cnt == 1) c->of = (v >> (bits - 1)) & 1u;
            set_szp(c, res, bits);
            return res;
        default: { /* SAR */
            int32_t sv = (bits == 8) ? (int8_t)v : ((bits == 16) ? (int16_t)v : (int32_t)v);
            c->cf = ((uint32_t)(sv >> (cnt - 1))) & 1u;
            res = ((uint32_t)(sv >> cnt)) & mask;
            if (cnt == 1) c->of = 0;
            set_szp(c, res, bits);
            return res;
        }
    }
}

/* ---- x87 Helper: Round according to FPU Control Word RC bits (10..11) ---- */
static inline double fpu_round_cw(const Hm2CpuState *c, double x) {
    switch ((c->fpu_cw >> 10) & 3u) {
        case 0: return nearbyint(x);
        case 1: return floor(x);
        case 2: return ceil(x);
        default: return trunc(x);
    }
}

static inline void fpu_compare_set_sw(Hm2CpuState *c, double a, double b) {
    /* Clear C0(0x0100), C1(0x0200), C2(0x0400), C3(0x4000) */
    c->fpu_sw &= ~0x4700u;
    if (isnan(a) || isnan(b)) {
        c->fpu_sw |= 0x4500u; /* C3 | C2 | C0 */
    } else if (a == b) {
        c->fpu_sw |= 0x4000u; /* C3 */
    } else if (a < b) {
        c->fpu_sw |= 0x0100u; /* C0 */
    }
}

static inline void fpu_compare_set_eflags(Hm2CpuState *c, double a, double b) {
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

/* 80-bit extended double load/store helpers (for rare m80fp FLD/FSTP in CRT) */
static double read_f80(Hm2CpuState *c, uint32_t ea) {
    uint64_t mant = hm2_r64(c, ea);
    uint16_t se   = hm2_r16(c, ea + 8);
    int sign = (se >> 15) & 1;
    int exp  = se & 0x7FFF;
    if (exp == 0 && mant == 0) return sign ? -0.0 : 0.0;
    if (exp == 0x7FFF) return sign ? -INFINITY : INFINITY;
    double v = ldexp((double)mant, exp - 16383 - 63);
    return sign ? -v : v;
}

static void write_f80(Hm2CpuState *c, uint32_t ea, double val) {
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
    double frac = frexp(av, &e); /* [0.5, 1.0) * 2^e */
    uint64_t mant = (uint64_t)ldexp(frac, 64);
    uint16_t biased = (uint16_t)((e - 1) + 16383);
    hm2_w64(c, ea, mant);
    hm2_w16(c, ea + 8, (uint16_t)((sign << 15) | (biased & 0x7FFFu)));
}

static __attribute__((noinline)) void exec_x87(Hm2CpuState * __restrict c, uint8_t esc, uint32_t *ip, bool seg_fs) {
    uint8_t * __restrict const mem = c->mem_base;
    int reg, mod, rm;
    uint32_t ea;
    decode_modrm(c, ip, seg_fs, &reg, &mod, &rm, &ea);

    switch (esc) {
        case 0xD8: {
            double rhs = (mod == 3) ? HM2_ST(c, rm) : (double)hm2_rf32(c, ea);
            switch (reg) {
                case 0: HM2_ST(c, 0) += rhs; break;
                case 1: HM2_ST(c, 0) *= rhs; break;
                case 2: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); break;
                case 3: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); (void)hm2_fpu_pop(c); break;
                case 4: HM2_ST(c, 0) -= rhs; break;
                case 5: HM2_ST(c, 0) = rhs - HM2_ST(c, 0); break;
                case 6: HM2_ST(c, 0) /= rhs; break;
                case 7: HM2_ST(c, 0) = rhs / HM2_ST(c, 0); break;
            }
            break;
        }
        case 0xD9: {
            if (mod != 3) {
                switch (reg) {
                    case 0: hm2_fpu_push(c, (double)hm2_rf32(c, ea)); break;
                    case 2: hm2_wf32(c, ea, (float)HM2_ST(c, 0)); break;
                    case 3: hm2_wf32(c, ea, (float)hm2_fpu_pop(c)); break;
                    case 4: c->fpu_cw = hm2_r16(c, ea); c->fpu_sw = hm2_r16(c, ea + 4); break; /* FLDENV */
                    case 5: c->fpu_cw = hm2_r16(c, ea); break; /* FLDCW */
                    case 6: hm2_w16(c, ea, c->fpu_cw); hm2_w16(c, ea + 4, c->fpu_sw); break; /* FNSTENV */
                    case 7: hm2_w16(c, ea, c->fpu_cw); break; /* FNSTCW */
                }
            } else {
                uint8_t sub = (uint8_t)(0xC0u | (reg << 3) | rm);
                if (sub >= 0xC0 && sub <= 0xC7)      hm2_fpu_push(c, HM2_ST(c, rm));
                else if (sub >= 0xC8 && sub <= 0xCF) { double t = HM2_ST(c, 0); HM2_ST(c, 0) = HM2_ST(c, rm); HM2_ST(c, rm) = t; }
                else switch (sub) {
                    case 0xD0: break; /* FNOP */
                    case 0xE0: HM2_ST(c, 0) = -HM2_ST(c, 0); break; /* FCHS */
                    case 0xE1: HM2_ST(c, 0) = fabs(HM2_ST(c, 0)); break; /* FABS */
                    case 0xE4: fpu_compare_set_sw(c, HM2_ST(c, 0), 0.0); break; /* FTST */
                    case 0xE5: fpu_compare_set_sw(c, HM2_ST(c, 0), 0.0); break; /* FXAM approx */
                    case 0xE8: hm2_fpu_push(c, 1.0); break;
                    case 0xE9: hm2_fpu_push(c, 3.32192809488736234787); break; /* FLDL2T */
                    case 0xEA: hm2_fpu_push(c, 1.44269504088896340736); break; /* FLDL2E */
                    case 0xEB: hm2_fpu_push(c, 3.14159265358979323846); break; /* FLDPI */
                    case 0xEC: hm2_fpu_push(c, 0.30102999566398119521); break; /* FLDLG2 */
                    case 0xED: hm2_fpu_push(c, 0.69314718055994530942); break; /* FLDLN2 */
                    case 0xEE: hm2_fpu_push(c, 0.0); break;
                    case 0xF0: HM2_ST(c, 0) = exp2(HM2_ST(c, 0)) - 1.0; break; /* F2XM1 */
                    case 0xF1: { double x = hm2_fpu_pop(c); HM2_ST(c, 0) *= log2(x); break; } /* FYL2X */
                    case 0xF2: { HM2_ST(c, 0) = tan(HM2_ST(c, 0)); hm2_fpu_push(c, 1.0); break; } /* FPTAN */
                    case 0xF3: { double x = hm2_fpu_pop(c); HM2_ST(c, 0) = atan2(HM2_ST(c, 0), x); break; } /* FPATAN */
                    case 0xF6: c->fpu_top = (c->fpu_top - 1) & 7; break; /* FDECSTP */
                    case 0xF7: c->fpu_top = (c->fpu_top + 1) & 7; break; /* FINCSTP */
                    case 0xF8: HM2_ST(c, 0) = fmod(HM2_ST(c, 0), HM2_ST(c, 1)); c->fpu_sw &= ~0x0400u; break; /* FPREM */
                    case 0xF5: HM2_ST(c, 0) = remainder(HM2_ST(c, 0), HM2_ST(c, 1)); c->fpu_sw &= ~0x0400u; break; /* FPREM1 */
                    case 0xF9: { double x = hm2_fpu_pop(c); HM2_ST(c, 0) *= log2(x + 1.0); break; }
                    case 0xFA: HM2_ST(c, 0) = sqrt(HM2_ST(c, 0)); break;
                    case 0xFB: { double a = HM2_ST(c, 0); HM2_ST(c, 0) = sin(a); hm2_fpu_push(c, cos(a)); break; }
                    case 0xFC: HM2_ST(c, 0) = fpu_round_cw(c, HM2_ST(c, 0)); break;
                    case 0xFD: HM2_ST(c, 0) = ldexp(HM2_ST(c, 0), (int)trunc(HM2_ST(c, 1))); break; /* FSCALE */
                    case 0xFE: HM2_ST(c, 0) = sin(HM2_ST(c, 0)); break;
                    case 0xFF: HM2_ST(c, 0) = cos(HM2_ST(c, 0)); break;
                }
            }
            break;
        }
        case 0xDA: {
            if (mod != 3) {
                double rhs = (double)(int32_t)hm2_r32(c, ea);
                switch (reg) {
                    case 0: HM2_ST(c, 0) += rhs; break;
                    case 1: HM2_ST(c, 0) *= rhs; break;
                    case 2: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); break;
                    case 3: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); (void)hm2_fpu_pop(c); break;
                    case 4: HM2_ST(c, 0) -= rhs; break;
                    case 5: HM2_ST(c, 0) = rhs - HM2_ST(c, 0); break;
                    case 6: HM2_ST(c, 0) /= rhs; break;
                    case 7: HM2_ST(c, 0) = rhs / HM2_ST(c, 0); break;
                }
            } else if (reg == 5 && rm == 1) { /* FUCOMPP */
                fpu_compare_set_sw(c, HM2_ST(c, 0), HM2_ST(c, 1));
                (void)hm2_fpu_pop(c);
                (void)hm2_fpu_pop(c);
            } else { /* FCMOVB, FCMOVE, FCMOVBE, FCMOVU */
                bool mv = false;
                if (reg == 0) mv = (c->cf != 0);
                else if (reg == 1) mv = (c->zf != 0);
                else if (reg == 2) mv = (c->cf || c->zf);
                else if (reg == 3) mv = (c->pf != 0);
                if (mv) HM2_ST(c, 0) = HM2_ST(c, rm);
            }
            break;
        }
        case 0xDB: {
            if (mod != 3) {
                switch (reg) {
                    case 0: hm2_fpu_push(c, (double)(int32_t)hm2_r32(c, ea)); break;
                    case 1: hm2_w32(c, ea, (uint32_t)(int32_t)trunc(hm2_fpu_pop(c))); break; /* FISTTP */
                    case 2: hm2_w32(c, ea, (uint32_t)(int32_t)fpu_round_cw(c, HM2_ST(c, 0))); break;
                    case 3: hm2_w32(c, ea, (uint32_t)(int32_t)fpu_round_cw(c, hm2_fpu_pop(c))); break;
                    case 5: hm2_fpu_push(c, read_f80(c, ea)); break;
                    case 7: write_f80(c, ea, hm2_fpu_pop(c)); break;
                }
            } else {
                if (reg == 4) {
                    if (rm == 2) c->fpu_sw &= 0x7F00u; /* FNCLEX */
                    else if (rm == 3) { c->fpu_cw = 0x037Fu; c->fpu_sw = 0; c->fpu_top = 0; } /* FNINIT */
                } else if (reg == 5 || reg == 6) { /* FUCOMI / FCOMI */
                    fpu_compare_set_eflags(c, HM2_ST(c, 0), HM2_ST(c, rm));
                } else {
                    bool mv = false;
                    if (reg == 0) mv = (c->cf == 0);
                    else if (reg == 1) mv = (c->zf == 0);
                    else if (reg == 2) mv = (!c->cf && !c->zf);
                    else if (reg == 3) mv = (c->pf == 0);
                    if (mv) HM2_ST(c, 0) = HM2_ST(c, rm);
                }
            }
            break;
        }
        case 0xDC: {
            if (mod != 3) {
                double rhs = hm2_rf64(c, ea);
                switch (reg) {
                    case 0: HM2_ST(c, 0) += rhs; break;
                    case 1: HM2_ST(c, 0) *= rhs; break;
                    case 2: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); break;
                    case 3: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); (void)hm2_fpu_pop(c); break;
                    case 4: HM2_ST(c, 0) -= rhs; break;
                    case 5: HM2_ST(c, 0) = rhs - HM2_ST(c, 0); break;
                    case 6: HM2_ST(c, 0) /= rhs; break;
                    case 7: HM2_ST(c, 0) = rhs / HM2_ST(c, 0); break;
                }
            } else {
                switch (reg) {
                    case 0: HM2_ST(c, rm) += HM2_ST(c, 0); break;
                    case 1: HM2_ST(c, rm) *= HM2_ST(c, 0); break;
                    case 4: HM2_ST(c, rm) = HM2_ST(c, 0) - HM2_ST(c, rm); break; /* FSUBR st(i), st0 */
                    case 5: HM2_ST(c, rm) -= HM2_ST(c, 0); break;                /* FSUB  st(i), st0 */
                    case 6: HM2_ST(c, rm) = HM2_ST(c, 0) / HM2_ST(c, rm); break; /* FDIVR st(i), st0 */
                    case 7: HM2_ST(c, rm) /= HM2_ST(c, 0); break;                /* FDIV  st(i), st0 */
                }
            }
            break;
        }
        case 0xDD: {
            if (mod != 3) {
                switch (reg) {
                    case 0: hm2_fpu_push(c, hm2_rf64(c, ea)); break;
                    case 1: hm2_w64(c, ea, (uint64_t)(int64_t)trunc(hm2_fpu_pop(c))); break;
                    case 2: hm2_wf64(c, ea, HM2_ST(c, 0)); break;
                    case 3: hm2_wf64(c, ea, hm2_fpu_pop(c)); break;
                    case 4: hm2_fpu_frstor(c, ea); break; /* FRSTOR m108 */
                    case 6: hm2_fpu_fnsave(c, ea); break; /* FNSAVE m108 */
                    case 7: hm2_w16(c, ea, c->fpu_sw); break; /* FNSTSW m16 */
                }
            } else {
                switch (reg) {
                    case 0: break; /* FFREE */
                    case 2: HM2_ST(c, rm) = HM2_ST(c, 0); break;
                    case 3: { double v = HM2_ST(c, 0); HM2_ST(c, rm) = v; (void)hm2_fpu_pop(c); break; }
                    case 4: fpu_compare_set_sw(c, HM2_ST(c, 0), HM2_ST(c, rm)); break; /* FUCOM */
                    case 5: fpu_compare_set_sw(c, HM2_ST(c, 0), HM2_ST(c, rm)); (void)hm2_fpu_pop(c); break; /* FUCOMP */
                }
            }
            break;
        }
        case 0xDE: {
            if (mod != 3) {
                double rhs = (double)(int16_t)hm2_r16(c, ea);
                switch (reg) {
                    case 0: HM2_ST(c, 0) += rhs; break;
                    case 1: HM2_ST(c, 0) *= rhs; break;
                    case 2: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); break;
                    case 3: fpu_compare_set_sw(c, HM2_ST(c, 0), rhs); (void)hm2_fpu_pop(c); break;
                    case 4: HM2_ST(c, 0) -= rhs; break;
                    case 5: HM2_ST(c, 0) = rhs - HM2_ST(c, 0); break;
                    case 6: HM2_ST(c, 0) /= rhs; break;
                    case 7: HM2_ST(c, 0) = rhs / HM2_ST(c, 0); break;
                }
            } else {
                switch (reg) {
                    case 0: HM2_ST(c, rm) += HM2_ST(c, 0); (void)hm2_fpu_pop(c); break;
                    case 1: HM2_ST(c, rm) *= HM2_ST(c, 0); (void)hm2_fpu_pop(c); break;
                    case 3: /* FCOMPP */
                        fpu_compare_set_sw(c, HM2_ST(c, 0), HM2_ST(c, 1));
                        (void)hm2_fpu_pop(c);
                        (void)hm2_fpu_pop(c);
                        break;
                    case 4: HM2_ST(c, rm) = HM2_ST(c, 0) - HM2_ST(c, rm); (void)hm2_fpu_pop(c); break; /* FSUBRP */
                    case 5: HM2_ST(c, rm) -= HM2_ST(c, 0); (void)hm2_fpu_pop(c); break;                /* FSUBP */
                    case 6: HM2_ST(c, rm) = HM2_ST(c, 0) / HM2_ST(c, rm); (void)hm2_fpu_pop(c); break; /* FDIVRP */
                    case 7: HM2_ST(c, rm) /= HM2_ST(c, 0); (void)hm2_fpu_pop(c); break;                /* FDIVP */
                }
            }
            break;
        }
        case 0xDF: {
            if (mod != 3) {
                switch (reg) {
                    case 0: hm2_fpu_push(c, (double)(int16_t)hm2_r16(c, ea)); break;
                    case 1: hm2_w16(c, ea, (uint16_t)(int16_t)trunc(hm2_fpu_pop(c))); break;
                    case 2: hm2_w16(c, ea, (uint16_t)(int16_t)fpu_round_cw(c, HM2_ST(c, 0))); break;
                    case 3: hm2_w16(c, ea, (uint16_t)(int16_t)fpu_round_cw(c, hm2_fpu_pop(c))); break;
                    case 5: hm2_fpu_push(c, (double)(int64_t)hm2_r64(c, ea)); break;
                    case 7: hm2_w64(c, ea, (uint64_t)(int64_t)fpu_round_cw(c, hm2_fpu_pop(c))); break;
                }
            } else {
                if (reg == 4 && rm == 0) {
                    c->ax = c->fpu_sw; /* FNSTSW AX */
                } else if (reg == 5 || reg == 6) {
                    fpu_compare_set_eflags(c, HM2_ST(c, 0), HM2_ST(c, rm));
                    (void)hm2_fpu_pop(c);
                }
            }
            break;
        }
    }
}

/* Lightweight sampling profiler (active only when --profile is passed) */
#define PROF_BUCKETS 65536
static uint32_t g_prof_eip_key[PROF_BUCKETS];
static uint32_t g_prof_eip_cnt[PROF_BUCKETS];
static uint32_t g_prof_fn_key[4096];
static uint32_t g_prof_fn_self[4096];
static uint32_t g_prof_fn_incl[4096];
static uint32_t g_prof_cstack[64];
static uint32_t g_prof_cdepth = 0;
static bool     g_prof_enabled = false;
bool            g_hm2_prof_active = false;
static uint64_t g_prof_next_sample = 300000000ULL;

static void prof_record_fn(uint32_t *keys, uint32_t *cnts, uint32_t fn) {
    if (!fn) return;
    uint32_t h = (fn * 2654435761u) >> 20;
    for (uint32_t p = 0; p < 32; ++p) {
        uint32_t idx = (h + p) & 4095u;
        if (keys[idx] == fn || cnts[idx] == 0) {
            keys[idx] = fn;
            cnts[idx]++;
            return;
        }
    }
}

void hm2_prof_tick(uint32_t va, uint64_t retired) {
    if (retired < g_prof_next_sample) return;
    g_prof_next_sample = retired + 4096ULL;
    uint32_t blk = va & ~63u;
    uint32_t h = (blk * 2654435761u) >> 16;
    for (int probe = 0; probe < 16; ++probe) {
        uint32_t idx = (h + (uint32_t)probe) & (PROF_BUCKETS - 1u);
        if (g_prof_eip_key[idx] == blk || g_prof_eip_cnt[idx] == 0) {
            g_prof_eip_key[idx] = blk;
            g_prof_eip_cnt[idx]++;
            break;
        }
    }
    prof_record_fn(g_prof_fn_key, g_prof_fn_self, va);
}

void hm2_prof_enable(bool enable) {
    g_prof_enabled = enable;
    g_hm2_prof_active = enable;
    if (enable) {
        memset(g_prof_eip_key, 0, sizeof(g_prof_eip_key));
        memset(g_prof_eip_cnt, 0, sizeof(g_prof_eip_cnt));
        memset(g_prof_fn_key,  0, sizeof(g_prof_fn_key));
        memset(g_prof_fn_self, 0, sizeof(g_prof_fn_self));
        memset(g_prof_fn_incl, 0, sizeof(g_prof_fn_incl));
        g_prof_cdepth = 0;
        g_prof_next_sample = 300000000ULL;
    }
}

void hm2_prof_dump(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    /* Collect top 25 hot 64-byte code blocks */
    typedef struct { uint32_t blk; uint32_t cnt; } HotBlk;
    HotBlk top[25];
    memset(top, 0, sizeof(top));
    uint64_t total = 0;
    for (int i = 0; i < PROF_BUCKETS; ++i) {
        if (!g_prof_eip_cnt[i]) continue;
        total += g_prof_eip_cnt[i];
        if (g_prof_eip_cnt[i] > top[24].cnt) {
            top[24].blk = g_prof_eip_key[i];
            top[24].cnt = g_prof_eip_cnt[i];
            for (int j = 24; j > 0 && top[j].cnt > top[j - 1].cnt; --j) {
                HotBlk t = top[j]; top[j] = top[j - 1]; top[j - 1] = t;
            }
        }
    }
    fprintf(fp, "=== HM2 x64 PROFILER (64-byte EIP buckets, total samples=%llu) ===\n", (unsigned long long)total);
    for (int i = 0; i < 25 && top[i].cnt > 0; ++i) {
        double pct = total ? (100.0 * (double)top[i].cnt / (double)total) : 0.0;
        fprintf(fp, "  #%02d  0x%08X..0x%08X : %8u samples (%5.2f%%)\n",
                i + 1, top[i].blk, top[i].blk + 63u, top[i].cnt, pct);
    }
    HotBlk top_self[20], top_incl[20];
    memset(top_self, 0, sizeof(top_self));
    memset(top_incl, 0, sizeof(top_incl));
    uint64_t tot_fn = 0;
    for (int i = 0; i < 4096; ++i) {
        if (g_prof_fn_self[i]) {
            tot_fn += g_prof_fn_self[i];
            if (g_prof_fn_self[i] > top_self[19].cnt) {
                top_self[19] = (HotBlk){ g_prof_fn_key[i], g_prof_fn_self[i] };
                for (int j = 19; j > 0 && top_self[j].cnt > top_self[j-1].cnt; --j) { HotBlk t = top_self[j]; top_self[j] = top_self[j-1]; top_self[j-1] = t; }
            }
        }
        if (g_prof_fn_incl[i] > top_incl[19].cnt) {
            top_incl[19] = (HotBlk){ g_prof_fn_key[i], g_prof_fn_incl[i] };
            for (int j = 19; j > 0 && top_incl[j].cnt > top_incl[j-1].cnt; --j) { HotBlk t = top_incl[j]; top_incl[j] = top_incl[j-1]; top_incl[j-1] = t; }
        }
    }
    fprintf(fp, "=== POST-LOAD GAMEPLAY FUNCTIONS (SELF, samples=%llu) ===\n", (unsigned long long)tot_fn);
    for (int i = 0; i < 20 && top_self[i].cnt > 0; ++i) {
        fprintf(fp, "  SELF #%02d  0x%08X : %6u (%5.2f%%)\n", i + 1, top_self[i].blk, top_self[i].cnt, tot_fn ? 100.0 * top_self[i].cnt / tot_fn : 0.0);
    }
    fprintf(fp, "=== POST-LOAD GAMEPLAY FUNCTIONS (INCLUSIVE) ===\n");
    for (int i = 0; i < 20 && top_incl[i].cnt > 0; ++i) {
        fprintf(fp, "  INCL #%02d  0x%08X : %6u (%5.2f%%)\n", i + 1, top_incl[i].blk, top_incl[i].cnt, tot_fn ? 100.0 * top_incl[i].cnt / tot_fn : 0.0);
    }
    fclose(fp);
}

void hm2_fast_point_l2w(Hm2CpuState * __restrict cpu) {
    uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t node = cpu->ecx;
    uint32_t v_va = hm2_r32(cpu, cpu->esp);
    if (__builtin_expect(v_va >= (uint32_t)(HM2_ARENA_SIZE - 16u), 0)) { cpu->eax = 0u; cpu->esp += 4u; return; }
    float *v = (float *)(mem + v_va);
    float vx = v[0], vy = v[1], vz = v[2];
    int guard = 0;
    while (node != 0u && node < (uint32_t)(HM2_ARENA_SIZE - 0x60u) && ++guard < 256) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0] + m[9];
        float ny = vx * m[7] + vy * m[4] + vz * m[1] + m[10];
        float nz = vx * m[8] + vy * m[5] + vz * m[2] + m[11];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    v[0] = vx; v[1] = vy; v[2] = vz;
    cpu->eax = 0u;
    cpu->esp += 4u;
}

void hm2_fast_dir_l2w(Hm2CpuState * __restrict cpu) {
    uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t node = cpu->ecx;
    uint32_t v_va = hm2_r32(cpu, cpu->esp);
    if (__builtin_expect(v_va >= (uint32_t)(HM2_ARENA_SIZE - 16u), 0)) { cpu->eax = 0u; cpu->esp += 4u; return; }
    float *v = (float *)(mem + v_va);
    float vx = v[0], vy = v[1], vz = v[2];
    int guard = 0;
    while (node != 0u && node < (uint32_t)(HM2_ARENA_SIZE - 0x60u) && ++guard < 256) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0];
        float ny = vx * m[7] + vy * m[4] + vz * m[1];
        float nz = vx * m[8] + vy * m[5] + vz * m[2];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    v[0] = vx; v[1] = vy; v[2] = vz;
    cpu->eax = 0u;
    cpu->esp += 4u;
}

void hm2_fast_dir_w2l(Hm2CpuState * __restrict cpu) {
    uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t chain[64];
    int depth = 0;
    if (cpu->ecx < (uint32_t)(HM2_ARENA_SIZE - 0x60u)) {
        uint32_t cur = *(const uint32_t *)(mem + cpu->ecx + 0x50u);
        if (cur != 0u) {
            uint32_t n = cpu->ecx;
            while (n != 0u && n < (uint32_t)(HM2_ARENA_SIZE - 0x60u) &&
                   *(const uint32_t *)(mem + n + 0x50u) != 0u && depth < 64) {
                chain[depth++] = n;
                n = *(const uint32_t *)(mem + n + 0x50u);
            }
            uint32_t v_va = hm2_r32(cpu, cpu->esp);
            if (v_va < (uint32_t)(HM2_ARENA_SIZE - 16u)) {
                float *v = (float *)(mem + v_va);
                float vx = v[0], vy = v[1], vz = v[2];
                for (int i = depth - 1; i >= 0; --i) {
                    const float *m = (const float *)(mem + chain[i]);
                    float nx = vx * m[6] + vy * m[7] + vz * m[8];
                    float ny = vx * m[3] + vy * m[4] + vz * m[5];
                    float nz = vx * m[0] + vy * m[1] + vz * m[2];
                    vx = nx; vy = ny; vz = nz;
                }
                v[0] = vx; v[1] = vy; v[2] = vz;
            }
        }
    }
    cpu->esp += 4u;
}

void hm2_fast_pixconv(Hm2CpuState * __restrict cpu) {
    const uint8_t * __restrict const mem = cpu->mem_base;
    if (__builtin_expect(cpu->ecx >= (uint32_t)(HM2_ARENA_SIZE - 0x60u) || cpu->esp >= (uint32_t)(HM2_ARENA_SIZE - 16u), 0)) {
        cpu->eax = 0u; cpu->esp += 8u; return;
    }
    const uint32_t *cv = (const uint32_t *)(mem + cpu->ecx);
    uint32_t p     = *(const uint32_t *)(mem + cpu->esp);
    uint8_t  inv_a = mem[cpu->esp + 4];
    uint32_t r = ((((p & cv[0]) >> (cv[4]  & 31u)) << (cv[8]  & 31u)) >> (cv[20] & 31u)) << (cv[16] & 31u);
    uint32_t g = ((((p & cv[1]) >> (cv[5]  & 31u)) << (cv[9]  & 31u)) >> (cv[21] & 31u)) << (cv[17] & 31u);
    uint32_t b = ((((p & cv[2]) >> (cv[6]  & 31u)) << (cv[10] & 31u)) >> (cv[22] & 31u)) << (cv[18] & 31u);
    uint32_t a =   ((p & cv[3]) >> (cv[7]  & 31u)) << (cv[11] & 31u);
    if (inv_a) a = 0xFFu - a;
    a = (a >> (cv[23] & 31u)) << (cv[19] & 31u);
    cpu->eax  = r + g + b + a;
    cpu->esp += 8u;
}

void hm2_fast_inflate_fast(Hm2CpuState * __restrict cpu, uint32_t err1_ptr_va, uint32_t err2_ptr_va) {
    uint8_t * __restrict const mem = cpu->mem_base;
    uint32_t bl    = cpu->ecx;
    uint32_t bd    = cpu->edx;
    uint32_t tl_va = *(const uint32_t *)(mem + cpu->esp + 0);
    uint32_t td_va = *(const uint32_t *)(mem + cpu->esp + 4);
    uint32_t s_va  = *(const uint32_t *)(mem + cpu->esp + 8);
    uint32_t z_va  = *(const uint32_t *)(mem + cpu->esp + 12);

    uint32_t p_orig = *(const uint32_t *)(mem + z_va + 0x00);
    uint32_t n_orig = *(const uint32_t *)(mem + z_va + 0x04);
    uint32_t p      = p_orig;
    uint32_t n      = n_orig;
    uint32_t k      = *(const uint32_t *)(mem + s_va + 0x1C);
    uint32_t b      = *(const uint32_t *)(mem + s_va + 0x20);
    uint32_t win    = *(const uint32_t *)(mem + s_va + 0x28);
    uint32_t end    = *(const uint32_t *)(mem + s_va + 0x2C);
    uint32_t rd     = *(const uint32_t *)(mem + s_va + 0x30);
    uint32_t q      = *(const uint32_t *)(mem + s_va + 0x34);
    uint32_t m      = (q < rd) ? (rd - q - 1u) : (end - q);
    uint32_t ml     = (bl < 32u) ? ((1u << bl) - 1u) : 0xFFFFFFFFu;
    uint32_t md     = (bd < 32u) ? ((1u << bd) - 1u) : 0xFFFFFFFFu;
    uint32_t ret_v  = 0u;

    do {
        while (k < 20u) {
            n--;
            b |= (uint32_t)mem[p++] << k;
            k += 8u;
        }
        uint32_t t_va = tl_va + ((b & ml) << 3);
        uint32_t e    = mem[t_va + 0];
        uint32_t bits = mem[t_va + 1];
        uint32_t base = *(const uint32_t *)(mem + t_va + 4);
        if (e == 0u) {
            b >>= bits; k -= bits;
            mem[q++] = (uint8_t)base;
            m--;
            continue;
        }
        for (;;) {
            b >>= bits; k -= bits;
            if (e & 16u) {
                e &= 15u;
                uint32_t c_len = base + (b & ((1u << e) - 1u));
                b >>= e; k -= e;
                while (k < 15u) {
                    n--;
                    b |= (uint32_t)mem[p++] << k;
                    k += 8u;
                }
                uint32_t td_cur = td_va + ((b & md) << 3);
                for (;;) {
                    uint32_t de    = mem[td_cur + 0];
                    uint32_t dbits = mem[td_cur + 1];
                    uint32_t dbase = *(const uint32_t *)(mem + td_cur + 4);
                    b >>= dbits; k -= dbits;
                    if (de & 16u) {
                        de &= 15u;
                        while (k < de) {
                            n--;
                            b |= (uint32_t)mem[p++] << k;
                            k += 8u;
                        }
                        uint32_t d = dbase + (b & ((1u << de) - 1u));
                        b >>= de; k -= de;
                        m -= c_len;
                        if ((q - win) >= d) {
                            uint32_t r = q - d;
                            do { mem[q++] = mem[r++]; } while (--c_len);
                        } else {
                            uint32_t e_wrap = d - (q - win);
                            uint32_t r = end - e_wrap;
                            if (c_len > e_wrap) {
                                c_len -= e_wrap;
                                do { mem[q++] = mem[r++]; } while (--e_wrap);
                                r = win;
                            }
                            do { mem[q++] = mem[r++]; } while (--c_len);
                        }
                        break;
                    } else if ((de & 64u) == 0u) {
                        td_cur += (dbase + (b & ((1u << de) - 1u))) << 3;
                    } else {
                        *(uint32_t *)(mem + z_va + 0x18) = err1_ptr_va;
                        ret_v = 0xFFFFFFFDu;
                        goto inflate_ungrab;
                    }
                }
                break;
            } else if ((e & 64u) == 0u) {
                t_va += (base + (b & ((1u << e) - 1u))) << 3;
                e    = mem[t_va + 0];
                bits = mem[t_va + 1];
                base = *(const uint32_t *)(mem + t_va + 4);
                if (e == 0u) {
                    b >>= bits; k -= bits;
                    mem[q++] = (uint8_t)base;
                    m--;
                    break;
                }
            } else if (e & 32u) {
                ret_v = 1u;
                goto inflate_ungrab;
            } else {
                *(uint32_t *)(mem + z_va + 0x18) = err2_ptr_va;
                ret_v = 0xFFFFFFFDu;
                goto inflate_ungrab;
            }
        }
    } while (m >= 258u && n >= 10u);

inflate_ungrab:;
    uint32_t c_ungrab = n_orig - n;
    if ((k >> 3) < c_ungrab) c_ungrab = (k >> 3);
    n += c_ungrab;
    p -= c_ungrab;
    k -= (c_ungrab << 3);
    *(uint32_t *)(mem + s_va + 0x20) = b;
    *(uint32_t *)(mem + s_va + 0x1C) = k;
    *(uint32_t *)(mem + z_va + 0x04) = n;
    *(uint32_t *)(mem + z_va + 0x08) += (p - p_orig);
    *(uint32_t *)(mem + z_va + 0x00) = p;
    *(uint32_t *)(mem + s_va + 0x34) = q;
    cpu->eax  = ret_v;
    cpu->esp += 16u;
}

/* Fast-call O(1) hash table populated once per PE module (eliminates per-CALL pattern scan & noinline overhead) */
#define HM2_FASTCALL_TABLE_SIZE 2048u
#define HM2_FASTCALL_HASH(ip)   ((uint32_t)((ip) * 0x9E3779B1u) >> 21)

enum {
    FC_NONE = 0,
    FC_FTOL,
    FC_STRICMP,
    FC_MEMICMP,
    FC_STRNICMP,
    FC_STRCHR,
    FC_VEC3_SCALE_OUT,
    FC_VEC3_SCALE_INPLACE,
    FC_FSQRT,
    FC_VEC3_NEGATE,
    FC_VEC3_MUL_INPLACE,
    FC_VEC3_DISTANCE,
    FC_POINT_L2W,
    FC_DIR_L2W,
    FC_DIR_W2L,
    FC_PIXCONV,
    FC_INFLATE_FAST
};

static uint32_t g_fastcall_va[HM2_FASTCALL_TABLE_SIZE];
static uint8_t  g_fastcall_kind[HM2_FASTCALL_TABLE_SIZE];
static uint32_t g_fastcall_arg1[HM2_FASTCALL_TABLE_SIZE];
static uint32_t g_fastcall_arg2[HM2_FASTCALL_TABLE_SIZE];

static void register_fastcall_va(uint32_t va, uint8_t kind, uint32_t arg1, uint32_t arg2) {
    if (va == 0u || kind == FC_NONE) return;
    uint32_t slot = HM2_FASTCALL_HASH(va);
    for (uint32_t p = 0; p < 8u; ++p) {
        uint32_t idx = (slot + p) & (HM2_FASTCALL_TABLE_SIZE - 1u);
        if (g_fastcall_va[idx] == 0u || g_fastcall_va[idx] == va) {
            g_fastcall_va[idx]   = va;
            g_fastcall_kind[idx] = kind;
            g_fastcall_arg1[idx] = arg1;
            g_fastcall_arg2[idx] = arg2;
            return;
        }
    }
}

static void scan_module_fastcalls(const uint8_t *mem, uint32_t text_va, uint32_t text_size) {
    if (!mem || text_va < 0x00401000u || text_size < 0x40u) return;
    const uint32_t text_end = text_va + text_size;
    for (uint32_t target = text_va; target + 0x10u < text_end; ++target) {
        const uint8_t b0 = mem[target];
        if (b0 == 0x55) {
            if (mem[target + 1] == 0x8B && mem[target + 2] == 0xEC &&
                mem[target + 3] == 0x83 && mem[target + 4] == 0xC4 && mem[target + 5] == 0xF4 &&
                mem[target + 6] == 0x9B && mem[target + 7] == 0xD9 && mem[target + 8] == 0x7D) {
                register_fastcall_va(target, FC_FTOL, 0u, 0u);
            } else if (target + 0x30u < text_end &&
                       mem[target + 1] == 0x8B && mem[target + 6] == 0x8B &&
                       mem[target + 7] == 0x75 && mem[target + 8] == 0x0C &&
                       mem[target + 0x2A] == 0x2C && mem[target + 0x2B] == 0x41) {
                uint32_t loc_va = 0u;
                memcpy(&loc_va, mem + target + 0x0E, 4);
                register_fastcall_va(target, FC_STRICMP, loc_va, 0u);
            } else if (target + 0x30u < text_end &&
                       mem[target + 1] == 0x8B && mem[target + 6] == 0x8B &&
                       mem[target + 7] == 0x4D && mem[target + 8] == 0x10 &&
                       mem[target + 0x23] == 0xB7 && mem[target + 0x24] == 0x41) {
                uint32_t loc_va = 0u;
                memcpy(&loc_va, mem + target + 0x19, 4);
                if (mem[target + 0x2E] == 0x46) register_fastcall_va(target, FC_MEMICMP, loc_va, 0u);
                else if (mem[target + 0x2E] == 0x0A) register_fastcall_va(target, FC_STRNICMP, loc_va, 0u);
            }
        } else if (b0 == 0x33) {
            if (target + 0x3Cu < text_end &&
                mem[target + 1] == 0xC0 && mem[target + 2] == 0x8A &&
                mem[target + 3] == 0x44 && mem[target + 4] == 0x24 && mem[target + 5] == 0x08 &&
                mem[target + 0x38] == 0xBF && mem[target + 0x39] == 0xFF && mem[target + 0x3A] == 0xFE) {
                register_fastcall_va(target, FC_STRCHR, 0u, 0u);
            }
        } else if (b0 == 0xD9) {
            if (mem[target + 1] == 0x44 && mem[target + 2] == 0x24 && mem[target + 3] == 0x04) {
                if (target + 0x20u < text_end &&
                    mem[target + 4] == 0xD8 && mem[target + 5] == 0x0A && mem[target + 6] == 0xD9 &&
                    mem[target + 0x1C] == 0xC2 && mem[target + 0x1D] == 0x04) {
                    register_fastcall_va(target, FC_VEC3_SCALE_OUT, 0u, 0u);
                } else if (target + 0x20u < text_end &&
                           mem[target + 4] == 0xD8 && mem[target + 5] == 0x09 && mem[target + 6] == 0xD9 &&
                           mem[target + 0x1C] == 0xC2 && mem[target + 0x1D] == 0x04) {
                    register_fastcall_va(target, FC_VEC3_SCALE_INPLACE, 0u, 0u);
                } else if (mem[target + 4] == 0xD9 && mem[target + 5] == 0xFA &&
                           mem[target + 6] == 0xC2 && mem[target + 7] == 0x04) {
                    register_fastcall_va(target, FC_FSQRT, 0u, 0u);
                }
            } else if (target + 0x18u < text_end &&
                       mem[target + 1] == 0x02 && mem[target + 2] == 0xD9 && mem[target + 3] == 0xE0 &&
                       mem[target + 0x16] == 0xC3) {
                register_fastcall_va(target, FC_VEC3_NEGATE, 0u, 0u);
            } else if (target + 0x1Au < text_end &&
                       mem[target + 1] == 0x01 && mem[target + 2] == 0xD8 && mem[target + 3] == 0x0A &&
                       mem[target + 0x18] == 0xC3) {
                register_fastcall_va(target, FC_VEC3_MUL_INPLACE, 0u, 0u);
            }
        } else if (b0 == 0x83) {
            if (target + 0x66u < text_end &&
                mem[target + 1] == 0xEC && mem[target + 2] == 0x18 &&
                mem[target + 3] == 0x8D && mem[target + 7] == 0x53 &&
                mem[target + 0x5A] == 0xE8 && mem[target + 0x63] == 0xC3) {
                register_fastcall_va(target, FC_VEC3_DISTANCE, 0u, 0u);
            } else if (target + 0x318u < text_end &&
                       mem[target + 1] == 0xEC && mem[target + 2] == 0x1C &&
                       mem[target + 3] == 0x8B && mem[target + 7] == 0x53 &&
                       mem[target + 13] == 0x8B && mem[target + 14] == 0x6B && mem[target + 15] == 0x34) {
                uint32_t e1 = 0u, e2 = 0u;
                memcpy(&e1, mem + target + 0x24Fu, 4);
                memcpy(&e2, mem + target + 0x311u, 4);
                register_fastcall_va(target, FC_INFLATE_FAST, e1, e2);
            }
        } else if (b0 == 0x51) {
            if (target + 0x9Cu < text_end &&
                mem[target + 1] == 0x8B && mem[target + 2] == 0xC1 &&
                mem[target + 3] == 0x89 && mem[target + 7] == 0x8B && mem[target + 10] == 0x08) {
                if (mem[target + 0x63] == 0x8D && mem[target + 0x65] == 0x24 &&
                    mem[target + 0x98] == 0xC2 && mem[target + 0x99] == 0x04) {
                    register_fastcall_va(target, FC_POINT_L2W, 0u, 0u);
                } else if (mem[target + 0x63] == 0x8B && mem[target + 0x65] == 0x50 &&
                           mem[target + 0x6B] == 0xC2 && mem[target + 0x6C] == 0x04) {
                    register_fastcall_va(target, FC_DIR_L2W, 0u, 0u);
                }
            } else if (target + 0x76u < text_end &&
                       mem[target + 1] == 0x89 && mem[target + 2] == 0x4C &&
                       mem[target + 5] == 0x8B && mem[target + 7] == 0x50 &&
                       mem[target + 0x73] == 0xC2 && mem[target + 0x74] == 0x04) {
                register_fastcall_va(target, FC_DIR_W2L, 0u, 0u);
            }
        } else if (b0 == 0x8B) {
            if (target + 0xA0u < text_end &&
                mem[target + 1] == 0xC1 && mem[target + 2] == 0x8B &&
                mem[target + 3] == 0x48 && mem[target + 4] == 0x10 && mem[target + 5] == 0x53 &&
                mem[target + 6] == 0x55 && mem[target + 0x9C] == 0xC2 && mem[target + 0x9D] == 0x08) {
                register_fastcall_va(target, FC_PIXCONV, 0u, 0u);
            }
        }
    }
}

static __attribute__((noinline)) bool exec_fast_call_slot(Hm2CpuState * __restrict cpu, uint32_t idx) {
    switch (g_fastcall_kind[idx]) {
        case FC_FTOL:               hm2_fast_ftol(cpu); return true;
        case FC_STRICMP:            return hm2_fast_stricmp(cpu, g_fastcall_arg1[idx]);
        case FC_MEMICMP:            return hm2_fast_memicmp(cpu, g_fastcall_arg1[idx]);
        case FC_STRNICMP:           return hm2_fast_strnicmp(cpu, g_fastcall_arg1[idx]);
        case FC_STRCHR:             hm2_fast_strchr(cpu); return true;
        case FC_VEC3_SCALE_OUT:     hm2_fast_vec3_scale_out(cpu); return true;
        case FC_VEC3_SCALE_INPLACE: hm2_fast_vec3_scale_inplace(cpu); return true;
        case FC_FSQRT:              hm2_fast_fsqrt(cpu); return true;
        case FC_VEC3_NEGATE:        hm2_fast_vec3_negate(cpu); return true;
        case FC_VEC3_MUL_INPLACE:   hm2_fast_vec3_mul_inplace(cpu); return true;
        case FC_VEC3_DISTANCE:      hm2_fast_vec3_distance(cpu); return true;
        case FC_POINT_L2W:          hm2_fast_point_l2w(cpu); return true;
        case FC_DIR_L2W:            hm2_fast_dir_l2w(cpu); return true;
        case FC_DIR_W2L:            hm2_fast_dir_w2l(cpu); return true;
        case FC_PIXCONV:            hm2_fast_pixconv(cpu); return true;
        case FC_INFLATE_FAST:       hm2_fast_inflate_fast(cpu, g_fastcall_arg1[idx], g_fastcall_arg2[idx]); return true;
        default:                    return false;
    }
}

static inline bool native_fast_call(Hm2CpuState * __restrict cpu, uint8_t * __restrict const mem, uint32_t target) {
    (void)mem;
    uint32_t slot = HM2_FASTCALL_HASH(target);
    uint32_t va0 = g_fastcall_va[slot];
    if (__builtin_expect(va0 == target && target != 0u, 0)) {
        return exec_fast_call_slot(cpu, slot);
    }
    if (__builtin_expect(va0 != 0u, 0)) {
        for (uint32_t p = 1; p < 8u; ++p) {
            uint32_t idx = (slot + p) & (HM2_FASTCALL_TABLE_SIZE - 1u);
            uint32_t vai = g_fastcall_va[idx];
            if (vai == 0u) return false;
            if (vai == target) return exec_fast_call_slot(cpu, idx);
        }
    }
    return false;
}

/* Dynamic 10-bit hash table (M = 0x9E3779B1u) populated by PE byte-signature scanning (Fase 7) */
#define HM2_HOTSPOT_TABLE_SIZE 1024u
#define HM2_HOTSPOT_HASH(ip)   ((uint32_t)((ip) * 0x9E3779B1u) >> 22)

static uint32_t g_hotspot_va[HM2_HOTSPOT_TABLE_SIZE];

typedef struct Hm2HotspotVAs {
    uint32_t zplayer_epilogue;
    uint32_t ai_los_loop;
    uint32_t sphere_frustum_a;
    uint32_t sphere_frustum_b;
    uint32_t str_table_find;
    uint32_t stricmp_locale_flag;
    uint32_t gl_pal_unpack;
    uint32_t gl_billboard_quad;
    uint32_t gl_bucket_skip;
    uint32_t gl_idx_bias;
    uint32_t gl_skin_vtx;
    uint32_t gl_particle_cull;
} Hm2HotspotVAs;

static Hm2HotspotVAs g_hs;

static void register_hotspot_va(uint32_t va) {
    if (va == 0u) return;
    g_hotspot_va[HM2_HOTSPOT_HASH(va)] = va;
}

void hm2_x86_reset_hotspots(void) {
    memset(g_hotspot_va, 0, sizeof(g_hotspot_va));
    memset(g_fastcall_va, 0, sizeof(g_fastcall_va));
    memset(g_fastcall_kind, 0, sizeof(g_fastcall_kind));
    memset(&g_hs, 0, sizeof(g_hs));
}

void hm2_x86_scan_module_hotspots(const uint8_t *mem, const char *mod_name,
                                  uint32_t text_va, uint32_t text_size) {
    if (!mem || !mod_name || text_va == 0u || text_size == 0u) return;
    scan_module_fastcalls(mem, text_va, text_size);

    if (hm2_stricmp(mod_name, "hitman2.exe") == 0) {
        static const uint8_t pat_los[] = {
            0x8B, 0x9E, 0x3E, 0x58, 0x01, 0x00, 0x33, 0xC0,
            0x66, 0x8B, 0x44, 0x5D, 0x20, 0x8D, 0x7C, 0x5D, 0x20
        };
        static const uint8_t pat_frust_a[] = {
            0xD9, 0x44, 0x24, 0x20, 0xD8, 0x4A, 0x04, 0xD9,
            0x44, 0x24, 0x18, 0xD8, 0x4A, 0xFC, 0xDE, 0xC1,
            0xD9, 0x44, 0x24, 0x1C, 0xD8, 0x0A, 0xDE, 0xC1,
            0xD8, 0x42, 0x08, 0xD8, 0x9C, 0x24, 0xA8, 0x00, 0x00, 0x00
        };
        static const uint8_t pat_frust_b[] = {
            0xD9, 0x44, 0x24, 0x24, 0xD8, 0x4E, 0x04, 0xD9,
            0x44, 0x24, 0x1C, 0xD8, 0x4E, 0xFC, 0xDE, 0xC1,
            0xD9, 0x44, 0x24, 0x20, 0xD8, 0x0E, 0xDE, 0xC1
        };
        static const uint8_t pat_strfind[] = {
            0x8B, 0x4C, 0x24, 0x18, 0x8B, 0x07, 0x8B, 0x71,
            0x0C, 0x8D, 0x54, 0x24, 0x1C, 0x03, 0xF0, 0x52,
            0x56, 0x83, 0xC7, 0x04, 0xE8, 0x00, 0x00, 0x00, 0x00,
            0x83, 0xC4, 0x08, 0x85, 0xC0, 0x74
        };
        static const uint8_t msk_strfind[] = {
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1
        };
        static const uint8_t pat_zplayer[] = {
            0x5F, 0x5B, 0x5E, 0x83, 0xC4, 0x70, 0xC3, 0x8B,
            0x16, 0x8B, 0xCE, 0xFF, 0x92, 0xB4, 0x05, 0x00,
            0x00, 0x5E, 0x83, 0xC4, 0x70, 0xC3
        };

        g_hs.ai_los_loop      = hm2_rt_scan_bytes(mem, text_va, text_size, pat_los, NULL, sizeof(pat_los));
        g_hs.sphere_frustum_a = hm2_rt_scan_bytes(mem, text_va, text_size, pat_frust_a, NULL, sizeof(pat_frust_a));
        g_hs.sphere_frustum_b = hm2_rt_scan_bytes(mem, text_va, text_size, pat_frust_b, NULL, sizeof(pat_frust_b));
        g_hs.str_table_find   = hm2_rt_scan_bytes(mem, text_va, text_size, pat_strfind, msk_strfind, sizeof(pat_strfind));
        g_hs.zplayer_epilogue = hm2_rt_scan_bytes(mem, text_va, text_size, pat_zplayer, NULL, sizeof(pat_zplayer));

        if (g_hs.str_table_find != 0u) {
            int32_t rel = 0;
            memcpy(&rel, mem + g_hs.str_table_find + 21u, 4);
            uint32_t callee = (uint32_t)((int32_t)(g_hs.str_table_find + 25u) + rel);
            if (callee >= text_va && callee + 24u < text_va + text_size &&
                mem[callee + 12u] == 0x8Du && mem[callee + 13u] == 0x05u &&
                mem[callee + 18u] == 0x83u && mem[callee + 19u] == 0x78u) {
                uint32_t base_loc = 0u;
                memcpy(&base_loc, mem + callee + 14u, 4);
                g_hs.stricmp_locale_flag = base_loc + (uint32_t)mem[callee + 20u];
            }
        }

        register_hotspot_va(g_hs.ai_los_loop);
        register_hotspot_va(g_hs.sphere_frustum_a);
        register_hotspot_va(g_hs.sphere_frustum_b);
        if (g_hs.stricmp_locale_flag != 0u) register_hotspot_va(g_hs.str_table_find);
        /* Register ZPlayer::Update epilogue last so mod hook always has highest slot priority */
        register_hotspot_va(g_hs.zplayer_epilogue);
    } else if (hm2_stricmp(mod_name, "RenderOpenGL.dll") == 0) {
        static const uint8_t pat_pal[] = {
            0x0F, 0xB6, 0x1C, 0x02, 0x8B, 0x6C, 0x24, 0x10,
            0x8B, 0x6D, 0x2D, 0x8B, 0x5C, 0x9D, 0x00, 0x89,
            0x1C, 0x86, 0x40, 0x3B, 0xC7, 0x7C, 0xE9
        };
        static const uint8_t pat_quad[] = {
            0x8B, 0x51, 0x10, 0x8B, 0x74, 0x24, 0x1C, 0x89,
            0x54, 0x24, 0x28, 0x89, 0x54, 0x24, 0x40, 0x8B,
            0x51, 0x14, 0x89, 0x54, 0x24, 0x30
        };
        static const uint8_t pat_bkt[] = {
            0x8B, 0x41, 0x08, 0x8B, 0x34, 0xA8, 0x85, 0xF6,
            0x8D, 0x04, 0xA8, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,
            0xC7, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        static const uint8_t msk_bkt[] = {
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1
        };
        static const uint8_t pat_idx[] = {
            0x66, 0x8B, 0x0E, 0x66, 0x03, 0x4C, 0x24, 0x48,
            0x83, 0xC6, 0x02, 0x66, 0x89, 0x0C, 0x47, 0x8B,
            0x4C, 0x24, 0x44, 0x40, 0x3B, 0xC1, 0x72, 0xE8
        };
        static const uint8_t pat_skin[] = {
            0xD9, 0x05, 0x00, 0x00, 0x00, 0x00,
            0xC7, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xD9, 0x05, 0x00, 0x00, 0x00, 0x00,
            0xC7, 0x44, 0x24, 0x34, 0x00, 0x00, 0x00, 0x00,
            0xC7, 0x44, 0x24, 0x38
        };
        static const uint8_t msk_skin[] = {
            1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1
        };
        static const uint8_t pat_part[] = {
            0x8B, 0x45, 0x18, 0x8B, 0x9C, 0x24, 0x10, 0x01,
            0x00, 0x00, 0x8B, 0xC8, 0x23, 0xCB, 0x3B, 0xC8,
            0x0F, 0x85, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x55
        };
        static const uint8_t msk_part[] = {
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 0, 0, 0, 0, 1, 1
        };

        g_hs.gl_pal_unpack     = hm2_rt_scan_bytes(mem, text_va, text_size, pat_pal, NULL, sizeof(pat_pal));
        g_hs.gl_billboard_quad = hm2_rt_scan_bytes(mem, text_va, text_size, pat_quad, NULL, sizeof(pat_quad));
        g_hs.gl_bucket_skip    = hm2_rt_scan_bytes(mem, text_va, text_size, pat_bkt, msk_bkt, sizeof(pat_bkt));
        g_hs.gl_idx_bias       = hm2_rt_scan_bytes(mem, text_va, text_size, pat_idx, NULL, sizeof(pat_idx));
        g_hs.gl_skin_vtx       = hm2_rt_scan_bytes(mem, text_va, text_size, pat_skin, msk_skin, sizeof(pat_skin));
        g_hs.gl_particle_cull  = hm2_rt_scan_bytes(mem, text_va, text_size, pat_part, msk_part, sizeof(pat_part));

        register_hotspot_va(g_hs.gl_pal_unpack);
        register_hotspot_va(g_hs.gl_billboard_quad);
        register_hotspot_va(g_hs.gl_bucket_skip);
        register_hotspot_va(g_hs.gl_idx_bias);
        register_hotspot_va(g_hs.gl_skin_vtx);
        register_hotspot_va(g_hs.gl_particle_cull);
        /* Keep ZPlayer::Update epilogue slot intact if ever collided */
        register_hotspot_va(g_hs.zplayer_epilogue);
    }
}

static __attribute__((noinline)) bool exec_hotspot_loop(Hm2CpuState * __restrict cpu, uint8_t * __restrict const mem, uint32_t ip) {
    if (ip == g_hs.zplayer_epilogue && g_hs.zplayer_epilogue != 0u &&
        mem[ip] == 0x5F && mem[ip + 1] == 0x5B && mem[ip + 2] == 0x5E) {
        /* Generic Mod Plugin Hook: ZPlayer::Update epilogue */
        hm2_mods_on_player_update(cpu);
        return false;
    }
    if (ip == g_hs.ai_los_loop && g_hs.ai_los_loop != 0u && mem[ip] == 0x8B && mem[ip + 1] == 0x9E &&
        mem[ip + 6] == 0x33 && mem[ip + 0x19] == 0x0F && mem[ip + 0x1A] == 0x84) {
        /* Glacier 200x200 AI Line-of-Sight / Visibility Matrix inactive & unexpired slot fast-skip */
        uint32_t esi_va = cpu->esi;
        uint32_t ebp_va = cpu->ebp;
        uint32_t ebx    = *(const uint32_t *)(mem + esi_va + 0x1583Eu);
        uint32_t cur_t  = *(const uint16_t *)(mem + cpu->esp + 0x30u);
        while (ebx < 0xC8u) {
            uint32_t edi_va = ebp_va + 0x20u + ebx * 2u;
            uint16_t sv     = *(const uint16_t *)(mem + edi_va);
            if ((sv & 0x8000u) != 0u) {
                uint32_t st = sv & 0x3FFFu;
                bool skip = (st > cur_t) ? ((st - cur_t) < 0x1FFFu) : ((cur_t - st) > 0x1FFFu);
                if (!skip) {
                    cpu->ebx = ebx;
                    cpu->edi = edi_va;
                    cpu->cl  = mem[cpu->esp + 0x1Fu];
                    cpu->eip = ip + 0x50u;
                    return true;
                }
            }
            ebx++;
            *(uint32_t *)(mem + esi_va + 0x1583Eu) = ebx;
        }
        cpu->ecx = ebx;
        cpu->eax = ebx;
        cpu->zf  = 1;
        cpu->eip = ip + 0x79Bu;
        return true;
    }
    if (ip == g_hs.gl_pal_unpack && g_hs.gl_pal_unpack != 0u && mem[ip] == 0x0F && mem[ip + 1] == 0xB6 &&
        mem[ip + 4] == 0x8B && mem[ip + 0x15] == 0x7C) {
        /* 8-bit paletted texture row LUT unpack to 32-bit RGBA */
        uint32_t cnt = cpu->edi;
        uint32_t idx = cpu->eax;
        if (idx < cnt) {
            uint32_t tex_obj = *(const uint32_t *)(mem + cpu->esp + 0x10u);
            const uint32_t *pal = (const uint32_t *)(mem + *(const uint32_t *)(mem + tex_obj + 0x2Du));
            const uint8_t  *src = mem + cpu->edx;
            uint32_t       *dst = (uint32_t *)(mem + cpu->esi);
            for (uint32_t i = idx; i < cnt; ++i) {
                dst[i] = pal[src[i]];
            }
            cpu->eax = cnt;
            cpu->zf = 1; cpu->sf = 0; cpu->of = 0;
            cpu->eip = ip + 0x17u;
            return true;
        }
        return false;
    }
    if (ip == g_hs.sphere_frustum_a && g_hs.sphere_frustum_a != 0u && mem[ip] == 0xD9 && mem[ip + 1] == 0x44 &&
        mem[ip + 4] == 0xD8 && mem[ip + 0x33] == 0x75) {
        /* Portal / octree sphere-vs-frustum planes loop */
        uint32_t sp  = cpu->esp;
        float px     = *(const float *)(mem + sp + 0x18);
        float py     = *(const float *)(mem + sp + 0x1C);
        float pz     = *(const float *)(mem + sp + 0x20);
        float rad    = *(const float *)(mem + sp + 0xA8);
        uint32_t idx = cpu->ecx;
        uint32_t cnt = cpu->ebp;
        uint32_t edx_va = cpu->edx;
        while (idx < cnt) {
            const float *pl = (const float *)(mem + edx_va - 4u);
            if (px * pl[0] + py * pl[1] + pz * pl[2] + pl[3] > rad) {
                cpu->ecx = idx;
                cpu->edx = edx_va;
                cpu->zf = 1;
                cpu->eip = ip + 0x15Bu;
                return true;
            }
            edx_va += 0x10u;
            idx++;
        }
        cpu->ecx = cnt;
        cpu->edx = edx_va;
        cpu->zf = 1;
        cpu->eip = ip + 0x35u;
        return true;
    }
    if (ip == g_hs.gl_billboard_quad && g_hs.gl_billboard_quad != 0u && mem[ip] == 0x8B && mem[ip + 1] == 0x51 &&
        mem[ip + 2] == 0x10 && mem[ip + 0x79] == 0x75 && mem[ip + 0x7B] == 0xEB) {
        /* Snowflake / billboard 4-vertex camera-aligned quad expander */
        uint32_t sp       = cpu->esp;
        uint32_t rem      = *(const uint32_t *)(mem + sp + 0x54);
        uint32_t crn_base = *(const uint32_t *)(mem + sp + 0x1C);
        const float *crn  = (const float *)(mem + crn_base - 8u);
        uint32_t pt_c     = cpu->ecx;
        uint32_t out_a    = cpu->eax;
        uint32_t edi_v    = cpu->edi;
        uint32_t ebx_v    = cpu->ebx;
        uint32_t v0 = *(const uint32_t *)(mem + sp + 0x2C);
        uint32_t v1 = *(const uint32_t *)(mem + sp + 0x34);
        uint32_t v2 = *(const uint32_t *)(mem + sp + 0x3C);
        uint32_t v3 = *(const uint32_t *)(mem + sp + 0x44);
        uint32_t last_u4 = 0u, last_u5 = 0u;
        while (rem > 0u) {
            const float    *pf = (const float *)(mem + pt_c);
            const uint32_t *pu = (const uint32_t *)(mem + pt_c);
            float px = pf[0], py = pf[1], pz = pf[2], sc = pf[3];
            uint32_t u4 = pu[4], u5 = pu[5];
            last_u4 = u4; last_u5 = u5;
            uint32_t u_arr[4] = { u4, u5, u5, u4 };
            uint32_t v_arr[4] = { v0, v1, v2, v3 };
            for (int k = 0; k < 4; ++k) {
                float    *vf = (float *)(mem + out_a - 8u);
                uint32_t *vu = (uint32_t *)vf;
                vf[0] = px + crn[k * 3 + 0] * sc;
                vf[1] = py + crn[k * 3 + 1] * sc;
                vf[2] = pz + crn[k * 3 + 2] * sc;
                vu[3] = edi_v;
                vu[4] = edi_v;
                vu[5] = 0x3F800000u;
                vu[6] = ebx_v;
                vu[7] = u_arr[k];
                vu[8] = v_arr[k];
                out_a += 0x24u;
            }
            pt_c += 0x18u;
            rem--;
        }
        *(uint32_t *)(mem + sp + 0x28) = last_u4;
        *(uint32_t *)(mem + sp + 0x40) = last_u4;
        *(uint32_t *)(mem + sp + 0x30) = last_u5;
        *(uint32_t *)(mem + sp + 0x38) = last_u5;
        *(uint32_t *)(mem + sp + 0x54) = 0u;
        cpu->ecx = pt_c;
        cpu->eax = out_a;
        cpu->esi = crn_base + 0x30u;
        cpu->ebp = v3;
        cpu->edx = 0u;
        cpu->zf = 1; cpu->sf = 0; cpu->of = 0;
        cpu->eip = ip + 0xF9u;
        return true;
    }
    if (ip == g_hs.sphere_frustum_b && g_hs.sphere_frustum_b != 0u && mem[ip] == 0xD9 && mem[ip + 1] == 0x44 &&
        mem[ip + 4] == 0xD8 && mem[ip + 0x2C] == 0x75 && mem[ip + 0x2E] == 0xEB) {
        /* Bounding-sphere vs frustum clip-planes loop */
        uint32_t sp  = cpu->esp;
        float px     = *(const float *)(mem + sp + 0x1C);
        float py     = *(const float *)(mem + sp + 0x20);
        float pz     = *(const float *)(mem + sp + 0x24);
        float rad    = *(const float *)(mem + sp + 0x40);
        uint32_t idx = cpu->ecx;
        uint32_t cnt = cpu->ebx;
        uint32_t esi_va = cpu->esi;
        while (idx < cnt) {
            const float *pl = (const float *)(mem + esi_va - 4u);
            if (px * pl[0] + py * pl[1] + pz * pl[2] + pl[3] > rad) {
                cpu->ecx = idx;
                cpu->esi = esi_va;
                cpu->zf = 0;
                cpu->eip = ip + 0x148u;
                return true;
            }
            esi_va += 0x10u;
            idx++;
        }
        cpu->ecx = cnt;
        cpu->esi = esi_va;
        cpu->zf = 1;
        cpu->eip = ip + 0x38u;
        return true;
    }
    if (ip == g_hs.gl_bucket_skip && g_hs.gl_bucket_skip != 0u && mem[ip] == 0x8B && mem[ip + 1] == 0x41 && mem[ip + 2] == 0x08) {
        uint32_t cnt = *(const uint32_t *)(mem + cpu->ecx + 4);
        uint32_t arr = *(const uint32_t *)(mem + cpu->ecx + 8);
        const uint32_t *buckets = (const uint32_t *)(mem + arr);
        uint32_t idx = cpu->ebp;
        while (idx < cnt && buckets[idx] == 0) idx++;
        if (idx >= cnt) {
            cpu->ebp = cnt;
            cpu->eax = cnt;
            cpu->zf = 1; cpu->cf = 0; cpu->sf = 0; cpu->of = 0;
            cpu->eip = ip + 0x149u;
            return true;
        }
        cpu->ebp = idx;
        return false;
    }
    if (ip == g_hs.gl_idx_bias && g_hs.gl_idx_bias != 0u && mem[ip] == 0x66 && mem[ip + 1] == 0x8B &&
        mem[ip + 2] == 0x0E && mem[ip + 22] == 0x72) {
        uint32_t cnt = *(const uint32_t *)(mem + cpu->esp + 0x44);
        uint32_t idx = cpu->eax;
        if (idx < cnt) {
            uint16_t add_v = *(const uint16_t *)(mem + cpu->esp + 0x48);
            const uint16_t *src = (const uint16_t *)(mem + cpu->esi);
            uint16_t *dst = (uint16_t *)(mem + cpu->edi);
            uint32_t n = cnt - idx;
            for (uint32_t k = 0; k < n; ++k) {
                dst[idx + k] = (uint16_t)(src[k] + add_v);
            }
            cpu->esi += n * 2u;
            cpu->eax = cnt;
            cpu->ecx = cnt;
            cpu->zf = 1; cpu->cf = 0; cpu->sf = 0; cpu->of = 0;
            cpu->eip = ip + 0x18u;
            return true;
        }
        return false;
    }
    if (ip == g_hs.gl_skin_vtx && g_hs.gl_skin_vtx != 0u && mem[ip] == 0xD9 && mem[ip + 1] == 0x05 &&
        mem[ip + 6] == 0xC7 && mem[ip + 0x19A] == 0x0F && mem[ip + 0x19B] == 0x82) {
        uint32_t sp = cpu->esp;
        if (sp >= (uint32_t)(HM2_ARENA_SIZE - 0x2000u)) return false;
        uint32_t v_cnt = *(const uint32_t *)(mem + sp + 0x10);
        uint32_t v_idx = *(const uint32_t *)(mem + sp + 0x18);
        uint32_t f_off = *(const uint32_t *)(mem + sp + 0x1C);
        uint32_t in_c  = cpu->ecx;
        uint32_t out_d = cpu->edx;
        if (v_idx < v_cnt) {
            uint64_t rem_v = (uint64_t)(v_cnt - v_idx);
            if (in_c < 0x10u || out_d < 0x08u ||
                (uint64_t)(in_c - 0x10u) + rem_v * 0x34u > (uint64_t)HM2_ARENA_SIZE ||
                (uint64_t)(out_d - 0x08u) + rem_v * 0x24u > (uint64_t)HM2_ARENA_SIZE) {
                return false;
            }
        }
        const uint8_t *pal_base = mem + sp + 0x88u;
        while (v_idx < v_cnt) {
            const uint8_t *in_vtx = mem + (in_c - 0x10u);
            const float   *in_f   = (const float *)in_vtx;
            const uint8_t *bones  = in_vtx + 0x18u;
            float px = in_f[0], py = in_f[1], pz = in_f[2];
            float nx = in_f[7], ny = in_f[8], nz = in_f[9];
            float w0 = in_f[3], w1 = in_f[4], w2 = in_f[5];
            float weights[4] = { w0, w1, w2, 1.0f - (w0 + w2 + w1) };
            float ox = 0.0f, oy = 0.0f, oz = 0.0f;
            float onx = 0.0f, ony = 0.0f, onz = 0.0f;
            for (int b = 0; b < 4; ++b) {
                float w = weights[b];
                if (w == 0.0f) break;
                const float *m = (const float *)(pal_base + ((uint32_t)bones[b] << 4));
                ox  += (px * m[0] + py * m[1] + pz * m[2]  + m[3])  * w;
                oy  += (px * m[4] + py * m[5] + pz * m[6]  + m[7])  * w;
                oz  += (px * m[8] + py * m[9] + pz * m[10] + m[11]) * w;
                onx += (nx * m[0] + ny * m[1] + nz * m[2])  * w;
                ony += (nx * m[4] + ny * m[5] + nz * m[6])  * w;
                onz += (nx * m[8] + ny * m[9] + nz * m[10]) * w;
            }
            float    *out_f = (float *)(mem + (out_d - 0x08u));
            uint32_t *out_u = (uint32_t *)out_f;
            const uint32_t *in_u = (const uint32_t *)in_vtx;
            out_f[0] = ox;  out_f[1] = oy;  out_f[2] = oz;
            out_f[3] = onx; out_f[4] = ony; out_f[5] = onz;
            out_u[6] = in_u[10];
            out_u[7] = in_u[11];
            out_u[8] = in_u[12];
            f_off += 13u;
            v_idx++;
            in_c  += 0x34u;
            out_d += 0x24u;
        }
        *(uint32_t *)(mem + sp + 0x18) = v_idx;
        *(uint32_t *)(mem + sp + 0x1C) = f_off;
        cpu->ecx = in_c;
        cpu->edx = out_d;
        cpu->eax = v_idx;
        cpu->esi = v_cnt;
        cpu->zf = 1; cpu->cf = 0; cpu->sf = 0; cpu->of = 0;
        cpu->eip = ip + 0x1A0u;
        return true;
    }
    if (ip == g_hs.gl_particle_cull && g_hs.gl_particle_cull != 0u && mem[ip] == 0x8B && mem[ip + 1] == 0x45 &&
        mem[ip + 2] == 0x18 && mem[ip + 16] == 0x0F && mem[ip + 17] == 0x85) {
        uint32_t sp        = cpu->esp;
        if (sp >= (uint32_t)(HM2_ARENA_SIZE - 0x200u) || cpu->esi >= (uint32_t)(HM2_ARENA_SIZE - 0x100u)) return false;
        uint32_t rem       = *(const uint32_t *)(mem + sp + 0xF8);
        uint32_t mask      = *(const uint32_t *)(mem + sp + 0x110);
        uint32_t plane_cnt = *(const uint32_t *)(mem + sp + 0xFC);
        uint32_t planes_va = *(const uint32_t *)(mem + sp + 0x100);
        uint32_t out_cnt   = *(const uint32_t *)(mem + sp + 0x68);
        uint32_t out_va    = cpu->edi;
        uint32_t pt_va     = cpu->ebp;
        if (plane_cnt > 64u || (plane_cnt > 0u && (uint64_t)planes_va + ((uint64_t)plane_cnt << 4) > (uint64_t)HM2_ARENA_SIZE) ||
            (uint64_t)pt_va + (uint64_t)rem * 0x20u > (uint64_t)HM2_ARENA_SIZE ||
            (uint64_t)out_va + (uint64_t)rem * 0x18u > (uint64_t)HM2_ARENA_SIZE) {
            return false;
        }
        const uint8_t *em  = mem + cpu->esi;
        const float *em_10 = (const float *)(em + 0x10);
        const float *em_1c = (const float *)(em + 0x1C);
        const float *em_28 = (const float *)(em + 0x28);
        const float *em_34 = (const float *)(em + 0x34);
        const float *em_40 = (const float *)(em + 0x40);
        const float *em_4c = (const float *)(em + 0x4C);
        const float *em_58 = (const float *)(em + 0x58);
        const float *em_64 = (const float *)(em + 0x64);

        while (rem > 0u) {
            uint32_t flags = *(const uint32_t *)(mem + pt_va + 0x18);
            if ((flags & mask) == flags) {
                const float *pt_f = (const float *)(mem + pt_va);
                float t0 = pt_f[0], t1 = pt_f[1], t2 = pt_f[2];
                float b0x = em_10[0] + em_40[0] * t0;
                float b0y = em_10[1] + em_40[1] * t0;
                float b0z = em_10[2] + em_40[2] * t0;
                float p0x = b0x + ((em_1c[0] + em_4c[0] * t0) - b0x) * t2;
                float p0y = b0y + ((em_1c[1] + em_4c[1] * t0) - b0y) * t2;
                float p0z = b0z + ((em_1c[2] + em_4c[2] * t0) - b0z) * t2;

                float c0x = em_28[0] + em_58[0] * t0;
                float c0y = em_28[1] + em_58[1] * t0;
                float c0z = em_28[2] + em_58[2] * t0;
                float p1x = c0x + ((em_34[0] + em_64[0] * t0) - c0x) * t2;
                float p1y = c0y + ((em_34[1] + em_64[1] * t0) - c0y) * t2;
                float p1z = c0z + ((em_34[2] + em_64[2] * t0) - c0z) * t2;

                float px = p0x + (p1x - p0x) * t1;
                float py = p0y + (p1y - p0y) * t1;
                float pz = p0z + (p1z - p0z) * t1;

                float *out_f = (float *)(mem + out_va);
                out_f[0] = px; out_f[1] = py; out_f[2] = pz;

                bool culled = false;
                for (uint32_t d = 0; d < plane_cnt; ++d) {
                    const float *pl = (const float *)(mem + planes_va + (d << 4));
                    if (px * pl[0] + py * pl[1] + pz * pl[2] + pl[3] > 0.0f) {
                        culled = true;
                        break;
                    }
                }
                if (!culled) {
                    const uint32_t *pt_u = (const uint32_t *)(mem + pt_va);
                    uint32_t *out_u = (uint32_t *)(mem + out_va);
                    out_u[3] = pt_u[3];
                    out_u[4] = pt_u[4];
                    out_u[5] = pt_u[5];
                    out_va += 0x18u;
                    out_cnt++;
                    if (out_cnt >= 0x800u) {
                        *(uint32_t *)(mem + sp + 0x98) = out_va;
                        *(uint32_t *)(mem + sp + 0x68) = out_cnt;
                        *(uint32_t *)(mem + sp + 0xF8) = rem;
                        cpu->edi = out_va;
                        cpu->ebp = pt_va;
                        cpu->eax = out_cnt;
                        cpu->eip = ip + 0x34Eu;
                        return true;
                    }
                }
            }
            pt_va += 0x20u;
            rem--;
        }
        *(uint32_t *)(mem + sp + 0x98) = out_va;
        *(uint32_t *)(mem + sp + 0x68) = out_cnt;
        *(uint32_t *)(mem + sp + 0xF8) = 0u;
        cpu->edi = out_va;
        cpu->ebp = pt_va;
        cpu->eax = 0u;
        cpu->zf = 1; cpu->sf = 0; cpu->of = 0;
        cpu->eip = ip + 0x39Cu;
        return true;
    }
    if (ip == g_hs.str_table_find && g_hs.str_table_find != 0u && g_hs.stricmp_locale_flag != 0u &&
        mem[ip] == 0x8B && mem[ip + 1] == 0x4C &&
        mem[ip + 2] == 0x24 && mem[ip + 3] == 0x18 && mem[ip + 20] == 0xE8 &&
        *(const uint32_t *)(mem + g_hs.stricmp_locale_flag) == 0u) {
        uint32_t sp      = cpu->esp;
        uint32_t idx     = *(const uint32_t *)(mem + sp + 0x14);
        uint32_t cnt     = *(const uint32_t *)(mem + sp + 0x10);
        uint32_t tbl_obj = *(const uint32_t *)(mem + sp + 0x18);
        uint32_t pool_va = *(const uint32_t *)(mem + tbl_obj + 0x0C);
        const uint8_t *needle = mem + sp + 0x1Cu;
        uint32_t edi_va  = cpu->edi;
        while (idx < cnt) {
            uint32_t entry_va = pool_va + *(const uint32_t *)(mem + edi_va);
            edi_va += 4u;
            const uint8_t *s1 = mem + entry_va;
            const uint8_t *s2 = needle;
            bool eq = true;
            for (;;) {
                uint8_t c1 = *s1++;
                uint8_t c2 = *s2++;
                if (c1 == c2) {
                    if (c1 == 0u) break;
                    continue;
                }
                if ((uint8_t)(c1 - 0x41u) < 26u) c1 += 0x20u;
                if ((uint8_t)(c2 - 0x41u) < 26u) c2 += 0x20u;
                if (c1 != c2) { eq = false; break; }
                if (c1 == 0u) break;
            }
            if (eq) {
                *(uint32_t *)(mem + sp + 0x14) = idx;
                cpu->edi = edi_va;
                cpu->esi = entry_va;
                cpu->eax = 0u;
                cpu->zf = 1; cpu->cf = 0; cpu->sf = 0; cpu->of = 0;
                cpu->eip = ip + 0x59u;
                return true;
            }
            idx++;
        }
        *(uint32_t *)(mem + sp + 0x14) = cnt;
        cpu->edi = edi_va;
        cpu->eax = cnt;
        cpu->ecx = cnt;
        cpu->zf = 1; cpu->cf = 0; cpu->sf = 0; cpu->of = 0;
        cpu->eip = ip + 0x31u;
        return true;
    }
    return false;
}

bool hm2_x86_exec_hotspot_loop(Hm2CpuState * __restrict cpu, uint32_t ip) {
    return exec_hotspot_loop(cpu, cpu->mem_base, ip);
}

static __attribute__((noinline)) uint32_t hm2_x86_exec_burst(
    Hm2CpuState * __restrict cpu,
    uint8_t * __restrict const mem,
    uint32_t ip,
    uint32_t ret_va,
    uint32_t call_esp,
    uint32_t skip_recomp_va,
    int32_t max_insns,
    int32_t * __restrict out_executed,
    uint32_t * __restrict out_unhandled)
{
    int32_t executed = 0;
    *out_unhandled = 0u;
    while (executed < max_insns && !cpu->halted) {
        if (__builtin_expect(ip == ret_va && cpu->esp > call_esp, 0)) {
            break;
        }
        if (__builtin_expect(ip >= HM2_THUNK_BASE || ip >= (uint32_t)(HM2_ARENA_SIZE - 16u), 0)) {
            break;
        }
        ++executed;

        if (__builtin_expect(g_hotspot_va[HM2_HOTSPOT_HASH(ip)] == ip && ip != 0u, 0)) {
            cpu->eip = ip;
            if (exec_hotspot_loop(cpu, mem, ip)) {
                ip = cpu->eip;
                continue;
            }
        }

        uint8_t op = mem[ip++];
        bool seg_fs  = false;
        bool opsz16  = false;
        int  rep_mode = 0; /* 0=none, 1=rep/repe(F3), 2=repne(F2) */

        /* Fast-path: 97% of x86 instructions have NO prefix byte! */
        if (__builtin_expect(op == 0x66 || op == 0xF3 || op == 0xF2 || op == 0x64 ||
                             op == 0x2E || op == 0x3E || op == 0x26 || op == 0x36 ||
                             op == 0x65 || op == 0x67 || op == 0xF0, 0)) {
            do {
                if (op == 0x64) seg_fs = true;
                else if (op == 0x66) opsz16 = true;
                else if (op == 0xF3) rep_mode = 1;
                else if (op == 0xF2) rep_mode = 2;
                op = mem[ip++];
            } while (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x64 || op == 0x65 ||
                     op == 0x66 || op == 0x67 || op == 0xF0 || op == 0xF2 || op == 0xF3);
        }

        int wbits = opsz16 ? 16 : 32;

        /* Fast-path standard ALU 0x00 .. 0x3D */
        if (op < 0x40 && (op & 7) <= 5) {
            int alu_kind = (op >> 3) & 7;
            int sub = op & 7;
            int bits = (sub & 1) ? wbits : 8;
            if (sub <= 3) {
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                if (sub < 2) { /* r/m, r */
                    uint32_t a = rm_read(cpu, mod, rm, ea, bits);
                    uint32_t b = (bits == 8) ? *reg8_ptr(cpu, reg) : ((bits == 16) ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg));
                    uint32_t r = alu_op(cpu, alu_kind, a, b, bits);
                    if (alu_kind != 7) rm_write(cpu, mod, rm, ea, r, bits);
                } else { /* r, r/m */
                    uint32_t a = (bits == 8) ? *reg8_ptr(cpu, reg) : ((bits == 16) ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg));
                    uint32_t b = rm_read(cpu, mod, rm, ea, bits);
                    uint32_t r = alu_op(cpu, alu_kind, a, b, bits);
                    if (alu_kind != 7) {
                        if (bits == 8) *reg8_ptr(cpu, reg) = (uint8_t)r;
                        else if (bits == 16) *reg16_ptr(cpu, reg) = (uint16_t)r;
                        else *reg32_ptr(cpu, reg) = r;
                    }
                }
            } else if (sub == 4) { /* AL, imm8 */
                uint8_t imm = hm2_r8(cpu, ip++);
                uint32_t r = alu_op(cpu, alu_kind, cpu->al, imm, 8);
                if (alu_kind != 7) cpu->al = (uint8_t)r;
            } else { /* eAX, imm16/32 */
                uint32_t imm = opsz16 ? hm2_r16(cpu, ip) : hm2_r32(cpu, ip);
                ip += opsz16 ? 2 : 4;
                uint32_t a = opsz16 ? cpu->ax : cpu->eax;
                uint32_t r = alu_op(cpu, alu_kind, a, imm, wbits);
                if (alu_kind != 7) {
                    if (opsz16) cpu->ax = (uint16_t)r;
                    else cpu->eax = r;
                }
            }
            continue;
        }

        switch (op) {
            case 0x40: case 0x41: case 0x42: case 0x43:
            case 0x44: case 0x45: case 0x46: case 0x47: { /* INC r16/32 */
                uint8_t saved_cf = cpu->cf;
                uint32_t v = opsz16 ? *reg16_ptr(cpu, op - 0x40) : *reg32_ptr(cpu, op - 0x40);
                uint32_t r = alu_op(cpu, 0, v, 1, wbits);
                cpu->cf = saved_cf;
                if (opsz16) *reg16_ptr(cpu, op - 0x40) = (uint16_t)r;
                else *reg32_ptr(cpu, op - 0x40) = r;
                break;
            }
            case 0x48: case 0x49: case 0x4A: case 0x4B:
            case 0x4C: case 0x4D: case 0x4E: case 0x4F: { /* DEC r16/32 */
                uint8_t saved_cf = cpu->cf;
                uint32_t v = opsz16 ? *reg16_ptr(cpu, op - 0x48) : *reg32_ptr(cpu, op - 0x48);
                uint32_t r = alu_op(cpu, 5, v, 1, wbits);
                cpu->cf = saved_cf;
                if (opsz16) *reg16_ptr(cpu, op - 0x48) = (uint16_t)r;
                else *reg32_ptr(cpu, op - 0x48) = r;
                break;
            }
            case 0x50: case 0x51: case 0x52: case 0x53:
            case 0x54: case 0x55: case 0x56: case 0x57: /* PUSH r16/32 */
                if (__builtin_expect(!opsz16, 1)) {
                    uint32_t v = cpu->gpr[op - 0x50];
                    cpu->esp -= 4u;
                    hm2_w32(cpu, cpu->esp, v);
                } else {
                    hm2_push16(cpu, *reg16_ptr(cpu, op - 0x50));
                }
                break;
            case 0x58: case 0x59: case 0x5A: case 0x5B:
            case 0x5C: case 0x5D: case 0x5E: case 0x5F: /* POP r16/32 */
                if (__builtin_expect(!opsz16, 1)) {
                    uint32_t v = hm2_r32(cpu, cpu->esp);
                    cpu->esp += 4u;
                    cpu->gpr[op - 0x58] = v;
                } else {
                    *reg16_ptr(cpu, op - 0x58) = hm2_pop16(cpu);
                }
                break;
            case 0x60: { /* PUSHAD */
                uint32_t tmp = cpu->esp;
                hm2_push32(cpu, cpu->eax); hm2_push32(cpu, cpu->ecx); hm2_push32(cpu, cpu->edx); hm2_push32(cpu, cpu->ebx);
                hm2_push32(cpu, tmp);      hm2_push32(cpu, cpu->ebp); hm2_push32(cpu, cpu->esi); hm2_push32(cpu, cpu->edi);
                break;
            }
            case 0x61: { /* POPAD */
                cpu->edi = hm2_pop32(cpu); cpu->esi = hm2_pop32(cpu); cpu->ebp = hm2_pop32(cpu); (void)hm2_pop32(cpu);
                cpu->ebx = hm2_pop32(cpu); cpu->edx = hm2_pop32(cpu); cpu->ecx = hm2_pop32(cpu); cpu->eax = hm2_pop32(cpu);
                break;
            }
            case 0x68: { /* PUSH imm16/32 */
                if (opsz16) { uint16_t im = hm2_r16(cpu, ip); ip += 2; hm2_push16(cpu, im); }
                else        { uint32_t im = hm2_r32(cpu, ip); ip += 4; hm2_push32(cpu, im); }
                break;
            }
            case 0x69: case 0x6B: { /* IMUL r, r/m, imm */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                int32_t a = opsz16 ? (int16_t)rm_read(cpu, mod, rm, ea, 16) : (int32_t)rm_read(cpu, mod, rm, ea, 32);
                int32_t b;
                if (op == 0x6B) b = (int8_t)hm2_r8(cpu, ip++);
                else if (opsz16){ b = (int16_t)hm2_r16(cpu, ip); ip += 2; }
                else            { b = (int32_t)hm2_r32(cpu, ip); ip += 4; }
                int64_t prod = (int64_t)a * (int64_t)b;
                if (opsz16) {
                    *reg16_ptr(cpu, reg) = (uint16_t)prod;
                    cpu->cf = cpu->of = (prod < -32768 || prod > 32767);
                } else {
                    *reg32_ptr(cpu, reg) = (uint32_t)prod;
                    cpu->cf = cpu->of = (prod < INT32_MIN || prod > INT32_MAX);
                }
                break;
            }
            case 0x6A: { /* PUSH imm8 */
                int8_t im = (int8_t)hm2_r8(cpu, ip++);
                if (opsz16) hm2_push16(cpu, (uint16_t)(int16_t)im);
                else        hm2_push32(cpu, (uint32_t)(int32_t)im);
                break;
            }
            case 0x70: case 0x71: case 0x72: case 0x73:
            case 0x74: case 0x75: case 0x76: case 0x77:
            case 0x78: case 0x79: case 0x7A: case 0x7B:
            case 0x7C: case 0x7D: case 0x7E: case 0x7F: { /* Jcc rel8 */
                int8_t rel = (int8_t)hm2_r8(cpu, ip++);
                if (eval_cc(cpu, op - 0x70)) ip += (uint32_t)(int32_t)rel;
                break;
            }
            case 0x80: case 0x82: { /* Grp1 r/m8, imm8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t imm = hm2_r8(cpu, ip++);
                uint32_t r = alu_op(cpu, reg, rm_read(cpu, mod, rm, ea, 8), imm, 8);
                if (reg != 7) rm_write(cpu, mod, rm, ea, r, 8);
                break;
            }
            case 0x81: { /* Grp1 r/m16/32, imm16/32 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t imm = opsz16 ? hm2_r16(cpu, ip) : hm2_r32(cpu, ip);
                ip += opsz16 ? 2 : 4;
                uint32_t r = alu_op(cpu, reg, rm_read(cpu, mod, rm, ea, wbits), imm, wbits);
                if (reg != 7) rm_write(cpu, mod, rm, ea, r, wbits);
                break;
            }
            case 0x83: { /* Grp1 r/m16/32, sign-ext imm8 */
                if (__builtin_expect(!opsz16 && mem[ip] >= 0xC0u, 1)) {
                    uint8_t mrm = mem[ip];
                    uint32_t b = (uint32_t)(int32_t)(int8_t)mem[ip + 1];
                    ip += 2;
                    int subop = (mrm >> 3) & 7;
                    uint32_t *rp = &cpu->gpr[mrm & 7];
                    uint32_t a = *rp;
                    if (subop == 0) { /* ADD r32, imm8 */
                        uint64_t r64 = (uint64_t)a + (uint64_t)b;
                        uint32_t res = (uint32_t)r64;
                        cpu->cf = (r64 > 0xFFFFFFFFULL);
                        cpu->af = (((a ^ b ^ res) & 0x10u) != 0);
                        cpu->of = (((~(a ^ b) & (a ^ res)) & 0x80000000u) != 0);
                        cpu->zf = (res == 0);
                        cpu->sf = (uint8_t)(res >> 31);
                        cpu->pf = k_parity[res & 0xFFu];
                        *rp = res;
                        break;
                    } else if (subop == 5 || subop == 7) { /* SUB / CMP r32, imm8 */
                        uint32_t res = a - b;
                        cpu->cf = (a < b);
                        cpu->af = (((a ^ b ^ res) & 0x10u) != 0);
                        cpu->of = ((((a ^ b) & (a ^ res)) & 0x80000000u) != 0);
                        cpu->zf = (res == 0);
                        cpu->sf = (uint8_t)(res >> 31);
                        cpu->pf = k_parity[res & 0xFFu];
                        if (subop == 5) *rp = res;
                        break;
                    }
                    uint32_t r = alu_op(cpu, subop, a, b, 32);
                    *rp = r;
                    break;
                }
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t imm = (uint32_t)(int32_t)(int8_t)hm2_r8(cpu, ip++);
                uint32_t r = alu_op(cpu, reg, rm_read(cpu, mod, rm, ea, wbits), imm, wbits);
                if (reg != 7) rm_write(cpu, mod, rm, ea, r, wbits);
                break;
            }
            case 0x84: { /* TEST r/m8, r8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                (void)alu_op(cpu, 4, rm_read(cpu, mod, rm, ea, 8), *reg8_ptr(cpu, reg), 8);
                break;
            }
            case 0x85: { /* TEST r/m16/32, r16/32 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t rv = opsz16 ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg);
                (void)alu_op(cpu, 4, rm_read(cpu, mod, rm, ea, wbits), rv, wbits);
                break;
            }
            case 0x86: { /* XCHG r/m8, r8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t a = (uint8_t)rm_read(cpu, mod, rm, ea, 8);
                uint8_t b = *reg8_ptr(cpu, reg);
                rm_write(cpu, mod, rm, ea, b, 8);
                *reg8_ptr(cpu, reg) = a;
                break;
            }
            case 0x87: { /* XCHG r/m16/32, r16/32 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t a = rm_read(cpu, mod, rm, ea, wbits);
                uint32_t b = opsz16 ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg);
                rm_write(cpu, mod, rm, ea, b, wbits);
                if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)a;
                else *reg32_ptr(cpu, reg) = a;
                break;
            }
            case 0x88: { /* MOV r/m8, r8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                rm_write(cpu, mod, rm, ea, *reg8_ptr(cpu, reg), 8);
                break;
            }
            case 0x89: { /* MOV r/m16/32, r16/32 */
                if (__builtin_expect(!opsz16 && !seg_fs, 1)) {
                    uint8_t mrm = mem[ip];
                    int mod = mrm >> 6;
                    if (mod == 3) {
                        ip++;
                        cpu->gpr[mrm & 7] = cpu->gpr[(mrm >> 3) & 7];
                        break;
                    } else if (mod == 1 && (mrm & 7) != 4) {
                        int8_t d8 = (int8_t)mem[ip + 1];
                        ip += 2;
                        hm2_w32(cpu, cpu->gpr[mrm & 7] + (uint32_t)(int32_t)d8, cpu->gpr[(mrm >> 3) & 7]);
                        break;
                    }
                }
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                rm_write(cpu, mod, rm, ea, opsz16 ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg), wbits);
                break;
            }
            case 0x8A: { /* MOV r8, r/m8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                *reg8_ptr(cpu, reg) = (uint8_t)rm_read(cpu, mod, rm, ea, 8);
                break;
            }
            case 0x8B: { /* MOV r16/32, r/m16/32 */
                if (__builtin_expect(!opsz16 && !seg_fs, 1)) {
                    uint8_t mrm = mem[ip];
                    int mod = mrm >> 6;
                    if (mod == 3) {
                        ip++;
                        cpu->gpr[(mrm >> 3) & 7] = cpu->gpr[mrm & 7];
                        break;
                    } else if (mod == 1 && (mrm & 7) != 4) {
                        int8_t d8 = (int8_t)mem[ip + 1];
                        ip += 2;
                        cpu->gpr[(mrm >> 3) & 7] = hm2_r32(cpu, cpu->gpr[mrm & 7] + (uint32_t)(int32_t)d8);
                        break;
                    }
                }
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t v = rm_read(cpu, mod, rm, ea, wbits);
                if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)v;
                else *reg32_ptr(cpu, reg) = v;
                break;
            }
            case 0x8D: { /* LEA */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, false, &reg, &mod, &rm, &ea);
                if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)ea;
                else *reg32_ptr(cpu, reg) = ea;
                break;
            }
            case 0x8F: { /* POP r/m16/32 */
                int reg, mod, rm; uint32_t ea;
                uint32_t val = opsz16 ? hm2_pop16(cpu) : hm2_pop32(cpu);
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                rm_write(cpu, mod, rm, ea, val, wbits);
                break;
            }
            case 0x90: break; /* NOP */
            case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
                int r = op - 0x90;
                if (opsz16) { uint16_t t = cpu->ax; cpu->ax = *reg16_ptr(cpu, r); *reg16_ptr(cpu, r) = t; }
                else        { uint32_t t = cpu->eax; cpu->eax = *reg32_ptr(cpu, r); *reg32_ptr(cpu, r) = t; }
                break;
            }
            case 0x98: /* CBW / CWDE */
                if (opsz16) cpu->ax = (uint16_t)(int16_t)(int8_t)cpu->al;
                else        cpu->eax = (uint32_t)(int32_t)(int16_t)cpu->ax;
                break;
            case 0x99: /* CWD / CDQ */
                if (opsz16) cpu->dx = (cpu->ax & 0x8000u) ? 0xFFFFu : 0u;
                else        cpu->edx = (cpu->eax & 0x80000000u) ? 0xFFFFFFFFu : 0u;
                break;
            case 0x9B: break; /* FWAIT */
            case 0x9C: /* PUSHFD */
                if (opsz16) hm2_push16(cpu, (uint16_t)hm2_x86_pack_eflags(cpu));
                else        hm2_push32(cpu, hm2_x86_pack_eflags(cpu));
                break;
            case 0x9D: /* POPFD */
                if (opsz16) hm2_x86_unpack_eflags(cpu, hm2_pop16(cpu));
                else        hm2_x86_unpack_eflags(cpu, hm2_pop32(cpu));
                break;
            case 0x9E: /* SAHF */
                cpu->cf = (cpu->ah >> 0) & 1u;
                cpu->pf = (cpu->ah >> 2) & 1u;
                cpu->af = (cpu->ah >> 4) & 1u;
                cpu->zf = (cpu->ah >> 6) & 1u;
                cpu->sf = (cpu->ah >> 7) & 1u;
                break;
            case 0x9F: /* LAHF */
                cpu->ah = (uint8_t)(hm2_x86_pack_eflags(cpu) & 0xFFu);
                break;
            case 0xA0: { uint32_t a = hm2_r32(cpu, ip) + (seg_fs ? cpu->teb32_va : 0u); ip += 4; cpu->al = hm2_r8(cpu, a); break; }
            case 0xA1: {
                uint32_t a = hm2_r32(cpu, ip) + (seg_fs ? cpu->teb32_va : 0u); ip += 4;
                if (opsz16) cpu->ax = hm2_r16(cpu, a);
                else        cpu->eax = hm2_r32(cpu, a);
                break;
            }
            case 0xA2: { uint32_t a = hm2_r32(cpu, ip) + (seg_fs ? cpu->teb32_va : 0u); ip += 4; hm2_w8(cpu, a, cpu->al); break; }
            case 0xA3: {
                uint32_t a = hm2_r32(cpu, ip) + (seg_fs ? cpu->teb32_va : 0u); ip += 4;
                if (opsz16) hm2_w16(cpu, a, cpu->ax);
                else        hm2_w32(cpu, a, cpu->eax);
                break;
            }
            case 0xA4: case 0xA5: { /* MOVSB / MOVSW / MOVSD */
                int step = (op == 0xA4) ? 1 : (opsz16 ? 2 : 4);
                int dir  = cpu->df ? -step : step;
                if (rep_mode == 0) {
                    if (step == 1)      hm2_w8(cpu, cpu->edi, hm2_r8(cpu, cpu->esi));
                    else if (step == 2) hm2_w16(cpu, cpu->edi, hm2_r16(cpu, cpu->esi));
                    else                hm2_w32(cpu, cpu->edi, hm2_r32(cpu, cpu->esi));
                    cpu->esi += (uint32_t)dir; cpu->edi += (uint32_t)dir;
                } else if (!cpu->df && cpu->ecx > 0) {
                    size_t nbytes = (size_t)cpu->ecx * (size_t)step;
                    uint8_t *dst_p = cpu->mem_base + cpu->edi;
                    const uint8_t *src_p = cpu->mem_base + cpu->esi;
                    /* Fast-path memcpy ONLY when source and destination do not overlap;
                       overlapping REP MOVS (e.g. edi == esi + 4 in ZWINDOW::Init at 0x004BF45A)
                       MUST propagate forward element-by-element like real x86 hardware! */
                    if ((size_t)cpu->edi + nbytes <= (size_t)HM2_ARENA_SIZE &&
                        (size_t)cpu->esi + nbytes <= (size_t)HM2_ARENA_SIZE &&
                        (uintptr_t)(dst_p - src_p) >= nbytes && (uintptr_t)(src_p - dst_p) >= nbytes) {
                        memcpy(dst_p, src_p, nbytes);
                        cpu->esi += (uint32_t)nbytes;
                        cpu->edi += (uint32_t)nbytes;
                        cpu->ecx = 0;
                    } else {
                        while (cpu->ecx != 0) {
                            if (step == 1)      hm2_w8(cpu, cpu->edi, hm2_r8(cpu, cpu->esi));
                            else if (step == 2) hm2_w16(cpu, cpu->edi, hm2_r16(cpu, cpu->esi));
                            else                hm2_w32(cpu, cpu->edi, hm2_r32(cpu, cpu->esi));
                            cpu->esi += (uint32_t)step;
                            cpu->edi += (uint32_t)step;
                            cpu->ecx--;
                        }
                    }
                } else {
                    while (cpu->ecx != 0) {
                        if (step == 1)      hm2_w8(cpu, cpu->edi, hm2_r8(cpu, cpu->esi));
                        else if (step == 2) hm2_w16(cpu, cpu->edi, hm2_r16(cpu, cpu->esi));
                        else                hm2_w32(cpu, cpu->edi, hm2_r32(cpu, cpu->esi));
                        cpu->esi += (uint32_t)dir; cpu->edi += (uint32_t)dir;
                        cpu->ecx--;
                    }
                }
                break;
            }
            case 0xA6: case 0xA7: { /* CMPSB / CMPSW / CMPSD */
                int step = (op == 0xA6) ? 1 : (opsz16 ? 2 : 4);
                int bits = step * 8;
                int dir  = cpu->df ? -step : step;
                if (rep_mode == 0) {
                    uint32_t a = rm_read(cpu, 0, 0, cpu->esi, bits);
                    uint32_t b = rm_read(cpu, 0, 0, cpu->edi, bits);
                    (void)alu_op(cpu, 7, a, b, bits);
                    cpu->esi += (uint32_t)dir; cpu->edi += (uint32_t)dir;
                } else {
                    while (cpu->ecx != 0) {
                        uint32_t a = rm_read(cpu, 0, 0, cpu->esi, bits);
                        uint32_t b = rm_read(cpu, 0, 0, cpu->edi, bits);
                        (void)alu_op(cpu, 7, a, b, bits);
                        cpu->esi += (uint32_t)dir; cpu->edi += (uint32_t)dir;
                        cpu->ecx--;
                        if (rep_mode == 1 && !cpu->zf) break;
                        if (rep_mode == 2 &&  cpu->zf) break;
                    }
                }
                break;
            }
            case 0xA8: { uint8_t im = hm2_r8(cpu, ip++); (void)alu_op(cpu, 4, cpu->al, im, 8); break; }
            case 0xA9: {
                uint32_t im = opsz16 ? hm2_r16(cpu, ip) : hm2_r32(cpu, ip);
                ip += opsz16 ? 2 : 4;
                (void)alu_op(cpu, 4, opsz16 ? cpu->ax : cpu->eax, im, wbits);
                break;
            }
            case 0xAA: case 0xAB: { /* STOSB / STOSW / STOSD */
                int step = (op == 0xAA) ? 1 : (opsz16 ? 2 : 4);
                int dir  = cpu->df ? -step : step;
                uint32_t cnt = (rep_mode != 0) ? cpu->ecx : 1u;
                if (!cpu->df && step == 1 && cnt > 0 && (size_t)cpu->edi + cnt <= (size_t)HM2_ARENA_SIZE) {
                    memset(mem + cpu->edi, cpu->al, cnt);
                    cpu->edi += cnt;
                } else if (!cpu->df && step == 4 && cnt > 0 && (size_t)cpu->edi + (size_t)cnt * 4u <= (size_t)HM2_ARENA_SIZE) {
                    uint32_t v = cpu->eax;
                    size_t nb = (size_t)cnt * 4u;
                    if (((v & 0xFFu) * 0x01010101u) == v) {
                        memset(mem + cpu->edi, (int)(v & 0xFFu), nb);
                    } else {
                        uint8_t *dst = mem + cpu->edi;
                        for (uint32_t i = 0; i < cnt; ++i) {
                            memcpy(dst + (size_t)i * 4u, &v, 4);
                        }
                    }
                    cpu->edi += (uint32_t)nb;
                } else {
                    while (cnt != 0) {
                        if (step == 1)      hm2_w8(cpu, cpu->edi, cpu->al);
                        else if (step == 2) hm2_w16(cpu, cpu->edi, cpu->ax);
                        else                hm2_w32(cpu, cpu->edi, cpu->eax);
                        cpu->edi += (uint32_t)dir;
                        cnt--;
                    }
                }
                if (rep_mode != 0) cpu->ecx = 0;
                break;
            }
            case 0xAC: case 0xAD: { /* LODSB / LODSW / LODSD */
                int step = (op == 0xAC) ? 1 : (opsz16 ? 2 : 4);
                int dir  = cpu->df ? -step : step;
                uint32_t cnt = (rep_mode != 0) ? cpu->ecx : 1u;
                while (cnt != 0) {
                    if (step == 1)      cpu->al  = hm2_r8(cpu, cpu->esi);
                    else if (step == 2) cpu->ax  = hm2_r16(cpu, cpu->esi);
                    else                cpu->eax = hm2_r32(cpu, cpu->esi);
                    cpu->esi += (uint32_t)dir;
                    cnt--;
                }
                if (rep_mode != 0) cpu->ecx = 0;
                break;
            }
            case 0xAE: case 0xAF: { /* SCASB / SCASW / SCASD */
                int step = (op == 0xAE) ? 1 : (opsz16 ? 2 : 4);
                int bits = step * 8;
                int dir  = cpu->df ? -step : step;
                uint32_t acc = (step == 1) ? cpu->al : ((step == 2) ? cpu->ax : cpu->eax);
                if (rep_mode == 0) {
                    (void)alu_op(cpu, 7, acc, rm_read(cpu, 0, 0, cpu->edi, bits), bits);
                    cpu->edi += (uint32_t)dir;
                } else if (rep_mode == 2 && !cpu->df && step == 1 && cpu->ecx > 0 && (uint64_t)cpu->edi < HM2_ARENA_SIZE) {
                    /* Native memchr fast-path for REPNE SCASB (strlen / strchr loops) */
                    size_t max_scan = (size_t)HM2_ARENA_SIZE - (size_t)cpu->edi;
                    if ((size_t)cpu->ecx < max_scan) max_scan = (size_t)cpu->ecx;
                    const uint8_t *start = mem + cpu->edi;
                    const uint8_t *found = (const uint8_t *)memchr(start, (int)acc, max_scan);
                    if (found) {
                        uint32_t n = (uint32_t)(found - start) + 1u;
                        cpu->edi += n;
                        cpu->ecx -= n;
                        (void)alu_op(cpu, 7, acc, acc, 8);
                    } else {
                        uint32_t n = (uint32_t)max_scan;
                        uint8_t last_b = start[n - 1u];
                        cpu->edi += n;
                        cpu->ecx -= n;
                        (void)alu_op(cpu, 7, acc, last_b, 8);
                    }
                } else {
                    while (cpu->ecx != 0) {
                        (void)alu_op(cpu, 7, acc, rm_read(cpu, 0, 0, cpu->edi, bits), bits);
                        cpu->edi += (uint32_t)dir;
                        cpu->ecx--;
                        if (rep_mode == 1 && !cpu->zf) break;
                        if (rep_mode == 2 &&  cpu->zf) break;
                    }
                }
                break;
            }
            case 0xB0: case 0xB1: case 0xB2: case 0xB3:
            case 0xB4: case 0xB5: case 0xB6: case 0xB7:
                *reg8_ptr(cpu, op - 0xB0) = hm2_r8(cpu, ip++);
                break;
            case 0xB8: case 0xB9: case 0xBA: case 0xBB:
            case 0xBC: case 0xBD: case 0xBE: case 0xBF:
                if (opsz16) { *reg16_ptr(cpu, op - 0xB8) = hm2_r16(cpu, ip); ip += 2; }
                else        { *reg32_ptr(cpu, op - 0xB8) = hm2_r32(cpu, ip); ip += 4; }
                break;
            case 0xC0: case 0xC1: { /* Shift r/m, imm8 */
                int bits = (op == 0xC0) ? 8 : wbits;
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t cnt = hm2_r8(cpu, ip++);
                rm_write(cpu, mod, rm, ea, shift_op(cpu, reg, rm_read(cpu, mod, rm, ea, bits), cnt, bits), bits);
                break;
            }
            case 0xC2: { /* RET imm16 */
                uint16_t pop_n = hm2_r16(cpu, ip);
                uint32_t ret_va = hm2_pop32(cpu);
                cpu->esp += pop_n;
                ip = ret_va;
                if (__builtin_expect(g_prof_enabled && g_prof_cdepth > 0, 0)) g_prof_cdepth--;
                break;
            }
            case 0xC3: /* RET */
                ip = hm2_pop32(cpu);
                if (__builtin_expect(g_prof_enabled && g_prof_cdepth > 0, 0)) g_prof_cdepth--;
                break;
            case 0xC6: { /* MOV r/m8, imm8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t imm = hm2_r8(cpu, ip++);
                rm_write(cpu, mod, rm, ea, imm, 8);
                break;
            }
            case 0xC7: { /* MOV r/m16/32, imm16/32 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t imm = opsz16 ? hm2_r16(cpu, ip) : hm2_r32(cpu, ip);
                ip += opsz16 ? 2 : 4;
                rm_write(cpu, mod, rm, ea, imm, wbits);
                break;
            }
            case 0xC8: { /* ENTER imm16, imm8 */
                uint16_t alloc_sz = hm2_r16(cpu, ip); ip += 2;
                (void)hm2_r8(cpu, ip++);
                hm2_push32(cpu, cpu->ebp);
                cpu->ebp = cpu->esp;
                cpu->esp -= alloc_sz;
                break;
            }
            case 0xC9: /* LEAVE */
                cpu->esp = cpu->ebp;
                cpu->ebp = hm2_pop32(cpu);
                break;
            case 0xCC: /* INT3 */
                break;
            case 0xD0: case 0xD1: case 0xD2: case 0xD3: { /* Shift r/m by 1 or CL */
                int bits = (op & 1) ? wbits : 8;
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t cnt = (op & 2) ? cpu->cl : 1u;
                rm_write(cpu, mod, rm, ea, shift_op(cpu, reg, rm_read(cpu, mod, rm, ea, bits), cnt, bits), bits);
                break;
            }
            case 0xD7: /* XLAT */
                cpu->al = hm2_r8(cpu, cpu->ebx + cpu->al + (seg_fs ? cpu->teb32_va : 0u));
                break;
            case 0xD8: case 0xD9: case 0xDA: case 0xDB:
            case 0xDC: case 0xDD: case 0xDE: case 0xDF:
                exec_x87(cpu, op, &ip, seg_fs);
                break;
            case 0xE0: case 0xE1: case 0xE2: { /* LOOPNE / LOOPE / LOOP */
                int8_t rel = (int8_t)hm2_r8(cpu, ip++);
                cpu->ecx--;
                bool take = (cpu->ecx != 0);
                if (op == 0xE0) take = take && !cpu->zf;
                else if (op == 0xE1) take = take && cpu->zf;
                if (take) ip += (uint32_t)(int32_t)rel;
                break;
            }
            case 0xE3: { /* JECXZ */
                int8_t rel = (int8_t)hm2_r8(cpu, ip++);
                if ((opsz16 ? cpu->cx : cpu->ecx) == 0) ip += (uint32_t)(int32_t)rel;
                break;
            }
            case 0xE8: { /* CALL rel32 */
                int32_t rel = (int32_t)hm2_r32(cpu, ip);
                ip += 4;
                uint32_t target = ip + (uint32_t)rel;
                if (__builtin_expect(g_hm2_mod_hook_count != 0u, 0)) {
                    hm2_push32(cpu, ip);
                    cpu->eip = target;
                    if (hm2_mod_dispatch_hook(cpu, target)) {
                        ip = cpu->eip;
                        cpu->calls_dispatched++;
                        break;
                    }
                    cpu->esp += 4u;
                }
                if (__builtin_expect(native_fast_call(cpu, mem, target), 0)) {
                    cpu->calls_dispatched++;
                    break;
                }
                if (__builtin_expect(g_hm2_recomp_count != 0, 0)) {
                    Hm2RecompFn fn = hm2_rt_lookup_recomp(target);
                    if (__builtin_expect(fn != NULL, 0)) {
                        hm2_push32(cpu, ip);
                        ip = target;
#ifdef HM2_USE_ASYNCIFY
                        goto burst_exit;
#else
                        cpu->eip = target;
                        cpu->calls_dispatched++;
                        fn(cpu);
                        ip = cpu->eip;
                        break;
#endif
                    }
                }
                hm2_push32(cpu, ip);
                ip = target;
                cpu->calls_dispatched++;
                if (__builtin_expect(g_prof_enabled && target < HM2_THUNK_BASE, 0)) {
                    if (g_prof_cdepth < 64u) g_prof_cstack[g_prof_cdepth] = target;
                    g_prof_cdepth++;
                }
                break;
            }
            case 0xE9: { /* JMP rel32 */
                int32_t rel = (int32_t)hm2_r32(cpu, ip);
                ip += 4;
                ip = ip + (uint32_t)rel;
                if (__builtin_expect(g_hm2_recomp_count != 0, 0) && ip < HM2_THUNK_BASE && ip != skip_recomp_va) {
                    Hm2RecompFn fn = hm2_rt_lookup_recomp(ip);
                    if (fn) {
#ifdef HM2_USE_ASYNCIFY
                        goto burst_exit;
#else
                        cpu->eip = ip;
                        cpu->calls_dispatched++;
                        fn(cpu);
                        ip = cpu->eip;
#endif
                    }
                }
                break;
            }
            case 0xEB: { /* JMP rel8 */
                int8_t rel = (int8_t)hm2_r8(cpu, ip++);
                ip += (uint32_t)(int32_t)rel;
                break;
            }
            case 0xF5: cpu->cf ^= 1u; break;
            case 0xF8: cpu->cf = 0; break;
            case 0xF9: cpu->cf = 1; break;
            case 0xFC: cpu->df = 0; break;
            case 0xFD: cpu->df = 1; break;
            case 0xF6: case 0xF7: { /* Grp3: TEST, NOT, NEG, MUL, IMUL, DIV, IDIV */
                int bits = (op == 0xF6) ? 8 : wbits;
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t v = rm_read(cpu, mod, rm, ea, bits);
                switch (reg) {
                    case 0: case 1: {
                        uint32_t im = (bits == 8) ? hm2_r8(cpu, ip++) : (opsz16 ? hm2_r16(cpu, ip) : hm2_r32(cpu, ip));
                        if (bits == 16) ip += 2; else if (bits == 32) ip += 4;
                        (void)alu_op(cpu, 4, v, im, bits);
                        break;
                    }
                    case 2: /* NOT */
                        rm_write(cpu, mod, rm, ea, ~v, bits);
                        break;
                    case 3: { /* NEG */
                        uint32_t r = alu_op(cpu, 5, 0, v, bits);
                        cpu->cf = (v != 0);
                        rm_write(cpu, mod, rm, ea, r, bits);
                        break;
                    }
                    case 4: { /* MUL unsigned */
                        if (bits == 8) {
                            uint16_t p = (uint16_t)cpu->al * (uint16_t)v;
                            cpu->ax = p;
                            cpu->cf = cpu->of = ((p >> 8) != 0);
                        } else if (bits == 16) {
                            uint32_t p = (uint32_t)cpu->ax * (uint32_t)v;
                            cpu->ax = (uint16_t)p; cpu->dx = (uint16_t)(p >> 16);
                            cpu->cf = cpu->of = (cpu->dx != 0);
                        } else {
                            uint64_t p = (uint64_t)cpu->eax * (uint64_t)v;
                            cpu->eax = (uint32_t)p; cpu->edx = (uint32_t)(p >> 32);
                            cpu->cf = cpu->of = (cpu->edx != 0);
                        }
                        break;
                    }
                    case 5: { /* IMUL signed */
                        if (bits == 8) {
                            int16_t p = (int16_t)(int8_t)cpu->al * (int16_t)(int8_t)v;
                            cpu->ax = (uint16_t)p;
                            cpu->cf = cpu->of = (p < -128 || p > 127);
                        } else if (bits == 16) {
                            int32_t p = (int32_t)(int16_t)cpu->ax * (int32_t)(int16_t)v;
                            cpu->ax = (uint16_t)p; cpu->dx = (uint16_t)((uint32_t)p >> 16);
                            cpu->cf = cpu->of = (p < -32768 || p > 32767);
                        } else {
                            int64_t p = (int64_t)(int32_t)cpu->eax * (int64_t)(int32_t)v;
                            cpu->eax = (uint32_t)p; cpu->edx = (uint32_t)((uint64_t)p >> 32);
                            cpu->cf = cpu->of = (p < INT32_MIN || p > INT32_MAX);
                        }
                        break;
                    }
                    case 6: { /* DIV unsigned */
                        if (v == 0) break;
                        if (bits == 8) {
                            uint16_t num = cpu->ax;
                            cpu->al = (uint8_t)(num / v);
                            cpu->ah = (uint8_t)(num % v);
                        } else if (bits == 16) {
                            uint32_t num = ((uint32_t)cpu->dx << 16) | cpu->ax;
                            cpu->ax = (uint16_t)(num / v);
                            cpu->dx = (uint16_t)(num % v);
                        } else {
                            uint64_t num = ((uint64_t)cpu->edx << 32) | cpu->eax;
                            cpu->eax = (uint32_t)(num / v);
                            cpu->edx = (uint32_t)(num % v);
                        }
                        break;
                    }
                    case 7: { /* IDIV signed */
                        if (v == 0) break;
                        if (bits == 8) {
                            int16_t num = (int16_t)cpu->ax, den = (int8_t)v;
                            cpu->al = (uint8_t)(int8_t)(num / den);
                            cpu->ah = (uint8_t)(int8_t)(num % den);
                        } else if (bits == 16) {
                            int32_t num = (int32_t)(((uint32_t)cpu->dx << 16) | cpu->ax), den = (int16_t)v;
                            cpu->ax = (uint16_t)(int16_t)(num / den);
                            cpu->dx = (uint16_t)(int16_t)(num % den);
                        } else {
                            int64_t num = (int64_t)(((uint64_t)cpu->edx << 32) | cpu->eax), den = (int32_t)v;
                            cpu->eax = (uint32_t)(int32_t)(num / den);
                            cpu->edx = (uint32_t)(int32_t)(num % den);
                        }
                        break;
                    }
                }
                break;
            }
            case 0xFE: { /* INC / DEC r/m8 */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint8_t saved_cf = cpu->cf;
                uint32_t v = rm_read(cpu, mod, rm, ea, 8);
                uint32_t r = alu_op(cpu, (reg == 0) ? 0 : 5, v, 1, 8);
                cpu->cf = saved_cf;
                rm_write(cpu, mod, rm, ea, r, 8);
                break;
            }
            case 0xFF: { /* Grp5: INC, DEC, CALL rm, JMP rm, PUSH rm */
                int reg, mod, rm; uint32_t ea;
                decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                uint32_t v = rm_read(cpu, mod, rm, ea, wbits);
                switch (reg) {
                    case 0: case 1: {
                        uint8_t saved_cf = cpu->cf;
                        uint32_t r = alu_op(cpu, (reg == 0) ? 0 : 5, v, 1, wbits);
                        cpu->cf = saved_cf;
                        rm_write(cpu, mod, rm, ea, r, wbits);
                        break;
                    }
                    case 2: /* CALL r/m32 */
                        if (__builtin_expect(g_hm2_mod_hook_count != 0u && v < HM2_THUNK_BASE, 0)) {
                            hm2_push32(cpu, ip);
                            cpu->eip = v;
                            if (hm2_mod_dispatch_hook(cpu, v)) {
                                ip = cpu->eip;
                                cpu->calls_dispatched++;
                                break;
                            }
                            cpu->esp += 4u;
                        }
                        if (__builtin_expect(native_fast_call(cpu, mem, v), 0)) {
                            cpu->calls_dispatched++;
                            break;
                        }
                        if (__builtin_expect(g_hm2_recomp_count != 0 && v < HM2_THUNK_BASE, 0)) {
                            Hm2RecompFn fn = hm2_rt_lookup_recomp(v);
                            if (__builtin_expect(fn != NULL, 0)) {
                                hm2_push32(cpu, ip);
                                ip = v;
#ifdef HM2_USE_ASYNCIFY
                                goto burst_exit;
#else
                                cpu->eip = v;
                                cpu->calls_dispatched++;
                                fn(cpu);
                                ip = cpu->eip;
                                break;
#endif
                            }
                        }
                        hm2_push32(cpu, ip);
                        ip = v;
                        cpu->calls_dispatched++;
                        if (__builtin_expect(g_prof_enabled && v < HM2_THUNK_BASE, 0)) {
                            if (g_prof_cdepth < 64u) g_prof_cstack[g_prof_cdepth] = v;
                            g_prof_cdepth++;
                        }
                        break;
                    case 4: /* JMP r/m32 */
                        ip = v;
                        if (__builtin_expect(g_hm2_recomp_count != 0, 0) && ip < HM2_THUNK_BASE && ip != skip_recomp_va) {
                            Hm2RecompFn fn = hm2_rt_lookup_recomp(ip);
                            if (fn) {
#ifdef HM2_USE_ASYNCIFY
                                goto burst_exit;
#else
                                cpu->eip = ip;
                                cpu->calls_dispatched++;
                                fn(cpu);
                                ip = cpu->eip;
#endif
                            }
                        }
                        break;
                    case 6: /* PUSH r/m16/32 */
                        if (opsz16) hm2_push16(cpu, (uint16_t)v);
                        else        hm2_push32(cpu, v);
                        break;
                }
                break;
            }
            case 0x0F: { /* Two-byte opcodes */
                uint8_t op2 = hm2_r8(cpu, ip++);
                if (op2 >= 0x80 && op2 <= 0x8F) { /* Jcc rel32 */
                    int32_t rel = (int32_t)hm2_r32(cpu, ip); ip += 4;
                    if (eval_cc(cpu, op2 - 0x80)) ip += (uint32_t)rel;
                } else if (op2 >= 0x90 && op2 <= 0x9F) { /* SETcc r/m8 */
                    int reg, mod, rm; uint32_t ea;
                    decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                    rm_write(cpu, mod, rm, ea, eval_cc(cpu, op2 - 0x90) ? 1u : 0u, 8);
                } else if (op2 >= 0x40 && op2 <= 0x4F) { /* CMOVcc */
                    int reg, mod, rm; uint32_t ea;
                    decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                    uint32_t v = rm_read(cpu, mod, rm, ea, wbits);
                    if (eval_cc(cpu, op2 - 0x40)) {
                        if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)v;
                        else *reg32_ptr(cpu, reg) = v;
                    }
                } else if (op2 >= 0xC8 && op2 <= 0xCF) { /* BSWAP r32 */
                    uint32_t *rp = reg32_ptr(cpu, op2 - 0xC8);
                    uint32_t x = *rp;
                    *rp = ((x >> 24) & 0xFFu) | ((x >> 8) & 0xFF00u) | ((x << 8) & 0xFF0000u) | ((x << 24) & 0xFF000000u);
                } else switch (op2) {
                    case 0x31: { /* RDTSC */
                        uint64_t tsc = cpu->instructions_retired * 12ULL;
                        cpu->eax = (uint32_t)tsc;
                        cpu->edx = (uint32_t)(tsc >> 32);
                        break;
                    }
                    case 0xA2: { /* CPUID */
                        if (cpu->eax == 0) {
                            cpu->eax = 1u;
                            cpu->ebx = 0x756E6547u; /* "Genu" */
                            cpu->edx = 0x49656E69u; /* "ineI" */
                            cpu->ecx = 0x6C65746Eu; /* "ntel" */
                        } else {
                            cpu->eax = 0x00000680u;
                            cpu->ebx = 0u;
                            cpu->ecx = 0u;
                            cpu->edx = 0x00008011u; /* FPU + TSC + CMOV (pure x87, no SSE) */
                        }
                        break;
                    }
                    case 0xAF: { /* IMUL r, r/m */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        if (opsz16) {
                            int32_t p = (int32_t)(int16_t)*reg16_ptr(cpu, reg) * (int32_t)(int16_t)rm_read(cpu, mod, rm, ea, 16);
                            *reg16_ptr(cpu, reg) = (uint16_t)p;
                            cpu->cf = cpu->of = (p < -32768 || p > 32767);
                        } else {
                            int64_t p = (int64_t)(int32_t)*reg32_ptr(cpu, reg) * (int64_t)(int32_t)rm_read(cpu, mod, rm, ea, 32);
                            *reg32_ptr(cpu, reg) = (uint32_t)p;
                            cpu->cf = cpu->of = (p < INT32_MIN || p > INT32_MAX);
                        }
                        break;
                    }
                    case 0xB6: { /* MOVZX r16/32, r/m8 */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint32_t v = rm_read(cpu, mod, rm, ea, 8);
                        if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)v;
                        else *reg32_ptr(cpu, reg) = v;
                        break;
                    }
                    case 0xB7: { /* MOVZX r32, r/m16 */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        *reg32_ptr(cpu, reg) = rm_read(cpu, mod, rm, ea, 16);
                        break;
                    }
                    case 0xBE: { /* MOVSX r16/32, r/m8 */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        int32_t sv = (int8_t)rm_read(cpu, mod, rm, ea, 8);
                        if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)(int16_t)sv;
                        else *reg32_ptr(cpu, reg) = (uint32_t)sv;
                        break;
                    }
                    case 0xBF: { /* MOVSX r32, r/m16 */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        *reg32_ptr(cpu, reg) = (uint32_t)(int32_t)(int16_t)rm_read(cpu, mod, rm, ea, 16);
                        break;
                    }
                    case 0xA4: case 0xA5: { /* SHLD r/m, r, imm8/CL */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint8_t cnt = ((op2 == 0xA4) ? hm2_r8(cpu, ip++) : cpu->cl) & 31u;
                        if (cnt) {
                            uint32_t dst = rm_read(cpu, mod, rm, ea, 32);
                            uint32_t src = *reg32_ptr(cpu, reg);
                            cpu->cf = (dst >> (32 - cnt)) & 1u;
                            uint32_t res = (dst << cnt) | (src >> (32 - cnt));
                            rm_write(cpu, mod, rm, ea, res, 32);
                            set_szp(cpu, res, 32);
                        }
                        break;
                    }
                    case 0xAC: case 0xAD: { /* SHRD r/m, r, imm8/CL */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint8_t cnt = ((op2 == 0xAC) ? hm2_r8(cpu, ip++) : cpu->cl) & 31u;
                        if (cnt) {
                            uint32_t dst = rm_read(cpu, mod, rm, ea, 32);
                            uint32_t src = *reg32_ptr(cpu, reg);
                            cpu->cf = (dst >> (cnt - 1)) & 1u;
                            uint32_t res = (dst >> cnt) | (src << (32 - cnt));
                            rm_write(cpu, mod, rm, ea, res, 32);
                            set_szp(cpu, res, 32);
                        }
                        break;
                    }
                    case 0xA3: case 0xAB: case 0xB3: case 0xBB: { /* BT, BTS, BTR, BTC r/m, r */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        int32_t bit = (int32_t)*reg32_ptr(cpu, reg);
                        if (mod == 3) {
                            uint32_t v = *reg32_ptr(cpu, rm);
                            uint32_t m = 1u << (bit & 31);
                            cpu->cf = (v & m) != 0;
                            if (op2 == 0xAB) *reg32_ptr(cpu, rm) = v | m;
                            else if (op2 == 0xB3) *reg32_ptr(cpu, rm) = v & ~m;
                            else if (op2 == 0xBB) *reg32_ptr(cpu, rm) = v ^ m;
                        } else {
                            uint32_t addr = ea + (uint32_t)((bit >> 5) * 4);
                            uint32_t v = hm2_r32(cpu, addr);
                            uint32_t m = 1u << (bit & 31);
                            cpu->cf = (v & m) != 0;
                            if (op2 == 0xAB) hm2_w32(cpu, addr, v | m);
                            else if (op2 == 0xB3) hm2_w32(cpu, addr, v & ~m);
                            else if (op2 == 0xBB) hm2_w32(cpu, addr, v ^ m);
                        }
                        break;
                    }
                    case 0xBA: { /* BT/BTS/BTR/BTC r/m, imm8 */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint8_t bit = hm2_r8(cpu, ip++) & 31u;
                        uint32_t v = rm_read(cpu, mod, rm, ea, wbits);
                        uint32_t m = 1u << bit;
                        cpu->cf = (v & m) != 0;
                        if (reg == 5) rm_write(cpu, mod, rm, ea, v | m, wbits);
                        else if (reg == 6) rm_write(cpu, mod, rm, ea, v & ~m, wbits);
                        else if (reg == 7) rm_write(cpu, mod, rm, ea, v ^ m, wbits);
                        break;
                    }
                    case 0xBC: case 0xBD: { /* BSF / BSR */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint32_t v = rm_read(cpu, mod, rm, ea, wbits);
                        if (v == 0) {
                            cpu->zf = 1;
                        } else {
                            cpu->zf = 0;
                            uint32_t idx = (op2 == 0xBC) ? (uint32_t)__builtin_ctz(v) : (uint32_t)(31 - __builtin_clz(v));
                            if (opsz16) *reg16_ptr(cpu, reg) = (uint16_t)idx;
                            else *reg32_ptr(cpu, reg) = idx;
                        }
                        break;
                    }
                    case 0xB0: case 0xB1: { /* CMPXCHG */
                        int bits = (op2 == 0xB0) ? 8 : wbits;
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint32_t dst = rm_read(cpu, mod, rm, ea, bits);
                        uint32_t acc = (bits == 8) ? cpu->al : ((bits == 16) ? cpu->ax : cpu->eax);
                        (void)alu_op(cpu, 7, acc, dst, bits);
                        if (cpu->zf) {
                            uint32_t src = (bits == 8) ? *reg8_ptr(cpu, reg) : ((bits == 16) ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg));
                            rm_write(cpu, mod, rm, ea, src, bits);
                        } else {
                            if (bits == 8) cpu->al = (uint8_t)dst;
                            else if (bits == 16) cpu->ax = (uint16_t)dst;
                            else cpu->eax = dst;
                        }
                        break;
                    }
                    case 0xC0: case 0xC1: { /* XADD */
                        int bits = (op2 == 0xC0) ? 8 : wbits;
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        uint32_t a = rm_read(cpu, mod, rm, ea, bits);
                        uint32_t b = (bits == 8) ? *reg8_ptr(cpu, reg) : ((bits == 16) ? *reg16_ptr(cpu, reg) : *reg32_ptr(cpu, reg));
                        uint32_t s = alu_op(cpu, 0, a, b, bits);
                        rm_write(cpu, mod, rm, ea, s, bits);
                        if (bits == 8) *reg8_ptr(cpu, reg) = (uint8_t)a;
                        else if (bits == 16) *reg16_ptr(cpu, reg) = (uint16_t)a;
                        else *reg32_ptr(cpu, reg) = a;
                        break;
                    }
                    case 0x18: { /* PREFETCH */
                        int reg, mod, rm; uint32_t ea;
                        decode_modrm(cpu, &ip, seg_fs, &reg, &mod, &rm, &ea);
                        break;
                    }
                    default:
                        cpu->eip = ip;
                        *out_unhandled = 0x20000u | (uint32_t)op2;
                        cpu->halted = true;
                        goto burst_exit;
                }
                break;
            }
            default:
                cpu->eip = ip;
                *out_unhandled = 0x10000u | (uint32_t)op;
                cpu->halted = true;
                goto burst_exit;
        }
    }
burst_exit:
    *out_executed = executed;
    return ip;
}

void hm2_x86_run_to_ret(Hm2CpuState * __restrict cpu, uint32_t start_eip, uint32_t ret_va, uint32_t call_esp, uint32_t skip_recomp_va) {
    uint32_t ip = start_eip;
    cpu->eip = ip;
    uint8_t * __restrict const mem = cpu->mem_base;
    const uint64_t budget = cpu->step_budget;
    int32_t batch = 4096;

    while (!cpu->halted) {
        if (__builtin_expect(ip == ret_va && cpu->esp > call_esp, 0)) {
            cpu->eip = ip;
            return;
        }
        if (__builtin_expect(ip >= HM2_THUNK_BASE, 0)) {
            cpu->eip = ip;
            hm2_rt_dispatch_thunk(cpu, ip);
            ip = cpu->eip;
            continue;
        }
        if (__builtin_expect(ip < 0x00400000u || ip >= (uint32_t)(HM2_ARENA_SIZE - 16u), 0)) {
            cpu->eip = ip;
            snprintf(cpu->last_symbol, sizeof(cpu->last_symbol), "oob_eip_%08X", ip);
            cpu->halted = true;
            return;
        }
        if (__builtin_expect(g_hm2_recomp_count != 0, 0) && ip != skip_recomp_va) {
            Hm2RecompFn fn = hm2_rt_lookup_recomp(ip);
            if (__builtin_expect(fn != NULL, 0)) {
                cpu->eip = ip;
                cpu->calls_dispatched++;
                fn(cpu);
                ip = cpu->eip;
                continue;
            }
        }

        int32_t executed = 0;
        uint32_t unhandled = 0u;
        int32_t burst_limit = (budget != 0) ? batch : 16384;
        ip = hm2_x86_exec_burst(cpu, mem, ip, ret_va, call_esp, skip_recomp_va, burst_limit, &executed, &unhandled);
        if (__builtin_expect(unhandled != 0u, 0)) {
            if (unhandled & 0x20000u)
                snprintf(cpu->last_symbol, sizeof(cpu->last_symbol), "unhandled_0F_%02X_at_%08X", unhandled & 0xFFu, cpu->eip);
            else
                snprintf(cpu->last_symbol, sizeof(cpu->last_symbol), "unhandled_%02X_at_%08X", unhandled & 0xFFu, cpu->eip);
            return;
        }

        if (__builtin_expect(budget != 0, 0)) {
            batch -= executed;
            if (__builtin_expect(batch <= 0, 0)) {
                cpu->instructions_retired += (uint64_t)(4096 - batch);
                batch = 4096;
                if (cpu->instructions_retired >= budget) {
                    cpu->eip = ip;
                    cpu->halted = true;
                    return;
                }
                if (g_prof_enabled && cpu->instructions_retired >= 300000000ULL) {
                    uint32_t blk = ip & ~63u;
                    uint32_t h = (blk * 2654435761u) >> 16;
                    for (int probe = 0; probe < 16; ++probe) {
                        uint32_t idx = (h + (uint32_t)probe) & (PROF_BUCKETS - 1u);
                        if (g_prof_eip_key[idx] == blk || g_prof_eip_cnt[idx] == 0) {
                            g_prof_eip_key[idx] = blk;
                            g_prof_eip_cnt[idx]++;
                            break;
                        }
                    }
                    if (g_prof_cdepth > 0) {
                        uint32_t top_i = (g_prof_cdepth < 64u) ? (g_prof_cdepth - 1u) : 63u;
                        prof_record_fn(g_prof_fn_key, g_prof_fn_self, g_prof_cstack[top_i]);
                        for (uint32_t d = 0; d <= top_i; ++d) {
                            bool dup = false;
                            for (uint32_t k = 0; k < d; ++k) if (g_prof_cstack[k] == g_prof_cstack[d]) { dup = true; break; }
                            if (!dup) prof_record_fn(g_prof_fn_key, g_prof_fn_incl, g_prof_cstack[d]);
                        }
                    }
                }
            }
        }
#ifdef HM2_USE_ASYNCIFY
        else {
            g_wasm_yield_cnt += (uint32_t)executed;
            if (__builtin_expect(g_wasm_yield_cnt >= 0x40000u, 0)) {
                g_wasm_yield_cnt &= 0x3FFFFu;
                static double s_last_aud_ms   = 0.0;
                static double s_last_coop_ms  = 0.0;
                extern void     hm2_pump_audio_and_threads(void);
                extern void     hm2_step_coop_threads(void);
                double now_ms = emscripten_get_now();
                if (now_ms - s_last_aud_ms >= 5.0) {
                    s_last_aud_ms = now_ms;
                    hm2_pump_audio_and_threads();
                }
                if (now_ms - s_last_coop_ms >= 16.0) {
                    s_last_coop_ms = now_ms;
                    hm2_step_coop_threads();
                }
            }
        }
#endif
    }
    cpu->eip = ip;
}

void hm2_x86_run_until_sentinel(Hm2CpuState * __restrict cpu, uint32_t start_eip, uint32_t sentinel_ret_va) {
    hm2_x86_run_to_ret(cpu, start_eip, sentinel_ret_va, 0u, 0u);
}
