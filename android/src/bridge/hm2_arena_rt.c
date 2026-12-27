/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_arena_rt.c — 4 GB Virtual Arena MMU, Free-List Heap, Multi-DLL PE32 Loader & Callback Bridge
 */

#include "hm2/hm2_recomp_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <signal.h>
#include <sys/mman.h>
#endif

uint32_t    g_hm2_recomp_hash_va[HM2_RECOMP_HASH_SIZE];
Hm2RecompFn g_hm2_recomp_hash_fn[HM2_RECOMP_HASH_SIZE];
static bool g_recomp_hash_ready    = false;
static bool g_static_recomp_active = false;

static uint32_t g_va_sys_interface_ptr  = 0u;
static uint32_t g_va_get_geom_by_ref_fn = 0u;
static uint32_t g_va_string_set_text    = 0u;

uint32_t hm2_rt_get_sys_interface_ptr_va(void)  { return g_va_sys_interface_ptr; }
uint32_t hm2_rt_get_geom_by_ref_fn_va(void)     { return g_va_get_geom_by_ref_fn; }
uint32_t hm2_rt_get_string_set_text_va(void)    { return g_va_string_set_text; }
bool     hm2_rt_is_static_recomp_active(void)   { return g_static_recomp_active; }

uint32_t hm2_rt_scan_bytes(const uint8_t *mem, uint32_t start_va, uint32_t size,
                           const uint8_t *pat, const uint8_t *mask, size_t len) {
    if (!mem || !pat || len == 0 || size < len) return 0u;
    const uint8_t *blob = mem + start_va;
    const uint32_t limit = size - (uint32_t)len;
    const uint8_t first = pat[0];
    const bool check_first = (!mask || mask[0] != 0u);
    for (uint32_t i = 0; i <= limit; ++i) {
        if (check_first && blob[i] != first) continue;
        bool ok = true;
        for (size_t j = 1; j < len; ++j) {
            if ((!mask || mask[j] != 0u) && blob[i + j] != pat[j]) {
                ok = false;
                break;
            }
        }
        if (ok) return start_va + i;
    }
    return 0u;
}

static void init_recomp_hash_table(bool enable_static_recomp) {
    memset(g_hm2_recomp_hash_va, 0, sizeof(g_hm2_recomp_hash_va));
    memset(g_hm2_recomp_hash_fn, 0, sizeof(g_hm2_recomp_hash_fn));
    g_static_recomp_active = enable_static_recomp;
    if (enable_static_recomp) {
        for (size_t i = 0; i < g_hm2_recomp_count; ++i) {
            uint32_t va = g_hm2_recomp_table[i].va;
            Hm2RecompFn fn = g_hm2_recomp_table[i].fn;
            if (!va || !fn) continue;
            uint32_t idx = (va * 0x9E3779B1u) >> 16;
            for (uint32_t p = 0; p < HM2_RECOMP_HASH_SIZE; ++p) {
                uint32_t slot = (idx + p) & HM2_RECOMP_HASH_MASK;
                if (g_hm2_recomp_hash_va[slot] == 0u || g_hm2_recomp_hash_va[slot] == va) {
                    g_hm2_recomp_hash_va[slot] = va;
                    g_hm2_recomp_hash_fn[slot] = fn;
                    break;
                }
            }
        }
    }
    g_recomp_hash_ready = true;
}

static void scan_loaded_pe_symbols(const uint8_t *arena_base, const uint8_t *raw_pe, uint32_t pe_off,
                                   uint32_t target_base, const char *mod_name, uint32_t entry_va) {
    if (!arena_base || !raw_pe || !mod_name) return;
    uint16_t num_sec  = *(const uint16_t *)(raw_pe + pe_off + 6);
    uint16_t opt_size = *(const uint16_t *)(raw_pe + pe_off + 20);
    uint32_t sec_off  = pe_off + 24u + opt_size;
    uint32_t text_va  = 0u, text_sz = 0u;
    for (uint16_t i = 0; i < num_sec; ++i) {
        const uint8_t *sh = raw_pe + sec_off + i * 40u;
        uint32_t vsize = *(const uint32_t *)(sh + 8);
        uint32_t vaddr = *(const uint32_t *)(sh + 12);
        uint32_t rsize = *(const uint32_t *)(sh + 16);
        uint32_t chars = *(const uint32_t *)(sh + 36);
        if (memcmp(sh, ".text", 5) == 0 || (text_va == 0u && (chars & 0x00000020u) != 0u)) {
            text_va = target_base + vaddr;
            text_sz = (rsize < vsize && rsize > 0u) ? rsize : vsize;
            if (memcmp(sh, ".text", 5) == 0) break;
        }
    }
    if (text_va == 0u || text_sz == 0u) return;

    hm2_x86_scan_module_hotspots(arena_base, mod_name, text_va, text_sz);

    if (hm2_stricmp(mod_name, "hitman2.exe") == 0) {
        /* 1) String::SetText(const char*) */
        static const uint8_t pat_settext[] = {
            0x53, 0x8B, 0x5C, 0x24, 0x08, 0x56, 0x8B, 0xF1,
            0x83, 0xC9, 0xFF, 0x33, 0xC0, 0x57, 0x8B, 0xFB,
            0xF2, 0xAE, 0x0F, 0xB7, 0x46, 0x10, 0xF7, 0xD1
        };
        g_va_string_set_text = hm2_rt_scan_bytes(arena_base, text_va, text_sz,
                                                 pat_settext, NULL, sizeof(pat_settext));

        /* 2) g_pSysInterface global pointer (extracted from mov ecx, [g_pSysInterface]) */
        static const uint8_t pat_sysif[] = {
            0x1C, 0xFF, 0x50, 0x30, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00,
            0x8B, 0x11, 0x56, 0xFF, 0x92, 0x60, 0x01, 0x00, 0x00
        };
        static const uint8_t msk_sysif[] = {
            1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1, 1, 1, 1
        };
        uint32_t hit_sys = hm2_rt_scan_bytes(arena_base, text_va, text_sz,
                                             pat_sysif, msk_sysif, sizeof(pat_sysif));
        if (hit_sys != 0u) {
            uint32_t ptr_va = 0u;
            memcpy(&ptr_va, arena_base + hit_sys + 6u, 4);
            g_va_sys_interface_ptr = ptr_va;
        }

        /* 3) EngineDB::GetGeomByRef real implementation (called with this = *(eng_db + 4)) */
        static const uint8_t pat_getgeom[] = {
            0x8B, 0x44, 0x24, 0x04, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
            0x85, 0xC0, 0x75, 0x03, 0xC2, 0x04, 0x00, 0x8B, 0x40, 0x54, 0xC2, 0x04, 0x00
        };
        static const uint8_t msk_getgeom[] = {
            1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
        };
        g_va_get_geom_by_ref_fn = hm2_rt_scan_bytes(arena_base, text_va, text_sz,
                                                    pat_getgeom, msk_getgeom, sizeof(pat_getgeom));

        /* Activate static EU 1.02 C11 recomp dispatch table only when binary layout matches */
        bool matches_eu102 = (entry_va == 0x005A184Eu &&
                              g_va_string_set_text == 0x005DE520u &&
                              g_va_get_geom_by_ref_fn == 0x00426BF0u);
        init_recomp_hash_table(matches_eu102);
    }
}

typedef struct PeMod32 {
    char     name[64];
    uint32_t base_va;
    uint32_t image_size;
    uint32_t entry_va;
    bool     is_dll;
    bool     dllmain_ran;
} PeMod32;

#define MAX_PE_MODS 16
#define MAX_THUNKS  2048

static uint8_t         *g_arena_base = NULL;
static volatile bool    g_arena_shutting_down = false;
static Hm2Mutex         g_heap_cs;
static uint32_t         g_heap_bump  = HM2_HEAP32_BASE;
static uint64_t         g_heap_live_bytes = 0;
static uint32_t         g_free_bins[32]; /* Power-of-two size class free lists (bins 4..19 = 16B..512KB) */
#define HEAP_SMALL_BIN_LIMIT 20
#define MAX_LARGE_FREE       256
static uint32_t         g_large_free_va[MAX_LARGE_FREE];
static uint32_t         g_large_free_cap[MAX_LARGE_FREE];
static int              g_large_free_count = 0;
#ifdef _WIN32
static PVOID            g_veh_handle = NULL;
#elif !defined(__EMSCRIPTEN__)
static struct sigaction g_prev_sigsegv;
static bool             g_sigsegv_installed = false;
#endif

static PeMod32          g_pe_mods[MAX_PE_MODS];
static int              g_pe_mod_count = 0;

static char             g_thunk_names[MAX_THUNKS][128];
static int              g_thunk_ops[MAX_THUNKS];
static int              g_thunk_count = 0;

/* Implemented in hm2_win32_gl_dx.c */
extern void hm2_win32_bridge_init(Hm2CpuState *cpu);
extern void hm2_win32_bridge_shutdown(void);
extern int  hm2_win32_resolve_thunk_op(const char *thunk_name);
extern void hm2_win32_execute_thunk_op(Hm2CpuState *cpu, int thunk_op, const char *thunk_name);

/* Demand-paging MMU handler for uncommitted pages inside the 4 GB Arena */
static _Thread_local Hm2CpuState *g_diag_cpu = NULL;

void hm2_rt_set_tls_cpu(Hm2CpuState *cpu) {
    g_diag_cpu = cpu;
}

#ifdef _WIN32
static LONG WINAPI arena_mmu_veh(PEXCEPTION_POINTERS ep) {
    if (g_arena_shutting_down || !g_arena_base) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t addr = (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base = (uintptr_t)g_arena_base;
        if (addr >= base + 0x10000ULL && addr < base + HM2_ARENA_SIZE) {
            void *page = (void *)(addr & ~0xFFFFULL);
            if (VirtualAlloc(page, 0x10000u, MEM_COMMIT, PAGE_READWRITE)) {
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        if (!g_diag_cpu) return EXCEPTION_CONTINUE_SEARCH;
        FILE *fc = fopen("user_data\\crash_diag.txt", "wb");
        if (fc) {
            fprintf(fc, "AV at host_rip=%p fault_addr=%p (arena_base=%p delta=0x%llX)\n",
                    (void *)ep->ContextRecord->Rip, (void *)addr, (void *)base,
                    (unsigned long long)(addr - base));
            if (g_diag_cpu) {
                fprintf(fc, "tid=%d guest_eip=0x%08X esp=0x%08X ebp=0x%08X eax=0x%08X ecx=0x%08X edx=0x%08X ebx=0x%08X esi=0x%08X edi=0x%08X\n",
                        g_diag_cpu->thread_id, g_diag_cpu->eip, g_diag_cpu->esp, g_diag_cpu->ebp,
                        g_diag_cpu->eax, g_diag_cpu->ecx, g_diag_cpu->edx, g_diag_cpu->ebx,
                        g_diag_cpu->esi, g_diag_cpu->edi);
                fprintf(fc, "insns=%llu thunks=%llu last_thunk=%s\n",
                        (unsigned long long)g_diag_cpu->instructions_retired,
                        (unsigned long long)g_diag_cpu->thunks_invoked,
                        g_diag_cpu->last_thunk_ptr ? g_diag_cpu->last_thunk_ptr : g_diag_cpu->last_thunk);
                fprintf(fc, "stack:");
                for (int s = 0; s < 16; ++s) {
                    uint64_t sp = (uint64_t)g_diag_cpu->esp + (uint64_t)(s * 4);
                    if (sp >= 0x10000ULL && sp + 4ULL < HM2_ARENA_SIZE) {
                        fprintf(fc, " [+%02X]=0x%08X", s * 4, *(uint32_t *)(g_arena_base + sp));
                    }
                }
                fprintf(fc, "\n");
            }
            fclose(fc);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#elif !defined(__EMSCRIPTEN__)
static void arena_mmu_sigsegv(int sig, siginfo_t *si, void *ucontext) {
    (void)ucontext;
    if (!g_arena_shutting_down && g_arena_base && si) {
        uintptr_t addr = (uintptr_t)si->si_addr;
        uintptr_t base = (uintptr_t)g_arena_base;
        if (addr >= base && addr < base + HM2_ARENA_SIZE) {
            void *page = (void *)(addr & ~0xFFFFULL);
            if (mprotect(page, 0x10000u, PROT_READ | PROT_WRITE) == 0) {
                return;
            }
        }
    }
    /* Unhandled fault: log diagnostics, restore previous handler and re-raise */
    if (si) {
        uintptr_t addr = (uintptr_t)si->si_addr;
        uintptr_t base = (uintptr_t)g_arena_base;
        fprintf(stderr, "[HM2 LINUX SIGSEGV] fault=%p arena=%p delta=0x%llX\n",
                si->si_addr, (void *)g_arena_base, (unsigned long long)(addr - base));
        if (g_diag_cpu) {
            fprintf(stderr, "[HM2 LINUX SIGSEGV] eip=0x%08X esp=0x%08X eax=0x%08X ecx=0x%08X edx=0x%08X insns=%llu thunks=%llu last_thunk=%s\n",
                    g_diag_cpu->eip, g_diag_cpu->esp, g_diag_cpu->eax, g_diag_cpu->ecx, g_diag_cpu->edx,
                    (unsigned long long)g_diag_cpu->instructions_retired,
                    (unsigned long long)g_diag_cpu->thunks_invoked,
                    g_diag_cpu->last_thunk_ptr ? g_diag_cpu->last_thunk_ptr : g_diag_cpu->last_thunk);
        }
        fflush(stderr);
    }
    if (g_sigsegv_installed) {
        sigaction(SIGSEGV, &g_prev_sigsegv, NULL);
        g_sigsegv_installed = false;
    }
    raise(sig);
}
#endif

/* ============================================================================
 * Thread-Safe Arena Heap Allocator (16-byte block header + power-of-2 bins)
 * Header at (ptr - 16): [magic=0x484D3241, bin_idx, user_size, next_free]
 * ============================================================================ */
#define HEAP_MAGIC      0x484D3241u
#define HEAP_FREE_MAGIC 0x46524545u

static int size_to_bin(uint32_t sz, uint32_t *out_cap) {
    int b = 4; /* min 16 bytes */
    while (b < HEAP_SMALL_BIN_LIMIT && (1u << b) < sz) b++;
    *out_cap = (b < HEAP_SMALL_BIN_LIMIT) ? (1u << b) : ((sz + 4095u) & ~4095u);
    return b;
}

static void reclaim_bump_tail(void) {
    uint32_t old_bump = g_heap_bump;
    bool shrunk = true;
    while (shrunk && g_large_free_count > 0) {
        shrunk = false;
        for (int i = 0; i < g_large_free_count; ++i) {
            if (g_large_free_va[i] + 16u + g_large_free_cap[i] == g_heap_bump) {
                g_heap_bump = g_large_free_va[i];
                int last = --g_large_free_count;
                if (i != last) {
                    g_large_free_va[i]  = g_large_free_va[last];
                    g_large_free_cap[i] = g_large_free_cap[last];
                }
                shrunk = true;
                break;
            }
        }
    }
    if (old_bump > g_heap_bump && (old_bump - g_heap_bump) >= 65536u && g_arena_base) {
        /* Physically return reclaimed bump tail pages to Android/Linux kernel! */
        hm2_arena_decommit(g_arena_base, g_heap_bump, old_bump - g_heap_bump);
    }
}

static void large_free_insert_and_coalesce(uint32_t hdr_va, uint32_t cap) {
    /* Coalesce with any adjacent left/right free large blocks */
    bool merged = true;
    while (merged) {
        merged = false;
        for (int i = 0; i < g_large_free_count; ++i) {
            uint32_t iv = g_large_free_va[i];
            uint32_t ic = g_large_free_cap[i];
            if (iv + 16u + ic == hdr_va) {
                hdr_va = iv;
                cap += 16u + ic;
                int last = --g_large_free_count;
                if (i != last) {
                    g_large_free_va[i]  = g_large_free_va[last];
                    g_large_free_cap[i] = g_large_free_cap[last];
                }
                merged = true;
                break;
            }
            if (hdr_va + 16u + cap == iv) {
                cap += 16u + ic;
                int last = --g_large_free_count;
                if (i != last) {
                    g_large_free_va[i]  = g_large_free_va[last];
                    g_large_free_cap[i] = g_large_free_cap[last];
                }
                merged = true;
                break;
            }
        }
    }
    if (hdr_va + 16u + cap == g_heap_bump) {
        g_heap_bump = hdr_va;
        reclaim_bump_tail();
        return;
    }
    if (g_large_free_count < MAX_LARGE_FREE) {
        if (cap >= 65536u && g_arena_base) {
            /* Return interior pages (skip header at hdr_va..hdr_va+16) to OS immediately */
            hm2_arena_decommit(g_arena_base, hdr_va + 4096u, (cap > 4096u) ? (cap - 4096u) : 0u);
        }
        *(uint32_t *)(g_arena_base + hdr_va + 0)  = HEAP_FREE_MAGIC;
        *(uint32_t *)(g_arena_base + hdr_va + 4)  = (uint32_t)HEAP_SMALL_BIN_LIMIT;
        *(uint32_t *)(g_arena_base + hdr_va + 12) = cap;
        g_large_free_va[g_large_free_count]  = hdr_va;
        g_large_free_cap[g_large_free_count] = cap;
        g_large_free_count++;
    }
}

uint32_t hm2_rt_arena_alloc(Hm2CpuState *cpu, uint32_t size) {
    if (size == 0) size = 4;
    uint32_t cap = 0;
    int bin = size_to_bin(size, &cap);

    hm2_mutex_lock(&g_heap_cs);
    uint32_t user_va = 0;
    if (bin < HEAP_SMALL_BIN_LIMIT && g_free_bins[bin] != 0) {
        uint32_t hdr_va = g_free_bins[bin];
        g_free_bins[bin] = *(uint32_t *)(g_arena_base + hdr_va + 12);
        *(uint32_t *)(g_arena_base + hdr_va + 0)  = HEAP_MAGIC;
        *(uint32_t *)(g_arena_base + hdr_va + 8)  = size;
        *(uint32_t *)(g_arena_base + hdr_va + 12) = cap;
        g_heap_live_bytes += (uint64_t)cap;
        user_va = hdr_va + 16u;
        memset(g_arena_base + user_va, 0, size);
    } else if (bin >= HEAP_SMALL_BIN_LIMIT && g_large_free_count > 0) {
        int best = -1;
        uint32_t best_cap = 0xFFFFFFFFu;
        for (int i = 0; i < g_large_free_count; ++i) {
            uint32_t lc = g_large_free_cap[i];
            if (lc >= cap && lc < best_cap) {
                best = i;
                best_cap = lc;
            }
        }
        if (best >= 0) {
            uint32_t hdr_va = g_large_free_va[best];
            uint32_t real_cap = g_large_free_cap[best];
            int last = --g_large_free_count;
            if (best != last) {
                g_large_free_va[best]  = g_large_free_va[last];
                g_large_free_cap[best] = g_large_free_cap[last];
            }
            /* Split oversized block to prevent multi-MB internal waste */
            uint32_t used_cap = real_cap;
            if (real_cap >= cap + 4096u + 16u) {
                uint32_t tail_va  = hdr_va + 16u + cap;
                uint32_t tail_cap = real_cap - cap - 16u;
                used_cap = cap;
                large_free_insert_and_coalesce(tail_va, tail_cap);
            }
            *(uint32_t *)(g_arena_base + hdr_va + 0)  = HEAP_MAGIC;
            *(uint32_t *)(g_arena_base + hdr_va + 4)  = (uint32_t)bin;
            *(uint32_t *)(g_arena_base + hdr_va + 8)  = size;
            *(uint32_t *)(g_arena_base + hdr_va + 12) = used_cap;
            g_heap_live_bytes += (uint64_t)used_cap;
            user_va = hdr_va + 16u;
            memset(g_arena_base + user_va, 0, size);
        }
    }
    if (user_va == 0) {
        uint64_t total  = (uint64_t)cap + 16ULL;
        uint64_t hdr_va = ((uint64_t)g_heap_bump + 15ULL) & ~15ULL;
        if (hdr_va + total < (uint64_t)HM2_HEAP32_LIMIT) {
            uint32_t h32 = (uint32_t)hdr_va;
            hm2_arena_commit(g_arena_base, (size_t)(h32 & ~0xFFFFu), (size_t)(((uint32_t)total + 0x1FFFFu) & ~0xFFFFu));
            *(uint32_t *)(g_arena_base + h32 + 0)  = HEAP_MAGIC;
            *(uint32_t *)(g_arena_base + h32 + 4)  = (uint32_t)bin;
            *(uint32_t *)(g_arena_base + h32 + 8)  = size;
            *(uint32_t *)(g_arena_base + h32 + 12) = cap;
            g_heap_live_bytes += (uint64_t)cap;
            user_va = h32 + 16u;
            memset(g_arena_base + user_va, 0, size);
            g_heap_bump = (uint32_t)(hdr_va + total);
        } else {
            /* Bump space exhausted (e.g. after scene unload/reload): reuse smallest larger free bin */
            for (int b = bin + 1; b < HEAP_SMALL_BIN_LIMIT && user_va == 0; ++b) {
                if (g_free_bins[b] != 0) {
                    uint32_t hdr_va = g_free_bins[b];
                    uint32_t bcap   = 1u << b;
                    g_free_bins[b]  = *(uint32_t *)(g_arena_base + hdr_va + 12);
                    *(uint32_t *)(g_arena_base + hdr_va + 0)  = HEAP_MAGIC;
                    *(uint32_t *)(g_arena_base + hdr_va + 4)  = (uint32_t)b;
                    *(uint32_t *)(g_arena_base + hdr_va + 8)  = size;
                    *(uint32_t *)(g_arena_base + hdr_va + 12) = bcap;
                    g_heap_live_bytes += (uint64_t)bcap;
                    user_va = hdr_va + 16u;
                    memset(g_arena_base + user_va, 0, size);
                }
            }
            if (user_va == 0 && g_large_free_count > 0) {
                int best = -1;
                uint32_t best_cap = 0xFFFFFFFFu;
                for (int i = 0; i < g_large_free_count; ++i) {
                    uint32_t lc = g_large_free_cap[i];
                    if (lc >= cap && lc < best_cap) {
                        best = i;
                        best_cap = lc;
                    }
                }
                if (best >= 0) {
                    uint32_t hdr_va   = g_large_free_va[best];
                    uint32_t real_cap = g_large_free_cap[best];
                    int last = --g_large_free_count;
                    if (best != last) {
                        g_large_free_va[best]  = g_large_free_va[last];
                        g_large_free_cap[best] = g_large_free_cap[last];
                    }
                    uint32_t used_cap = real_cap;
                    if (real_cap >= cap + 4096u + 16u) {
                        uint32_t tail_va  = hdr_va + 16u + cap;
                        uint32_t tail_cap = real_cap - cap - 16u;
                        used_cap = cap;
                        large_free_insert_and_coalesce(tail_va, tail_cap);
                    }
                    *(uint32_t *)(g_arena_base + hdr_va + 0)  = HEAP_MAGIC;
                    *(uint32_t *)(g_arena_base + hdr_va + 4)  = (uint32_t)HEAP_SMALL_BIN_LIMIT;
                    *(uint32_t *)(g_arena_base + hdr_va + 8)  = size;
                    *(uint32_t *)(g_arena_base + hdr_va + 12) = used_cap;
                    g_heap_live_bytes += (uint64_t)used_cap;
                    user_va = hdr_va + 16u;
                    memset(g_arena_base + user_va, 0, size);
                }
            }
            if (user_va == 0) {
                fprintf(stderr, "[HM2 ARENA] OOM! req=%u cap=%u live=%llu bump=0x%08X limit=0x%08X\n",
                        size, cap, (unsigned long long)g_heap_live_bytes, g_heap_bump, (uint32_t)HM2_HEAP32_LIMIT);
            }
        }
    }
    hm2_mutex_unlock(&g_heap_cs);
    (void)cpu;
    return user_va;
}

void hm2_rt_arena_free(uint32_t ptr) {
    if (ptr < HM2_HEAP32_BASE + 16u || ptr >= HM2_HEAP32_LIMIT) return;
    uint32_t hdr_va = ptr - 16u;
    hm2_mutex_lock(&g_heap_cs);
    /* Guard against double-free & concurrent free races that corrupt the free list! */
    if (*(uint32_t *)(g_arena_base + hdr_va) == HEAP_MAGIC) {
        *(uint32_t *)(g_arena_base + hdr_va) = HEAP_FREE_MAGIC;
        uint32_t bin = *(uint32_t *)(g_arena_base + hdr_va + 4);
        uint32_t cap = *(uint32_t *)(g_arena_base + hdr_va + 12);
        if (g_heap_live_bytes >= (uint64_t)cap) g_heap_live_bytes -= (uint64_t)cap;
        else g_heap_live_bytes = 0;
        if (hdr_va + 16u + cap == g_heap_bump) {
            g_heap_bump = hdr_va;
            reclaim_bump_tail();
        } else if (bin < HEAP_SMALL_BIN_LIMIT) {
            *(uint32_t *)(g_arena_base + hdr_va + 12) = g_free_bins[bin];
            g_free_bins[bin] = hdr_va;
        } else {
            large_free_insert_and_coalesce(hdr_va, cap);
        }
    }
    hm2_mutex_unlock(&g_heap_cs);
}

uint32_t hm2_rt_arena_msize(Hm2CpuState *cpu, uint32_t ptr) {
    (void)cpu;
    if (ptr < HM2_HEAP32_BASE + 16u || ptr >= HM2_HEAP32_LIMIT) return 0;
    uint32_t hdr_va = ptr - 16u;
    if (*(uint32_t *)(g_arena_base + hdr_va) != HEAP_MAGIC) return 0;
    return *(uint32_t *)(g_arena_base + hdr_va + 8);
}

uint32_t hm2_rt_arena_realloc(Hm2CpuState *cpu, uint32_t old_ptr, uint32_t new_size) {
    if (old_ptr == 0) return hm2_rt_arena_alloc(cpu, new_size);
    if (new_size == 0) { hm2_rt_arena_free(old_ptr); return 0; }
    if (old_ptr >= HM2_HEAP32_BASE + 16u && old_ptr < HM2_HEAP32_LIMIT) {
        uint32_t hdr_va = old_ptr - 16u;
        hm2_mutex_lock(&g_heap_cs);
        if (*(uint32_t *)(g_arena_base + hdr_va) == HEAP_MAGIC) {
            uint32_t old_sz = *(uint32_t *)(g_arena_base + hdr_va + 8);
            uint32_t cap    = *(uint32_t *)(g_arena_base + hdr_va + 12);
            if (new_size <= cap) {
                if (new_size > old_sz) {
                    memset(g_arena_base + old_ptr + old_sz, 0, new_size - old_sz);
                }
                *(uint32_t *)(g_arena_base + hdr_va + 8) = new_size;
                hm2_mutex_unlock(&g_heap_cs);
                return old_ptr;
            }
        }
        hm2_mutex_unlock(&g_heap_cs);
    }
    uint32_t old_sz = hm2_rt_arena_msize(cpu, old_ptr);
    uint32_t nw = hm2_rt_arena_alloc(cpu, new_size);
    if (nw && old_sz) {
        memcpy(g_arena_base + nw, g_arena_base + old_ptr, (old_sz < new_size) ? old_sz : new_size);
    }
    hm2_rt_arena_free(old_ptr);
    return nw;
}

void hm2_rt_arena_get_stats(uint32_t *out_bump_bytes, uint32_t *out_live_bytes) {
    hm2_mutex_lock(&g_heap_cs);
    if (out_bump_bytes) *out_bump_bytes = (g_heap_bump >= HM2_HEAP32_BASE) ? (g_heap_bump - HM2_HEAP32_BASE) : 0u;
    if (out_live_bytes) *out_live_bytes = (g_heap_live_bytes > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)g_heap_live_bytes;
    hm2_mutex_unlock(&g_heap_cs);
}

size_t hm2_rt_arena_purge_free_pages(void) {
    size_t reclaimed = 0;
    if (!g_arena_base) return 0;
    hm2_mutex_lock(&g_heap_cs);
    uint32_t before_bump = g_heap_bump;
    reclaim_bump_tail();
    if (before_bump > g_heap_bump) {
        reclaimed += (size_t)(before_bump - g_heap_bump);
    }
    /* Return physical pages of all free large blocks (>= 8 KB) to Android kernel */
    for (int i = 0; i < g_large_free_count; ++i) {
        uint32_t va  = g_large_free_va[i];
        uint32_t cap = g_large_free_cap[i];
        if (cap >= 8192u) {
            uint32_t start = (va + 16u + 4095u) & ~4095u;
            uint32_t end   = (va + 16u + cap) & ~4095u;
            if (end > start && hm2_arena_decommit(g_arena_base, start, end - start)) {
                reclaimed += (size_t)(end - start);
            }
        }
    }
    /* Return interior pages of free medium power-of-two bins (16 KB..512 KB, bins 14..19) */
    for (int b = 14; b < HEAP_SMALL_BIN_LIMIT; ++b) {
        uint32_t bcap = 1u << b;
        uint32_t cur = g_free_bins[b];
        int guard = 0;
        while (cur != 0 && guard++ < 4096) {
            uint32_t next = *(uint32_t *)(g_arena_base + cur + 12);
            uint32_t start = (cur + 16u + 4095u) & ~4095u;
            uint32_t end   = (cur + 16u + bcap) & ~4095u;
            if (end > start && hm2_arena_decommit(g_arena_base, start, end - start)) {
                reclaimed += (size_t)(end - start);
            }
            cur = next;
        }
    }
    hm2_mutex_unlock(&g_heap_cs);
    return reclaimed;
}

/* ============================================================================
 * Thunk Registry & PE32 Export / Import / Relocation Loader
 * ============================================================================ */
uint32_t hm2_rt_register_thunk(const char *full_name) {
    for (int i = 0; i < g_thunk_count; ++i) {
        if (hm2_stricmp(g_thunk_names[i], full_name) == 0) {
            return HM2_THUNK_BASE + (uint32_t)i * 4u;
        }
    }
    if (g_thunk_count >= MAX_THUNKS) return HM2_THUNK_BASE;
    int idx = g_thunk_count++;
    snprintf(g_thunk_names[idx], sizeof(g_thunk_names[idx]), "%s", full_name);
    g_thunk_ops[idx] = hm2_win32_resolve_thunk_op(g_thunk_names[idx]);
    return HM2_THUNK_BASE + (uint32_t)idx * 4u;
}

static uint32_t find_pe_export_in_arena(uint32_t mod_base, const char *sym_name, uint32_t ordinal, bool by_ord) {
    if (mod_base < 0x00400000u || mod_base >= 0x70000000u) return 0;
    const uint8_t *img = g_arena_base + mod_base;
    if (img[0] != 'M' || img[1] != 'Z') return 0;
    uint32_t pe_off  = *(const uint32_t *)(img + 0x3C);
    uint32_t exp_rva = *(const uint32_t *)(img + pe_off + 24 + 96);
    if (!exp_rva) return 0;

    const uint8_t *exp = img + exp_rva;
    uint32_t ord_base  = *(const uint32_t *)(exp + 16);
    uint32_t num_funcs = *(const uint32_t *)(exp + 20);
    uint32_t num_names = *(const uint32_t *)(exp + 24);
    uint32_t addr_f    = *(const uint32_t *)(exp + 28);
    uint32_t addr_n    = *(const uint32_t *)(exp + 32);
    uint32_t addr_o    = *(const uint32_t *)(exp + 36);

    if (by_ord) {
        uint32_t idx = ordinal - ord_base;
        if (idx < num_funcs) {
            uint32_t frva = *(const uint32_t *)(img + addr_f + idx * 4);
            return frva ? (mod_base + frva) : 0;
        }
        return 0;
    }

    for (uint32_t i = 0; i < num_names; ++i) {
        uint32_t nrva = *(const uint32_t *)(img + addr_n + i * 4);
        const char *ename = (const char *)(img + nrva);
        if (strcmp(ename, sym_name) == 0) {
            uint16_t oidx = *(const uint16_t *)(img + addr_o + i * 2);
            uint32_t frva = *(const uint32_t *)(img + addr_f + oidx * 4);
            return frva ? (mod_base + frva) : 0;
        }
    }
    return 0;
}

static bool is_game_pe_dll(const char *dll_base_name, const char **out_canon, uint32_t *out_pref_va) {
    if (hm2_stricmp(dll_base_name, "hitman2.exe") == 0) {
        *out_canon = "hitman2.exe"; *out_pref_va = 0x00400000u; return true;
    }
    if (hm2_stricmp(dll_base_name, "RenderOpenGL.dll") == 0 || hm2_stricmp(dll_base_name, "RenderD3D.dll") == 0) {
        /* Unify rendering through RenderOpenGL.dll at native 0x10000000 so static C11 recomp works identically on Win64 & WASM! */
        *out_canon = "RenderOpenGL.dll"; *out_pref_va = 0x10000000u; return true;
    }
    if (hm2_stricmp(dll_base_name, "xmlparse.dll") == 0) {
#ifdef __EMSCRIPTEN__
        *out_canon = "xmlparse.dll"; *out_pref_va = 0x10400000u; return true;
#else
        *out_canon = "xmlparse.dll"; *out_pref_va = 0x11000000u; return true;
#endif
    }
    if (hm2_stricmp(dll_base_name, "jpegdll.dll") == 0) {
#ifdef __EMSCRIPTEN__
        *out_canon = "jpegdll.dll"; *out_pref_va = 0x10600000u; return true;
#else
        *out_canon = "jpegdll.dll"; *out_pref_va = 0x12000000u; return true;
#endif
    }
    return false;
}

static uint32_t synthetic_sys_hmod(const char *dll_name) {
    if (hm2_strnicmp(dll_name, "kernel32", 8) == 0) return 0x70010000u;
    if (hm2_strnicmp(dll_name, "user32",   6) == 0) return 0x70020000u;
    if (hm2_strnicmp(dll_name, "gdi32",    5) == 0) return 0x70030000u;
    if (hm2_strnicmp(dll_name, "opengl32", 8) == 0) return 0x70040000u;
    if (hm2_strnicmp(dll_name, "dsound",   6) == 0) return 0x70050000u;
    if (hm2_strnicmp(dll_name, "dinput8",  7) == 0) return 0x70060000u;
    if (hm2_strnicmp(dll_name, "advapi32", 8) == 0) return 0x70070000u;
    if (hm2_strnicmp(dll_name, "eax",      3) == 0) return 0x70080000u;
    if (hm2_strnicmp(dll_name, "ws2_32",   6) == 0) return 0x700A0000u;
    if (hm2_strnicmp(dll_name, "winmm",    5) == 0) return 0x700B0000u;
    /* Non-existent optional DLLs (SoundEngine.dll, SDL_Engine.dll, P5DLL.dll, etc.) MUST return 0! */
#ifdef _WIN32
    SetLastError(ERROR_MOD_NOT_FOUND);
#endif
    return 0u;
}

static const char *sys_hmod_to_name(uint32_t hmod) {
    switch (hmod) {
        case 0x70010000u: return "KERNEL32.dll";
        case 0x70020000u: return "USER32.dll";
        case 0x70030000u: return "GDI32.dll";
        case 0x70040000u: return "OPENGL32.dll";
        case 0x70050000u: return "DSOUND.dll";
        case 0x70060000u: return "DINPUT8.dll";
        case 0x70070000u: return "ADVAPI32.dll";
        case 0x70080000u: return "EAX.DLL";
        case 0x70090000u: return "P5DLL.dll";
        default:          return "SYS.dll";
    }
}

uint32_t hm2_rt_load_pe_dll(Hm2CpuState *cpu, const char *raw_dll_name, bool run_dllmain) {
    const char *base_fn = strrchr(raw_dll_name, '\\');
    if (!base_fn) base_fn = strrchr(raw_dll_name, '/');
    base_fn = base_fn ? (base_fn + 1) : raw_dll_name;

    const char *canon = NULL;
    uint32_t target_base = 0;
    if (!is_game_pe_dll(base_fn, &canon, &target_base)) {
        return synthetic_sys_hmod(base_fn);
    }

    for (int i = 0; i < g_pe_mod_count; ++i) {
        if (hm2_stricmp(g_pe_mods[i].name, canon) == 0) {
            if (run_dllmain && g_pe_mods[i].is_dll && !g_pe_mods[i].dllmain_ran && g_pe_mods[i].entry_va) {
                g_pe_mods[i].dllmain_ran = true;
                uint32_t args[3] = { g_pe_mods[i].base_va, 1u /* DLL_PROCESS_ATTACH */, 0u };
                hm2_rt_invoke_stdcall_callback(cpu, g_pe_mods[i].entry_va, 3, args);
            }
            return g_pe_mods[i].base_va;
        }
    }

    char resolved_path[HM2_MAX_PATH];
    if (!hm2_vfs_resolve_read(cpu->vfs, canon, resolved_path, NULL)) return 0;

    FILE *fp = fopen(resolved_path, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw || fread(raw, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp); free(raw); return 0;
    }
    fclose(fp);

    uint32_t pe_off    = *(uint32_t *)(raw + 0x3C);
    uint16_t nsec      = *(uint16_t *)(raw + pe_off + 6);
    uint16_t optsz     = *(uint16_t *)(raw + pe_off + 20);
    uint16_t chars     = *(uint16_t *)(raw + pe_off + 22);
    uint32_t ep_rva    = *(uint32_t *)(raw + pe_off + 24 + 16);
    uint32_t orig_base = *(uint32_t *)(raw + pe_off + 24 + 28);
    uint32_t img_sz    = *(uint32_t *)(raw + pe_off + 24 + 56);
    uint32_t hdr_sz    = *(uint32_t *)(raw + pe_off + 24 + 60);

    hm2_arena_commit(g_arena_base, (size_t)target_base, (size_t)((img_sz + 0xFFFFu) & ~0xFFFFu));
    memset(g_arena_base + target_base, 0, img_sz);
    memcpy(g_arena_base + target_base, raw, (hdr_sz < (uint32_t)fsz) ? hdr_sz : 4096u);

    size_t sec_off = pe_off + 24 + optsz;
    for (uint16_t i = 0; i < nsec; ++i) {
        size_t so     = sec_off + (size_t)i * 40;
        uint32_t vsz  = *(uint32_t *)(raw + so + 8);
        uint32_t va   = *(uint32_t *)(raw + so + 12);
        uint32_t rsz  = *(uint32_t *)(raw + so + 16);
        uint32_t rptr = *(uint32_t *)(raw + so + 20);
        uint32_t clen = (vsz == 0 || rsz < vsz) ? rsz : vsz;
        if (rptr + clen <= (uint32_t)fsz) {
            memcpy(g_arena_base + target_base + va, raw + rptr, clen);
        }
    }

    /* Apply PE base relocations (.reloc) if target_base != orig_base */
    int32_t delta = (int32_t)(target_base - orig_base);
    uint32_t rel_rva = *(uint32_t *)(raw + pe_off + 24 + 96 + 40);
    uint32_t rel_sz  = *(uint32_t *)(raw + pe_off + 24 + 96 + 44);
    if (delta != 0 && rel_rva != 0 && rel_sz >= 8) {
        uint32_t rp = 0;
        while (rp + 8 <= rel_sz) {
            uint32_t page_rva = *(uint32_t *)(g_arena_base + target_base + rel_rva + rp);
            uint32_t blk_sz   = *(uint32_t *)(g_arena_base + target_base + rel_rva + rp + 4);
            if (blk_sz < 8) break;
            uint32_t cnt = (blk_sz - 8) / 2;
            const uint16_t *entries = (const uint16_t *)(g_arena_base + target_base + rel_rva + rp + 8);
            for (uint32_t k = 0; k < cnt; ++k) {
                uint16_t type = entries[k] >> 12;
                uint16_t off  = entries[k] & 0x0FFFu;
                if (type == 3 /* IMAGE_REL_BASED_HIGHLOW */) {
                    uint32_t *patch = (uint32_t *)(g_arena_base + target_base + page_rva + off);
                    *patch = (uint32_t)((int32_t)(*patch) + delta);
                }
            }
            rp += blk_sz;
        }
    }

    PeMod32 *pm = &g_pe_mods[g_pe_mod_count++];
    snprintf(pm->name, sizeof(pm->name), "%s", canon);
    pm->base_va     = target_base;
    pm->image_size  = img_sz;
    pm->entry_va    = ep_rva ? (target_base + ep_rva) : 0;
    pm->is_dll      = ((chars & 0x2000u) != 0);
    pm->dllmain_ran = false;

    /* Resolve IAT imports (cross-module Arena PE exports FIRST, host Win32/DX/GL thunks SECOND) */
    uint32_t imp_rva = *(uint32_t *)(raw + pe_off + 24 + 96 + 8);
    if (imp_rva != 0) {
        uint32_t desc_off = target_base + imp_rva;
        while (1) {
            uint32_t ilt      = hm2_r32(cpu, desc_off + 0);
            uint32_t name_rva = hm2_r32(cpu, desc_off + 12);
            uint32_t iat      = hm2_r32(cpu, desc_off + 16);
            if (!name_rva) break;
            const char *imp_dll = (const char *)(g_arena_base + target_base + name_rva);
            const char *imp_canon = NULL;
            uint32_t imp_pref = 0;
            uint32_t peer_base = 0;
            if (is_game_pe_dll(imp_dll, &imp_canon, &imp_pref)) {
                peer_base = hm2_rt_load_pe_dll(cpu, imp_canon, false);
            }

            uint32_t lookup = ilt ? ilt : iat;
            uint32_t idx = 0;
            while (1) {
                uint32_t val = hm2_r32(cpu, target_base + lookup + idx * 4);
                if (!val) break;
                uint32_t iat_va = target_base + iat + idx * 4;
                uint32_t resolved = 0;

                if (peer_base != 0) {
                    if (val & 0x80000000u) {
                        resolved = find_pe_export_in_arena(peer_base, NULL, val & 0xFFFFu, true);
                    } else {
                        const char *fn = (const char *)(g_arena_base + target_base + val + 2);
                        resolved = find_pe_export_in_arena(peer_base, fn, 0, false);
                    }
                }
                if (resolved == 0) {
                    char tname[128];
                    if (val & 0x80000000u) {
                        snprintf(tname, sizeof(tname), "%s!ord_%u", imp_dll, val & 0xFFFFu);
                    } else {
                        const char *fn = (const char *)(g_arena_base + target_base + val + 2);
                        snprintf(tname, sizeof(tname), "%s!%s", imp_dll, fn);
                    }
                    resolved = hm2_rt_register_thunk(tname);
                }
                hm2_w32(cpu, iat_va, resolved);
                idx++;
            }
            desc_off += 20;
        }
    }

    scan_loaded_pe_symbols(g_arena_base, raw, pe_off, target_base, pm->name, pm->entry_va);

    free(raw);

    if (run_dllmain && pm->is_dll && !pm->dllmain_ran && pm->entry_va) {
        pm->dllmain_ran = true;
        uint32_t args[3] = { pm->base_va, 1u, 0u };
        hm2_rt_invoke_stdcall_callback(cpu, pm->entry_va, 3, args);
    }
    return pm->base_va;
}

uint32_t hm2_rt_get_proc_address(Hm2CpuState *cpu, uint32_t mod_base, const char *proc_name_or_ord, bool is_ord) {
    (void)cpu;
    if (mod_base == 0) mod_base = 0x00400000u;
    if (mod_base < 0x70000000u) {
        uint32_t ord = is_ord ? (uint32_t)(uintptr_t)proc_name_or_ord : 0u;
        return find_pe_export_in_arena(mod_base, is_ord ? NULL : proc_name_or_ord, ord, is_ord);
    }
    /* Synthetic system DLL */
    const char *dll = sys_hmod_to_name(mod_base);
    /* P5 Glove VR controller returns 0 for exports so game skips optional P5 glove cleanly */
    if (hm2_stricmp(dll, "P5DLL.dll") == 0) return 0;

    char full[128];
    if (is_ord) snprintf(full, sizeof(full), "%s!ord_%u", dll, (uint32_t)(uintptr_t)proc_name_or_ord);
    else        snprintf(full, sizeof(full), "%s!%s", dll, proc_name_or_ord);
    return hm2_rt_register_thunk(full);
}

void hm2_rt_dispatch_thunk(Hm2CpuState *cpu, uint32_t thunk_va) {
    uint32_t idx = (thunk_va - HM2_THUNK_BASE) / 4u;
    if (idx < (uint32_t)g_thunk_count) {
        cpu->thunks_invoked++;
        cpu->last_thunk_ptr = g_thunk_names[idx];
        hm2_win32_execute_thunk_op(cpu, g_thunk_ops[idx], g_thunk_names[idx]);
        return;
    }
    cpu->halted = true;
}

void hm2_rt_call(Hm2CpuState *cpu, uint32_t target_va) {
    if (target_va >= HM2_THUNK_BASE) {
        hm2_rt_dispatch_thunk(cpu, target_va);
        return;
    }
    if (__builtin_expect(target_va < 0x00400000u, 0)) {
        uint32_t ret_va = hm2_r32(cpu, cpu->esp);
        static int s_bad_call_logs = 0;
        if (s_bad_call_logs < 16) {
            s_bad_call_logs++;
            fprintf(stderr, "[HM2 BAD CALL] target=0x%08X from ret=0x%08X (eax=0x%08X ecx=0x%08X edx=0x%08X esi=0x%08X esp=0x%08X)\n",
                    target_va, ret_va, cpu->eax, cpu->ecx, cpu->edx, cpu->esi, cpu->esp);
            if (s_bad_call_logs == 1) {
                fprintf(stderr, "[HM2 STACK]");
                for (uint32_t off = 0; off < 0x300u; off += 4u) {
                    uint32_t v = hm2_r32(cpu, cpu->esp + off);
                    if ((v >= 0x00401000u && v < 0x00638000u) || (v >= 0x10001000u && v < 0x1003F000u)) {
                        fprintf(stderr, " +0x%X:0x%08X", off, v);
                    }
                }
                fprintf(stderr, "\n");
            }
        }
        cpu->eip = hm2_pop32(cpu);
        if (ret_va == 0x005B1C78u) {
            /* fn_005B1C40 scalar deleting destructor(1): __thiscall with 1 pushed arg (ret 4) */
            cpu->esp += 4u;
        }
        cpu->eax = 0u;
        return;
    }
    Hm2RecompFn fn = hm2_rt_lookup_recomp(target_va);
    if (__builtin_expect(fn != NULL, 1)) {
        if (__builtin_expect(g_va_string_set_text != 0u && target_va == g_va_string_set_text && hm2_r32(cpu, cpu->esp + 4u) == 0u, 0)) {
            /* Guard Glacier String::SetText(NULL) when a standalone cutscene/mod references a missing .LOC key */
            uint32_t empty_va = HM2_COM_VTABLE_BASE + 0xFFF0u;
            hm2_w8(cpu, empty_va, 0u);
            hm2_w32(cpu, cpu->esp + 4u, empty_va);
        }
        cpu->calls_dispatched++;
        cpu->eip = target_va;
        fn(cpu);
        return;
    }
    uint32_t call_esp = cpu->esp;
    uint32_t ret_va   = hm2_r32(cpu, call_esp);
    cpu->calls_dispatched++;
    hm2_x86_run_to_ret(cpu, target_va, ret_va, call_esp, 0u);
}

void hm2_rt_tail_jmp(Hm2CpuState *cpu, uint32_t target_va, uint32_t entry_ret, uint32_t entry_esp) {
    if (target_va >= HM2_THUNK_BASE) {
        hm2_rt_dispatch_thunk(cpu, target_va);
        return;
    }
    if (__builtin_expect(target_va < 0x00400000u, 0)) {
        static int s_bad_tj_logs = 0;
        if (s_bad_tj_logs < 16) {
            s_bad_tj_logs++;
            fprintf(stderr, "[HM2 BAD TAIL_JMP] target=0x%08X entry_ret=0x%08X (eax=0x%08X ecx=0x%08X esp=0x%08X)\n",
                    target_va, entry_ret, cpu->eax, cpu->ecx, cpu->esp);
        }
        cpu->esp = entry_esp + 4u;
        cpu->eip = entry_ret;
        cpu->eax = 0u;
        return;
    }
    /* Only dispatch to a lifted function entry if the stack frame was unwound (true tail-call).
     * Mid-function switch/jump-table targets (cpu->esp != entry_esp) must keep the caller's entry_ret/entry_esp! */
    if (__builtin_expect(cpu->esp == entry_esp, 1)) {
        Hm2RecompFn fn = hm2_rt_lookup_recomp(target_va);
        if (__builtin_expect(fn != NULL, 1)) {
            if (__builtin_expect(g_va_string_set_text != 0u && target_va == g_va_string_set_text && hm2_r32(cpu, cpu->esp + 4u) == 0u, 0)) {
                /* Guard Glacier String::SetText(NULL) when a standalone cutscene/mod references a missing .LOC key */
                uint32_t empty_va = HM2_COM_VTABLE_BASE + 0xFFF0u;
                hm2_w8(cpu, empty_va, 0u);
                hm2_w32(cpu, cpu->esp + 4u, empty_va);
            }
            cpu->calls_dispatched++;
            cpu->eip = target_va;
            fn(cpu);
            return;
        }
    }
    hm2_x86_run_to_ret(cpu, target_va, entry_ret, entry_esp, target_va);
}

void hm2_rt_fallback_interp(Hm2CpuState *cpu, uint32_t ip, uint32_t entry_ret, uint32_t entry_esp, uint32_t skip_recomp_va) {
    hm2_x86_run_to_ret(cpu, ip, entry_ret, entry_esp, skip_recomp_va);
}

/* Re-entrant host->guest __stdcall callback invoker (used by WndProc, DllMain, DirectSoundEnumerateA) */
uint32_t hm2_rt_invoke_stdcall_callback(Hm2CpuState *cpu, uint32_t fn_va, int argc, const uint32_t *args) {
    if (!cpu || fn_va == 0) return 0;
    Hm2CpuState saved = *cpu;

    uint32_t sentinel = HM2_SENTINEL_RET_VA - (uint32_t)(saved.calls_dispatched & 0xFFu) * 4u;
    /* Push arguments right-to-left */
    for (int i = argc - 1; i >= 0; --i) {
        hm2_push32(cpu, args[i]);
    }
    hm2_push32(cpu, sentinel);
    cpu->halted = false;
    hm2_x86_run_until_sentinel(cpu, fn_va, sentinel);
    uint32_t ret_eax = cpu->eax;

    /* Preserve global counters while restoring outer caller registers */
    saved.instructions_retired = cpu->instructions_retired;
    saved.calls_dispatched     = cpu->calls_dispatched;
    saved.thunks_invoked       = cpu->thunks_invoked;
    saved.halted               = cpu->halted;
    saved.exit_code            = cpu->exit_code;
    if (cpu->halted) {
        saved.eip            = cpu->eip;
        saved.last_thunk_ptr = cpu->last_thunk_ptr;
        memcpy(saved.last_symbol, cpu->last_symbol, sizeof(saved.last_symbol));
    }
    *cpu = saved;
    return ret_eax;
}

uint32_t hm2_rt_invoke_thiscall(Hm2CpuState *cpu, uint32_t fn_va, uint32_t this_va, int argc, const uint32_t *args) {
    if (!cpu || fn_va == 0) return 0;
    Hm2CpuState saved = *cpu;

    uint32_t sentinel = HM2_SENTINEL_RET_VA - 0x400u - (uint32_t)(saved.calls_dispatched & 0x3Fu) * 4u;
    for (int i = argc - 1; i >= 0; --i) {
        hm2_push32(cpu, args[i]);
    }
    hm2_push32(cpu, sentinel);
    cpu->ecx    = this_va;
    cpu->halted = false;
    hm2_x86_run_until_sentinel(cpu, fn_va, sentinel);
    uint32_t ret_eax = cpu->eax;

    saved.instructions_retired = cpu->instructions_retired;
    saved.calls_dispatched     = cpu->calls_dispatched;
    saved.thunks_invoked       = cpu->thunks_invoked;
    saved.halted               = cpu->halted;
    saved.exit_code            = cpu->exit_code;
    if (cpu->halted) {
        saved.eip            = cpu->eip;
        saved.last_thunk_ptr = cpu->last_thunk_ptr;
        memcpy(saved.last_symbol, cpu->last_symbol, sizeof(saved.last_symbol));
    }
    *cpu = saved;
    return ret_eax;
}

bool hm2_rt_init(Hm2CpuState *cpu, Hm2Config *cfg, Hm2Vfs *vfs, Hm2I18n *i18n) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->cfg  = cfg;
    cpu->vfs  = vfs;
    cpu->i18n = i18n;

    hm2_mutex_init(&g_heap_cs);
    memset(g_free_bins, 0, sizeof(g_free_bins));
    g_heap_bump        = HM2_HEAP32_BASE;
    g_heap_live_bytes  = 0;
    g_large_free_count = 0;
    g_pe_mod_count     = 0;
    g_thunk_count      = 0;

    g_arena_shutting_down = false;
    g_arena_base = hm2_arena_reserve((size_t)HM2_ARENA_SIZE);
    if (!g_arena_base) return false;
    cpu->mem_base = g_arena_base;
    g_diag_cpu    = cpu;

#ifdef _WIN32
    if (!g_veh_handle) {
        g_veh_handle = AddVectoredExceptionHandler(1, arena_mmu_veh);
    }
#elif !defined(__EMSCRIPTEN__)
    if (!g_sigsegv_installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = arena_mmu_sigsegv;
        sa.sa_flags     = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGSEGV, &sa, &g_prev_sigsegv) == 0) {
            g_sigsegv_installed = true;
        }
    }
#endif

    /* Commit main thread TEB (0x00100000) and 2 MB stack (0x01000000..0x01200000) */
    cpu->teb32_va = HM2_TEB32_VA;
    hm2_arena_commit(g_arena_base, HM2_TEB32_VA, 0x10000u);
    hm2_arena_commit(g_arena_base, HM2_STACK32_BASE, HM2_STACK32_SIZE);
    hm2_arena_commit(g_arena_base, HM2_COM_VTABLE_BASE, 0x40000u);

    hm2_w32(cpu, HM2_TEB32_VA + 0x00, 0xFFFFFFFFu);
    hm2_w32(cpu, HM2_TEB32_VA + 0x04, HM2_STACK32_BASE + HM2_STACK32_SIZE);
    hm2_w32(cpu, HM2_TEB32_VA + 0x08, HM2_STACK32_BASE);
    hm2_w32(cpu, HM2_TEB32_VA + 0x18, HM2_TEB32_VA);
    hm2_w32(cpu, HM2_TEB32_VA + 0x24, hm2_current_thread_id());

    cpu->esp    = HM2_STACK32_BASE + HM2_STACK32_SIZE - 0x200u;
    cpu->ebp    = cpu->esp;
    cpu->fpu_cw = 0x027Fu;

    g_va_sys_interface_ptr  = 0u;
    g_va_get_geom_by_ref_fn = 0u;
    g_va_string_set_text    = 0u;
    g_static_recomp_active  = false;
    g_recomp_hash_ready     = false;
    hm2_x86_reset_hotspots();
    hm2_win32_bridge_init(cpu);

    if (hm2_rt_load_pe_dll(cpu, "hitman2.exe", false) != 0x00400000u) {
        return false;
    }
    return true;
}

void hm2_rt_shutdown(Hm2CpuState *cpu) {
    g_arena_shutting_down = true;
    hm2_memory_barrier();
#ifdef _WIN32
    if (g_veh_handle) {
        RemoveVectoredExceptionHandler(g_veh_handle);
        g_veh_handle = NULL;
    }
#elif !defined(__EMSCRIPTEN__)
    if (g_sigsegv_installed) {
        sigaction(SIGSEGV, &g_prev_sigsegv, NULL);
        g_sigsegv_installed = false;
    }
#endif
    hm2_win32_bridge_shutdown();
    if (g_arena_base) {
        uint8_t *old = g_arena_base;
        g_arena_base = NULL;
        hm2_memory_barrier();
        hm2_arena_release(old, (size_t)HM2_ARENA_SIZE);
    }
    if (cpu) cpu->mem_base = NULL;
    hm2_mutex_destroy(&g_heap_cs);
}

uint32_t hm2_rt_get_exe_entry_va(void) {
    for (int i = 0; i < g_pe_mod_count; ++i) {
        if (!g_pe_mods[i].is_dll && g_pe_mods[i].entry_va != 0) {
            return g_pe_mods[i].entry_va;
        }
    }
    return 0x005A184Eu;
}

int hm2_rt_run_full_game(Hm2CpuState *cpu) {
    cpu->halted      = false;
    cpu->step_budget = 0; /* Unlimited: run the complete game loop! */
    uint32_t entry_va = hm2_rt_get_exe_entry_va();
    hm2_push32(cpu, HM2_SENTINEL_RET_VA);
    Hm2RecompFn fn = hm2_rt_lookup_recomp(entry_va);
    if (fn) {
        cpu->eip = entry_va;
        fn(cpu);
        if (!cpu->halted && cpu->eip != HM2_SENTINEL_RET_VA) {
            hm2_x86_run_until_sentinel(cpu, cpu->eip, HM2_SENTINEL_RET_VA);
        }
    } else {
        hm2_x86_run_until_sentinel(cpu, entry_va, HM2_SENTINEL_RET_VA);
    }
    return cpu->exit_code;
}
