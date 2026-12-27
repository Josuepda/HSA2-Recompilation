/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_crash_log.c — Native POSIX Signal Crash Logger & Freeze/Hang Watchdog
 *
 * Captures:
 *  - Fatal signals (SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL) on an alternate signal stack
 *  - Game-loop freezes/stalls (> 6 seconds without frame heartbeat) via background watchdog thread
 * Writes timestamped .log reports to <rootDir>/hm2_crash_logs/.
 */
#include "hm2/hm2_crash_log.h"
#include "hm2/hm2_config.h"
#include "hm2/hm2_platform.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#define CLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "HM2CrashLog", __VA_ARGS__)
#else
#define CLOGE(...) fprintf(stderr, __VA_ARGS__)
#endif

static char                 g_log_dir[HM2_MAX_PATH] = {0};
static char                 g_scene[128]            = "Boot";
static char                 g_gpu_api[64]           = "Init";
static char                 g_last_note[256]        = "Startup";
static volatile int         g_fps                   = 0;
static volatile int         g_rss_mb                = 0;
static volatile int         g_avail_mb              = 0;
static volatile int         g_draws                 = 0;
static volatile float       g_cpu_ms                = 0.0f;
static volatile float       g_gl_ms                 = 0.0f;
static atomic_uint_fast64_t g_last_hb_ms            = 0;
static atomic_uint_fast64_t g_hb_count              = 0;
static atomic_bool          g_watchdog_run          = false;
static pthread_t            g_watchdog_thr;
static bool                 g_inited                = false;
static uint8_t              g_alt_stack[32768];

static const char *sig_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (Segmentation Fault)";
        case SIGABRT: return "SIGABRT (Abort)";
        case SIGBUS:  return "SIGBUS (Bus Error)";
        case SIGFPE:  return "SIGFPE (Floating Point Exception)";
        case SIGILL:  return "SIGILL (Illegal Instruction)";
        default:      return "UNKNOWN SIGNAL";
    }
}

static void write_str_fd(int fd, const char *s) {
    if (fd < 0 || !s) return;
    size_t len = strlen(s);
    while (len > 0) {
        ssize_t n = write(fd, s, len);
        if (n <= 0) break;
        s += n;
        len -= (size_t)n;
    }
}

static void format_hex64(uint64_t v, char out[20]) {
    static const char hex[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < 16; ++i) {
        out[2 + i] = hex[(v >> ((15 - i) * 4)) & 0xFu];
    }
    out[18] = '\0';
}

static void format_int(int64_t v, char out[32]) {
    char tmp[32];
    int n = 0;
    bool neg = (v < 0);
    uint64_t uv = neg ? (uint64_t)(-v) : (uint64_t)v;
    if (uv == 0) tmp[n++] = '0';
    else {
        while (uv > 0 && n < 30) { tmp[n++] = (char)('0' + (uv % 10u)); uv /= 10u; }
    }
    int p = 0;
    if (neg) out[p++] = '-';
    while (n > 0) out[p++] = tmp[--n];
    out[p] = '\0';
}

/* Async-signal-safe crash handler */
static void crash_signal_handler(int sig, siginfo_t *info, void *uctx) {
    (void)uctx;
    if (g_log_dir[0]) {
        char path[HM2_MAX_PATH];
        char ts[32];
        format_int((int64_t)time(NULL), ts);
        size_t dlen = strlen(g_log_dir);
        if (dlen + 32 < sizeof(path)) {
            memcpy(path, g_log_dir, dlen);
            const char *pfx = "/crash_";
            memcpy(path + dlen, pfx, 7);
            size_t tlen = strlen(ts);
            memcpy(path + dlen + 7, ts, tlen);
            memcpy(path + dlen + 7 + tlen, ".log", 5);

            int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) {
                char num[32], addr[20];
                write_str_fd(fd, "=== HITMAN 2 ANDROID ARM64 — CRASH REPORT ===\n");
                write_str_fd(fd, "Signal: "); write_str_fd(fd, sig_name(sig)); write_str_fd(fd, "\n");
                write_str_fd(fd, "Fault Address: ");
                format_hex64((uint64_t)(uintptr_t)(info ? info->si_addr : NULL), addr);
                write_str_fd(fd, addr); write_str_fd(fd, "\n");
                write_str_fd(fd, "Scene: "); write_str_fd(fd, g_scene); write_str_fd(fd, "\n");
                write_str_fd(fd, "GPU API: "); write_str_fd(fd, g_gpu_api); write_str_fd(fd, "\n");
                write_str_fd(fd, "FPS: "); format_int(g_fps, num); write_str_fd(fd, num); write_str_fd(fd, "\n");
                write_str_fd(fd, "RSS MB: "); format_int(g_rss_mb, num); write_str_fd(fd, num);
                write_str_fd(fd, " | Free RAM MB: "); format_int(g_avail_mb, num); write_str_fd(fd, num); write_str_fd(fd, "\n");
                write_str_fd(fd, "Draws/frame: "); format_int(g_draws, num); write_str_fd(fd, num); write_str_fd(fd, "\n");
                write_str_fd(fd, "Last Note: "); write_str_fd(fd, g_last_note); write_str_fd(fd, "\n");
                close(fd);
            }
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void write_freeze_report(uint64_t stall_ms) {
    if (!g_log_dir[0]) return;
    time_t now_t = time(NULL);
    struct tm tmv;
    localtime_r(&now_t, &tmv);
    char path[HM2_MAX_PATH];
    snprintf(path, sizeof(path), "%s/freeze_%04d%02d%02d_%02d%02d%02d.log",
             g_log_dir,
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "=== HITMAN 2 ANDROID ARM64 — FREEZE / TRAVAMENTO DETECTADO ===\n");
    fprintf(fp, "Timestamp: %04d-%02d-%02d %02d:%02d:%02d\n",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    fprintf(fp, "Tempo congelado: %.1f s\n", (double)stall_ms / 1000.0);
    fprintf(fp, "Cena ativa: %s\n", g_scene);
    fprintf(fp, "GPU Backend: %s\n", g_gpu_api);
    fprintf(fp, "Ultimo FPS: %d | CPU: %.1f ms | GPU: %.1f ms | Draws: %d\n",
            g_fps, g_cpu_ms, g_gl_ms, g_draws);
    fprintf(fp, "Memoria RSS: %d MB | RAM Livre: %d MB\n", g_rss_mb, g_avail_mb);
    fprintf(fp, "Ultimo evento: %s\n", g_last_note);
    fclose(fp);
    CLOGE("Freeze report written: %s (stalled %.1fs)", path, (double)stall_ms / 1000.0);
}

static void *watchdog_thread_main(void *arg) {
    (void)arg;
    uint64_t last_report_ms = 0;
    while (atomic_load(&g_watchdog_run)) {
        hm2_sleep_ms(1000);
        if (!atomic_load(&g_watchdog_run)) break;
        uint64_t hb = atomic_load(&g_last_hb_ms);
        uint64_t cnt = atomic_load(&g_hb_count);
        if (hb == 0 || cnt < 3) continue; /* Wait until game has started rendering */
        uint64_t now = hm2_time_ms();
        if (now > hb && (now - hb) >= 6000u) {
            if (last_report_ms == 0 || (now - last_report_ms) >= 30000u) {
                write_freeze_report(now - hb);
                last_report_ms = now;
            }
        }
    }
    return NULL;
}

void hm2_crash_log_init(const char *log_dir) {
    if (g_inited) return;
    if (log_dir && log_dir[0]) {
        snprintf(g_log_dir, sizeof(g_log_dir), "%s", log_dir);
        hm2_mkdir_p(g_log_dir);
    }

    stack_t ss;
    ss.ss_sp    = g_alt_stack;
    ss.ss_size  = sizeof(g_alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_signal_handler;
    sa.sa_flags     = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGBUS,  &sa, NULL);
    sigaction(SIGFPE,  &sa, NULL);
    sigaction(SIGILL,  &sa, NULL);

    atomic_store(&g_last_hb_ms, hm2_time_ms());
    atomic_store(&g_hb_count, 0);
    atomic_store(&g_watchdog_run, true);
    pthread_create(&g_watchdog_thr, NULL, watchdog_thread_main, NULL);
    g_inited = true;
}

void hm2_crash_log_shutdown(void) {
    if (!g_inited) return;
    atomic_store(&g_watchdog_run, false);
    pthread_join(g_watchdog_thr, NULL);
    g_inited = false;
}

void hm2_crash_log_heartbeat(const char *scene, const char *gpu_api,
                             int fps, int rss_mb, int avail_mb,
                             float cpu_ms, float gl_ms, int draws) {
    if (scene && scene[0]) snprintf(g_scene, sizeof(g_scene), "%s", scene);
    if (gpu_api && gpu_api[0]) snprintf(g_gpu_api, sizeof(g_gpu_api), "%s", gpu_api);
    g_fps      = fps;
    g_rss_mb   = rss_mb;
    g_avail_mb = avail_mb;
    g_cpu_ms   = cpu_ms;
    g_gl_ms    = gl_ms;
    g_draws    = draws;
    atomic_store(&g_last_hb_ms, hm2_time_ms());
    atomic_fetch_add(&g_hb_count, 1);
}

void hm2_crash_log_note(const char *tag, const char *detail) {
    snprintf(g_last_note, sizeof(g_last_note), "%s: %s",
             tag ? tag : "INFO", detail ? detail : "");
}
