/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mobile_mem.h — Scene-Partitioned Low-RAM Budget Manager (1.3 GB Free RAM Target)
 *
 * Ensures Hitman 2 NEVER resides completely in RAM:
 *   - Divides runtime memory into 4 explicit partitions (Engine Core, Active Scene,
 *     Audio Streaming, GPU Textures)
 *   - Detects scene/mission transitions via VFS opens and purges previous scene pages
 *   - Monitors live /proc/self/statm RSS & /proc/meminfo MemAvailable
 *   - Hooks Android onTrimMemory() to prevent LMK (Low Memory Killer) termination
 */
#ifndef HM2_MOBILE_MEM_H
#define HM2_MOBILE_MEM_H

#include "hm2/hm2_types.h"

typedef enum Hm2MemPartition {
    HM2_PART_ENGINE_CORE  = 0,
    HM2_PART_ACTIVE_SCENE = 1,
    HM2_PART_AUDIO_STREAM = 2,
    HM2_PART_GPU_TEXTURES = 3,
    HM2_PART_COUNT        = 4
} Hm2MemPartition;

typedef enum Hm2MemPressureLevel {
    HM2_MEM_OK       = 0,
    HM2_MEM_MODERATE = 1, /* Soft trim: drop ZIP/scratch caches, madvise free arena pages */
    HM2_MEM_CRITICAL = 2  /* Hard trim: cap future textures, flush everything non-essential */
} Hm2MemPressureLevel;

typedef struct Hm2MobileMemStats {
    char     active_scene[128];
    uint32_t scene_transitions;
    uint64_t rss_bytes;
    uint64_t avail_ram_bytes;
    uint64_t budget_target_bytes;
    uint64_t partition_bytes[HM2_PART_COUNT];
    uint64_t total_reclaimed_bytes;
    Hm2MemPressureLevel pressure;
} Hm2MobileMemStats;

typedef void (*Hm2MemTrimCallback)(Hm2MemPressureLevel level, const char *reason);

/* Initialize with free-RAM target in MB (default 1300 MB -> keeps game RSS < 560 MB!) */
void hm2_mobile_mem_init(uint32_t device_free_ram_mb);
void hm2_mobile_mem_shutdown(void);

/* Register subsystem purge callbacks (bridge ZIP cache, GPU renderer, etc.) */
void hm2_mobile_mem_register_trim_cb(Hm2MemTrimCallback cb);

/* Track partition accounting */
void hm2_mobile_mem_set_partition_bytes(Hm2MemPartition part, uint64_t bytes);
void hm2_mobile_mem_add_partition_bytes(Hm2MemPartition part, int64_t delta);

/* Called whenever VFS opens a scene .ZIP (e.g. Scenes/C1-1/C1-1__MAIN.ZIP) */
void hm2_mobile_mem_on_scene_open(const char *scene_path);

/* Periodic watchdog check (call once per ~60 frames or every 2s) */
Hm2MemPressureLevel hm2_mobile_mem_poll_pressure(void);

/* Called from JNI Activity.onTrimMemory(int level) */
void hm2_mobile_mem_on_android_trim(int android_trim_level);

/* Force full purge of free pages + caches */
size_t hm2_mobile_mem_purge_now(Hm2MemPressureLevel level, const char *reason);

/* Query live stats + Mali texture budget policy */
void     hm2_mobile_mem_get_stats(Hm2MobileMemStats *out_stats);
bool     hm2_mobile_mem_use_compact_textures(void);
int32_t  hm2_mobile_mem_max_texture_dim(void);

#endif /* HM2_MOBILE_MEM_H */
