/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_platform.h — Portable Platform Abstraction Layer (Windows x64 / Emscripten WASM / POSIX)
 *
 * Isolates OS-specific primitives (strings, paths, directory iteration, time,
 * mutexes, thread IDs, and virtual arena memory) behind zero-overhead C11 APIs.
 */
#ifndef HM2_PLATFORM_H
#define HM2_PLATFORM_H

#include "hm2_types.h"
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <direct.h>

#define HM2_PATH_SEP      '\\'
#define HM2_PATH_SEP_STR  "\\"
#define hm2_stricmp       _stricmp
#define hm2_strnicmp      _strnicmp
#define hm2_strtoui64     _strtoui64
#define hm2_mkdir(p)      _mkdir(p)

typedef CRITICAL_SECTION Hm2Mutex;

#else /* POSIX / Emscripten */

#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <pthread.h>
#define HM2_HAVE_PTHREADS 1
typedef pthread_mutex_t Hm2Mutex;
#else
#define HM2_HAVE_PTHREADS 0
typedef struct Hm2DummyMutex { int unused; } Hm2Mutex;
#endif

#define HM2_PATH_SEP      '/'
#define HM2_PATH_SEP_STR  "/"
#define hm2_stricmp       strcasecmp
#define hm2_strnicmp      strncasecmp
#define hm2_strtoui64     strtoull
#define hm2_mkdir(p)      mkdir((p), 0755)

#endif /* _WIN32 */

/* Path helpers */
static inline void hm2_normalize_slashes(char *path) {
    if (!path) return;
#ifdef _WIN32
    for (char *p = path; *p; ++p) {
        if (*p == '/') *p = '\\';
    }
#else
    for (char *p = path; *p; ++p) {
        if (*p == '\\') *p = '/';
    }
#endif
}

bool hm2_path_exists(const char *path);
bool hm2_path_is_dir(const char *path);
bool hm2_mkdir_p(const char *path);
bool hm2_wildcard_match_ci(const char *pattern, const char *str);
bool hm2_resolve_path_ci(const char *root_dir, const char *rel_path, char *out_path, size_t out_cap);

/* Directory enumeration (portable replacement for FindFirstFileA / FindNextFileA) */
typedef struct Hm2DirEntry {
    char     name[260];
    bool     is_dir;
    uint64_t size;
} Hm2DirEntry;

typedef struct Hm2Dir Hm2Dir;

Hm2Dir *hm2_dir_open(const char *dir_path);
bool    hm2_dir_next(Hm2Dir *dir, Hm2DirEntry *out_entry);
void    hm2_dir_close(Hm2Dir *dir);

/* Time & Synchronization */
uint64_t hm2_time_ms(void);
uint64_t hm2_qpc_freq(void);
uint64_t hm2_qpc_now(void);
void     hm2_sleep_ms(uint32_t ms);
uint32_t hm2_current_thread_id(void);
void     hm2_memory_barrier(void);

void     hm2_mutex_init(Hm2Mutex *m);
void     hm2_mutex_destroy(Hm2Mutex *m);
void     hm2_mutex_lock(Hm2Mutex *m);
void     hm2_mutex_unlock(Hm2Mutex *m);

/* Virtual Arena Memory */
uint8_t *hm2_arena_reserve(size_t size);
bool     hm2_arena_commit(uint8_t *arena_base, size_t offset, size_t size);
bool     hm2_arena_decommit(uint8_t *arena_base, size_t offset, size_t size);
void     hm2_arena_release(uint8_t *arena_base, size_t size);

#endif /* HM2_PLATFORM_H */
