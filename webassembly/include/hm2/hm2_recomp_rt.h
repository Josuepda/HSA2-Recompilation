/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_RECOMP_RT_H
#define HM2_RECOMP_RT_H

#include "hm2_types.h"
#include "hm2_platform.h"
#include "hm2_config.h"
#include "hm2_vfs.h"
#include "hm2_i18n.h"
#include <string.h>

#ifdef __EMSCRIPTEN__
#ifdef HM2_LOW_RAM
/* Low-RAM Mobile Arena (384 MB contiguous): RenderOpenGL.dll @ 0x10000000 + 88 MB guest heap @ 0x11000000..0x16800000 */
#define HM2_ARENA_SIZE        0x18000000ULL
#define HM2_TEB32_VA          0x00100000U
#define HM2_STACK32_BASE      0x01000000U
#define HM2_STACK32_SIZE      0x00200000U    /* 2 MB x86 stack per thread */
#define HM2_HEAP32_BASE       0x11000000U    /* 88 MB guest heap above native RenderOpenGL.dll (0x10000000) */
#define HM2_HEAP32_LIMIT      0x16800000U
#define HM2_WORKER_STACK_BASE 0x16800000U    /* 16 MB cooperative worker stacks */
#define HM2_COM_VTABLE_BASE   0x17800000U    /* 8 MB COM vtables & objects */
#else
/* Compact wasm32 Virtual Arena (512 MB contiguous): RenderOpenGL.dll @ native 0x10000000 + 224 MB guest heap @ 0x11000000..0x1F000000 */
#define HM2_ARENA_SIZE        0x20000000ULL
#define HM2_TEB32_VA          0x00100000U
#define HM2_STACK32_BASE      0x01000000U
#define HM2_STACK32_SIZE      0x00200000U    /* 2 MB x86 stack per thread */
#define HM2_HEAP32_BASE       0x11000000U    /* 224 MB guest heap above native RenderOpenGL.dll (0x10000000) */
#define HM2_HEAP32_LIMIT      0x1F000000U
#define HM2_WORKER_STACK_BASE 0x1F000000U    /* 12 MB cooperative worker stacks */
#define HM2_COM_VTABLE_BASE   0x1FC00000U    /* 4 MB COM vtables & objects */
#endif
#else
#define HM2_ARENA_SIZE        0x100000000ULL /* 4 GB virtual address space */
#define HM2_TEB32_VA          0x00100000U
#define HM2_STACK32_BASE      0x01000000U
#define HM2_STACK32_SIZE      0x00200000U    /* 2 MB x86 stack per thread */
#define HM2_HEAP32_BASE       0x02000000U
#define HM2_HEAP32_LIMIT      0x68000000U
#define HM2_WORKER_STACK_BASE 0x68000000U
#define HM2_COM_VTABLE_BASE   0x6E000000U
#endif
#define HM2_THUNK_BASE        0xF0000000U
#define HM2_SENTINEL_RET_VA   0xF0FFFFF0U

typedef struct Hm2CpuState Hm2CpuState;
typedef void (*Hm2RecompFn)(Hm2CpuState *cpu);

struct Hm2CpuState {
    uint8_t *mem_base;   /* Shared 4 GB VirtualAlloc arena base */
    uint32_t teb32_va;   /* Per-thread 32-bit FS: segment base (NT_TIB) */
    int      thread_id;

    /* General-purpose 32-bit x86 registers (contiguous gpr[8] for branchless indexing!) */
    union {
        uint32_t gpr[8];
        struct {
            union { uint32_t eax; uint16_t ax; struct { uint8_t al, ah; }; };
            union { uint32_t ecx; uint16_t cx; struct { uint8_t cl, ch; }; };
            union { uint32_t edx; uint16_t dx; struct { uint8_t dl, dh; }; };
            union { uint32_t ebx; uint16_t bx; struct { uint8_t bl, bh; }; };
            union { uint32_t esp; uint16_t sp; };
            union { uint32_t ebp; uint16_t bp; };
            union { uint32_t esi; uint16_t si; };
            union { uint32_t edi; uint16_t di; };
        };
    };
    uint32_t eip;

    /* Exact x86 status flags */
    uint8_t cf, pf, af, zf, sf, of, df;

    /* x87 FPU 8-register stack */
    double   fpu_st[8];
    int      fpu_top;
    uint16_t fpu_sw;
    uint16_t fpu_cw;

    /* Telemetry & execution control */
    uint64_t instructions_retired;
    uint64_t calls_dispatched;
    uint64_t thunks_invoked;
    uint64_t step_budget; /* 0 = unlimited (full game loop) */
    bool     halted;
    int      exit_code;
    char     last_symbol[128];
    char     last_thunk[128];
    const char *last_thunk_ptr; /* Zero-overhead hot-path pointer to last thunk name */
    const char *boot_scene_override; /* Optional CLI --boot-scene override for automated tests */

    /* Runtime Context */
    Hm2Config *cfg;
    Hm2Vfs    *vfs;
    Hm2I18n   *i18n;
};

/* Strict-aliasing-safe guest arena memory accessors (C11 memcpy compiles to single mov/movss/movsd). */
#ifdef __EMSCRIPTEN__
/* Branchless WASM i32.lt_u + select: mirrors Win64 VEH zero-page behavior on wild guest reads/writes without trapping! */
#define HM2_OOB_ZERO_VA  ((uint32_t)(HM2_ARENA_SIZE - 0x80U))
#define HM2_OOB_SINK_VA  ((uint32_t)(HM2_ARENA_SIZE - 0x40U))
#define HM2_SAFE_RVA(a)  (__builtin_expect((uint32_t)(a) < (uint32_t)(HM2_ARENA_SIZE - 16u), 1) ? (uint32_t)(a) : HM2_OOB_ZERO_VA)
#define HM2_SAFE_WVA(a)  (__builtin_expect((uint32_t)(a) < (uint32_t)(HM2_ARENA_SIZE - 16u), 1) ? (uint32_t)(a) : HM2_OOB_SINK_VA)
#else
#define HM2_SAFE_RVA(a)  ((uint32_t)(a))
#define HM2_SAFE_WVA(a)  ((uint32_t)(a))
#endif

static inline uint8_t  hm2_r8 (Hm2CpuState *c, uint32_t a) { return c->mem_base[HM2_SAFE_RVA(a)]; }
static inline uint16_t hm2_r16(Hm2CpuState *c, uint32_t a) { uint16_t v; memcpy(&v, c->mem_base + HM2_SAFE_RVA(a), sizeof(v)); return v; }
static inline uint32_t hm2_r32(Hm2CpuState *c, uint32_t a) { uint32_t v; memcpy(&v, c->mem_base + HM2_SAFE_RVA(a), sizeof(v)); return v; }
static inline uint64_t hm2_r64(Hm2CpuState *c, uint32_t a) { uint64_t v; memcpy(&v, c->mem_base + HM2_SAFE_RVA(a), sizeof(v)); return v; }
static inline float    hm2_rf32(Hm2CpuState *c, uint32_t a){ float    v; memcpy(&v, c->mem_base + HM2_SAFE_RVA(a), sizeof(v)); return v; }
static inline double   hm2_rf64(Hm2CpuState *c, uint32_t a){ double   v; memcpy(&v, c->mem_base + HM2_SAFE_RVA(a), sizeof(v)); return v; }

static inline void hm2_w8 (Hm2CpuState *c, uint32_t a, uint8_t  v) { c->mem_base[HM2_SAFE_WVA(a)] = v; }
static inline void hm2_w16(Hm2CpuState *c, uint32_t a, uint16_t v) { memcpy(c->mem_base + HM2_SAFE_WVA(a), &v, sizeof(v)); }
static inline void hm2_w32(Hm2CpuState *c, uint32_t a, uint32_t v) { memcpy(c->mem_base + HM2_SAFE_WVA(a), &v, sizeof(v)); }
static inline void hm2_w64(Hm2CpuState *c, uint32_t a, uint64_t v) { memcpy(c->mem_base + HM2_SAFE_WVA(a), &v, sizeof(v)); }
static inline void hm2_wf32(Hm2CpuState *c, uint32_t a, float   v) { memcpy(c->mem_base + HM2_SAFE_WVA(a), &v, sizeof(v)); }
static inline void hm2_wf64(Hm2CpuState *c, uint32_t a, double  v) { memcpy(c->mem_base + HM2_SAFE_WVA(a), &v, sizeof(v)); }

static inline void hm2_push32(Hm2CpuState *c, uint32_t v) {
    c->esp -= 4;
    hm2_w32(c, c->esp, v);
}
static inline uint32_t hm2_pop32(Hm2CpuState *c) {
    uint32_t v = hm2_r32(c, c->esp);
    c->esp += 4;
    return v;
}
static inline void hm2_push16(Hm2CpuState *c, uint16_t v) {
    c->esp -= 2;
    hm2_w16(c, c->esp, v);
}
static inline uint16_t hm2_pop16(Hm2CpuState *c) {
    uint16_t v = hm2_r16(c, c->esp);
    c->esp += 2;
    return v;
}

static inline void hm2_fpu_push(Hm2CpuState *c, double v) {
    c->fpu_top = (c->fpu_top - 1) & 7;
    c->fpu_st[c->fpu_top] = v;
    c->fpu_sw = (uint16_t)((c->fpu_sw & ~(7u << 11)) | ((uint16_t)c->fpu_top << 11));
}
static inline double hm2_fpu_pop(Hm2CpuState *c) {
    double v = c->fpu_st[c->fpu_top];
    c->fpu_top = (c->fpu_top + 1) & 7;
    c->fpu_sw = (uint16_t)((c->fpu_sw & ~(7u << 11)) | ((uint16_t)c->fpu_top << 11));
    return v;
}
#define HM2_ST(c, idx) ((c)->fpu_st[((c)->fpu_top + (idx)) & 7])

typedef struct Hm2RecompEntry {
    uint32_t    va;
    const char *name;
    Hm2RecompFn fn;
} Hm2RecompEntry;

typedef struct Hm2ClassDescriptor {
    uint32_t    info_va;
    const char *class_name;
} Hm2ClassDescriptor;

extern const Hm2RecompEntry     g_hm2_recomp_table[];
extern const size_t             g_hm2_recomp_count;
extern const Hm2ClassDescriptor g_hm2_classes[];
extern const size_t             g_hm2_class_count;

#define HM2_RECOMP_HASH_SIZE 65536u
#define HM2_RECOMP_HASH_MASK (HM2_RECOMP_HASH_SIZE - 1u)
extern uint32_t    g_hm2_recomp_hash_va[HM2_RECOMP_HASH_SIZE];
extern Hm2RecompFn g_hm2_recomp_hash_fn[HM2_RECOMP_HASH_SIZE];

static inline Hm2RecompFn hm2_rt_lookup_recomp(uint32_t va) {
    if (va == 0u) return NULL;
    uint32_t idx = (va * 0x9E3779B1u) >> 16;
    for (;;) {
        uint32_t k = g_hm2_recomp_hash_va[idx];
        if (k == va) return g_hm2_recomp_hash_fn[idx];
        if (k == 0u) return NULL;
        idx = (idx + 1u) & HM2_RECOMP_HASH_MASK;
    }
}

/* Complete C11 x86 + x87 Execution Engine (src/recomp/hm2_x86_core.c) */
void     hm2_x86_run_until_sentinel(Hm2CpuState *cpu, uint32_t start_eip, uint32_t sentinel_ret_va);
void     hm2_x86_run_to_ret(Hm2CpuState *cpu, uint32_t start_eip, uint32_t ret_va, uint32_t call_esp, uint32_t skip_recomp_va);
uint32_t hm2_x86_pack_eflags(const Hm2CpuState *c);
void     hm2_x86_unpack_eflags(Hm2CpuState *c, uint32_t fl);

/* Runtime, PE32 Loader & Win32/DX/GL Thunk Bridge (src/bridge/) */
bool     hm2_rt_init(Hm2CpuState *cpu, Hm2Config *cfg, Hm2Vfs *vfs, Hm2I18n *i18n);
void     hm2_rt_shutdown(Hm2CpuState *cpu);
uint32_t hm2_rt_arena_alloc(Hm2CpuState *cpu, uint32_t size);
void     hm2_rt_arena_free(uint32_t ptr);
uint32_t hm2_rt_arena_realloc(Hm2CpuState *cpu, uint32_t old_ptr, uint32_t new_size);
uint32_t hm2_rt_arena_msize(Hm2CpuState *cpu, uint32_t ptr);
void     hm2_rt_arena_get_stats(uint32_t *out_bump_bytes, uint32_t *out_live_bytes);
uint32_t hm2_rt_load_pe_dll(Hm2CpuState *cpu, const char *dll_name, bool run_dllmain);
uint32_t hm2_rt_get_proc_address(Hm2CpuState *cpu, uint32_t mod_base, const char *proc_name_or_ord, bool is_ord);
uint32_t hm2_rt_register_thunk(const char *full_name);
void     hm2_rt_dispatch_thunk(Hm2CpuState *cpu, uint32_t thunk_va);
void     hm2_rt_call(Hm2CpuState *cpu, uint32_t target_va);
void     hm2_rt_tail_jmp(Hm2CpuState *cpu, uint32_t target_va, uint32_t entry_ret, uint32_t entry_esp);
void     hm2_rt_fallback_interp(Hm2CpuState *cpu, uint32_t ip, uint32_t entry_ret, uint32_t entry_esp, uint32_t skip_recomp_va);
uint32_t hm2_rt_invoke_stdcall_callback(Hm2CpuState *cpu, uint32_t fn_va, int argc, const uint32_t *args);
uint32_t hm2_rt_invoke_thiscall(Hm2CpuState *cpu, uint32_t fn_va, uint32_t this_va, int argc, const uint32_t *args);
void     hm2_mods_on_player_update(Hm2CpuState *cpu);

/* Mod SDK v2.0: reversible runtime function hooks & memory patches */
extern uint32_t g_hm2_mod_hook_count;
bool     hm2_mod_register_fn_hook(uint32_t fn_va, void (*hook)(void *cpu, uint32_t fn_va, void *ud), void *ud);
bool     hm2_mod_unregister_fn_hook(uint32_t fn_va);
void     hm2_mod_call_original_fn(Hm2CpuState *cpu, uint32_t fn_va);
bool     hm2_mod_dispatch_hook(Hm2CpuState *cpu, uint32_t fn_va);
bool     hm2_mod_patch_memory(Hm2CpuState *cpu, uint32_t va, const void *bytes, uint32_t len);
void     hm2_mod_revert_all_patches(uint8_t *mem_base);
void     hm2_mod_hooks_reset(void);
uint32_t hm2_rt_get_exe_entry_va(void);
int      hm2_rt_run_full_game(Hm2CpuState *cpu);

/* Multi-Version PE Byte-Signature Scanner & Dynamic Symbol Resolution (Fase 7) */
uint32_t hm2_rt_scan_bytes(const uint8_t *mem, uint32_t start_va, uint32_t size,
                           const uint8_t *pat, const uint8_t *mask, size_t len);
uint32_t hm2_rt_get_sys_interface_ptr_va(void);
uint32_t hm2_rt_get_geom_by_ref_fn_va(void);
uint32_t hm2_rt_get_string_set_text_va(void);
bool     hm2_rt_is_static_recomp_active(void);
void     hm2_x86_reset_hotspots(void);
void     hm2_x86_scan_module_hotspots(const uint8_t *mem, const char *mod_name,
                                      uint32_t text_va, uint32_t text_size);

#endif /* HM2_RECOMP_RT_H */
