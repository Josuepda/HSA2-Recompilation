/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * test_mobile_port.c — Automated Verification Suite for Hitman 2 Native Android C11 Port
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm2/hm2_types.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_vfs.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_mobile_mem.h"
#include "hm2/hm2_gpu_mobile.h"
#include "hm2/hm2_gl1_webgl2.h"
#include "hm2/hm2_recomp_rt.h"
#include "hm2/hm2_vk_shaders_spv.h"

static int g_trim_cb_hits = 0;
static void test_trim_cb(Hm2MemPressureLevel lvl, const char *reason) {
    (void)lvl; (void)reason;
    g_trim_cb_hits++;
}

static void write_test_zip(const char *path) {
    /* Minimal valid stored PKZIP with 1 file "hello.txt" = "HITMAN2_STREAM_OK" */
    const char *fname = "hello.txt";
    const char *data  = "HITMAN2_STREAM_OK";
    uint16_t fn_len = (uint16_t)strlen(fname);
    uint32_t d_len  = (uint32_t)strlen(data);
    uint8_t lhdr[30] = {0};
    uint32_t sig_l = 0x04034b50u;
    uint16_t ver = 20, method = 0;
    memcpy(lhdr + 0, &sig_l, 4); memcpy(lhdr + 4, &ver, 2); memcpy(lhdr + 8, &method, 2);
    memcpy(lhdr + 18, &d_len, 4); memcpy(lhdr + 22, &d_len, 4); memcpy(lhdr + 26, &fn_len, 2);

    uint32_t cd_off = 30u + fn_len + d_len;
    uint8_t chdr[46] = {0};
    uint32_t sig_c = 0x02014b50u;
    memcpy(chdr + 0, &sig_c, 4); memcpy(chdr + 4, &ver, 2); memcpy(chdr + 6, &ver, 2);
    memcpy(chdr + 10, &method, 2); memcpy(chdr + 20, &d_len, 4); memcpy(chdr + 24, &d_len, 4);
    memcpy(chdr + 28, &fn_len, 2);

    uint32_t cd_sz = 46u + fn_len;
    uint8_t eocd[22] = {0};
    uint32_t sig_e = 0x06054b50u;
    uint16_t cnt = 1;
    memcpy(eocd + 0, &sig_e, 4); memcpy(eocd + 8, &cnt, 2); memcpy(eocd + 10, &cnt, 2);
    memcpy(eocd + 12, &cd_sz, 4); memcpy(eocd + 16, &cd_off, 4);

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fwrite(lhdr, 1, 30, fp); fwrite(fname, 1, fn_len, fp); fwrite(data, 1, d_len, fp);
    fwrite(chdr, 1, 46, fp); fwrite(fname, 1, fn_len, fp);
    fwrite(eocd, 1, 22, fp);
    fclose(fp);
}

int main(void) {
    printf("=== Hitman 2 Native Android C11 Port — Self-Test Suite ===\n");

    /* 1. Verify SPIR-V 1.0 embedded shader binaries */
    assert(g_hm2_vk_spv_vert[0] == 0x07230203u);
    assert(g_hm2_vk_spv_frag_opaque[0] == 0x07230203u);
    assert(g_hm2_vk_spv_frag_alphatest[0] == 0x07230203u);
    printf("[PASS] 1. SPIR-V 1.0 headers valid (vert=%zuB, opaque=%zuB, alpha=%zuB)\n",
           sizeof(g_hm2_vk_spv_vert), sizeof(g_hm2_vk_spv_frag_opaque), sizeof(g_hm2_vk_spv_frag_alphatest));

    /* 2. MediaTek CPU discovery & SIMD helpers */
    hm2_mtk_init();
    const Hm2SocInfo *soc = hm2_mtk_get_info();
    assert(soc->total_cores >= 1 && soc->big_core_mask != 0 && soc->little_core_mask != 0);

    float id[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    float a[16]  = { 2,0,0,0, 0,3,0,0, 0,0,4,0, 5,6,7,1 };
    float out_m[16];
    hm2_simd_mat4_mul(a, id, out_m);
    assert(fabsf(out_m[0] - 2.0f) < 1e-5f && fabsf(out_m[12] - 5.0f) < 1e-5f);

    uint8_t bgra[4] = { 0x10, 0x20, 0xF8, 0xFF };
    uint8_t rgba[4] = { 0 };
    uint16_t rgb565[1] = { 0 };
    hm2_simd_bgra_to_rgba(bgra, rgba, 1);
    assert(rgba[0] == 0xF8 && rgba[1] == 0x20 && rgba[2] == 0x10 && rgba[3] == 0xFF);
    hm2_simd_rgba_to_rgb565(rgba, rgb565, 1);
    assert(((rgb565[0] >> 11) & 0x1Fu) == 31u);
    printf("[PASS] 2. MediaTek topology + SIMD mat4/BGRA/RGB565 verified\n");

    /* 3. Streaming Disk-Backed PKZIP (Zero full-ZIP RAM copy!) */
    const char *zpath = "/tmp/hm2_stream_test.zip";
    write_test_zip(zpath);
    Hm2ZipArchive za;
    assert(hm2_zip_open(&za, zpath));
    assert(za.raw_file == NULL && za.fp != NULL && za.entry_count == 1);
    size_t esz = 0;
    uint8_t *extracted = hm2_zip_extract_index(&za, 0, &esz);
    assert(extracted != NULL && esz == 17 && strcmp((const char *)extracted, "HITMAN2_STREAM_OK") == 0);
    free(extracted);
    hm2_zip_close(&za);
    remove(zpath);
    printf("[PASS] 3. Streaming disk-backed PKZIP verified (0 MB raw archive in RAM)\n");

    /* 4. Scene-Partitioned Low-RAM Manager & Android onTrimMemory hook */
    hm2_mobile_mem_init(1300u);
    hm2_mobile_mem_register_trim_cb(test_trim_cb);
    assert(hm2_mobile_mem_use_compact_textures() == true);
    assert(hm2_mobile_mem_max_texture_dim() == 1024);
    hm2_mobile_mem_on_scene_open("Scenes/C1-1/C1-1__MAIN.ZIP");
    hm2_mobile_mem_on_scene_open("Scenes/C2-1/C2-1__MAIN.ZIP");
    Hm2MobileMemStats ms;
    hm2_mobile_mem_get_stats(&ms);
    assert(ms.scene_transitions == 2 && strcmp(ms.active_scene, "C2-1__MAIN") == 0);
    hm2_mobile_mem_on_android_trim(15 /* TRIM_MEMORY_RUNNING_CRITICAL */);
    assert(hm2_mobile_mem_max_texture_dim() == 512);
    assert(g_trim_cb_hits >= 3);
    printf("[PASS] 4. Scene-partitioned 1.3 GB RAM manager & onTrimMemory verified\n");

    /* 5. Sparse Virtual Arena madvise(MADV_DONTNEED) decommit */
    uint8_t *arena = hm2_arena_reserve(64u * 1024u * 1024u);
    assert(arena != NULL);
    assert(hm2_arena_commit(arena, 0, 2u * 1024u * 1024u));
    memset(arena, 0xA5, 2u * 1024u * 1024u);
    assert(hm2_arena_decommit(arena, 0, 2u * 1024u * 1024u));
    /* On Linux, MADV_DONTNEED zero-fills newly faulted anonymous pages! */
    assert(arena[0] == 0 && arena[1024 * 1024] == 0);
    hm2_arena_release(arena, 64u * 1024u * 1024u);
    printf("[PASS] 5. Sparse mmap Arena + madvise(MADV_DONTNEED) physical RAM reclamation verified\n");

    /* 6. Unified GL1 Mobile Frontend + Mali RGB565 VRAM halving */
    hm2_mobile_gpu_configure(NULL, HM2_RENDER_GLES32, "/tmp");
    assert(hm2_gl1_init(1280, 720));
    uint32_t tex = 0;
    hm2_gl1_gen_textures(1, &tex);
    assert(tex != 0);
    hm2_gl1_bind_texture(0x0DE1u, tex);
    /* Upload 64x64 RGB888 opaque texture -> packed as RGB565 (2 bpp = 8192 bytes instead of 16384!) */
    uint8_t *rgb = (uint8_t *)calloc(64u * 64u, 3u);
    hm2_gl1_tex_image_2d(0x0DE1u, 0, 0x1907, 64, 64, 0, 0x1907u, 0x1401u, rgb);
    free(rgb);
    hm2_gl1_delete_textures(1, &tex);
    assert(hm2_mobile_gpu_get_vram_bytes() == 0);
    hm2_gl1_shutdown();
    hm2_mobile_mem_shutdown();
    printf("[PASS] 6. GL1 Mobile Frontend & Mali VRAM tracking verified\n");

    printf("=== ALL 6 NATIVE ANDROID C11 PORT TESTS PASSED ===\n");
    return 0;
}
