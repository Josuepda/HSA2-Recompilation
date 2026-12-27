/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_platform_win32.c — Windows x64 implementation of hm2_platform.h
 */
#ifdef _WIN32

#include "hm2/hm2_platform.h"
#include <ctype.h>
#include <stdio.h>

struct Hm2Dir {
    HANDLE           handle;
    WIN32_FIND_DATAA fd;
    bool             has_first;
};

bool hm2_path_exists(const char *path) {
    if (!path || !path[0]) return false;
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

bool hm2_path_is_dir(const char *path) {
    if (!path || !path[0]) return false;
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

bool hm2_mkdir_p(const char *path) {
    if (!path || !path[0]) return false;
    char tmp[520];
    snprintf(tmp, sizeof(tmp), "%s", path);
    hm2_normalize_slashes(tmp);
    for (char *p = tmp; *p; ++p) {
        if (*p == '\\') {
            if (p > tmp && *(p - 1) == ':') continue;
            *p = '\0';
            if (tmp[0]) CreateDirectoryA(tmp, NULL);
            *p = '\\';
        }
    }
    if (CreateDirectoryA(tmp, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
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
    snprintf(out_path, out_cap, "%s\\%s", root_dir, rel_path);
    hm2_normalize_slashes(out_path);
    return hm2_path_exists(out_path);
}

Hm2Dir *hm2_dir_open(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return NULL;
    char pat[520];
    snprintf(pat, sizeof(pat), "%s\\*", dir_path);
    hm2_normalize_slashes(pat);

    Hm2Dir *d = (Hm2Dir *)calloc(1, sizeof(Hm2Dir));
    if (!d) return NULL;
    d->handle = FindFirstFileA(pat, &d->fd);
    if (d->handle == INVALID_HANDLE_VALUE) {
        free(d);
        return NULL;
    }
    d->has_first = true;
    return d;
}

bool hm2_dir_next(Hm2Dir *dir, Hm2DirEntry *out_entry) {
    if (!dir || !out_entry || dir->handle == INVALID_HANDLE_VALUE) return false;
    for (;;) {
        if (dir->has_first) {
            dir->has_first = false;
        } else {
            if (!FindNextFileA(dir->handle, &dir->fd)) return false;
        }
        if (strcmp(dir->fd.cFileName, ".") == 0 || strcmp(dir->fd.cFileName, "..") == 0) {
            continue;
        }
        snprintf(out_entry->name, sizeof(out_entry->name), "%s", dir->fd.cFileName);
        out_entry->is_dir = (dir->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out_entry->size   = ((uint64_t)dir->fd.nFileSizeHigh << 32) | (uint64_t)dir->fd.nFileSizeLow;
        return true;
    }
}

void hm2_dir_close(Hm2Dir *dir) {
    if (!dir) return;
    if (dir->handle != INVALID_HANDLE_VALUE) {
        FindClose(dir->handle);
    }
    free(dir);
}

uint64_t hm2_time_ms(void) {
    return (uint64_t)GetTickCount64();
}

uint64_t hm2_qpc_freq(void) {
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    return (uint64_t)fq.QuadPart;
}

uint64_t hm2_qpc_now(void) {
    LARGE_INTEGER pc;
    QueryPerformanceCounter(&pc);
    return (uint64_t)pc.QuadPart;
}

void hm2_sleep_ms(uint32_t ms) {
    Sleep(ms);
}

uint32_t hm2_current_thread_id(void) {
    return (uint32_t)GetCurrentThreadId();
}

void hm2_memory_barrier(void) {
    MemoryBarrier();
}

void hm2_mutex_init(Hm2Mutex *m) {
    InitializeCriticalSection(m);
}

void hm2_mutex_destroy(Hm2Mutex *m) {
    DeleteCriticalSection(m);
}

void hm2_mutex_lock(Hm2Mutex *m) {
    EnterCriticalSection(m);
}

void hm2_mutex_unlock(Hm2Mutex *m) {
    LeaveCriticalSection(m);
}

uint8_t *hm2_arena_reserve(size_t size) {
    return (uint8_t *)VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
}

bool hm2_arena_commit(uint8_t *arena_base, size_t offset, size_t size) {
    if (!arena_base || size == 0) return false;
    return VirtualAlloc(arena_base + offset, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

void hm2_arena_release(uint8_t *arena_base, size_t size) {
    (void)size;
    if (arena_base) {
        VirtualFree(arena_base, 0, MEM_RELEASE);
    }
}

#endif /* _WIN32 */
