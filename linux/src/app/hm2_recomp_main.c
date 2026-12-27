/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_recomp.exe — Hitman 2: Silent Assassin Native Windows x64 Playable Game Runtime
 *
 * Executes the complete Hitman 2: Silent Assassin game (Glacier 1 Engine) via our
 * C11 x86->x64 static recompilation + execution runtime over the 4 GB Virtual Arena,
 * with:
 *   - 1920x1080+ Widescreen (Hor+) resolution & Windowed / Borderless / Fullscreen
 *   - Selectable Direct3D 11, Vulkan 1.x, and OpenGL 3.3+ presentation backends
 *   - Non-destructive Mod Overlay VFS (mods/ priority over read-only game_files/)
 *   - External 8-language UTF-8 localization (locales/<lang>.json)
 */

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm2/hm2_types.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_config.h"
#include "hm2/hm2_vfs.h"
#include "hm2/hm2_i18n.h"
#include "hm2/hm2_recomp_rt.h"

static void get_exe_root_dir(char out_root[HM2_MAX_PATH]) {
#ifdef _WIN32
    char mod_path[HM2_MAX_PATH] = {0};
    GetModuleFileNameA(NULL, mod_path, sizeof(mod_path) - 1);
    char *slash = strrchr(mod_path, '\\');
    if (slash) *slash = '\0';
    char probe[HM2_MAX_PATH];
    snprintf(probe, sizeof(probe), "%s\\%s", mod_path, HM2_GAME_SUBDIR);
    if (GetFileAttributesA(probe) == INVALID_FILE_ATTRIBUTES) {
        char *parent = strrchr(mod_path, '\\');
        if (parent) *parent = '\0';
    }
    snprintf(out_root, HM2_MAX_PATH, "%s", mod_path);
#elif defined(__EMSCRIPTEN__)
    snprintf(out_root, HM2_MAX_PATH, "/hm2");
#else
    char exe_path[HM2_MAX_PATH] = {0};
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n > 0) {
        exe_path[n] = '\0';
        char *slash = strrchr(exe_path, '/');
        if (slash) *slash = '\0';
        char probe[HM2_MAX_PATH];
        snprintf(probe, sizeof(probe), "%s/%s", exe_path, HM2_GAME_SUBDIR);
        if (!hm2_path_is_dir(probe)) {
            char *parent = strrchr(exe_path, '/');
            if (parent) {
                *parent = '\0';
                snprintf(probe, sizeof(probe), "%s/%s", exe_path, HM2_GAME_SUBDIR);
            }
        }
        if (hm2_path_is_dir(probe)) {
            snprintf(out_root, HM2_MAX_PATH, "%s", exe_path);
            return;
        }
    }
    if (!getcwd(out_root, HM2_MAX_PATH)) {
        snprintf(out_root, HM2_MAX_PATH, ".");
    }
#endif
}

static int run_hm2_app(const char *cmd_line, const char *root_override) {
    char root_dir[HM2_MAX_PATH], cfg_path[HM2_MAX_PATH];
    if (root_override && root_override[0]) snprintf(root_dir, sizeof(root_dir), "%s", root_override);
    else get_exe_root_dir(root_dir);

    Hm2Config cfg;
    hm2_config_init_defaults(&cfg, root_dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s" HM2_PATH_SEP_STR "hm2_config.ini", cfg.userdata_dir);
    hm2_normalize_slashes(cfg_path);
    hm2_config_load(&cfg, cfg_path);

    uint64_t boot_test_budget = 0;
    bool run_profile = false;
    char boot_scene_buf[128] = {0};
    if (cmd_line) {
        if (strstr(cmd_line, "--api vulkan"))      cfg.render_api = HM2_RENDER_VULKAN;
        else if (strstr(cmd_line, "--api opengl")) cfg.render_api = HM2_RENDER_OPENGL;
        else if (strstr(cmd_line, "--api d3d11"))  cfg.render_api = HM2_RENDER_D3D11;
        else if (strstr(cmd_line, "--api webgl2")) cfg.render_api = HM2_RENDER_WEBGL2;
        if (strstr(cmd_line, "--boot-test"))       boot_test_budget = 2500000000ULL;
        if (strstr(cmd_line, "--profile"))       { boot_test_budget = 900000000ULL; run_profile = true; }
        const char *st_arg = strstr(cmd_line, "--steps ");
        if (st_arg) boot_test_budget = hm2_strtoui64(st_arg + 8, NULL, 10);
        const char *bs = strstr(cmd_line, "--boot-scene ");
        if (bs) {
            bs += 13;
            size_t bi = 0;
            while (bs[bi] && bs[bi] != ' ' && bi + 1 < sizeof(boot_scene_buf)) { boot_scene_buf[bi] = bs[bi]; bi++; }
            boot_scene_buf[bi] = '\0';
            if (boot_test_budget == 0) boot_test_budget = 400000000ULL;
        }
    }

    Hm2ValidationReport val;
    if (hm2_validate_game_files(cfg.game_dir, &val) != HM2_VAL_OK) {
        if (!boot_test_budget) {
#ifdef _WIN32
            wchar_t wmsg[1024] = {0};
            MultiByteToWideChar(CP_UTF8, 0, val.summary, -1, wmsg, 1023);
            MessageBoxW(NULL, wmsg, L"Hitman 2: Silent Assassin — Arquivos Originais Ausentes", MB_ICONWARNING | MB_OK);
#else
            fprintf(stderr, "[HM2] %s\n", val.summary);
#endif
        }
        return 1;
    }
#ifndef _WIN32
    printf("[HM2] %s\n", val.summary);
#endif

    Hm2Vfs vfs;
    Hm2I18n i18n;
    hm2_vfs_init(&vfs, &cfg);
    hm2_i18n_init(&i18n, cfg.locales_dir, cfg.language, &vfs);
#ifndef _WIN32
    printf("[HM2] VFS initialized (%d scenes), initializing Arena...\n", vfs.scene_count);
#endif

    Hm2CpuState *cpu = (Hm2CpuState *)calloc(1, sizeof(Hm2CpuState));
    if (!hm2_rt_init(cpu, &cfg, &vfs, &i18n)) {
#ifdef _WIN32
        MessageBoxW(NULL, L"Falha ao inicializar a Arena x64 de 4 GB.", L"Erro Fatal", MB_ICONERROR);
#else
        fprintf(stderr, "[HM2] Falha ao inicializar a Arena Virtual.\n");
#endif
        free(cpu);
        return 2;
    }
#ifndef _WIN32
    printf("[HM2] Arena & Bridge ready (entry=0x%08X), starting engine...\n", hm2_rt_get_exe_entry_va());
#endif

    int rc = 0;
    if (boot_test_budget > 0) {
        extern void hm2_prof_enable(bool enable);
        extern void hm2_prof_dump(const char *path);
        if (run_profile) hm2_prof_enable(true);
        cpu->boot_scene_override = boot_scene_buf[0] ? boot_scene_buf : NULL;
        cpu->halted      = false;
        cpu->step_budget = boot_test_budget;
        uint64_t fq = hm2_qpc_freq();
        uint64_t t0 = hm2_qpc_now();
        hm2_push32(cpu, HM2_SENTINEL_RET_VA);
        hm2_x86_run_until_sentinel(cpu, hm2_rt_get_exe_entry_va(), HM2_SENTINEL_RET_VA);
        uint64_t t1 = hm2_qpc_now();
        double total_secs = fq ? ((double)(t1 - t0) / (double)fq) : 0.0;

        hm2_mkdir_p(cfg.userdata_dir);
        if (run_profile) {
            char ppath[HM2_MAX_PATH];
            snprintf(ppath, sizeof(ppath), "%s" HM2_PATH_SEP_STR "profiler_hotspots.txt", cfg.userdata_dir);
            hm2_normalize_slashes(ppath);
            hm2_prof_dump(ppath);
        }
        char rep[HM2_MAX_PATH];
        snprintf(rep, sizeof(rep), "%s" HM2_PATH_SEP_STR "boot_trace_report.txt", cfg.userdata_dir);
        hm2_normalize_slashes(rep);
        FILE *fp = fopen(rep, "wb");
        if (fp) {
            extern uint64_t hm2_get_frames_swapped(void);
            extern void hm2_get_postload_stats(uint64_t *out_frames, double *out_secs);
            uint64_t pl_frames = 0;
            double pl_secs = 0.0;
            uint32_t arena_bump = 0, arena_live = 0;
            hm2_get_postload_stats(&pl_frames, &pl_secs);
            hm2_rt_arena_get_stats(&arena_bump, &arena_live);
            double pl_fps = (pl_secs > 0.001) ? ((double)pl_frames / pl_secs) : 0.0;
            fprintf(fp, "=== HITMAN 2 REAL ENGINE BOOT TRACE ===\n");
            fprintf(fp, "Instructions Retired : %llu\n", (unsigned long long)cpu->instructions_retired);
            fprintf(fp, "Calls Dispatched     : %llu\n", (unsigned long long)cpu->calls_dispatched);
            fprintf(fp, "Win32/GL/DX Thunks   : %llu\n", (unsigned long long)cpu->thunks_invoked);
            fprintf(fp, "Frames Swapped (GPU) : %llu\n", (unsigned long long)hm2_get_frames_swapped());
            fprintf(fp, "Elapsed Total (s)    : %.3f\n", total_secs);
            fprintf(fp, "Post-Load Frames     : %llu\n", (unsigned long long)pl_frames);
            fprintf(fp, "Post-Load Elapsed(s) : %.3f\n", pl_secs);
            fprintf(fp, "Post-Load Avg FPS    : %.2f\n", pl_fps);
            fprintf(fp, "Arena Bump (MB)      : %.2f\n", (double)arena_bump / (1024.0 * 1024.0));
            fprintf(fp, "Arena Live (MB)      : %.2f\n", (double)arena_live / (1024.0 * 1024.0));
            fprintf(fp, "Stop EIP             : 0x%08X\n", cpu->eip);
            fprintf(fp, "Last Symbol/Error    : %s\n", cpu->last_symbol);
            fprintf(fp, "Last Thunk           : %s\n", cpu->last_thunk_ptr ? cpu->last_thunk_ptr : cpu->last_thunk);
            fprintf(fp, "Exit Code            : %d\n", cpu->exit_code);
            fclose(fp);
        }
    } else {
        rc = hm2_rt_run_full_game(cpu);
#ifndef _WIN32
        printf("[HM2] Engine exited (rc=%d, eip=0x%08X, sym=%s, thunk=%s)\n",
               rc, cpu->eip, cpu->last_symbol,
               cpu->last_thunk_ptr ? cpu->last_thunk_ptr : cpu->last_thunk);
#endif
    }

    hm2_rt_shutdown(cpu);
    free(cpu);
    hm2_i18n_shutdown(&i18n);
    hm2_vfs_shutdown(&vfs);
    return rc;
}

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShowCmd) {
    (void)hInst; (void)hPrev; (void)nShowCmd;
    SetProcessDPIAware();
    {
        typedef void (WINAPI *PFN_DisableGhost)(void);
        HMODULE hu32 = GetModuleHandleA("user32.dll");
        PFN_DisableGhost pfn = hu32 ? (PFN_DisableGhost)(void *)GetProcAddress(hu32, "DisableProcessWindowsGhosting") : NULL;
        if (pfn) pfn();
    }
    return run_hm2_app(lpCmdLine, NULL);
}
#else
int main(int argc, char **argv) {
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
    if (argc == 1) {
        char self_path[HM2_MAX_PATH] = {0};
        ssize_t n = readlink("/proc/self/exe", self_path, sizeof(self_path) - 1);
        if (n > 0) {
            self_path[n] = '\0';
            char *sl = strrchr(self_path, '/');
            if (sl) {
                *sl = '\0';
                char launcher_bin[HM2_MAX_PATH];
                snprintf(launcher_bin, sizeof(launcher_bin), "%s/hm2_launcher", self_path);
                if (access(launcher_bin, X_OK) == 0) {
                    char *l_argv[] = { launcher_bin, NULL };
                    execv(launcher_bin, l_argv);
                }
            }
        }
    }
#endif
    char cmd[1024] = {0};
    const char *root_override = NULL;
    size_t pos = 0;
    for (int i = 1; i < argc && pos + 2 < sizeof(cmd); ++i) {
        if (strcmp(argv[i], "--from-launcher") == 0 || strcmp(argv[i], "--direct") == 0) {
            continue;
        }
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            root_override = argv[++i];
            continue;
        }
        int n = snprintf(cmd + pos, sizeof(cmd) - pos, "%s%s", (pos > 0) ? " " : "", argv[i]);
        if (n > 0) pos += (size_t)n;
    }
#ifdef __EMSCRIPTEN__
    if (!root_override) root_override = "/hm2";
#endif
    return run_hm2_app(cmd, root_override);
}
#endif
