/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mod_hooks.c — Mod SDK v2.0 Reversible Runtime Function Hooks & Memory Patches
 *
 * Lets native mod plugins (.dll / .so) temporarily intercept/replace any guest
 * function VA and patch bytes inside the 4 GB virtual arena WITHOUT ever
 * modifying the real game source code or game_files/.
 *
 * Zero overhead when inactive: a single check of g_hm2_mod_hook_count == 0
 * skips the hook table completely.
 */
#include "hm2/hm2_recomp_rt.h"
#include <stdlib.h>
#include <string.h>

#define HM2_MAX_FN_HOOKS     128
#define HM2_MAX_MEM_PATCHES  128
#define HM2_MAX_PATCH_BYTES  256

typedef void (*Hm2RawHookFn)(void *cpu, uint32_t fn_va, void *ud);

typedef struct Hm2FnHookSlot {
    bool         active;
    uint32_t     fn_va;
    Hm2RawHookFn hook;
    void        *user_data;
    Hm2RecompFn  orig_recomp;
} Hm2FnHookSlot;

typedef struct Hm2MemPatchSlot {
    bool     active;
    uint32_t va;
    uint32_t len;
    uint8_t  orig_bytes[HM2_MAX_PATCH_BYTES];
} Hm2MemPatchSlot;

uint32_t               g_hm2_mod_hook_count = 0;
static Hm2FnHookSlot   g_fn_hooks[HM2_MAX_FN_HOOKS];
static Hm2MemPatchSlot g_mem_patches[HM2_MAX_MEM_PATCHES];
static int             g_in_original_call_depth = 0;
static uint32_t        g_bypass_va = 0u;

void hm2_mod_hooks_reset(void) {
    memset(g_fn_hooks, 0, sizeof(g_fn_hooks));
    memset(g_mem_patches, 0, sizeof(g_mem_patches));
    g_hm2_mod_hook_count = 0;
    g_in_original_call_depth = 0;
    g_bypass_va = 0u;
}

bool hm2_mod_register_fn_hook(uint32_t fn_va, Hm2RawHookFn hook, void *ud) {
    if (fn_va == 0u || !hook) return false;

    /* Update existing hook if already registered for this VA */
    for (int i = 0; i < HM2_MAX_FN_HOOKS; ++i) {
        if (g_fn_hooks[i].active && g_fn_hooks[i].fn_va == fn_va) {
            g_fn_hooks[i].hook      = hook;
            g_fn_hooks[i].user_data = ud;
            return true;
        }
    }

    for (int i = 0; i < HM2_MAX_FN_HOOKS; ++i) {
        if (!g_fn_hooks[i].active) {
            g_fn_hooks[i].active      = true;
            g_fn_hooks[i].fn_va       = fn_va;
            g_fn_hooks[i].hook        = hook;
            g_fn_hooks[i].user_data   = ud;
            g_fn_hooks[i].orig_recomp = hm2_rt_lookup_recomp(fn_va);
            g_hm2_mod_hook_count++;
            return true;
        }
    }
    return false;
}

bool hm2_mod_unregister_fn_hook(uint32_t fn_va) {
    for (int i = 0; i < HM2_MAX_FN_HOOKS; ++i) {
        if (g_fn_hooks[i].active && g_fn_hooks[i].fn_va == fn_va) {
            memset(&g_fn_hooks[i], 0, sizeof(g_fn_hooks[i]));
            if (g_hm2_mod_hook_count > 0) g_hm2_mod_hook_count--;
            return true;
        }
    }
    return false;
}

bool hm2_mod_dispatch_hook(Hm2CpuState *cpu, uint32_t fn_va) {
    if (g_hm2_mod_hook_count == 0u || !cpu || fn_va == 0u) return false;
    if (g_in_original_call_depth > 0 && g_bypass_va == fn_va) return false;

    for (int i = 0; i < HM2_MAX_FN_HOOKS; ++i) {
        if (g_fn_hooks[i].active && g_fn_hooks[i].fn_va == fn_va && g_fn_hooks[i].hook) {
            g_fn_hooks[i].hook(cpu, fn_va, g_fn_hooks[i].user_data);
            return true;
        }
    }
    return false;
}

void hm2_mod_call_original_fn(Hm2CpuState *cpu, uint32_t fn_va) {
    if (!cpu || fn_va == 0u) return;

    Hm2RecompFn orig = NULL;
    for (int i = 0; i < HM2_MAX_FN_HOOKS; ++i) {
        if (g_fn_hooks[i].active && g_fn_hooks[i].fn_va == fn_va) {
            orig = g_fn_hooks[i].orig_recomp;
            break;
        }
    }
    if (!orig) orig = hm2_rt_lookup_recomp(fn_va);

    uint32_t prev_bypass = g_bypass_va;
    g_bypass_va = fn_va;
    g_in_original_call_depth++;
    if (orig) {
        orig(cpu);
    } else {
        uint32_t ret_sent = 0x7FF00004u;
        cpu->esp -= 4u;
        hm2_w32(cpu, cpu->esp, ret_sent);
        hm2_x86_run_to_ret(cpu, fn_va, ret_sent, cpu->esp, fn_va);
    }
    g_in_original_call_depth--;
    g_bypass_va = prev_bypass;
}

bool hm2_mod_patch_memory(Hm2CpuState *cpu, uint32_t va, const void *bytes, uint32_t len) {
    if (!cpu || !cpu->mem_base || va < 0x10000u || !bytes || len == 0u || len > HM2_MAX_PATCH_BYTES) {
        return false;
    }
    /* Save original bytes before modifying arena memory so shutdown restores everything cleanly */
    int slot = -1;
    for (int i = 0; i < HM2_MAX_MEM_PATCHES; ++i) {
        if (!g_mem_patches[i].active) { slot = i; break; }
    }
    if (slot < 0) return false;

    g_mem_patches[slot].active = true;
    g_mem_patches[slot].va     = va;
    g_mem_patches[slot].len    = len;
    memcpy(g_mem_patches[slot].orig_bytes, cpu->mem_base + va, len);
    memcpy(cpu->mem_base + va, bytes, len);
    return true;
}

void hm2_mod_revert_all_patches(uint8_t *mem_base) {
    if (!mem_base) return;
    /* Revert in reverse order so overlapping patches unwind cleanly */
    for (int i = HM2_MAX_MEM_PATCHES - 1; i >= 0; --i) {
        if (g_mem_patches[i].active) {
            memcpy(mem_base + g_mem_patches[i].va, g_mem_patches[i].orig_bytes, g_mem_patches[i].len);
            g_mem_patches[i].active = false;
        }
    }
}
