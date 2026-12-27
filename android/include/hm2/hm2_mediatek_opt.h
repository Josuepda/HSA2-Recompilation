/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_mediatek_opt.h — MediaTek SoC (MT6833P / Dimensity 700 / 6020) Hardware Optimization Layer
 *
 * Provides:
 *   - Automatic big.LITTLE core discovery (Cortex-A76 big vs Cortex-A55 LITTLE)
 *   - Thread affinity pinning (Main/Render -> big, Audio/Streaming/Workers -> LITTLE)
 *   - Thermal monitoring & dynamic render-scale / FPS recommendation
 *   - ARM64 NEON SIMD fast paths (with portable C11 fallback)
 */
#ifndef HM2_MEDIATEK_OPT_H
#define HM2_MEDIATEK_OPT_H

#include "hm2/hm2_types.h"

typedef struct Hm2SocInfo {
    char     soc_name[128];
    bool     is_mediatek;
    int      total_cores;
    int      big_core_count;
    int      little_core_count;
    uint32_t big_core_mask;
    uint32_t little_core_mask;
    uint32_t max_big_khz;
    uint32_t max_little_khz;
} Hm2SocInfo;

void hm2_mtk_init(void);
const Hm2SocInfo *hm2_mtk_get_info(void);

/* Thread affinity helpers (safe no-op if unavailable) */
bool hm2_mtk_pin_big_cores(void);
bool hm2_mtk_pin_little_cores(void);

/* Thermal monitoring (cached every ~2s) and adaptive Mali-G57 scaling */
float hm2_mtk_sample_thermal_c(void);
float hm2_mtk_recommended_render_scale(void);
int   hm2_mtk_recommended_fps_cap(void);

/* ARM64 NEON / portable SIMD helpers */
void hm2_simd_mat4_mul(const float a[16], const float b[16], float out[16]);
void hm2_simd_bgra_to_rgba(const uint8_t *src, uint8_t *dst, size_t npix);
void hm2_simd_rgba_to_rgb565(const uint8_t *src, uint16_t *dst, size_t npix);
void hm2_simd_rgb_to_rgb565(const uint8_t *src, uint16_t *dst, size_t npix);
void hm2_simd_rgba_to_rgba4444(const uint8_t *src, uint16_t *dst, size_t npix);

#endif /* HM2_MEDIATEK_OPT_H */
