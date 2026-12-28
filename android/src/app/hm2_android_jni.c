/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_android_jni.c — Android NDK JNI Entry Point for Hitman 2: Silent Assassin Native C11 Port
 *
 * Bridges Java/Kotlin SurfaceView + SAF Storage + Multi-Touch Virtual Gamepad Overlay
 * directly to the native C11 Glacier 1 runtime on MediaTek MT6833P / ARM Mali-G57 MC2.
 */
#include "hm2/hm2_types.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_config.h"
#include "hm2/hm2_vfs.h"
#include "hm2/hm2_i18n.h"
#include "hm2/hm2_recomp_rt.h"
#include "hm2/hm2_gpu_mobile.h"
#include "hm2/hm2_mobile_mem.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_android_api.h"
#include "hm2/hm2_crash_log.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  "HM2Native", __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "HM2Native", __VA_ARGS__)

typedef struct AndroidRunArgs {
    ANativeWindow *window;
    char           root_dir[HM2_MAX_PATH];
    char           api_code[32];
    char           lang_code[16];
    int            width;
    int            height;
    int            volume;
    int            fps_limit;
    int            aspect_mode;
    int            gfx_quality;
} AndroidRunArgs;

static pthread_t g_game_thread;
static volatile bool g_game_running = false;
static ANativeWindow *g_active_window = NULL;

static void *android_game_thread_main(void *arg) {
    AndroidRunArgs *ra = (AndroidRunArgs *)arg;
    hm2_mtk_init();
    hm2_mtk_pin_big_cores();

    Hm2Config cfg;
    hm2_config_init_defaults(&cfg, ra->root_dir);
    char cfg_path[HM2_MAX_PATH];
    snprintf(cfg_path, sizeof(cfg_path), "%s/hm2_config.ini", cfg.userdata_dir);
    hm2_config_load(&cfg, cfg_path);

    if (ra->width > 0 && ra->height > 0) { cfg.width = ra->width; cfg.height = ra->height; }
    if (ra->api_code[0])  cfg.render_api    = hm2_render_api_from_code(ra->api_code);
    if (ra->lang_code[0]) cfg.language      = hm2_lang_from_code(ra->lang_code);
    if (ra->volume >= 0)  cfg.master_volume = ra->volume;
    if (ra->fps_limit >= 0) cfg.fps_limit   = ra->fps_limit;
    if (ra->aspect_mode >= 0 && ra->aspect_mode <= 4) cfg.aspect_mode = (Hm2AspectMode)ra->aspect_mode;
    cfg.gfx_quality = (ra->gfx_quality >= 0 && ra->gfx_quality <= 2) ? ra->gfx_quality : 0;

    /* Lock native hardware buffer geometry to opaque RGBX_8888 at exact aspect-matched resolution! */
    ANativeWindow_setBuffersGeometry(ra->window, cfg.width, cfg.height, WINDOW_FORMAT_RGBX_8888);

    hm2_mkdir_p(cfg.userdata_dir);
    char crash_dir[HM2_MAX_PATH];
    snprintf(crash_dir, sizeof(crash_dir), "%s/hm2_crash_logs", ra->root_dir);
    hm2_crash_log_init(crash_dir);
    hm2_crash_log_note("BOOT", ra->api_code[0] ? ra->api_code : "gles32");
    g_active_window = ra->window;
    hm2_mobile_gpu_configure(ra->window, cfg.render_api, cfg.userdata_dir);

    Hm2ValidationReport val;
    if (hm2_validate_game_files(cfg.game_dir, &val) != HM2_VAL_OK) {
        ALOGE("Game files validation failed: %s", val.summary);
        ANativeWindow_release(ra->window);
        free(ra);
        g_game_running = false;
        return NULL;
    }
    ALOGI("Game validated: %s (res=%dx%d aspect=%d static_recomp=%zu)",
          val.summary, cfg.width, cfg.height, (int)cfg.aspect_mode, g_hm2_recomp_count);

    Hm2Vfs vfs;
    Hm2I18n i18n;
    hm2_vfs_init(&vfs, &cfg);
    hm2_i18n_init(&i18n, cfg.locales_dir, cfg.language, &vfs);

    Hm2CpuState *cpu = (Hm2CpuState *)calloc(1, sizeof(Hm2CpuState));
    if (cpu && hm2_rt_init(cpu, &cfg, &vfs, &i18n)) {
        ALOGI("Arena & Bridge ready (entry=0x%08X, static_active=%d), starting Hitman 2 native loop...",
              hm2_rt_get_exe_entry_va(), hm2_rt_is_static_recomp_active() ? 1 : 0);
        hm2_rt_run_full_game(cpu);
        hm2_rt_shutdown(cpu);
    } else {
        ALOGE("Failed to initialize HM2 runtime!");
    }

    free(cpu);
    hm2_crash_log_shutdown();
    hm2_i18n_shutdown(&i18n);
    hm2_vfs_shutdown(&vfs);
    if (g_active_window) { ANativeWindow_release(g_active_window); g_active_window = NULL; }
    free(ra);
    g_game_running = false;
    return NULL;
}

JNIEXPORT jboolean JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeStart(
    JNIEnv *env, jclass cls, jobject surface, jstring jRootDir,
    jstring jApiCode, jstring jLangCode, jint width, jint height, jint volume, jint fpsLimit, jint aspectMode, jint gfxQuality) {
    (void)cls;
    if (g_game_running || !surface || !jRootDir) return JNI_FALSE;

    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    if (!win) return JNI_FALSE;

    AndroidRunArgs *ra = (AndroidRunArgs *)calloc(1, sizeof(AndroidRunArgs));
    if (!ra) { ANativeWindow_release(win); return JNI_FALSE; }
    ra->window      = win;
    ra->width       = (width > 0) ? width : ANativeWindow_getWidth(win);
    ra->height      = (height > 0) ? height : ANativeWindow_getHeight(win);
    ra->volume      = volume;
    ra->fps_limit   = fpsLimit;
    ra->aspect_mode = aspectMode;
    ra->gfx_quality = gfxQuality;

    const char *s_root = (*env)->GetStringUTFChars(env, jRootDir, NULL);
    snprintf(ra->root_dir, sizeof(ra->root_dir), "%s", s_root ? s_root : "");
    if (s_root) (*env)->ReleaseStringUTFChars(env, jRootDir, s_root);

    if (jApiCode) {
        const char *s_api = (*env)->GetStringUTFChars(env, jApiCode, NULL);
        snprintf(ra->api_code, sizeof(ra->api_code), "%s", s_api ? s_api : "gles32");
        if (s_api) (*env)->ReleaseStringUTFChars(env, jApiCode, s_api);
    }
    if (jLangCode) {
        const char *s_lang = (*env)->GetStringUTFChars(env, jLangCode, NULL);
        snprintf(ra->lang_code, sizeof(ra->lang_code), "%s", s_lang ? s_lang : "pt");
        if (s_lang) (*env)->ReleaseStringUTFChars(env, jLangCode, s_lang);
    }

    g_game_running = true;
    if (pthread_create(&g_game_thread, NULL, android_game_thread_main, ra) != 0) {
        ANativeWindow_release(win);
        free(ra);
        g_game_running = false;
        return JNI_FALSE;
    }
    pthread_detach(g_game_thread);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeStop(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    hm2_android_request_quit();
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeResize(JNIEnv *env, jclass cls, jint w, jint h) {
    (void)env; (void)cls;
    hm2_android_push_resize(w, h);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeSurfaceDestroyed(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    if (!g_game_running) return;
    hm2_android_push_surface_destroyed();
    if (g_active_window) {
        ANativeWindow_release(g_active_window);
        g_active_window = NULL;
    }
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeSurfaceCreated(JNIEnv *env, jclass cls, jobject surface, jint w, jint h) {
    (void)cls;
    if (!g_game_running || !surface) return;
    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    if (!win) return;
    if (g_active_window) ANativeWindow_release(g_active_window);
    g_active_window = win;
    ANativeWindow_setBuffersGeometry(win, w > 0 ? w : ANativeWindow_getWidth(win),
                                     h > 0 ? h : ANativeWindow_getHeight(win), WINDOW_FORMAT_RGBX_8888);
    hm2_android_push_surface_created(win, w, h);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeOnTrimMemory(JNIEnv *env, jclass cls, jint level) {
    (void)env; (void)cls;
    hm2_mobile_mem_on_android_trim(level);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeKeyEvent(JNIEnv *env, jclass cls, jint dikCode, jboolean down) {
    (void)env; (void)cls;
    hm2_android_push_key((uint8_t)(dikCode & 0xFF), down ? true : false);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeMouseDelta(JNIEnv *env, jclass cls, jint dx, jint dy) {
    (void)env; (void)cls;
    hm2_android_push_mouse_delta(dx, dy);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeMouseAbs(JNIEnv *env, jclass cls, jint x, jint y) {
    (void)env; (void)cls;
    hm2_android_push_mouse_abs(x, y);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeTouchMouse(JNIEnv *env, jclass cls, jint x, jint y) {
    (void)env; (void)cls;
    hm2_android_push_touch_mouse(x, y);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeMouseButton(JNIEnv *env, jclass cls, jint btn, jboolean down) {
    (void)env; (void)cls;
    hm2_android_push_mouse_button(btn, down ? true : false);
}

JNIEXPORT void JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeMouseWheel(JNIEnv *env, jclass cls, jint dz) {
    (void)env; (void)cls;
    hm2_android_push_mouse_wheel((int32_t)dz);
}

JNIEXPORT jboolean JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeIsScopeActive(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return hm2_android_is_scope_active() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_pt_josue_hm2recomp_NativeBridge_nativeGetTelemetry(JNIEnv *env, jclass cls) {
    (void)cls;
    Hm2AndroidTelemetry t;
    hm2_android_get_telemetry(&t);
    char buf[256];
    snprintf(buf, sizeof(buf), "%d FPS | %s (%s) | C:%.0fms G:%.0fms %dd | RSS %dMB (Free %dMB) | %.0fC",
             t.fps, t.gpu_api[0] ? t.gpu_api : "Init",
             t.static_recomp ? "ARM64" : "x86",
             t.cpu_ms, t.gl_ms, t.draws_per_frame,
             t.rss_mb, t.avail_mb, t.thermal_c);
    return (*env)->NewStringUTF(env, buf);
}
#endif /* __ANDROID__ */
