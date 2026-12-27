/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_platform_posix.c — Emscripten (WebAssembly) & POSIX implementation of hm2_platform.h
 */
#ifndef _WIN32

#include "hm2/hm2_platform.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#if HM2_HAVE_PTHREADS
#include <emscripten/threading.h>
#endif
#else
#include <sys/mman.h>
#endif

struct Hm2Dir {
    DIR *dp;
    char base_path[520];
};

bool hm2_path_exists(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    return stat(path, &st) == 0;
}

bool hm2_path_is_dir(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    return (stat(path, &st) == 0) && S_ISDIR(st.st_mode);
}

bool hm2_mkdir_p(const char *path) {
    if (!path || !path[0]) return false;
    char tmp[520];
    snprintf(tmp, sizeof(tmp), "%s", path);
    hm2_normalize_slashes(tmp);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (tmp[0]) mkdir(tmp, 0755);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) == 0) return true;
    return errno == EEXIST;
}

bool hm2_wildcard_match_ci(const char *pattern, const char *str) {
    if (!pattern || !str) return false;
    const char *p = pattern, *s = str;
    const char *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) {
            p++;
            s++;
        } else if (star_p) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return false;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

bool hm2_resolve_path_ci(const char *root_dir, const char *rel_path, char *out_path, size_t out_cap) {
    if (!root_dir || !rel_path || !out_path || out_cap == 0) return false;
    /* Fast-path: exact case match */
    char clean_rel[520];
    snprintf(clean_rel, sizeof(clean_rel), "%s", rel_path);
    hm2_normalize_slashes(clean_rel);
    const char *r = clean_rel;
    while (*r == '/') r++;
    if (!*r) {
        snprintf(out_path, out_cap, "%s", root_dir);
        return hm2_path_exists(out_path);
    }
    snprintf(out_path, out_cap, "%s/%s", root_dir, r);
    if (hm2_path_exists(out_path)) return true;

    /* Component-by-component case-insensitive lookup on POSIX/MEMFS */
    char cur[520];
    snprintf(cur, sizeof(cur), "%s", root_dir);
    size_t clen = strlen(cur);
    while (clen > 1 && cur[clen - 1] == '/') cur[--clen] = '\0';

    const char *p = r;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *slash = strchr(p, '/');
        size_t seglen = slash ? (size_t)(slash - p) : strlen(p);
        char seg[260];
        if (seglen >= sizeof(seg)) return false;
        memcpy(seg, p, seglen);
        seg[seglen] = '\0';

        DIR *dp = opendir(cur);
        if (!dp) return false;
        struct dirent *ent;
        bool matched = false;
        while ((ent = readdir(dp)) != NULL) {
            if (strcasecmp(ent->d_name, seg) == 0) {
                char next[520];
                snprintf(next, sizeof(next), "%s/%s", cur, ent->d_name);
                snprintf(cur, sizeof(cur), "%s", next);
                matched = true;
                break;
            }
        }
        closedir(dp);
        if (!matched) return false;
        p = slash ? (slash + 1) : (p + seglen);
    }
    snprintf(out_path, out_cap, "%s", cur);
    return hm2_path_exists(out_path);
}

Hm2Dir *hm2_dir_open(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return NULL;
    DIR *dp = opendir(dir_path);
    if (!dp) return NULL;
    Hm2Dir *d = (Hm2Dir *)calloc(1, sizeof(Hm2Dir));
    if (!d) {
        closedir(dp);
        return NULL;
    }
    d->dp = dp;
    snprintf(d->base_path, sizeof(d->base_path), "%s", dir_path);
    return d;
}

bool hm2_dir_next(Hm2Dir *dir, Hm2DirEntry *out_entry) {
    if (!dir || !dir->dp || !out_entry) return false;
    for (;;) {
        struct dirent *ent = readdir(dir->dp);
        if (!ent) return false;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        snprintf(out_entry->name, sizeof(out_entry->name), "%s", ent->d_name);
        char full[784];
        snprintf(full, sizeof(full), "%s/%s", dir->base_path, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            out_entry->is_dir = S_ISDIR(st.st_mode);
            out_entry->size   = (uint64_t)st.st_size;
        } else {
            out_entry->is_dir = false;
            out_entry->size   = 0;
        }
        return true;
    }
}

void hm2_dir_close(Hm2Dir *dir) {
    if (!dir) return;
    if (dir->dp) closedir(dir->dp);
    free(dir);
}

uint64_t hm2_time_ms(void) {
#ifdef __EMSCRIPTEN__
    return (uint64_t)emscripten_get_now();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

uint64_t hm2_qpc_freq(void) {
    return 1000000000ULL; /* nanoseconds */
}

uint64_t hm2_qpc_now(void) {
#ifdef __EMSCRIPTEN__
    return (uint64_t)(emscripten_get_now() * 1000000.0);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

void hm2_sleep_ms(uint32_t ms) {
#ifdef __EMSCRIPTEN__
#if HM2_HAVE_PTHREADS
    emscripten_thread_sleep(ms);
#elif defined(HM2_USE_ASYNCIFY)
    emscripten_sleep(ms);
#else
    (void)ms;
#endif
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
#endif
}

uint32_t hm2_current_thread_id(void) {
#if HM2_HAVE_PTHREADS
    return (uint32_t)(uintptr_t)pthread_self();
#else
    return 1u;
#endif
}

void hm2_memory_barrier(void) {
    __sync_synchronize();
}

void hm2_mutex_init(Hm2Mutex *m) {
#if HM2_HAVE_PTHREADS
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
#else
    (void)m;
#endif
}

void hm2_mutex_destroy(Hm2Mutex *m) {
#if HM2_HAVE_PTHREADS
    pthread_mutex_destroy(m);
#else
    (void)m;
#endif
}

void hm2_mutex_lock(Hm2Mutex *m) {
#if HM2_HAVE_PTHREADS
    pthread_mutex_lock(m);
#else
    (void)m;
#endif
}

void hm2_mutex_unlock(Hm2Mutex *m) {
#if HM2_HAVE_PTHREADS
    pthread_mutex_unlock(m);
#else
    (void)m;
#endif
}

uint8_t *hm2_arena_reserve(size_t size) {
#ifdef __EMSCRIPTEN__
    /* Compact wasm32 arena: contiguous zero-initialized buffer in WASM linear memory */
    return (uint8_t *)calloc(1, size);
#else
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : (uint8_t *)p;
#endif
}

bool hm2_arena_commit(uint8_t *arena_base, size_t offset, size_t size) {
    if (!arena_base || size == 0) return false;
#ifdef __EMSCRIPTEN__
    (void)offset;
    return true;
#else
    return mprotect(arena_base + offset, size, PROT_READ | PROT_WRITE) == 0;
#endif
}

bool hm2_arena_decommit(uint8_t *arena_base, size_t offset, size_t size) {
    if (!arena_base || size == 0) return false;
#ifdef __EMSCRIPTEN__
    (void)offset;
    return true;
#else
    /* Immediately return unused physical RAM pages to Linux/Android kernel (crucial for 1.3 GB RAM budget) */
    size_t page_sz = (size_t)sysconf(_SC_PAGESIZE);
    if (page_sz == 0) page_sz = 4096u;
    size_t start = (offset + page_sz - 1u) & ~(page_sz - 1u);
    size_t end   = (offset + size) & ~(page_sz - 1u);
    if (end <= start) return false;
    return madvise(arena_base + start, end - start, MADV_DONTNEED) == 0;
#endif
}

void hm2_arena_release(uint8_t *arena_base, size_t size) {
    if (!arena_base) return;
#ifdef __EMSCRIPTEN__
    (void)size;
    free(arena_base);
#else
    munmap(arena_base, size);
#endif
}

#endif /* !_WIN32 */
