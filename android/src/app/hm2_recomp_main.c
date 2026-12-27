/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_recomp_main.c — Standalone POSIX/Linux CLI Runner for Hitman 2 Native Mobile C11 Port
 * (Used to verify the exact C11 runtime, streaming VFS, Arena madvise, MediaTek & Mali code on host!)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm2/hm2_types.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_config.h"
#include "hm2/hm2_vfs.h"
#include "hm2/hm2_i18n.h"
#include "hm2/hm2_recomp_rt.h"
#include "hm2/hm2_gpu_mobile.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_mobile_mem.h"

int main(int argc, char **argv) {
    const char *root_dir = ".";
    Hm2RenderApi api = HM2_RENDER_GLES32;
    uint64_t boot_budget = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) root_dir = argv[++i];
        else if (strcmp(argv[i], "--api") == 0 && i + 1 < argc) api = hm2_render_api_from_code(argv[++i]);
        else if (strcmp(argv[i], "--boot-test") == 0) boot_budget = 50000000ULL;
    }

    hm2_mtk_init();
    hm2_mobile_mem_init(1300u);

    Hm2Config cfg;
    hm2_config_init_defaults(&cfg, root_dir);
    cfg.render_api = api;
    hm2_mobile_gpu_configure(NULL, cfg.render_api, cfg.userdata_dir);

    Hm2ValidationReport val;
    if (hm2_validate_game_files(cfg.game_dir, &val) != HM2_VAL_OK) {
        fprintf(stderr, "[HM2 MOBILE] %s\n", val.summary);
        hm2_mobile_mem_shutdown();
        return 1;
    }

    Hm2Vfs vfs;
    Hm2I18n i18n;
    hm2_vfs_init(&vfs, &cfg);
    hm2_i18n_init(&i18n, cfg.locales_dir, cfg.language, &vfs);

    Hm2CpuState *cpu = (Hm2CpuState *)calloc(1, sizeof(Hm2CpuState));
    if (!cpu || !hm2_rt_init(cpu, &cfg, &vfs, &i18n)) {
        fprintf(stderr, "[HM2 MOBILE] Arena initialization failed!\n");
        free(cpu);
        hm2_i18n_shutdown(&i18n);
        hm2_vfs_shutdown(&vfs);
        hm2_mobile_mem_shutdown();
        return 2;
    }

    int rc = 0;
    if (boot_budget > 0) {
        cpu->step_budget = boot_budget;
        hm2_push32(cpu, HM2_SENTINEL_RET_VA);
        hm2_x86_run_until_sentinel(cpu, hm2_rt_get_exe_entry_va(), HM2_SENTINEL_RET_VA);
    } else {
        rc = hm2_rt_run_full_game(cpu);
    }

    hm2_rt_shutdown(cpu);
    free(cpu);
    hm2_i18n_shutdown(&i18n);
    hm2_vfs_shutdown(&vfs);
    hm2_mobile_mem_shutdown();
    return rc;
}
