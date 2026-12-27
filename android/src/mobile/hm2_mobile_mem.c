/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mobile_mem.c — Scene-Partitioned Low-RAM Budget Manager for 4 GB / 1.3 GB Free Android Devices
 */
#include "hm2/hm2_mobile_mem.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_recomp_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#define HM2_MAX_TRIM_CBS 8

static struct {
    bool                 inited;
    Hm2Mutex             mtx;
    char                 active_scene[128];
    uint32_t             scene_transitions;
    uint64_t             budget_soft_bytes;
    uint64_t             budget_hard_bytes;
    uint64_t             partition_bytes[HM2_PART_COUNT];
    uint64_t             total_reclaimed_bytes;
    Hm2MemPressureLevel  pressure;
    uint64_t             last_poll_ms;
    Hm2MemTrimCallback   trim_cbs[HM2_MAX_TRIM_CBS];
    int                  trim_cb_count;
} g_mem;

static uint64_t read_process_rss_bytes(void) {
    FILE *fp = fopen("/proc/self/statm", "rb");
    if (!fp) return 0;
    unsigned long size_pages = 0, rss_pages = 0;
    int got = fscanf(fp, "%lu %lu", &size_pages, &rss_pages);
    fclose(fp);
    if (got < 2) return 0;
    long page_sz = sysconf(_SC_PAGESIZE);
    if (page_sz <= 0) page_sz = 4096;
    return (uint64_t)rss_pages * (uint64_t)page_sz;
}

static uint64_t read_system_avail_bytes(void) {
    FILE *fp = fopen("/proc/meminfo", "rb");
    if (!fp) return 0;
    char line[256];
    uint64_t avail_kb = 0, free_kb = 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned long v = 0;
        if (sscanf(line, "MemAvailable: %lu kB", &v) == 1) {
            avail_kb = (uint64_t)v;
            break;
        }
        if (sscanf(line, "MemFree: %lu kB", &v) == 1) {
            free_kb = (uint64_t)v;
        }
    }
    fclose(fp);
    uint64_t kb = avail_kb ? avail_kb : free_kb;
    return kb * 1024ULL;
}

static void extract_scene_stem(const char *path, char out[128]) {
    if (!path || !path[0]) {
        snprintf(out, 128, "Boot");
        return;
    }
    const char *base = strrchr(path, '/');
    const char *bs   = strrchr(path, '\\');
    if (bs && (!base || bs > base)) base = bs;
    base = base ? (base + 1) : path;
    snprintf(out, 128, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
}

void hm2_mobile_mem_init(uint32_t device_free_ram_mb) {
    if (g_mem.inited) return;
    memset(&g_mem, 0, sizeof(g_mem));
    hm2_mutex_init(&g_mem.mtx);

    /* For 1.3 GB free RAM (1300 MB):
     *   - Soft trim at ~42% (~550 MB)
     *   - Hard trim at ~56% (~728 MB)
     * Leaving >= 550 MB free headroom so Android 13 LMK never kills the process! */
    if (device_free_ram_mb < 512u) device_free_ram_mb = 512u;
    uint64_t free_bytes = (uint64_t)device_free_ram_mb * 1024ULL * 1024ULL;
    g_mem.budget_soft_bytes = (free_bytes * 42ULL) / 100ULL;
    g_mem.budget_hard_bytes = (free_bytes * 56ULL) / 100ULL;
    snprintf(g_mem.active_scene, sizeof(g_mem.active_scene), "Boot/Core");
    g_mem.pressure = HM2_MEM_OK;
    g_mem.inited = true;

    printf("[HM2 MEM] Partitioned Low-RAM manager active (free_target=%u MB, soft=%llu MB, hard=%llu MB)\n",
           device_free_ram_mb,
           (unsigned long long)(g_mem.budget_soft_bytes / (1024ULL * 1024ULL)),
           (unsigned long long)(g_mem.budget_hard_bytes / (1024ULL * 1024ULL)));
}

void hm2_mobile_mem_shutdown(void) {
    if (!g_mem.inited) return;
    hm2_mutex_destroy(&g_mem.mtx);
    memset(&g_mem, 0, sizeof(g_mem));
}

void hm2_mobile_mem_register_trim_cb(Hm2MemTrimCallback cb) {
    if (!cb || !g_mem.inited) return;
    hm2_mutex_lock(&g_mem.mtx);
    if (g_mem.trim_cb_count < HM2_MAX_TRIM_CBS) {
        g_mem.trim_cbs[g_mem.trim_cb_count++] = cb;
    }
    hm2_mutex_unlock(&g_mem.mtx);
}

void hm2_mobile_mem_set_partition_bytes(Hm2MemPartition part, uint64_t bytes) {
    if (!g_mem.inited || part >= HM2_PART_COUNT) return;
    hm2_mutex_lock(&g_mem.mtx);
    g_mem.partition_bytes[part] = bytes;
    hm2_mutex_unlock(&g_mem.mtx);
}

void hm2_mobile_mem_add_partition_bytes(Hm2MemPartition part, int64_t delta) {
    if (!g_mem.inited || part >= HM2_PART_COUNT) return;
    hm2_mutex_lock(&g_mem.mtx);
    if (delta >= 0) {
        g_mem.partition_bytes[part] += (uint64_t)delta;
    } else {
        uint64_t sub = (uint64_t)(-delta);
        g_mem.partition_bytes[part] = (g_mem.partition_bytes[part] > sub) ? (g_mem.partition_bytes[part] - sub) : 0ULL;
    }
    hm2_mutex_unlock(&g_mem.mtx);
}

size_t hm2_mobile_mem_purge_now(Hm2MemPressureLevel level, const char *reason) {
    if (!g_mem.inited) return 0;

    /* 1. Reclaim every free page in the 4 GB virtual arena back to Android kernel via madvise(MADV_DONTNEED) */
    size_t arena_reclaimed = hm2_rt_arena_purge_free_pages();

    /* 2. Notify registered subsystems (ZIP cache flush, GPU scratch/staging buffer trim) */
    Hm2MemTrimCallback cbs[HM2_MAX_TRIM_CBS];
    int cb_cnt = 0;
    hm2_mutex_lock(&g_mem.mtx);
    cb_cnt = g_mem.trim_cb_count;
    for (int i = 0; i < cb_cnt; ++i) cbs[i] = g_mem.trim_cbs[i];
    g_mem.total_reclaimed_bytes += arena_reclaimed;
    hm2_mutex_unlock(&g_mem.mtx);

    for (int i = 0; i < cb_cnt; ++i) {
        if (cbs[i]) cbs[i](level, reason ? reason : "purge");
    }

#if defined(__GLIBC__)
    malloc_trim(0);
#endif

    uint64_t rss_mb = read_process_rss_bytes() / (1024ULL * 1024ULL);
    printf("[HM2 MEM] Purge(%s, lvl=%d): arena_reclaimed=%.2f MB | process_rss=%llu MB\n",
           reason ? reason : "manual", (int)level,
           (double)arena_reclaimed / (1024.0 * 1024.0),
           (unsigned long long)rss_mb);
    return arena_reclaimed;
}

void hm2_mobile_mem_on_scene_open(const char *scene_path) {
    if (!g_mem.inited || !scene_path) return;
    char stem[128];
    extract_scene_stem(scene_path, stem);

    bool changed = false;
    hm2_mutex_lock(&g_mem.mtx);
    if (hm2_stricmp(g_mem.active_scene, stem) != 0) {
        snprintf(g_mem.active_scene, sizeof(g_mem.active_scene), "%s", stem);
        g_mem.scene_transitions++;
        changed = true;
    }
    hm2_mutex_unlock(&g_mem.mtx);

    if (changed) {
        printf("[HM2 SCENE] Entering partition '%s' (transition #%u) -> purging previous scene RAM...\n",
               stem, g_mem.scene_transitions);
        hm2_mobile_mem_purge_now(HM2_MEM_MODERATE, "scene_transition");
    }
}

Hm2MemPressureLevel hm2_mobile_mem_poll_pressure(void) {
    if (!g_mem.inited) return HM2_MEM_OK;
    uint64_t now = hm2_time_ms();
    if (g_mem.last_poll_ms != 0 && (now - g_mem.last_poll_ms) < 2000u) {
        return g_mem.pressure;
    }
    g_mem.last_poll_ms = now;

    uint64_t rss   = read_process_rss_bytes();
    uint64_t avail = read_system_avail_bytes();
    uint32_t bump_b = 0, live_b = 0;
    hm2_rt_arena_get_stats(&bump_b, &live_b);
    hm2_mobile_mem_set_partition_bytes(HM2_PART_ACTIVE_SCENE, live_b);

    Hm2MemPressureLevel lvl = HM2_MEM_OK;
    if ((rss >= g_mem.budget_hard_bytes) || (avail > 0 && avail < 240ULL * 1024ULL * 1024ULL)) {
        lvl = HM2_MEM_CRITICAL;
    } else if ((rss >= g_mem.budget_soft_bytes) || (avail > 0 && avail < 380ULL * 1024ULL * 1024ULL)) {
        lvl = HM2_MEM_MODERATE;
    }

    hm2_mutex_lock(&g_mem.mtx);
    g_mem.pressure = lvl;
    hm2_mutex_unlock(&g_mem.mtx);

    if (lvl != HM2_MEM_OK) {
        hm2_mobile_mem_purge_now(lvl, (lvl == HM2_MEM_CRITICAL) ? "rss_critical" : "rss_moderate");
    }
    return lvl;
}

void hm2_mobile_mem_on_android_trim(int android_trim_level) {
    if (!g_mem.inited) return;
    /* Android ComponentCallbacks2 constants:
     *   TRIM_MEMORY_RUNNING_MODERATE = 5
     *   TRIM_MEMORY_RUNNING_LOW      = 10
     *   TRIM_MEMORY_RUNNING_CRITICAL = 15
     *   TRIM_MEMORY_UI_HIDDEN        = 20
     *   TRIM_MEMORY_COMPLETE         = 80 */
    Hm2MemPressureLevel lvl = (android_trim_level >= 15) ? HM2_MEM_CRITICAL : HM2_MEM_MODERATE;
    hm2_mutex_lock(&g_mem.mtx);
    g_mem.pressure = lvl;
    hm2_mutex_unlock(&g_mem.mtx);
    hm2_mobile_mem_purge_now(lvl, "android_onTrimMemory");
}

void hm2_mobile_mem_get_stats(Hm2MobileMemStats *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!g_mem.inited) return;

    hm2_mutex_lock(&g_mem.mtx);
    snprintf(out_stats->active_scene, sizeof(out_stats->active_scene), "%s", g_mem.active_scene);
    out_stats->scene_transitions     = g_mem.scene_transitions;
    out_stats->budget_target_bytes   = g_mem.budget_soft_bytes;
    out_stats->total_reclaimed_bytes = g_mem.total_reclaimed_bytes;
    out_stats->pressure              = g_mem.pressure;
    memcpy(out_stats->partition_bytes, g_mem.partition_bytes, sizeof(out_stats->partition_bytes));
    hm2_mutex_unlock(&g_mem.mtx);

    out_stats->rss_bytes       = read_process_rss_bytes();
    out_stats->avail_ram_bytes = read_system_avail_bytes();
}

bool hm2_mobile_mem_use_compact_textures(void) {
    /* Always enable RGB565 / compact textures on 1.3 GB free RAM target to halve Mali LPDDR4X VRAM! */
    return true;
}

int32_t hm2_mobile_mem_max_texture_dim(void) {
    /* Under critical RAM pressure, downscale future >512px textures to 512px; normally allow 1024px */
    return (g_mem.pressure == HM2_MEM_CRITICAL) ? 512 : 1024;
}
