/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_crash_log.h — Native Crash Signal Handler & Freeze/Hang Watchdog Logger for Android
 */
#ifndef HM2_CRASH_LOG_H
#define HM2_CRASH_LOG_H

#include "hm2/hm2_types.h"

void hm2_crash_log_init(const char *log_dir);
void hm2_crash_log_shutdown(void);
void hm2_crash_log_heartbeat(const char *scene, const char *gpu_api,
                             int fps, int rss_mb, int avail_mb,
                             float cpu_ms, float gl_ms, int draws);
void hm2_crash_log_note(const char *tag, const char *detail);

#endif /* HM2_CRASH_LOG_H */
