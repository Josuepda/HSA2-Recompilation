/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mediatek_opt.c — MediaTek MT6833P (Dimensity 700/6020) Topology, Affinity, Thermal & NEON SIMD
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_platform.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__linux__)
#include <sched.h>
#endif

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define HM2_HAS_NEON 1
#else
#define HM2_HAS_NEON 0
#endif

static Hm2SocInfo g_soc;
static bool       g_soc_inited = false;
static uint64_t   g_last_therm_ms = 0;
static float      g_cached_therm_c = 36.0f;

static uint32_t read_sysfs_u32(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0u;
    unsigned long val = 0;
    if (fscanf(fp, "%lu", &val) != 1) val = 0;
    fclose(fp);
    return (uint32_t)val;
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        if (hm2_strnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

void hm2_mtk_init(void) {
    if (g_soc_inited) return;
    memset(&g_soc, 0, sizeof(g_soc));
    snprintf(g_soc.soc_name, sizeof(g_soc.soc_name), "Generic ARM64/POSIX");

    /* 1. Probe /proc/cpuinfo for MediaTek / MT6833 / Dimensity / Helio branding */
    FILE *fp = fopen("/proc/cpuinfo", "rb");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "Hardware", 8) == 0 || strncmp(line, "model name", 10) == 0) {
                char *colon = strchr(line, ':');
                if (colon) {
                    colon++;
                    while (*colon == ' ' || *colon == '\t') colon++;
                    size_t len = strlen(colon);
                    while (len > 0 && (colon[len - 1] == '\n' || colon[len - 1] == '\r')) colon[--len] = '\0';
                    if (len > 0) {
                        snprintf(g_soc.soc_name, sizeof(g_soc.soc_name), "%s", colon);
                        if (str_contains_ci(colon, "MT6") || str_contains_ci(colon, "MT8") ||
                            str_contains_ci(colon, "MediaTek") || str_contains_ci(colon, "Dimensity") ||
                            str_contains_ci(colon, "Helio")) {
                            g_soc.is_mediatek = true;
                        }
                    }
                }
            }
        }
        fclose(fp);
    }

    /* 2. Discover big.LITTLE topology via cpuinfo_max_freq & cpu_capacity */
    long ncpu = sysconf(_SC_NPROCESSORS_CONF);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > 32) ncpu = 32;
    g_soc.total_cores = (int)ncpu;

    uint32_t freqs[32] = {0};
    uint32_t caps[32]  = {0};
    uint32_t max_freq  = 0;
    uint32_t min_freq  = 0xFFFFFFFFu;
    uint32_t max_cap   = 0;
    uint32_t min_cap   = 0xFFFFFFFFu;

    for (int i = 0; i < g_soc.total_cores; ++i) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        freqs[i] = read_sysfs_u32(path);
        if (freqs[i] > 0) {
            if (freqs[i] > max_freq) max_freq = freqs[i];
            if (freqs[i] < min_freq) min_freq = freqs[i];
        }
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        caps[i] = read_sysfs_u32(path);
        if (caps[i] > 0) {
            if (caps[i] > max_cap) max_cap = caps[i];
            if (caps[i] < min_cap) min_cap = caps[i];
        }
    }

    bool hetero_cap  = (max_cap > 0 && min_cap < max_cap);
    bool hetero_freq = (max_freq > 0 && min_freq < max_freq);

    for (int i = 0; i < g_soc.total_cores; ++i) {
        bool is_big = false;
        if (hetero_cap) {
            /* MT6833P: Cortex-A76 capacity ~1024, Cortex-A55 capacity ~450-550 */
            is_big = (caps[i] >= (max_cap * 3u) / 4u);
        } else if (hetero_freq) {
            is_big = (freqs[i] >= (max_freq * 95u) / 100u);
        } else if (g_soc.is_mediatek && g_soc.total_cores == 8) {
            /* Standard MediaTek Dimensity 700 / MT6833P layout: CPU 0..5 = A55, CPU 6..7 = A76 */
            is_big = (i >= 6);
        } else {
            /* Homogeneous CPU (e.g. desktop host) */
            is_big = (i < (g_soc.total_cores + 1) / 2);
        }

        if (is_big) {
            g_soc.big_core_mask |= (1u << i);
            g_soc.big_core_count++;
            if (freqs[i] > g_soc.max_big_khz) g_soc.max_big_khz = freqs[i];
        } else {
            g_soc.little_core_mask |= (1u << i);
            g_soc.little_core_count++;
            if (freqs[i] > g_soc.max_little_khz) g_soc.max_little_khz = freqs[i];
        }
    }

    if (g_soc.big_core_mask == 0) {
        g_soc.big_core_mask = (g_soc.total_cores >= 32) ? 0xFFFFFFFFu : ((1u << g_soc.total_cores) - 1u);
        g_soc.big_core_count = g_soc.total_cores;
    }
    if (g_soc.little_core_mask == 0) {
        g_soc.little_core_mask = g_soc.big_core_mask;
        g_soc.little_core_count = g_soc.big_core_count;
    }

    g_soc_inited = true;
    printf("[HM2 MTK] SoC='%s' (MediaTek=%d) cores=%d big=%d(mask=0x%X,%uMHz) LITTLE=%d(mask=0x%X,%uMHz) NEON=%d\n",
           g_soc.soc_name, g_soc.is_mediatek ? 1 : 0, g_soc.total_cores,
           g_soc.big_core_count, g_soc.big_core_mask, g_soc.max_big_khz / 1000u,
           g_soc.little_core_count, g_soc.little_core_mask, g_soc.max_little_khz / 1000u,
           HM2_HAS_NEON);
}

const Hm2SocInfo *hm2_mtk_get_info(void) {
    if (!g_soc_inited) hm2_mtk_init();
    return &g_soc;
}

static bool pin_mask(uint32_t mask) {
#if defined(__linux__)
    if (mask == 0) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < 32; ++i) {
        if (mask & (1u << i)) CPU_SET(i, &set);
    }
    return sched_setaffinity(0, sizeof(set), &set) == 0;
#else
    (void)mask;
    return false;
#endif
}

bool hm2_mtk_pin_big_cores(void) {
    if (!g_soc_inited) hm2_mtk_init();
    return pin_mask(g_soc.big_core_mask);
}

bool hm2_mtk_pin_little_cores(void) {
    if (!g_soc_inited) hm2_mtk_init();
    return pin_mask(g_soc.little_core_mask);
}

float hm2_mtk_sample_thermal_c(void) {
    uint64_t now = hm2_time_ms();
    if (g_last_therm_ms != 0 && (now - g_last_therm_ms) < 2000u) {
        return g_cached_therm_c;
    }
    g_last_therm_ms = now;

    /* Probe thermal_zone0..15 for highest realistic CPU/GPU/SoC reading (millidegrees C) */
    float max_c = 0.0f;
    for (int z = 0; z < 16; ++z) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", z);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        long raw = 0;
        if (fscanf(fp, "%ld", &raw) == 1) {
            float c = (raw > 1000) ? ((float)raw / 1000.0f) : (float)raw;
            if (c >= 15.0f && c <= 110.0f && c > max_c) {
                max_c = c;
            }
        }
        fclose(fp);
    }
    if (max_c > 0.0f) g_cached_therm_c = max_c;
    return g_cached_therm_c;
}

float hm2_mtk_recommended_render_scale(void) {
    float t = hm2_mtk_sample_thermal_c();
    if (t >= 76.0f) return 0.72f; /* Hot SoC: drop Mali-G57 fillrate to prevent hard throttle */
    if (t >= 66.0f) return 0.85f; /* Warm SoC: slight scale reduction */
    return 1.0f;
}

int hm2_mtk_recommended_fps_cap(void) {
    float t = hm2_mtk_sample_thermal_c();
    if (t >= 78.0f) return 30;
    if (t >= 70.0f) return 45;
    return 60;
}

/* ============================================================================
 * ARM64 NEON / Portable SIMD Fast-Paths
 * ============================================================================ */
void hm2_simd_mat4_mul(const float a[16], const float b[16], float out[16]) {
#if HM2_HAS_NEON
    float32x4_t a0 = vld1q_f32(&a[0]);
    float32x4_t a1 = vld1q_f32(&a[4]);
    float32x4_t a2 = vld1q_f32(&a[8]);
    float32x4_t a3 = vld1q_f32(&a[12]);
    float r[16];
    for (int col = 0; col < 4; ++col) {
        float32x4_t bc = vld1q_f32(&b[col * 4]);
        float32x4_t acc = vmulq_laneq_f32(a0, bc, 0);
        acc = vmlaq_laneq_f32(acc, a1, bc, 1);
        acc = vmlaq_laneq_f32(acc, a2, bc, 2);
        acc = vmlaq_laneq_f32(acc, a3, bc, 3);
        vst1q_f32(&r[col * 4], acc);
    }
    memcpy(out, r, sizeof(r));
#else
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
#endif
}

void hm2_simd_bgra_to_rgba(const uint8_t *src, uint8_t *dst, size_t npix) {
    size_t i = 0;
#if HM2_HAS_NEON
    for (; i + 16u <= npix; i += 16u) {
        uint8x16x4_t px = vld4q_u8(src + i * 4u);
        uint8x16_t tmp  = px.val[0];
        px.val[0] = px.val[2];
        px.val[2] = tmp;
        vst4q_u8(dst + i * 4u, px);
    }
#endif
    for (; i < npix; ++i) {
        dst[i * 4 + 0] = src[i * 4 + 2];
        dst[i * 4 + 1] = src[i * 4 + 1];
        dst[i * 4 + 2] = src[i * 4 + 0];
        dst[i * 4 + 3] = src[i * 4 + 3];
    }
}

void hm2_simd_rgba_to_rgb565(const uint8_t *src, uint16_t *dst, size_t npix) {
    size_t i = 0;
#if HM2_HAS_NEON
    for (; i + 8u <= npix; i += 8u) {
        uint8x8x4_t px = vld4_u8(src + i * 4u);
        uint16x8_t r5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(px.val[0], 3)), 11);
        uint16x8_t g6 = vshlq_n_u16(vmovl_u8(vshr_n_u8(px.val[1], 2)), 5);
        uint16x8_t b5 = vmovl_u8(vshr_n_u8(px.val[2], 3));
        vst1q_u16(dst + i, vorrq_u16(vorrq_u16(r5, g6), b5));
    }
#endif
    for (; i < npix; ++i) {
        uint16_t r = (uint16_t)(src[i * 4 + 0] >> 3);
        uint16_t g = (uint16_t)(src[i * 4 + 1] >> 2);
        uint16_t b = (uint16_t)(src[i * 4 + 2] >> 3);
        dst[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

void hm2_simd_rgb_to_rgb565(const uint8_t *src, uint16_t *dst, size_t npix) {
    size_t i = 0;
#if HM2_HAS_NEON
    for (; i + 8u <= npix; i += 8u) {
        uint8x8x3_t px = vld3_u8(src + i * 3u);
        uint16x8_t r5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(px.val[0], 3)), 11);
        uint16x8_t g6 = vshlq_n_u16(vmovl_u8(vshr_n_u8(px.val[1], 2)), 5);
        uint16x8_t b5 = vmovl_u8(vshr_n_u8(px.val[2], 3));
        vst1q_u16(dst + i, vorrq_u16(vorrq_u16(r5, g6), b5));
    }
#endif
    for (; i < npix; ++i) {
        uint16_t r = (uint16_t)(src[i * 3 + 0] >> 3);
        uint16_t g = (uint16_t)(src[i * 3 + 1] >> 2);
        uint16_t b = (uint16_t)(src[i * 3 + 2] >> 3);
        dst[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

void hm2_simd_rgba_to_rgba4444(const uint8_t *src, uint16_t *dst, size_t npix) {
    for (size_t i = 0; i < npix; ++i) {
        uint16_t r = (uint16_t)(src[i * 4 + 0] >> 4);
        uint16_t g = (uint16_t)(src[i * 4 + 1] >> 4);
        uint16_t b = (uint16_t)(src[i * 4 + 2] >> 4);
        uint16_t a = (uint16_t)(src[i * 4 + 3] >> 4);
        dst[i] = (uint16_t)((r << 12) | (g << 8) | (b << 4) | a);
    }
}
