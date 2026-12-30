/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_wasm_bridge.c — Complete x86->WASM Host Bridge for Hitman 2: Silent Assassin (Emscripten)
 *
 * Bridges:
 *   1. KERNEL32.dll (POSIX/MEMFS/IDBFS File I/O via Mod Overlay VFS, Sync, Heap, Timers, CP1252 NLS)
 *   2. USER32.dll & GDI32.dll (HTML5 <canvas> Windowing, Pointer Lock, Keyboard/Mouse, SwapBuffers)
 *   3. OPENGL32.dll (Routed through hm2_gl1_webgl2.c -> WebGL 2.0 / GLSL ES 3.00)
 *   4. DINPUT8.dll (IDirectInput8A & IDirectInputDevice8A 32-bit COM Proxies -> HTML5 Input)
 *   5. DSOUND.dll & EAX.DLL (IDirectSound8/Buffer/3D/Notify 32-bit COM Proxies -> Shadow + WebAudio hook)
 *   6. ADVAPI32.dll (Virtualized Registry)
 */
#ifdef __EMSCRIPTEN__

#include "hm2/hm2_recomp_rt.h"
#include "hm2/hm2_gl1_webgl2.h"
#include "hm2/hm2_dsound_webaudio.h"
#include "hm2/hm2_gfx.h"
#include "hm2/hm2_mod_api.h"
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <ctype.h>
#ifdef HM2_WASM_MODS_DLOPEN
#include <dlfcn.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if HM2_HAVE_PTHREADS
#include <pthread.h>
#include <emscripten/threading.h>
static pthread_mutex_t g_ev_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ev_cv  = PTHREAD_COND_INITIALIZER;
static volatile bool   g_bridge_shutting_down = false;
#endif

/* ============================================================================
 * Calling Convention Return Helper (__stdcall: pops return IP + N*4 arg bytes)
 * ============================================================================ */
static inline uint32_t arg32(Hm2CpuState *c, int idx) {
    return hm2_r32(c, c->esp + 4u + (uint32_t)idx * 4u);
}
static inline float argf32(Hm2CpuState *c, int idx) {
    return hm2_rf32(c, c->esp + 4u + (uint32_t)idx * 4u);
}
static inline double argf64_slot(Hm2CpuState *c, int dword_idx) {
    return hm2_rf64(c, c->esp + 4u + (uint32_t)dword_idx * 4u);
}
static inline void stdcall_ret(Hm2CpuState *c, int num_dwords, uint32_t eax_val) {
    uint32_t ret_ip = hm2_pop32(c);
    c->esp += (uint32_t)num_dwords * 4u;
    c->eax = eax_val;
    c->eip = ret_ip;
}

static uint32_t g_last_error = 0;

/* Ring buffer of recent thunks/file opens for instant diagnostics on RaiseException */
#define HM2_TRACE_CAP 64
static char g_trace_ring[HM2_TRACE_CAP][128];
static int  g_trace_pos = 0;
static void trace_push(const char *tag, const char *detail) {
    snprintf(g_trace_ring[g_trace_pos], sizeof(g_trace_ring[0]), "%s: %s", tag, detail ? detail : "");
    g_trace_pos = (g_trace_pos + 1) % HM2_TRACE_CAP;
}
static void trace_dump(void) {
    fprintf(stderr, "[HM2 TRACE] Last %d events:\n", HM2_TRACE_CAP);
    for (int i = 0; i < HM2_TRACE_CAP; ++i) {
        int idx = (g_trace_pos + i) % HM2_TRACE_CAP;
        if (g_trace_ring[idx][0]) fprintf(stderr, "  %s\n", g_trace_ring[idx]);
    }
}

/* Minimal Win32 Global Atom Table */
#define HM2_ATOM_CAP 128
static char g_atoms[HM2_ATOM_CAP][128];
static uint16_t atom_add(const char *s) {
    if (!s || !s[0]) return 0;
    for (int i = 0; i < HM2_ATOM_CAP; ++i) {
        if (g_atoms[i][0] && hm2_stricmp(g_atoms[i], s) == 0) return (uint16_t)(0xC000 + i);
    }
    for (int i = 0; i < HM2_ATOM_CAP; ++i) {
        if (!g_atoms[i][0]) { snprintf(g_atoms[i], sizeof(g_atoms[i]), "%s", s); return (uint16_t)(0xC000 + i); }
    }
    return 0;
}
static uint16_t atom_del(uint16_t a) {
    int i = (int)a - 0xC000;
    if (i >= 0 && i < HM2_ATOM_CAP) g_atoms[i][0] = '\0';
    return 0;
}
static int atom_get(uint16_t a, char *dst, int cap) {
    int i = (int)a - 0xC000;
    if (i < 0 || i >= HM2_ATOM_CAP || !g_atoms[i][0] || !dst || cap <= 0) return 0;
    int n = snprintf(dst, (size_t)cap, "%s", g_atoms[i]);
    return (n < cap) ? n : (cap - 1);
}

static uint16_t ctype1_for_char(unsigned char ch) {
    uint16_t m = 0;
    if (isupper(ch))  m |= 0x0001u | 0x0100u; /* C1_UPPER | C1_ALPHA */
    if (islower(ch))  m |= 0x0002u | 0x0100u; /* C1_LOWER | C1_ALPHA */
    if (isdigit(ch))  m |= 0x0004u;           /* C1_DIGIT */
    if (isspace(ch))  m |= 0x0008u;           /* C1_SPACE */
    if (ispunct(ch))  m |= 0x0010u;           /* C1_PUNCT */
    if (iscntrl(ch))  m |= 0x0020u;           /* C1_CNTRL */
    if (ch == ' ' || ch == '\t') m |= 0x0040u;/* C1_BLANK */
    if (isxdigit(ch)) m |= 0x0080u;           /* C1_XDIGIT */
    if (ch >= 0xC0u && ch != 0xD7u && ch != 0xF7u) m |= 0x0100u; /* Latin-1 letters */
    return m;
}

/* ============================================================================
 * Handle & Object Mapping Tables (SoA + O(1) Free-Stack Pool)
 * ============================================================================ */
typedef enum HandleKind {
    HK_NONE = 0,
    HK_POSIX_FD,
    HK_MEM_STREAM,
    HK_MEM_BORROWED,
    HK_FIND_FILE,
    HK_EVENT
} HandleKind;

static inline bool is_mem_hdl(uint8_t k) {
    return (k == HK_MEM_STREAM || k == HK_MEM_BORROWED);
}

typedef struct MemStream {
    uint8_t *data;
    size_t   size;
    size_t   pos;
    int      cache_slot;
} MemStream;

typedef struct FindState {
    Hm2Dir *dir;
    char    pattern[128];
} FindState;

#ifdef HM2_LOW_RAM
#define ZIP_CACHE_SLOTS 1
#else
#define ZIP_CACHE_SLOTS 2
#endif
typedef struct ZipCacheEntry {
    char      path[HM2_MAX_PATH];
    Hm2LangId lang;
    uint8_t  *data;
    size_t    size;
    uint64_t  tick;
    int       refcnt;
} ZipCacheEntry;

static ZipCacheEntry g_zip_cache[ZIP_CACHE_SLOTS];
static uint64_t      g_zip_cache_clock = 1;

#define MAX_HANDLES 2048
static uint8_t   g_hdl_kind[MAX_HANDLES];
static int       g_hdl_fd[MAX_HANDLES];
static MemStream g_hdl_mem[MAX_HANDLES];
static FindState g_hdl_find[MAX_HANDLES];
static bool      g_hdl_event_sig[MAX_HANDLES];
static bool      g_hdl_event_manual[MAX_HANDLES];
static int       g_hdl_free_stack[MAX_HANDLES];
static int       g_hdl_free_top = 0;
static Hm2Mutex  g_handle_cs;

static void init_handle_pool(void) {
    memset(g_hdl_kind, 0, sizeof(g_hdl_kind));
    memset(g_hdl_fd,  -1, sizeof(g_hdl_fd));
    memset(g_hdl_mem,  0, sizeof(g_hdl_mem));
    memset(g_hdl_find, 0, sizeof(g_hdl_find));
    memset(g_hdl_event_sig, 0, sizeof(g_hdl_event_sig));
    memset(g_hdl_event_manual, 0, sizeof(g_hdl_event_manual));
    g_hdl_free_top = 0;
    for (int i = MAX_HANDLES - 1; i >= 4; --i) {
        g_hdl_free_stack[g_hdl_free_top++] = i;
    }
}

static inline int lookup_handle_idx(uint32_t h32) {
    uint32_t idx = h32 - 0x1000u;
    return (idx >= 4u && idx < MAX_HANDLES && g_hdl_kind[idx] != HK_NONE) ? (int)idx : -1;
}

static void free_handle_idx(int idx) {
    if (idx < 4 || idx >= MAX_HANDLES) return;
    hm2_mutex_lock(&g_handle_cs);
    if (g_hdl_kind[idx] != HK_NONE) {
        g_hdl_kind[idx] = HK_NONE;
        g_hdl_fd[idx]   = -1;
        g_hdl_free_stack[g_hdl_free_top++] = idx;
    }
    hm2_mutex_unlock(&g_handle_cs);
}

static uint32_t alloc_fd_handle(int fd) {
    if (fd < 0) return 0xFFFFFFFFu;
    hm2_mutex_lock(&g_handle_cs);
    uint32_t out = 0xFFFFFFFFu;
    if (g_hdl_free_top > 0) {
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx] = HK_POSIX_FD;
        g_hdl_fd[idx]   = fd;
        out = (uint32_t)(0x1000 + idx);
    }
    hm2_mutex_unlock(&g_handle_cs);
    return out;
}

static uint32_t alloc_mem_handle(uint8_t *data, size_t size) {
    hm2_mutex_lock(&g_handle_cs);
    uint32_t out = 0xFFFFFFFFu;
    if (g_hdl_free_top > 0) {
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx]           = HK_MEM_STREAM;
        g_hdl_mem[idx].data       = data;
        g_hdl_mem[idx].size       = size;
        g_hdl_mem[idx].pos        = 0;
        g_hdl_mem[idx].cache_slot = -1;
        out = (uint32_t)(0x1000 + idx);
    }
    hm2_mutex_unlock(&g_handle_cs);
    return out;
}

static uint32_t alloc_event_handle(bool manual_reset, bool initial_state) {
    hm2_mutex_lock(&g_handle_cs);
    uint32_t out = 0xFFFFFFFFu;
    if (g_hdl_free_top > 0) {
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx]         = HK_EVENT;
        g_hdl_event_sig[idx]    = initial_state;
        g_hdl_event_manual[idx] = manual_reset;
        out = (uint32_t)(0x1000 + idx);
    }
    hm2_mutex_unlock(&g_handle_cs);
    return out;
}

static void flush_zip_cache(void) {
    hm2_mutex_lock(&g_handle_cs);
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (g_zip_cache[i].data && g_zip_cache[i].refcnt <= 0) {
            free(g_zip_cache[i].data);
            memset(&g_zip_cache[i], 0, sizeof(g_zip_cache[i]));
        }
    }
    hm2_mutex_unlock(&g_handle_cs);
}

static uint32_t open_or_cache_patched_zip(const Hm2I18n *i18n, const Hm2Vfs *vfs, const char *real_path) {
    Hm2LangId cur_lang = i18n ? i18n->current_lang : HM2_LANG_EN;
    hm2_mutex_lock(&g_handle_cs);
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (g_zip_cache[i].data && g_zip_cache[i].lang == cur_lang &&
            hm2_stricmp(g_zip_cache[i].path, real_path) == 0) {
            if (g_hdl_free_top > 0) {
                int idx = g_hdl_free_stack[--g_hdl_free_top];
                g_zip_cache[i].refcnt++;
                g_zip_cache[i].tick = ++g_zip_cache_clock;
                g_hdl_kind[idx]           = HK_MEM_BORROWED;
                g_hdl_mem[idx].data       = g_zip_cache[i].data;
                g_hdl_mem[idx].size       = g_zip_cache[i].size;
                g_hdl_mem[idx].pos        = 0;
                g_hdl_mem[idx].cache_slot = i;
                hm2_mutex_unlock(&g_handle_cs);
                return (uint32_t)(0x1000 + idx);
            }
            break;
        }
    }
    hm2_mutex_unlock(&g_handle_cs);

    size_t patched_sz = 0;
    uint8_t *patched_zip = hm2_i18n_build_patched_zip(i18n, vfs, real_path, &patched_sz);
    if (!patched_zip || patched_sz == 0) {
        free(patched_zip);
        return 0;
    }

    hm2_mutex_lock(&g_handle_cs);
    int victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < ZIP_CACHE_SLOTS; ++i) {
        if (!g_zip_cache[i].data) { victim = i; break; }
        if (g_zip_cache[i].refcnt <= 0 && g_zip_cache[i].tick < oldest) {
            oldest = g_zip_cache[i].tick;
            victim = i;
        }
    }
    if (victim >= 0 && g_hdl_free_top > 0) {
        free(g_zip_cache[victim].data);
        snprintf(g_zip_cache[victim].path, sizeof(g_zip_cache[victim].path), "%s", real_path);
        g_zip_cache[victim].lang   = cur_lang;
        g_zip_cache[victim].data   = patched_zip;
        g_zip_cache[victim].size   = patched_sz;
        g_zip_cache[victim].tick   = ++g_zip_cache_clock;
        g_zip_cache[victim].refcnt = 1;
        int idx = g_hdl_free_stack[--g_hdl_free_top];
        g_hdl_kind[idx]           = HK_MEM_BORROWED;
        g_hdl_mem[idx].data       = patched_zip;
        g_hdl_mem[idx].size       = patched_sz;
        g_hdl_mem[idx].pos        = 0;
        g_hdl_mem[idx].cache_slot = victim;
        hm2_mutex_unlock(&g_handle_cs);
        return (uint32_t)(0x1000 + idx);
    }
    hm2_mutex_unlock(&g_handle_cs);
    return alloc_mem_handle(patched_zip, patched_sz);
}

/* ============================================================================
 * HTML5 Canvas Window, DirectInput8 Queues & Frame Stats
 * ============================================================================ */
static Hm2CpuState *g_main_cpu         = NULL;
static uint32_t     g_guest_wndproc_va = 0;
static int          g_fb_w             = 1920;
static int          g_fb_h             = 1080;
static uint32_t     g_gl_str_vendor    = 0;
static uint32_t     g_gl_str_renderer  = 0;
static uint32_t     g_gl_str_version   = 0;
static uint32_t     g_gl_str_exts      = 0;

static uint64_t g_frames_swapped  = 0;
static double   g_last_swap_ms    = 0.0;
static uint64_t g_postload_warmup = 0;
static uint64_t g_postload_frames = 0;
static uint64_t g_postload_t0_ns  = 0;
static uint64_t g_postload_t1_ns  = 0;

uint64_t hm2_get_frames_swapped(void) { return g_frames_swapped; }
double   hm2_get_last_swap_ms(void)   { return g_last_swap_ms; }
void hm2_get_postload_stats(uint64_t *out_frames, double *out_secs) {
    if (out_frames) *out_frames = g_postload_frames;
    if (out_secs) {
        *out_secs = (g_postload_t1_ns > g_postload_t0_ns)
            ? ((double)(g_postload_t1_ns - g_postload_t0_ns) / 1e9)
            : 0.0;
    }
}

typedef struct DiEvent {
    uint32_t ofs;
    uint32_t data;
    uint32_t ts;
    uint32_t seq;
} DiEvent;

#define DI_QUEUE_CAP 256
static DiEvent  g_dik_queue[DI_QUEUE_CAP];
static int      g_dik_head = 0, g_dik_tail = 0;
static uint32_t g_di_seq = 1;
static uint8_t  g_dik_state[256];

static DiEvent  g_dim_queue[DI_QUEUE_CAP];
static int      g_dim_head = 0, g_dim_tail = 0;
static int32_t  g_mouse_dx = 0, g_mouse_dy = 0, g_mouse_dz = 0;
static uint32_t g_di9_mouse_calls = 0;
static int32_t  g_mouse_x  = 960, g_mouse_y = 540;
static uint8_t  g_mouse_btns[8];

static void push_dik_event(uint8_t dik, bool down) {
    if (!dik) return;
    g_dik_state[dik] = down ? 0x80u : 0x00u;
    int nxt = (g_dik_tail + 1) % DI_QUEUE_CAP;
    if (nxt != g_dik_head) {
        g_dik_queue[g_dik_tail] = (DiEvent){ dik, down ? 0x80u : 0x00u, (uint32_t)hm2_time_ms(), g_di_seq++ };
        g_dik_tail = nxt;
    }
}

static void push_dim_event(uint32_t ofs, uint32_t data) {
    int nxt = (g_dim_tail + 1) % DI_QUEUE_CAP;
    if (nxt != g_dim_head) {
        g_dim_queue[g_dim_tail] = (DiEvent){ ofs, data, (uint32_t)hm2_time_ms(), g_di_seq++ };
        g_dim_tail = nxt;
    }
}

static uint8_t dom_code_to_dik(const char *code) {
    if (!code || !code[0]) return 0;
    if (strcmp(code, "Escape") == 0)       return 0x01;
    if (strcmp(code, "Digit1") == 0)       return 0x02;
    if (strcmp(code, "Digit2") == 0)       return 0x03;
    if (strcmp(code, "Digit3") == 0)       return 0x04;
    if (strcmp(code, "Digit4") == 0)       return 0x05;
    if (strcmp(code, "Digit5") == 0)       return 0x06;
    if (strcmp(code, "Digit6") == 0)       return 0x07;
    if (strcmp(code, "Digit7") == 0)       return 0x08;
    if (strcmp(code, "Digit8") == 0)       return 0x09;
    if (strcmp(code, "Digit9") == 0)       return 0x0A;
    if (strcmp(code, "Digit0") == 0)       return 0x0B;
    if (strcmp(code, "Backspace") == 0)    return 0x0E;
    if (strcmp(code, "Tab") == 0)          return 0x0F;
    if (strcmp(code, "KeyQ") == 0)         return 0x10;
    if (strcmp(code, "KeyW") == 0)         return 0x11;
    if (strcmp(code, "KeyE") == 0)         return 0x12;
    if (strcmp(code, "KeyR") == 0)         return 0x13;
    if (strcmp(code, "KeyT") == 0)         return 0x14;
    if (strcmp(code, "KeyY") == 0)         return 0x15;
    if (strcmp(code, "KeyU") == 0)         return 0x16;
    if (strcmp(code, "KeyI") == 0)         return 0x17;
    if (strcmp(code, "KeyO") == 0)         return 0x18;
    if (strcmp(code, "KeyP") == 0)         return 0x19;
    if (strcmp(code, "Enter") == 0)        return 0x1C;
    if (strcmp(code, "ControlLeft") == 0)  return 0x1D;
    if (strcmp(code, "KeyA") == 0)         return 0x1E;
    if (strcmp(code, "KeyS") == 0)         return 0x1F;
    if (strcmp(code, "KeyD") == 0)         return 0x20;
    if (strcmp(code, "KeyF") == 0)         return 0x21;
    if (strcmp(code, "KeyG") == 0)         return 0x22;
    if (strcmp(code, "KeyH") == 0)         return 0x23;
    if (strcmp(code, "KeyJ") == 0)         return 0x24;
    if (strcmp(code, "KeyK") == 0)         return 0x25;
    if (strcmp(code, "KeyL") == 0)         return 0x26;
    if (strcmp(code, "ShiftLeft") == 0)    return 0x2A;
    if (strcmp(code, "KeyZ") == 0)         return 0x2C;
    if (strcmp(code, "KeyX") == 0)         return 0x2D;
    if (strcmp(code, "KeyC") == 0)         return 0x2E;
    if (strcmp(code, "KeyV") == 0)         return 0x2F;
    if (strcmp(code, "KeyB") == 0)         return 0x30;
    if (strcmp(code, "KeyN") == 0)         return 0x31;
    if (strcmp(code, "KeyM") == 0)         return 0x32;
    if (strcmp(code, "ShiftRight") == 0)   return 0x36;
    if (strcmp(code, "AltLeft") == 0)      return 0x38;
    if (strcmp(code, "Space") == 0)        return 0x39;
    if (strcmp(code, "CapsLock") == 0)     return 0x3A;
    if (strcmp(code, "F1") == 0)           return 0x3B;
    if (strcmp(code, "F2") == 0)           return 0x3C;
    if (strcmp(code, "F3") == 0)           return 0x3D;
    if (strcmp(code, "F4") == 0)           return 0x3E;
    if (strcmp(code, "F5") == 0)           return 0x3F;
    if (strcmp(code, "F6") == 0)           return 0x40;
    if (strcmp(code, "F7") == 0)           return 0x41;
    if (strcmp(code, "F8") == 0)           return 0x42;
    if (strcmp(code, "F9") == 0)           return 0x43;
    if (strcmp(code, "F10") == 0)          return 0x44;
    if (strcmp(code, "F11") == 0)          return 0x57;
    if (strcmp(code, "F12") == 0)          return 0x58;
    if (strcmp(code, "ControlRight") == 0) return 0x9D;
    if (strcmp(code, "AltRight") == 0)     return 0xB8;
    if (strcmp(code, "ArrowUp") == 0)      return 0xC8;
    if (strcmp(code, "ArrowLeft") == 0)    return 0xCB;
    if (strcmp(code, "ArrowRight") == 0)   return 0xCD;
    if (strcmp(code, "ArrowDown") == 0)    return 0xD0;
    return 0;
}

/* ============================================================================
 * Zero-JS-Call SharedArrayBuffer Input & VSync Collector (Pthreads-Safe!)
 * Main thread DOM listeners write directly into WASM linear memory via Atomics;
 * Worker reads via lock-free atomics with 0 JS proxy calls per frame!
 * ============================================================================ */
#define HM2_INP_KEY_CAP 64
#define HM2_INP_DIM_CAP 256

typedef struct Hm2SharedInput {
    int32_t  i32[5];                 /* 0:dx, 1:dy, 2:dz, 3:x, 4:y */
    int32_t  btns[8];                /* mouse button states (0 or 0x80) */
    int32_t  vsync_seq;              /* incremented by main-thread rAF */
    int32_t  key_rw[2];              /* 0:read, 1:write */
    int32_t  key_down[HM2_INP_KEY_CAP];
    uint8_t  key_code[HM2_INP_KEY_CAP][24];
    int32_t  dim_rw[2];              /* 0:read, 1:write */
    uint32_t dim_ofs[HM2_INP_DIM_CAP];
    uint32_t dim_data[HM2_INP_DIM_CAP];
} Hm2SharedInput;

static Hm2SharedInput g_shared_inp;

EM_JS(void, hm2_js_init_input_shared_impl, (int ptrs_addr), {
    if (window._hm2InputInit) return;
    window._hm2InputInit = true;
    var p = ptrs_addr >> 2;
    var i32_ptr      = HEAPU32[p + 0];
    var btns_ptr     = HEAPU32[p + 1];
    var vsync_ptr    = HEAPU32[p + 2];
    var key_rw_ptr   = HEAPU32[p + 3];
    var key_down_ptr = HEAPU32[p + 4];
    var key_code_ptr = HEAPU32[p + 5];
    var dim_rw_ptr   = HEAPU32[p + 6];
    var dim_ofs_ptr  = HEAPU32[p + 7];
    var dim_data_ptr = HEAPU32[p + 8];
    var dbg_frames   = HEAPU32[p + 9] >> 2;
    var dbg_eip      = HEAPU32[p + 10] >> 2;
    var dbg_esp      = HEAPU32[p + 11] >> 2;
    var dbg_thunks   = HEAPU32[p + 12] >> 2;

    var hasSAB = (typeof SharedArrayBuffer !== 'undefined') && (HEAP32.buffer instanceof SharedArrayBuffer);
    var aLoad   = hasSAB ? function(arr, i)    { return Atomics.load(arr, i); }       : function(arr, i)    { return arr[i]; };
    var aStore  = hasSAB ? function(arr, i, v) { Atomics.store(arr, i, v); }          : function(arr, i, v) { arr[i] = v; };
    var aAdd    = hasSAB ? function(arr, i, v) { return Atomics.add(arr, i, v); }     : function(arr, i, v) { var o = arr[i]; arr[i] = o + v; return o; };
    var aNotify = hasSAB ? function(arr, i)    { Atomics.notify(arr, i); }            : function() {};

    if (!window._hm2HangWatch) {
        window._hm2HangWatch = true;
        var lastF = 0, lastT = 0, stuckTicks = 0;
        setInterval(function() {
            var f = aLoad(HEAPU32, dbg_frames);
            var t = aLoad(HEAPU32, dbg_thunks);
            if (f > 5 && f === lastF) {
                stuckTicks++;
                if (stuckTicks === 2 || stuckTicks === 4) {
                    var eip = aLoad(HEAPU32, dbg_eip) >>> 0;
                    var esp = aLoad(HEAPU32, dbg_esp) >>> 0;
                    var msg = '[HM2 HANG] frames=' + f + ' eip=0x' + eip.toString(16).toUpperCase().padStart(8,'0') +
                              ' esp=0x' + esp.toString(16).toUpperCase().padStart(8,'0') +
                              ' thunks=' + t + ' (dThunks=' + (t - lastT) + ')';
                    if (Module.printErr) Module.printErr(msg);
                }
            } else {
                stuckTicks = 0;
            }
            lastF = f;
            lastT = t;
        }, 2500);
    }
    var i32Base   = i32_ptr >> 2;
    var btnsBase  = btns_ptr >> 2;
    var vsyncIdx  = vsync_ptr >> 2;
    var keyRw     = key_rw_ptr >> 2;
    var keyDown   = key_down_ptr >> 2;
    var keyCode   = key_code_ptr >>> 0;
    var dimRw     = dim_rw_ptr >> 2;
    var dimOfs    = dim_ofs_ptr >> 2;
    var dimData   = dim_data_ptr >> 2;

    var lastCx = 0, lastCy = 0, haveLast = false;
    var curX = 640, curY = 360;
    aStore(HEAP32, i32Base + 3, curX);
    aStore(HEAP32, i32Base + 4, curY);

    /* Native monitor VSync ticker (60/120/144Hz) -> wakes worker emscripten_futex_wait */
    if (!window._hm2VsyncLoopStarted) {
        window._hm2VsyncLoopStarted = true;
        function vsyncTick() {
            aAdd(HEAP32, vsyncIdx, 1);
            aNotify(HEAP32, vsyncIdx);
            requestAnimationFrame(vsyncTick);
        }
        requestAnimationFrame(vsyncTick);
    }

    function pushKey(codeStr, down) {
        var w = aLoad(HEAP32, keyRw + 1);
        var r = aLoad(HEAP32, keyRw + 0);
        var nw = (w + 1) & 63;
        if (nw === r) return;
        var base = keyCode + w * 24;
        var s = codeStr || "";
        var n = Math.min(s.length, 23);
        for (var i = 0; i < n; i++) HEAPU8[base + i] = s.charCodeAt(i) & 0x7F;
        HEAPU8[base + n] = 0;
        HEAP32[keyDown + w] = down ? 1 : 0;
        aStore(HEAP32, keyRw + 1, nw);
    }

    function pushDim(ofs, data) {
        var w = aLoad(HEAP32, dimRw + 1);
        var r = aLoad(HEAP32, dimRw + 0);
        var nw = (w + 1) & 255;
        if (nw === r) return;
        HEAPU32[dimOfs + w]  = ofs >>> 0;
        HEAPU32[dimData + w] = data >>> 0;
        aStore(HEAP32, dimRw + 1, nw);
    }

    function shouldCaptureKey(e) {
        var st = document.getElementById('game-stage');
        if (!st || st.classList.contains('hidden')) return false;
        var t = e.target;
        if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.tagName === 'SELECT')) return false;
        if (e.code === 'F5' || e.code === 'F11' || e.code === 'F12') return false;
        return true;
    }
    window.addEventListener('keydown', function(e) {
        if (!shouldCaptureKey(e)) return;
        e.preventDefault();
        e.stopPropagation();
        pushKey(e.code, 1);
    }, true);
    window.addEventListener('keypress', function(e) {
        if (!shouldCaptureKey(e)) return;
        e.preventDefault();
        e.stopPropagation();
    }, true);
    window.addEventListener('keyup', function(e) {
        if (!shouldCaptureKey(e)) return;
        e.preventDefault();
        e.stopPropagation();
        pushKey(e.code, 0);
    }, true);
    document.addEventListener('mousemove', function(e) {
        var c = document.getElementById('canvas');
        var locked = (document.pointerLockElement && c && document.pointerLockElement === c);
        var dx = e.movementX | 0;
        var dy = e.movementY | 0;
        if (!locked) {
            if (dx === 0 && dy === 0 && haveLast) {
                dx = (e.clientX | 0) - lastCx;
                dy = (e.clientY | 0) - lastCy;
            }
            lastCx = e.clientX | 0;
            lastCy = e.clientY | 0;
            haveLast = true;
        } else {
            haveLast = false;
        }
        if (dx !== 0) { aAdd(HEAP32, i32Base + 0, dx); pushDim(0, dx | 0); }
        if (dy !== 0) { aAdd(HEAP32, i32Base + 1, dy); pushDim(4, dy | 0); }
        if (c) {
            var r = c.getBoundingClientRect();
            var rw = r.width > 0 ? r.width : 1280;
            var rh = r.height > 0 ? r.height : 720;
            if (locked) {
                curX = Math.max(0, Math.min(c.width - 1, curX + dx));
                curY = Math.max(0, Math.min(c.height - 1, curY + dy));
            } else {
                curX = Math.max(0, Math.min(c.width - 1, (((e.clientX - r.left) * c.width) / rw) | 0));
                curY = Math.max(0, Math.min(c.height - 1, (((e.clientY - r.top) * c.height) / rh) | 0));
            }
            aStore(HEAP32, i32Base + 3, curX | 0);
            aStore(HEAP32, i32Base + 4, curY | 0);
        }
    }, true);
    document.addEventListener('mousedown', function(e) {
        var c = document.getElementById('canvas');
        if (!c || e.target !== c) return;
        var b = e.button;
        if (b === 0)      { aStore(HEAP32, btnsBase + 0, 0x80); pushDim(12, 0x80); }
        else if (b === 2) { aStore(HEAP32, btnsBase + 1, 0x80); pushDim(13, 0x80); }
        else if (b === 1) { aStore(HEAP32, btnsBase + 2, 0x80); pushDim(14, 0x80); }
        if (c.requestPointerLock && document.pointerLockElement !== c) {
            try { Promise.resolve(c.requestPointerLock()).catch(function(){}); } catch (_) {}
        }
    }, true);
    document.addEventListener('mouseup', function(e) {
        var b = e.button;
        if (b === 0)      { aStore(HEAP32, btnsBase + 0, 0); pushDim(12, 0); }
        else if (b === 2) { aStore(HEAP32, btnsBase + 1, 0); pushDim(13, 0); }
        else if (b === 1) { aStore(HEAP32, btnsBase + 2, 0); pushDim(14, 0); }
    }, true);
    document.addEventListener('wheel', function(e) {
        var c = document.getElementById('canvas');
        if (!c || e.target !== c) return;
        var dz = (e.deltaY < 0) ? 120 : ((e.deltaY > 0) ? -120 : 0);
        if (dz !== 0) { aAdd(HEAP32, i32Base + 2, dz); pushDim(8, dz); }
    }, { passive: true });
});

static void hm2_js_init_input_shared(
    int32_t *i32_ptr, int32_t *btns_ptr, int32_t *vsync_ptr,
    int32_t *key_rw_ptr, int32_t *key_down_ptr, uint8_t *key_code_ptr,
    int32_t *dim_rw_ptr, uint32_t *dim_ofs_ptr, uint32_t *dim_data_ptr) {
    uint32_t ptrs[13] = {
        (uint32_t)(uintptr_t)i32_ptr,
        (uint32_t)(uintptr_t)btns_ptr,
        (uint32_t)(uintptr_t)vsync_ptr,
        (uint32_t)(uintptr_t)key_rw_ptr,
        (uint32_t)(uintptr_t)key_down_ptr,
        (uint32_t)(uintptr_t)key_code_ptr,
        (uint32_t)(uintptr_t)dim_rw_ptr,
        (uint32_t)(uintptr_t)dim_ofs_ptr,
        (uint32_t)(uintptr_t)dim_data_ptr,
        (uint32_t)(uintptr_t)&g_frames_swapped,
        (uint32_t)(uintptr_t)&g_main_cpu->eip,
        (uint32_t)(uintptr_t)&g_main_cpu->esp,
        (uint32_t)(uintptr_t)&g_main_cpu->thunks_invoked
    };
#ifdef __EMSCRIPTEN_PTHREADS__
    emscripten_sync_run_in_main_runtime_thread(EM_FUNC_SIG_VI, hm2_js_init_input_shared_impl, (int)(uintptr_t)ptrs);
#else
    hm2_js_init_input_shared_impl((int)(uintptr_t)ptrs);
#endif
}

static bool wasm_mods_on_key_event(uint8_t dik, bool down, uint32_t ascii);
static bool wasm_mods_on_mouse_event(int x, int y, int button, bool down);
static bool wasm_mods_should_suppress_dik(uint8_t dik);

static void pump_js_input(void) {
    static uint8_t s_prev_mbtns[3] = {0, 0, 0};
    g_mouse_dx += __atomic_exchange_n(&g_shared_inp.i32[0], 0, __ATOMIC_ACQ_REL);
    g_mouse_dy += __atomic_exchange_n(&g_shared_inp.i32[1], 0, __ATOMIC_ACQ_REL);
    g_mouse_dz += __atomic_exchange_n(&g_shared_inp.i32[2], 0, __ATOMIC_ACQ_REL);
    g_mouse_x   = __atomic_load_n(&g_shared_inp.i32[3], __ATOMIC_ACQUIRE);
    g_mouse_y   = __atomic_load_n(&g_shared_inp.i32[4], __ATOMIC_ACQUIRE);
    for (int i = 0; i < 8; ++i) {
        g_mouse_btns[i] = (uint8_t)__atomic_load_n(&g_shared_inp.btns[i], __ATOMIC_RELAXED);
    }
    for (int b = 0; b < 3; ++b) {
        bool now_dn  = (g_mouse_btns[b] & 0x80u) != 0;
        bool prev_dn = (s_prev_mbtns[b] & 0x80u) != 0;
        if (now_dn != prev_dn) {
            s_prev_mbtns[b] = g_mouse_btns[b];
            wasm_mods_on_mouse_event(g_mouse_x, g_mouse_y, b, now_dn);
        }
    }

    int32_t kr = __atomic_load_n(&g_shared_inp.key_rw[0], __ATOMIC_RELAXED);
    int32_t kw = __atomic_load_n(&g_shared_inp.key_rw[1], __ATOMIC_ACQUIRE);
    while (kr != kw) {
        char code[24];
        memcpy(code, g_shared_inp.key_code[kr], sizeof(code));
        code[23] = '\0';
        int down = g_shared_inp.key_down[kr];
        kr = (kr + 1) & (HM2_INP_KEY_CAP - 1);
        __atomic_store_n(&g_shared_inp.key_rw[0], kr, __ATOMIC_RELEASE);

        uint8_t dik = dom_code_to_dik(code);
        if (dik) {
            bool consumed = wasm_mods_on_key_event(dik, down != 0, 0u);
            if (!consumed && !wasm_mods_should_suppress_dik(dik)) {
                push_dik_event(dik, down != 0);
            }
            if (down && dik == 0x42 /* F8 */ && g_main_cpu && g_main_cpu->cfg && g_main_cpu->i18n) {
                Hm2LangId nxt = (Hm2LangId)((g_main_cpu->cfg->language + 1) % HM2_LANG_COUNT);
                g_main_cpu->cfg->language = nxt;
                hm2_i18n_set_language(g_main_cpu->i18n, nxt, g_main_cpu->vfs);
                flush_zip_cache();
            }
        }
    }

    int32_t dr = __atomic_load_n(&g_shared_inp.dim_rw[0], __ATOMIC_RELAXED);
    int32_t dw = __atomic_load_n(&g_shared_inp.dim_rw[1], __ATOMIC_ACQUIRE);
    while (dr != dw) {
        uint32_t ofs  = g_shared_inp.dim_ofs[dr];
        uint32_t data = g_shared_inp.dim_data[dr];
        dr = (dr + 1) & (HM2_INP_DIM_CAP - 1);
        __atomic_store_n(&g_shared_inp.dim_rw[0], dr, __ATOMIC_RELEASE);
        push_dim_event(ofs, data);
    }
}

/* ============================================================================
 * 32-bit COM Proxies (DirectInput8 & DirectSound8/3D/Notify)
 * ============================================================================ */
static uint32_t g_vt_dinput8   = 0;
static uint32_t g_vt_didevice8 = 0;
static uint32_t g_vt_dsound8   = 0;
static uint32_t g_vt_dsbuf     = 0;
static uint32_t g_vt_ds3db     = 0;
static uint32_t g_vt_ds3dl     = 0;
static uint32_t g_vt_dsnotify  = 0;
static uint32_t g_com_obj_bump = 0;

#define MAX_DS_BUFS 2048
static uint8_t  g_ds_in_use[MAX_DS_BUFS];
static int32_t  g_ds_refcnt[MAX_DS_BUFS];
static int32_t  g_ds_guest_vol[MAX_DS_BUFS];
static uint32_t g_ds_shadow_va[MAX_DS_BUFS];
static uint32_t g_ds_buf_bytes[MAX_DS_BUFS];
static uint32_t g_ds_lock_off1[MAX_DS_BUFS];
static float    g_ds_pos_x[MAX_DS_BUFS];
static float    g_ds_pos_y[MAX_DS_BUFS];
static float    g_ds_pos_z[MAX_DS_BUFS];
static float    g_ds_min_dist[MAX_DS_BUFS];
static float    g_ds_max_dist[MAX_DS_BUFS];
static uint32_t g_ds_mode_3d[MAX_DS_BUFS];
static float    g_ds_lis_pos[3]   = { 0.0f, 0.0f, 0.0f };
static float    g_ds_lis_front[3] = { 0.0f, 0.0f, 1.0f };
static float    g_ds_lis_top[3]   = { 0.0f, 1.0f, 0.0f };
static float    g_ds_lis_rolloff  = 1.0f;
static int      g_ds_free_stack[MAX_DS_BUFS];
static int      g_ds_free_top = 0;
static Hm2Mutex g_ds_cs;

static bool g_audio_notify_fired = false;

static void signal_event_handle(uint32_t event_handle32) {
#if HM2_HAVE_PTHREADS
    pthread_mutex_lock(&g_ev_mtx);
    int hi = lookup_handle_idx(event_handle32);
    if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) {
        g_hdl_event_sig[hi] = true;
        pthread_cond_broadcast(&g_ev_cv);
    }
    pthread_mutex_unlock(&g_ev_mtx);
#else
    int hi = lookup_handle_idx(event_handle32);
    if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) {
        g_hdl_event_sig[hi] = true;
    }
#endif
}

static void on_webaudio_notify(uint32_t event_handle32) {
    signal_event_handle(event_handle32);
    g_audio_notify_fired = true;
}

static void init_ds_pool(void) {
    memset(g_ds_in_use, 0, sizeof(g_ds_in_use));
    memset(g_ds_refcnt, 0, sizeof(g_ds_refcnt));
    memset(g_ds_guest_vol, 0, sizeof(g_ds_guest_vol));
    memset(g_ds_shadow_va, 0, sizeof(g_ds_shadow_va));
    memset(g_ds_buf_bytes, 0, sizeof(g_ds_buf_bytes));
    memset(g_ds_lock_off1, 0, sizeof(g_ds_lock_off1));
    memset(g_ds_pos_x, 0, sizeof(g_ds_pos_x));
    memset(g_ds_pos_y, 0, sizeof(g_ds_pos_y));
    memset(g_ds_pos_z, 0, sizeof(g_ds_pos_z));
    memset(g_ds_mode_3d, 0, sizeof(g_ds_mode_3d));
    for (int i = 0; i < MAX_DS_BUFS; ++i) {
        g_ds_min_dist[i] = 1.0f;
        g_ds_max_dist[i] = 1000000000.0f;
    }
    g_ds_free_top = 0;
    for (int i = MAX_DS_BUFS - 1; i >= 1; --i) {
        g_ds_free_stack[g_ds_free_top++] = i;
    }
}

static int alloc_ds_slot(void) {
    hm2_mutex_lock(&g_ds_cs);
    int slot = (g_ds_free_top > 0) ? g_ds_free_stack[--g_ds_free_top] : (MAX_DS_BUFS - 1);
    g_ds_in_use[slot]    = 1;
    g_ds_refcnt[slot]    = 1;
    g_ds_guest_vol[slot] = 0;
    g_ds_shadow_va[slot] = 0;
    g_ds_buf_bytes[slot] = 0;
    g_ds_lock_off1[slot] = 0;
    g_ds_pos_x[slot]     = 0.0f; g_ds_pos_y[slot] = 0.0f; g_ds_pos_z[slot] = 0.0f;
    g_ds_min_dist[slot]  = 1.0f; g_ds_max_dist[slot] = 1000000000.0f;
    g_ds_mode_3d[slot]   = 0u;
    hm2_mutex_unlock(&g_ds_cs);
    return slot;
}

static void release_ds_slot(uint32_t slot) {
    extern void hm2_rt_arena_free(uint32_t);
    if (slot == 0 || slot >= MAX_DS_BUFS) return;
    hm2_webaudio_release_slot(slot);
    hm2_mutex_lock(&g_ds_cs);
    if (g_ds_shadow_va[slot]) {
        hm2_rt_arena_free(g_ds_shadow_va[slot]);
        g_ds_shadow_va[slot] = 0;
    }
    if (g_ds_in_use[slot]) {
        g_ds_in_use[slot] = 0;
        if (g_ds_free_top < MAX_DS_BUFS) g_ds_free_stack[g_ds_free_top++] = (int)slot;
    }
    hm2_mutex_unlock(&g_ds_cs);
}

static uint32_t build_com_vtable(Hm2CpuState *cpu, uint32_t vt_va, const char *prefix, int method_count) {
    for (int m = 0; m < method_count; ++m) {
        char tname[64];
        snprintf(tname, sizeof(tname), "COM!%s_%d", prefix, m);
        hm2_w32(cpu, vt_va + (uint32_t)m * 4u, hm2_rt_register_thunk(tname));
    }
    return vt_va;
}

static uint32_t create_com_obj(Hm2CpuState *cpu, uint32_t vt_va, uint32_t tag, uint32_t extra) {
    hm2_mutex_lock(&g_ds_cs);
    uint32_t obj = g_com_obj_bump;
    g_com_obj_bump += 32u;
    if (g_com_obj_bump >= HM2_COM_VTABLE_BASE + 0x003E0000u) {
        g_com_obj_bump = HM2_COM_VTABLE_BASE + 0x20000u;
    }
    hm2_mutex_unlock(&g_ds_cs);
    hm2_w32(cpu, obj + 0,  vt_va);
    hm2_w32(cpu, obj + 4,  1u);
    hm2_w32(cpu, obj + 8,  tag);
    hm2_w32(cpu, obj + 12, extra);
    return obj;
}

static void handle_com_thunk(Hm2CpuState *c, const char *sub) {
    uint32_t self = arg32(c, 0);
    uint32_t tag  = self ? hm2_r32(c, self + 8) : 0;

    if (strncmp(sub, "DI8_", 4) == 0) {
        int m = atoi(sub + 4);
        switch (m) {
            case 0: if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self); stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: {
                uint32_t rguid = arg32(c, 1), ppdev = arg32(c, 2);
                uint32_t d0 = rguid ? hm2_r32(c, rguid) : 0;
                uint32_t dev_kind = (d0 == 0x6F1D2B60u) ? 2u : 1u;
                uint32_t dev_obj = create_com_obj(c, g_vt_didevice8, dev_kind, 0);
                if (ppdev) hm2_w32(c, ppdev, dev_obj);
                stdcall_ret(c, 4, 0); return;
            }
            case 4: {
                uint32_t dtype = arg32(c, 1), cb_va = arg32(c, 2), pvref = arg32(c, 3);
                if (cb_va) {
                    uint32_t inst = hm2_rt_arena_alloc(c, 600);
                    if (dtype == 0 || dtype == 3 || (dtype & 0xFFu) == 0x13u) {
                        memset(c->mem_base + inst, 0, 580);
                        hm2_w32(c, inst, 580u);
                        static const uint8_t guid_kbd[16] = { 0x61,0x2B,0x1D,0x6F, 0xA0,0xD5, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        memcpy(c->mem_base + inst + 4,  guid_kbd, 16);
                        memcpy(c->mem_base + inst + 20, guid_kbd, 16);
                        hm2_w32(c, inst + 36, 0x00000413u);
                        memcpy(c->mem_base + inst + 40,  "Keyboard", 9);
                        memcpy(c->mem_base + inst + 300, "Keyboard", 9);
                        uint32_t args[2] = { inst, pvref };
                        hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args);
                    }
                    if (dtype == 0 || dtype == 2 || (dtype & 0xFFu) == 0x12u) {
                        memset(c->mem_base + inst, 0, 580);
                        hm2_w32(c, inst, 580u);
                        static const uint8_t guid_mse[16] = { 0x60,0x2B,0x1D,0x6F, 0xA0,0xD5, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        memcpy(c->mem_base + inst + 4,  guid_mse, 16);
                        memcpy(c->mem_base + inst + 20, guid_mse, 16);
                        hm2_w32(c, inst + 36, 0x00000112u);
                        memcpy(c->mem_base + inst + 40,  "Mouse", 6);
                        memcpy(c->mem_base + inst + 300, "Mouse", 6);
                        uint32_t args[2] = { inst, pvref };
                        hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args);
                    }
                }
                stdcall_ret(c, 5, 0); return;
            }
            case 7: stdcall_ret(c, 3, 0); return;
            default: {
                static const int argc_di8[11] = { 3,1,1, 4,5,2,3,3,4,6,5 };
                stdcall_ret(c, (m >= 0 && m < 11) ? argc_di8[m] : 1, 0); return;
            }
        }
    }

    if (strncmp(sub, "DIDev_", 6) == 0) {
        int m = atoi(sub + 6);
        switch (m) {
            case 0: if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self); stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: {
                uint32_t caps = arg32(c, 1);
                if (caps) {
                    uint32_t csz = hm2_r32(c, caps);
                    if (csz < 24 || csz > 64) csz = 44;
                    memset(c->mem_base + caps, 0, csz);
                    hm2_w32(c, caps + 0,  csz);
                    hm2_w32(c, caps + 4,  1u);
                    hm2_w32(c, caps + 8,  (tag == 2) ? 0x00000112u : 0x00000413u);
                    hm2_w32(c, caps + 12, (tag == 2) ? 3u : 0u);
                    hm2_w32(c, caps + 16, (tag == 2) ? 5u : 128u);
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 4: { /* EnumObjects(this, lpCallback, pvRef, dwFlags) */
                uint32_t cb_va = arg32(c, 1);
                uint32_t pvref = arg32(c, 2);
                if (cb_va) {
                    uint32_t inst = hm2_rt_arena_alloc(c, 336);
                    if (tag == 1) { /* Keyboard: enumerate DIK keys */
                        static const uint8_t guid_key[16] = { 0x20,0x82,0x72,0x55, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        for (uint32_t dik = 1; dik <= 0xD3u; ++dik) {
                            char kname[32];
                            snprintf(kname, sizeof(kname), "Key %u", dik);
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_key, 16);
                            hm2_w32(c, inst + 20, dik);
                            hm2_w32(c, inst + 24, (dik << 8) | 0x04u /* DIDFT_PSHBUTTON */);
                            memcpy(c->mem_base + inst + 32, kname, strlen(kname) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                    } else if (tag == 2) { /* Mouse: X/Y/Z relative axes + 5 buttons */
                        static const uint8_t guid_axes[3][16] = {
                            { 0xE0,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 },
                            { 0xE1,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 },
                            { 0xE2,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 }
                        };
                        static const char *ax_names[3] = { "X-axis", "Y-axis", "Wheel" };
                        for (uint32_t a = 0; a < 3; ++a) {
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_axes[a], 16);
                            hm2_w32(c, inst + 20, a * 4u);
                            hm2_w32(c, inst + 24, (a << 8) | 0x01u /* DIDFT_RELAXIS */);
                            memcpy(c->mem_base + inst + 32, ax_names[a], strlen(ax_names[a]) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                        static const uint8_t guid_btn[16] = { 0xF0,0x02,0x6D,0xA3, 0x3C,0xD3, 0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 };
                        for (uint32_t b = 0; b < 5; ++b) {
                            char bname[32];
                            snprintf(bname, sizeof(bname), "Button %u", b);
                            memset(c->mem_base + inst, 0, 320);
                            hm2_w32(c, inst + 0,  320u);
                            memcpy(c->mem_base + inst + 4, guid_btn, 16);
                            hm2_w32(c, inst + 20, 12u + b);
                            hm2_w32(c, inst + 24, ((b + 3u) << 8) | 0x04u /* DIDFT_PSHBUTTON */);
                            memcpy(c->mem_base + inst + 32, bname, strlen(bname) + 1);
                            uint32_t args[2] = { inst, pvref };
                            if (hm2_rt_invoke_stdcall_callback(c, cb_va, 2, args) == 0) break;
                        }
                    }
                }
                stdcall_ret(c, 4, 0); return;
            }
            case 9: {
                pump_js_input();
                uint32_t cb = arg32(c, 1), ptr = arg32(c, 2);
                if (ptr && cb > 0) {
                    memset(c->mem_base + ptr, 0, cb);
                    if (tag == 1) {
                        uint32_t n = cb < 256 ? cb : 256;
                        memcpy(c->mem_base + ptr, g_dik_state, n);
                    } else if (tag == 2 && cb >= 16) {
                        g_di9_mouse_calls++;
                        hm2_w32(c, ptr + 0, (uint32_t)g_mouse_dx);
                        hm2_w32(c, ptr + 4, (uint32_t)g_mouse_dy);
                        hm2_w32(c, ptr + 8, (uint32_t)g_mouse_dz);
                        g_mouse_dx = g_mouse_dy = g_mouse_dz = 0;
                        uint32_t nbtn = (cb >= 20) ? 8u : 4u;
                        memcpy(c->mem_base + ptr + 12, g_mouse_btns, nbtn);
                    }
                }
                stdcall_ret(c, 3, 0); return;
            }
            case 10: {
                pump_js_input();
                uint32_t stride = arg32(c, 1), rgdod = arg32(c, 2), pdwInOut = arg32(c, 3), flags = arg32(c, 4);
                if (stride < 16) stride = 16;
                uint32_t max_items = pdwInOut ? hm2_r32(c, pdwInOut) : 0;
                uint32_t written = 0;
                bool peek = (flags & 1u) != 0;
                if (tag == 1) {
                    int h = g_dik_head;
                    while (h != g_dik_tail && written < max_items) {
                        if (rgdod) {
                            uint32_t dst = rgdod + written * stride;
                            memset(c->mem_base + dst, 0, stride);
                            hm2_w32(c, dst + 0,  g_dik_queue[h].ofs);
                            hm2_w32(c, dst + 4,  g_dik_queue[h].data);
                            hm2_w32(c, dst + 8,  g_dik_queue[h].ts);
                            hm2_w32(c, dst + 12, g_dik_queue[h].seq);
                        }
                        h = (h + 1) % DI_QUEUE_CAP;
                        written++;
                    }
                    if (!peek) g_dik_head = h;
                } else {
                    int h = g_dim_head;
                    while (h != g_dim_tail && written < max_items) {
                        if (rgdod) {
                            uint32_t dst = rgdod + written * stride;
                            memset(c->mem_base + dst, 0, stride);
                            hm2_w32(c, dst + 0,  g_dim_queue[h].ofs);
                            hm2_w32(c, dst + 4,  g_dim_queue[h].data);
                            hm2_w32(c, dst + 8,  g_dim_queue[h].ts);
                            hm2_w32(c, dst + 12, g_dim_queue[h].seq);
                        }
                        h = (h + 1) % DI_QUEUE_CAP;
                        written++;
                    }
                    if (!peek) g_dim_head = h;
                }
                if (pdwInOut) hm2_w32(c, pdwInOut, written);
                stdcall_ret(c, 5, 0); return;
            }
            default: {
                static const int argc_didev[32] = { 3,1,1, 2,4,3,3,1,1,3,5,2,2,3, 4,2,3,4,5,4,3,2,2,4,2,1,5,5,5,4,4,2 };
                stdcall_ret(c, (m >= 0 && m < 32) ? argc_didev[m] : 1, 0); return;
            }
        }
    }

    if (strncmp(sub, "DS8_", 4) == 0) {
        int m = atoi(sub + 4);
        switch (m) {
            case 0: if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), self); stdcall_ret(c, 3, 0); return;
            case 1: stdcall_ret(c, 1, 2); return;
            case 2: stdcall_ret(c, 1, 0); return;
            case 3: {
                uint32_t desc32 = arg32(c, 1), ppbuf = arg32(c, 2);
                uint32_t flags  = desc32 ? hm2_r32(c, desc32 + 4) : 0;
                uint32_t bbytes = desc32 ? hm2_r32(c, desc32 + 8) : 0;
                uint32_t wfx32  = desc32 ? hm2_r32(c, desc32 + 16) : 0;
                if (bbytes == 0) bbytes = 32768u;
                int slot = alloc_ds_slot();
                g_ds_buf_bytes[slot] = bbytes;
                g_ds_shadow_va[slot] = hm2_rt_arena_alloc(c, bbytes + 64);
                if (g_ds_shadow_va[slot]) {
                    uint16_t bits_init = (wfx32 != 0) ? hm2_r16(c, wfx32 + 14) : 16u;
                    memset(c->mem_base + g_ds_shadow_va[slot], (bits_init == 8u) ? 0x80 : 0, bbytes);
                }
                if (!(flags & 1u /* DSBCAPS_PRIMARYBUFFER */) && wfx32 != 0) {
                    uint16_t ch   = hm2_r16(c, wfx32 + 2);
                    uint32_t srat = hm2_r32(c, wfx32 + 4);
                    uint16_t bits = hm2_r16(c, wfx32 + 14);
                    static bool s_logged_sb = false;
                    if (!s_logged_sb) {
                        s_logged_sb = true;
                        printf("[HM2 AUDIO] First CreateSoundBuffer! slot=%d bytes=%u srate=%u ch=%u bits=%u flags=0x%X\n",
                               slot, bbytes, srat, ch, bits, flags);
                        fflush(stdout);
                    }
                    hm2_webaudio_create_slot((uint32_t)slot, g_ds_shadow_va[slot], bbytes,
                                             srat, ch, bits,
                                             (flags & 0x10u /* DSBCAPS_CTRL3D */) != 0,
                                             (flags & 0x20000u /* DSBCAPS_MUTE3DATMAXDISTANCE */) != 0);
                }
                uint32_t bobj = create_com_obj(c, g_vt_dsbuf, (uint32_t)slot, flags);
                if (ppbuf) hm2_w32(c, ppbuf, bobj);
                stdcall_ret(c, 4, 0); return;
            }
            case 4: { /* GetCaps(this, pDSCaps) */
                uint32_t caps = arg32(c, 1);
                if (caps) {
                    uint32_t gsz = hm2_r32(c, caps);
                    if (gsz < 20 || gsz > 96) gsz = 96;
                    uint32_t hc[24];
                    memset(hc, 0, sizeof(hc));
                    hc[0]  = gsz;
                    hc[1]  = 0x00000F1Fu; /* PRIMARY + SECONDARY MONO/STEREO 8/16BIT + CONTINUOUSRATE */
                    hc[2]  = 100u;        /* dwMinSecondarySampleRate */
                    hc[3]  = 100000u;     /* dwMaxSecondarySampleRate */
                    hc[4]  = 1u;          /* dwPrimaryBuffers */
                    hc[5]  = 64u; hc[6]  = 64u; hc[7]  = 64u; /* MaxHwMixing */
                    hc[8]  = 64u; hc[9]  = 64u; hc[10] = 64u; /* FreeHwMixing */
                    hc[11] = 64u; hc[12] = 64u; hc[13] = 64u; /* MaxHw3D */
                    hc[14] = 64u; hc[15] = 64u; hc[16] = 64u; /* FreeHw3D */
                    hc[17] = 16u * 1024u * 1024u;             /* dwTotalHwMemBytes */
                    hc[18] = 16u * 1024u * 1024u;             /* dwFreeHwMemBytes */
                    memcpy(c->mem_base + caps, hc, gsz);
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 5: {
                uint32_t orig = arg32(c, 1), ppdup = arg32(c, 2);
                uint32_t oslot = orig ? hm2_r32(c, orig + 8) : 0;
                int nslot = alloc_ds_slot();
                if (oslot > 0 && oslot < MAX_DS_BUFS) {
                    uint32_t obytes = g_ds_buf_bytes[oslot] ? g_ds_buf_bytes[oslot] : 32768u;
                    g_ds_buf_bytes[nslot] = obytes;
                    g_ds_shadow_va[nslot] = hm2_rt_arena_alloc(c, obytes + 64);
                    if (g_ds_shadow_va[oslot] && g_ds_shadow_va[nslot]) {
                        memcpy(c->mem_base + g_ds_shadow_va[nslot], c->mem_base + g_ds_shadow_va[oslot], obytes);
                    }
                    g_ds_guest_vol[nslot] = g_ds_guest_vol[oslot];
                    hm2_webaudio_dup_slot((uint32_t)nslot, oslot, g_ds_shadow_va[nslot]);
                }
                if (ppdup) hm2_w32(c, ppdup, create_com_obj(c, g_vt_dsbuf, (uint32_t)nslot, 0));
                stdcall_ret(c, 3, 0); return;
            }
            case 6: stdcall_ret(c, 3, 0); return;
            case 8: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 0x4u); stdcall_ret(c, 2, 0); return;
            case 9: case 10: stdcall_ret(c, 2, 0); return;
            case 11: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 0); stdcall_ret(c, 2, 0); return;
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DSB_", 4) == 0) {
        int m = atoi(sub + 4);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        switch (m) {
            case 0: {
                uint32_t riid = arg32(c, 1), ppv = arg32(c, 2);
                uint32_t d0 = riid ? hm2_r32(c, riid) : 0;
                if (d0 == 0x279AFA84u) {
                    if (s) g_ds_refcnt[s]++;
                    if (ppv) hm2_w32(c, ppv, create_com_obj(c, g_vt_ds3dl, tag, 0));
                    stdcall_ret(c, 3, 0); return;
                }
                if (d0 == 0x279AFA86u) {
                    if (s) g_ds_refcnt[s]++;
                    if (ppv) hm2_w32(c, ppv, create_com_obj(c, g_vt_ds3db, tag, 0));
                    stdcall_ret(c, 3, 0); return;
                }
                if (d0 == 0xB0210783u) {
                    if (s) g_ds_refcnt[s]++;
                    if (ppv) hm2_w32(c, ppv, create_com_obj(c, g_vt_dsnotify, tag, 0));
                    stdcall_ret(c, 3, 0); return;
                }
                if (d0 == 0x279AFA85u || d0 == 0x6825A449u || d0 == 0x00000000u) {
                    if (s) g_ds_refcnt[s]++;
                    if (ppv) hm2_w32(c, ppv, self);
                    stdcall_ret(c, 3, 0); return;
                }
                if (ppv) hm2_w32(c, ppv, 0);
                stdcall_ret(c, 3, 0x80004002u); return;
            }
            case 1: stdcall_ret(c, 1, (uint32_t)(s ? ++g_ds_refcnt[s] : 1)); return;
            case 2: {
                int32_t rc = s ? --g_ds_refcnt[s] : 0;
                if (s && rc <= 0) release_ds_slot(s);
                stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return;
            }
            case 3: { /* GetCaps(this, pDSBCaps) */
                uint32_t pcaps = arg32(c, 1);
                if (pcaps) {
                    uint32_t gsz = hm2_r32(c, pcaps);
                    if (gsz < 16 || gsz > 20) gsz = 20;
                    hm2_w32(c, pcaps + 0, gsz);
                    hm2_w32(c, pcaps + 4, 0x000100E2u); /* CTRL3D|CTRLFREQ|CTRLPAN|CTRLVOLUME|LOCSOFTWARE */
                    hm2_w32(c, pcaps + 8, g_ds_buf_bytes[s]);
                }
                stdcall_ret(c, 2, 0); return;
            }
            case 4: {
                uint32_t pplay = arg32(c, 1), pwrite = arg32(c, 2);
                uint32_t play = 0, write = 0;
                hm2_webaudio_get_pos(s, &play, &write);
                if (pplay) hm2_w32(c, pplay, play);
                if (pwrite) hm2_w32(c, pwrite, write);
                stdcall_ret(c, 3, 0); return;
            }
            case 5: { /* GetFormat(this, pwfx, dwSizeAllocated, pdwSizeWritten) */
                uint32_t pwfx = arg32(c, 1), sz = arg32(c, 2), pwritten = arg32(c, 3);
                if (pwfx && sz >= 16) {
                    uint32_t sr = 44100u;
                    uint16_t ch = 2u, bits = 16u;
                    hm2_webaudio_get_format(s, &sr, &ch, &bits);
                    uint16_t blk = (uint16_t)(ch * (bits / 8u));
                    if (blk == 0) blk = 4u;
                    uint32_t bps = sr * (uint32_t)blk;
                    uint8_t wfx[18];
                    memset(wfx, 0, sizeof(wfx));
                    wfx[0] = 1;
                    memcpy(wfx + 2,  &ch,   2);
                    memcpy(wfx + 4,  &sr,   4);
                    memcpy(wfx + 8,  &bps,  4);
                    memcpy(wfx + 12, &blk,  2);
                    memcpy(wfx + 14, &bits, 2);
                    memcpy(c->mem_base + pwfx, wfx, (sz >= 18) ? 18 : 16);
                }
                if (pwritten) hm2_w32(c, pwritten, (sz >= 18 || pwfx == 0) ? 18u : 16u);
                stdcall_ret(c, 4, 0); return;
            }
            case 6: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), (uint32_t)g_ds_guest_vol[s]); stdcall_ret(c, 2, 0); return;
            case 7: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 0); stdcall_ret(c, 2, 0); return;
            case 8: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), hm2_webaudio_get_freq(s)); stdcall_ret(c, 2, 0); return;
            case 9: if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), hm2_webaudio_is_playing(s) ? (hm2_webaudio_is_looping(s) ? 5u : 1u) : 0u); stdcall_ret(c, 2, 0); return;
            case 10: stdcall_ret(c, 3, 0); return;
            case 11: {
                uint32_t off = arg32(c, 1), bytes = arg32(c, 2);
                uint32_t ppv1 = arg32(c, 3), pdw1 = arg32(c, 4), ppv2 = arg32(c, 5), pdw2 = arg32(c, 6);
                uint32_t flg = arg32(c, 7);
                if (g_ds_buf_bytes[s] == 0) g_ds_buf_bytes[s] = 32768u;
                uint32_t bsz = g_ds_buf_bytes[s];
                if (flg & 1u /* DSBLOCK_FROMWRITECURSOR */) {
                    uint32_t pl = 0, wr = 0;
                    hm2_webaudio_get_pos(s, &pl, &wr);
                    off = wr;
                }
                if (flg & 2u /* DSBLOCK_ENTIREBUFFER */) { off = 0; bytes = bsz; }
                off %= bsz;
                if (bytes == 0 || bytes > bsz) bytes = bsz;
                uint32_t len1 = (off + bytes <= bsz) ? bytes : (bsz - off);
                uint32_t len2 = bytes - len1;
                g_ds_lock_off1[s] = off;
                if (ppv1) hm2_w32(c, ppv1, g_ds_shadow_va[s] + off);
                if (pdw1) hm2_w32(c, pdw1, len1);
                if (ppv2) hm2_w32(c, ppv2, len2 ? g_ds_shadow_va[s] : 0);
                if (pdw2) hm2_w32(c, pdw2, len2);
                stdcall_ret(c, 8, 0); return;
            }
            case 12: hm2_webaudio_play(s, (arg32(c, 3) & 1u) != 0); stdcall_ret(c, 4, 0); return;
            case 13: hm2_webaudio_set_pos(s, arg32(c, 1)); stdcall_ret(c, 2, 0); return;
            case 14: stdcall_ret(c, 2, 0); return;
            case 15: if (s) { g_ds_guest_vol[s] = (int32_t)arg32(c, 1); hm2_webaudio_set_volume(s, g_ds_guest_vol[s]); } stdcall_ret(c, 2, 0); return;
            case 16: if (s) hm2_webaudio_set_pan(s, (int32_t)arg32(c, 1)); stdcall_ret(c, 2, 0); return;
            case 17: if (s) hm2_webaudio_set_freq(s, arg32(c, 1)); stdcall_ret(c, 2, 0); return;
            case 18: hm2_webaudio_stop(s); stdcall_ret(c, 1, 0); return;
            case 20: stdcall_ret(c, 1, 0); return;
            case 19: stdcall_ret(c, 5, 0); return;
            case 21: case 22: stdcall_ret(c, 4, 0); return;
            case 23: stdcall_ret(c, 5, 0x80004002u); return;
            default: stdcall_ret(c, 1, 0); return;
        }
    }

    if (strncmp(sub, "DSNotify_", 9) == 0) {
        int m = atoi(sub + 9);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        if (m == 0) { if (s) g_ds_refcnt[s]++; if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); stdcall_ret(c, 3, 0); return; }
        if (m == 1) { stdcall_ret(c, 1, (uint32_t)(s ? ++g_ds_refcnt[s] : 1)); return; }
        if (m == 2) { int32_t rc = s ? --g_ds_refcnt[s] : 0; if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
        if (m == 3) {
            uint32_t cnt = arg32(c, 1), arr = arg32(c, 2);
            if (s && cnt > 0 && cnt <= 16 && arr) {
                uint32_t offs[16], evs[16];
                for (uint32_t i = 0; i < cnt; ++i) {
                    offs[i] = hm2_r32(c, arr + i * 8u + 0u);
                    evs[i]  = hm2_r32(c, arr + i * 8u + 4u);
                }
                hm2_webaudio_set_notify(s, (int)cnt, offs, evs);
            }
            stdcall_ret(c, 3, 0); return;
        }
        stdcall_ret(c, 1, 0); return;
    }

    if (strncmp(sub, "DS3DB_", 6) == 0) {
        static const int argc_3db[21] = { 3,1,1, 2,3,2,2,2,2,2,2,2, 3,4,5,3,3,3,3,5,5 };
        int m = atoi(sub + 6);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        if (m == 0) { if (s) g_ds_refcnt[s]++; if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); stdcall_ret(c, 3, 0); return; }
        if (m == 1) { stdcall_ret(c, 1, (uint32_t)(s ? ++g_ds_refcnt[s] : 1)); return; }
        if (m == 2) { int32_t rc = s ? --g_ds_refcnt[s] : 0; if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
        if (s) {
            if (m == 3 && arg32(c, 1)) { /* GetAllParameters */
                uint32_t p = arg32(c, 1);
                memset(c->mem_base + p, 0, 64);
                hm2_w32(c,  p + 0,  64u);
                hm2_wf32(c, p + 4,  g_ds_pos_x[s]);
                hm2_wf32(c, p + 8,  g_ds_pos_y[s]);
                hm2_wf32(c, p + 12, g_ds_pos_z[s]);
                hm2_w32(c,  p + 28, 360u);
                hm2_w32(c,  p + 32, 360u);
                hm2_wf32(c, p + 44, 1.0f);
                hm2_wf32(c, p + 52, g_ds_min_dist[s]);
                hm2_wf32(c, p + 56, g_ds_max_dist[s]);
                hm2_w32(c,  p + 60, g_ds_mode_3d[s]);
            } else if (m == 4) {
                if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), 360u);
                if (arg32(c, 2)) hm2_w32(c, arg32(c, 2), 360u);
            } else if (m == 5 && arg32(c, 1)) {
                hm2_wf32(c, arg32(c, 1) + 0, 0.0f); hm2_wf32(c, arg32(c, 1) + 4, 0.0f); hm2_wf32(c, arg32(c, 1) + 8, 1.0f);
            } else if (m == 6 && arg32(c, 1)) {
                hm2_w32(c, arg32(c, 1), 0u);
            } else if (m == 7 && arg32(c, 1)) {
                hm2_wf32(c, arg32(c, 1), g_ds_max_dist[s]);
            } else if (m == 8 && arg32(c, 1)) {
                hm2_wf32(c, arg32(c, 1), g_ds_min_dist[s]);
            } else if (m == 9 && arg32(c, 1)) {
                hm2_w32(c, arg32(c, 1), g_ds_mode_3d[s]);
            } else if (m == 10 && arg32(c, 1)) {
                hm2_wf32(c, arg32(c, 1) + 0, g_ds_pos_x[s]);
                hm2_wf32(c, arg32(c, 1) + 4, g_ds_pos_y[s]);
                hm2_wf32(c, arg32(c, 1) + 8, g_ds_pos_z[s]);
            } else if (m == 11 && arg32(c, 1)) {
                memset(c->mem_base + arg32(c, 1), 0, 12);
            } else if (m == 12 && arg32(c, 1)) {
                uint32_t p = arg32(c, 1);
                g_ds_pos_x[s]    = hm2_rf32(c, p + 4);
                g_ds_pos_y[s]    = hm2_rf32(c, p + 8);
                g_ds_pos_z[s]    = hm2_rf32(c, p + 12);
                g_ds_min_dist[s] = hm2_rf32(c, p + 52);
                g_ds_max_dist[s] = hm2_rf32(c, p + 56);
                g_ds_mode_3d[s]  = hm2_r32(c, p + 60);
                hm2_webaudio_set_3d_params(s, g_ds_pos_x[s], g_ds_pos_y[s], g_ds_pos_z[s],
                                           g_ds_min_dist[s], g_ds_max_dist[s], g_ds_mode_3d[s], arg32(c, 2) == 0);
            } else if (m == 16) {
                g_ds_max_dist[s] = argf32(c, 1);
                hm2_webaudio_set_3d_params(s, g_ds_pos_x[s], g_ds_pos_y[s], g_ds_pos_z[s],
                                           g_ds_min_dist[s], g_ds_max_dist[s], g_ds_mode_3d[s], arg32(c, 2) == 0);
            } else if (m == 17) {
                g_ds_min_dist[s] = argf32(c, 1);
                hm2_webaudio_set_3d_params(s, g_ds_pos_x[s], g_ds_pos_y[s], g_ds_pos_z[s],
                                           g_ds_min_dist[s], g_ds_max_dist[s], g_ds_mode_3d[s], arg32(c, 2) == 0);
            } else if (m == 18) {
                g_ds_mode_3d[s] = arg32(c, 1);
                hm2_webaudio_set_3d_params(s, g_ds_pos_x[s], g_ds_pos_y[s], g_ds_pos_z[s],
                                           g_ds_min_dist[s], g_ds_max_dist[s], g_ds_mode_3d[s], arg32(c, 2) == 0);
            } else if (m == 19) {
                g_ds_pos_x[s] = argf32(c, 1); g_ds_pos_y[s] = argf32(c, 2); g_ds_pos_z[s] = argf32(c, 3);
                hm2_webaudio_set_3d_params(s, g_ds_pos_x[s], g_ds_pos_y[s], g_ds_pos_z[s],
                                           g_ds_min_dist[s], g_ds_max_dist[s], g_ds_mode_3d[s], arg32(c, 4) == 0);
            }
        }
        stdcall_ret(c, (m >= 0 && m < 21) ? argc_3db[m] : 1, 0); return;
    }
    if (strncmp(sub, "DS3DL_", 6) == 0) {
        static const int argc_3dl[18] = { 3,1,1, 2,2,2,3,2,2,2, 3,3,3,8,5,3,5,1 };
        int m = atoi(sub + 6);
        uint32_t s = (tag > 0 && tag < MAX_DS_BUFS) ? tag : 0u;
        if (m == 0) { if (s) g_ds_refcnt[s]++; if (arg32(c,2)) hm2_w32(c, arg32(c,2), self); stdcall_ret(c, 3, 0); return; }
        if (m == 1) { stdcall_ret(c, 1, (uint32_t)(s ? ++g_ds_refcnt[s] : 1)); return; }
        if (m == 2) { int32_t rc = s ? --g_ds_refcnt[s] : 0; if (s && rc <= 0) release_ds_slot(s); stdcall_ret(c, 1, (rc > 0) ? (uint32_t)rc : 0u); return; }
        if (m == 3 && arg32(c, 1)) { /* GetAllParameters */
            uint32_t p = arg32(c, 1);
            memset(c->mem_base + p, 0, 64);
            hm2_w32(c,  p + 0,  64u);
            hm2_wf32(c, p + 4,  g_ds_lis_pos[0]);   hm2_wf32(c, p + 8,  g_ds_lis_pos[1]);   hm2_wf32(c, p + 12, g_ds_lis_pos[2]);
            hm2_wf32(c, p + 28, g_ds_lis_front[0]); hm2_wf32(c, p + 32, g_ds_lis_front[1]); hm2_wf32(c, p + 36, g_ds_lis_front[2]);
            hm2_wf32(c, p + 40, g_ds_lis_top[0]);   hm2_wf32(c, p + 44, g_ds_lis_top[1]);   hm2_wf32(c, p + 48, g_ds_lis_top[2]);
            hm2_wf32(c, p + 52, 1.0f);
            hm2_wf32(c, p + 56, g_ds_lis_rolloff);
            hm2_wf32(c, p + 60, 1.0f);
        } else if (m == 4 && arg32(c, 1)) {
            hm2_wf32(c, arg32(c, 1), 1.0f);
        } else if (m == 5 && arg32(c, 1)) {
            hm2_wf32(c, arg32(c, 1), 1.0f);
        } else if (m == 6) {
            if (arg32(c, 1)) { hm2_wf32(c, arg32(c,1)+0, g_ds_lis_front[0]); hm2_wf32(c, arg32(c,1)+4, g_ds_lis_front[1]); hm2_wf32(c, arg32(c,1)+8, g_ds_lis_front[2]); }
            if (arg32(c, 2)) { hm2_wf32(c, arg32(c,2)+0, g_ds_lis_top[0]);   hm2_wf32(c, arg32(c,2)+4, g_ds_lis_top[1]);   hm2_wf32(c, arg32(c,2)+8, g_ds_lis_top[2]); }
        } else if (m == 7 && arg32(c, 1)) {
            hm2_wf32(c, arg32(c,1)+0, g_ds_lis_pos[0]); hm2_wf32(c, arg32(c,1)+4, g_ds_lis_pos[1]); hm2_wf32(c, arg32(c,1)+8, g_ds_lis_pos[2]);
        } else if (m == 8 && arg32(c, 1)) {
            hm2_wf32(c, arg32(c, 1), g_ds_lis_rolloff);
        } else if (m == 9 && arg32(c, 1)) {
            memset(c->mem_base + arg32(c, 1), 0, 12);
        } else if (m == 10 && arg32(c, 1)) {
            uint32_t p = arg32(c, 1);
            g_ds_lis_pos[0] = hm2_rf32(c, p+4);  g_ds_lis_pos[1] = hm2_rf32(c, p+8);  g_ds_lis_pos[2] = hm2_rf32(c, p+12);
            g_ds_lis_front[0] = hm2_rf32(c, p+28); g_ds_lis_front[1] = hm2_rf32(c, p+32); g_ds_lis_front[2] = hm2_rf32(c, p+36);
            g_ds_lis_top[0] = hm2_rf32(c, p+40);   g_ds_lis_top[1] = hm2_rf32(c, p+44);   g_ds_lis_top[2] = hm2_rf32(c, p+48);
            g_ds_lis_rolloff = hm2_rf32(c, p+56);
            hm2_webaudio_set_listener(g_ds_lis_pos[0], g_ds_lis_pos[1], g_ds_lis_pos[2],
                                      g_ds_lis_front[0], g_ds_lis_front[1], g_ds_lis_front[2],
                                      g_ds_lis_top[0], g_ds_lis_top[1], g_ds_lis_top[2],
                                      g_ds_lis_rolloff, arg32(c, 2) == 0);
        } else if (m == 13) {
            g_ds_lis_front[0] = argf32(c,1); g_ds_lis_front[1] = argf32(c,2); g_ds_lis_front[2] = argf32(c,3);
            g_ds_lis_top[0]   = argf32(c,4); g_ds_lis_top[1]   = argf32(c,5); g_ds_lis_top[2]   = argf32(c,6);
            hm2_webaudio_set_listener(g_ds_lis_pos[0], g_ds_lis_pos[1], g_ds_lis_pos[2],
                                      g_ds_lis_front[0], g_ds_lis_front[1], g_ds_lis_front[2],
                                      g_ds_lis_top[0], g_ds_lis_top[1], g_ds_lis_top[2],
                                      g_ds_lis_rolloff, arg32(c, 7) == 0);
        } else if (m == 14) {
            g_ds_lis_pos[0] = argf32(c,1); g_ds_lis_pos[1] = argf32(c,2); g_ds_lis_pos[2] = argf32(c,3);
            hm2_webaudio_set_listener(g_ds_lis_pos[0], g_ds_lis_pos[1], g_ds_lis_pos[2],
                                      g_ds_lis_front[0], g_ds_lis_front[1], g_ds_lis_front[2],
                                      g_ds_lis_top[0], g_ds_lis_top[1], g_ds_lis_top[2],
                                      g_ds_lis_rolloff, arg32(c, 4) == 0);
        } else if (m == 15) {
            g_ds_lis_rolloff = argf32(c, 1);
            hm2_webaudio_set_listener(g_ds_lis_pos[0], g_ds_lis_pos[1], g_ds_lis_pos[2],
                                      g_ds_lis_front[0], g_ds_lis_front[1], g_ds_lis_front[2],
                                      g_ds_lis_top[0], g_ds_lis_top[1], g_ds_lis_top[2],
                                      g_ds_lis_rolloff, arg32(c, 2) == 0);
        } else if (m == 17) {
            hm2_webaudio_set_listener(g_ds_lis_pos[0], g_ds_lis_pos[1], g_ds_lis_pos[2],
                                      g_ds_lis_front[0], g_ds_lis_front[1], g_ds_lis_front[2],
                                      g_ds_lis_top[0], g_ds_lis_top[1], g_ds_lis_top[2],
                                      g_ds_lis_rolloff, true);
        }
        stdcall_ret(c, (m >= 0 && m < 18) ? argc_3dl[m] : 1, 0); return;
    }

    stdcall_ret(c, 1, 0);
}

/* ============================================================================
 * Virtual Hitman2.ini & POSIX Path Normalization
 * ============================================================================ */
static uint8_t *build_virtual_hitman2_ini(const Hm2Config *cfg, const char *scene_override, size_t *out_len) {
    char buf[2048];
    int n = snprintf(buf, sizeof(buf),
        "DefaultScene=%s\r\n"
        "SoundDll SoundEngine.dll\r\n"
        "ScriptDll SDL_Engine.dll\r\n"
        "ScriptIfDll ScriptInterfaces.dll\r\n"
        "DrawDll RenderOpenGL.dll\r\n"
        "LocaleFile=Locale\\English.xml\r\n"
        "AutoDumpName ScreenDump0000.jpg\r\n"
        "ColorDepth 32\r\n"
        "ErrorLog error.log\r\n"
        "EnableConsole\r\n"
        "Antialias 0\r\n"
        "ShadowDetail 2\r\n"
        "TextureResolution 0\r\n"
        "UseDirectInputMouse\r\n"
        "UseDirectInputKeyboard\r\n"
        "HeroControlMode 1\r\n"
        "MouseSpeed 0.850000\r\n"
        "SpeechVolume 100\r\n"
        "MusicVolume 100\r\n"
        "SoundEffectsVolume 100\r\n"
        "ConfigFile=Keyboard.cfg\r\n"
        "DisablePolyLimit\r\n"
        "UseEAX 0\r\n"
        "Resolution %dx%d\r\n"
        "DisableHWTnL 0\r\n"
        "Window 1\r\n"
        "EnableP5 0\r\n"
        "NumSoundBuffers 16\r\n"
        "DrawDistance 1.200000\r\n"
        "LevelOfDetail 2\r\n"
        "Subtitles 1\r\n"
        "WeatherEffects 1\r\n"
        "GammaValue 1.000000\r\n"
        "SoundRender DirectSound\r\n"
        "Anisotropy 1\r\n",
        (scene_override && scene_override[0]) ? scene_override : "AllLevels/Logos.gms",
        cfg->width, cfg->height);
    uint8_t *out = (uint8_t *)malloc((size_t)n + 1);
    memcpy(out, buf, (size_t)n + 1);
    *out_len = (size_t)n;
    return out;
}

static void normalize_rel_path(const Hm2CpuState *c, const char *in_path, char out_rel[HM2_MAX_PATH]) {
    if (!in_path) { out_rel[0] = '\0'; return; }
    while (*in_path == ' ') in_path++;
    /* Strip synthetic Windows drive prefix e.g. C:\hm2\game_files\ */
    if (isalpha((unsigned char)in_path[0]) && in_path[1] == ':') in_path += 2;
    while (*in_path == '\\' || *in_path == '/') in_path++;
    while (in_path[0] == '.' && (in_path[1] == '\\' || in_path[1] == '/')) in_path += 2;
    while (*in_path == '\\' || *in_path == '/') in_path++;

    if (hm2_strnicmp(in_path, "hm2\\game_files\\", 15) == 0 || hm2_strnicmp(in_path, "hm2/game_files/", 15) == 0) {
        in_path += 15;
    } else if (hm2_strnicmp(in_path, "hm2\\user_data\\", 14) == 0 || hm2_strnicmp(in_path, "hm2/user_data/", 14) == 0) {
        in_path += 14;
    }
    size_t g_len = strlen(c->cfg->game_dir);
    if (g_len > 0 && hm2_strnicmp(in_path, c->cfg->game_dir, g_len) == 0 && (in_path[g_len] == '\\' || in_path[g_len] == '/')) {
        in_path += g_len + 1;
    }
    size_t u_len = strlen(c->cfg->userdata_dir);
    if (u_len > 0 && hm2_strnicmp(in_path, c->cfg->userdata_dir, u_len) == 0 && (in_path[u_len] == '\\' || in_path[u_len] == '/')) {
        in_path += u_len + 1;
    }
    while (*in_path == '\\' || *in_path == '/') in_path++;

    size_t oi = 0;
    for (size_t i = 0; in_path[i] && oi + 1 < HM2_MAX_PATH; ++i) {
        char ch = (in_path[i] == '\\') ? '/' : in_path[i];
        if (ch == '.' && in_path[i + 1] == '.' &&
            (i == 0 || in_path[i - 1] == '\\' || in_path[i - 1] == '/') &&
            (in_path[i + 2] == '\0' || in_path[i + 2] == '\\' || in_path[i + 2] == '/')) {
            i++;
            if (in_path[i + 1] == '\\' || in_path[i + 1] == '/') i++;
            continue;
        }
        out_rel[oi++] = ch;
    }
    out_rel[oi] = '\0';
}

static void make_userdata_path(const Hm2CpuState *c, const char *guest_path, char out_path[HM2_MAX_PATH]) {
    char rel[HM2_MAX_PATH];
    normalize_rel_path(c, guest_path, rel);
    snprintf(out_path, HM2_MAX_PATH, "%s/%s", c->cfg->userdata_dir, rel);
    hm2_normalize_slashes(out_path);
}

static void ensure_parent_dirs_posix(const char *full_path) {
    char tmp[HM2_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s", full_path);
    char *slash = strrchr(tmp, '/');
    if (slash && slash > tmp) {
        *slash = '\0';
        hm2_mkdir_p(tmp);
    }
}

/* ============================================================================
 * Threading & Sync Primitives
 * ============================================================================ */
#define HM2_CS_CAP  4096
#define HM2_CS_MASK (HM2_CS_CAP - 1)
static volatile uint32_t g_cs_va[HM2_CS_CAP];
static Hm2Mutex          g_cs_host[HM2_CS_CAP];
static Hm2Mutex          g_cs_table_lock;

static inline Hm2Mutex *get_or_init_cs(uint32_t guest_va) {
    if (!guest_va) guest_va = 1u;
    uint32_t s = (guest_va * 2654435761u) >> 20;
    for (int p = 0; p < HM2_CS_CAP; ++p) {
        uint32_t idx = (s + (uint32_t)p) & HM2_CS_MASK;
        uint32_t v = g_cs_va[idx];
        if (v == guest_va) return &g_cs_host[idx];
        if (v == 0) break;
    }
    hm2_mutex_lock(&g_cs_table_lock);
    for (int p = 0; p < HM2_CS_CAP; ++p) {
        uint32_t idx = (s + (uint32_t)p) & HM2_CS_MASK;
        uint32_t v = g_cs_va[idx];
        if (v == guest_va) {
            hm2_mutex_unlock(&g_cs_table_lock);
            return &g_cs_host[idx];
        }
        if (v == 0) {
            hm2_mutex_init(&g_cs_host[idx]);
            hm2_memory_barrier();
            g_cs_va[idx] = guest_va;
            hm2_mutex_unlock(&g_cs_table_lock);
            return &g_cs_host[idx];
        }
    }
    hm2_mutex_unlock(&g_cs_table_lock);
    return &g_cs_host[0];
}

/* ============================================================================
 * Guest Worker Threads (Real OS/WebWorker pthreads when HM2_HAVE_PTHREADS=1)
 * ============================================================================ */
#define MAX_COOP_THREADS 8
#define MAX_TLS_SLOTS    64
typedef struct CoopThread {
    Hm2CpuState cpu;
    uint32_t    handle;
    bool        used;
    bool        active;
    bool        finished;
    bool        in_timed_wait;
    double      wait_until_ms;
#if HM2_HAVE_PTHREADS
    pthread_t   pt;
    bool        suspended;
    bool        terminated;
#endif
} CoopThread;

static CoopThread g_coop_threads[MAX_COOP_THREADS];
static uint32_t   g_coop_exit_va = 0;
static bool       g_in_coop_step = false;
static bool       g_tls_used[MAX_TLS_SLOTS];
static uint32_t   g_tls_values[MAX_COOP_THREADS + 1][MAX_TLS_SLOTS];

static inline CoopThread *find_coop_by_cpu(const Hm2CpuState *c) {
    for (int i = 0; i < MAX_COOP_THREADS; ++i) {
        if (&g_coop_threads[i].cpu == c) return &g_coop_threads[i];
    }
    return NULL;
}

static inline int get_tls_thread_idx(const Hm2CpuState *c) {
    for (int i = 0; i < MAX_COOP_THREADS; ++i) {
        if (&g_coop_threads[i].cpu == c) return i + 1;
    }
    return 0;
}

static double g_prof_audio_ms = 0.0;
static double g_prof_coop_ms  = 0.0;
static double g_prof_yield_ms = 0.0;

#if HM2_HAVE_PTHREADS
static void *worker_pthread_entry(void *arg) {
    CoopThread *t = (CoopThread *)arg;
    pthread_mutex_lock(&g_ev_mtx);
    while (t->suspended && !t->terminated && !g_bridge_shutting_down) {
        pthread_cond_wait(&g_ev_cv, &g_ev_mtx);
    }
    pthread_mutex_unlock(&g_ev_mtx);

    if (!t->terminated && !g_bridge_shutting_down) {
        t->cpu.halted      = false;
        t->cpu.step_budget = 0;
        hm2_x86_run_until_sentinel(&t->cpu, t->cpu.eip, g_coop_exit_va);
        if (t->cpu.eip != g_coop_exit_va) {
            fprintf(stderr, "[HM2 WORKER EXIT] tid=%d eip=0x%08X sym=%s thunk=%s\n",
                    t->cpu.thread_id, t->cpu.eip, t->cpu.last_symbol,
                    t->cpu.last_thunk_ptr ? t->cpu.last_thunk_ptr : "");
            fflush(stderr);
        }
    }

    pthread_mutex_lock(&g_ev_mtx);
    t->finished = true;
    t->active   = false;
    int hi = lookup_handle_idx(t->handle);
    if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) {
        g_hdl_event_sig[hi] = true;
        pthread_cond_broadcast(&g_ev_cv);
    }
    pthread_mutex_unlock(&g_ev_mtx);
    return NULL;
}

static void step_coop_threads(void) { /* No-op: worker threads run on real pthreads */ }
void hm2_step_coop_threads(void)    { /* No-op: worker threads run on real pthreads */ }
#else
static void step_coop_threads(void) {
    if (g_in_coop_step) return;
    g_in_coop_step = true;
    double now_ms = emscripten_get_now();
    for (int i = 0; i < MAX_COOP_THREADS; ++i) {
        CoopThread *t = &g_coop_threads[i];
        if (!t->used || !t->active || t->finished) continue;
        if (!t->in_timed_wait && t->wait_until_ms > 0.0) {
            if (now_ms < t->wait_until_ms) continue;
            t->wait_until_ms = 0.0;
        }
        t->cpu.halted      = false;
        t->cpu.step_budget = t->cpu.instructions_retired + 262144ULL;
        hm2_x86_run_until_sentinel(&t->cpu, t->cpu.eip, g_coop_exit_va);
        if (t->finished || t->cpu.eip == g_coop_exit_va) {
            t->finished      = true;
            t->active        = false;
            t->in_timed_wait = false;
            t->wait_until_ms = 0.0;
            int hi = lookup_handle_idx(t->handle);
            if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) g_hdl_event_sig[hi] = true;
        }
    }
    g_prof_coop_ms += (emscripten_get_now() - now_ms);
    g_in_coop_step = false;
}

void hm2_step_coop_threads(void) {
    if (g_audio_notify_fired) {
        g_audio_notify_fired = false;
        step_coop_threads();
    } else {
        step_coop_threads();
    }
}
#endif

void hm2_pump_audio_and_threads(void) {
    double t0 = emscripten_get_now();
    hm2_webaudio_pump();
    g_prof_audio_ms += (emscripten_get_now() - t0);
#if !HM2_HAVE_PTHREADS
    if (g_audio_notify_fired) {
        g_audio_notify_fired = false;
        step_coop_threads();
    }
#endif
}

/* ============================================================================
 * WebAssembly Mod Plugin SDK v2.0 (100% ABI-Compatible with Windows & Linux!)
 * ============================================================================ */
typedef struct WasmLoadedModPlugin {
    void           *dl_handle;
    Hm2ModCallbacks cb;
} WasmLoadedModPlugin;

static WasmLoadedModPlugin g_mod_plugins[HM2_MAX_MODS];
static int                 g_mod_plugin_count   = 0;
static uint32_t            g_mod_tp_scratch_va  = 0u;
static uint32_t            g_mod_last_player_va = 0u;
static float               g_mod_frame_dt       = 0.0166f;
static char                g_active_scene[64]   = "MainMenu";
static bool                g_save_blocked       = false;

static bool wmod_register_fn_hook(uint32_t fn_va, Hm2ModHookFn hook, void *ud) {
    return hm2_mod_register_fn_hook(fn_va, hook, ud);
}
static bool wmod_unregister_fn_hook(uint32_t fn_va) {
    return hm2_mod_unregister_fn_hook(fn_va);
}
static void wmod_call_original_fn(void *cpu, uint32_t fn_va) {
    hm2_mod_call_original_fn((Hm2CpuState *)cpu, fn_va);
}
static bool wmod_patch_memory(uint32_t va, const void *bytes, uint32_t len) {
    return hm2_mod_patch_memory(g_main_cpu, va, bytes, len);
}
static void wmod_revert_memory_patches(void) {
    if (g_main_cpu) hm2_mod_revert_all_patches(g_main_cpu->mem_base);
}
static uint32_t wmod_arena_alloc(void *cpu, uint32_t sz) {
    return hm2_rt_arena_alloc((Hm2CpuState *)cpu, sz);
}
static uint32_t wmod_invoke_thiscall(void *cpu, uint32_t fn_va, uint32_t this_va, int argc, const uint32_t *args) {
    return hm2_rt_invoke_thiscall((Hm2CpuState *)cpu, fn_va, this_va, argc, args);
}
static uint32_t wmod_invoke_stdcall(void *cpu, uint32_t fn_va, int argc, const uint32_t *args) {
    return hm2_rt_invoke_thiscall((Hm2CpuState *)cpu, fn_va, 0u, argc, args);
}
static HWND wmod_get_hwnd(void) { return NULL; }
static void wmod_set_title(const char *t) { (void)t; }
static void wmod_get_fb_size(int *ow, int *oh) { if (ow) *ow = g_fb_w; if (oh) *oh = g_fb_h; }

static uint32_t wmod_geom_get_matpos(const uint8_t *mem, uint32_t zgeom_va) {
    if (!mem || zgeom_va < 0x10000u) return 0u;
    uint32_t base = *(const uint32_t *)(mem + zgeom_va + 0x08u);
    return (base >= 0x10000u) ? base : 0u;
}
static void wmod_geom_world_pos(const uint8_t *mem, uint32_t matpos_va, float out[3]) {
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    uint32_t node = matpos_va;
    for (int g = 0; node >= 0x10000u && g < 32; ++g) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0] + m[9];
        float ny = vx * m[7] + vy * m[4] + vz * m[1] + m[10];
        float nz = vx * m[8] + vy * m[5] + vz * m[2] + m[11];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    out[0] = vx; out[1] = vy; out[2] = vz;
}
static void wmod_geom_world_dir(const uint8_t *mem, uint32_t matpos_va, float ix, float iy, float iz, float out[3]) {
    float vx = ix, vy = iy, vz = iz;
    uint32_t node = matpos_va;
    for (int g = 0; node >= 0x10000u && g < 32; ++g) {
        const float *m = (const float *)(mem + node);
        float nx = vx * m[6] + vy * m[3] + vz * m[0];
        float ny = vx * m[7] + vy * m[4] + vz * m[1];
        float nz = vx * m[8] + vy * m[5] + vz * m[2];
        vx = nx; vy = ny; vz = nz;
        node = *(const uint32_t *)(mem + node + 0x50u);
    }
    float len = sqrtf(vx * vx + vy * vy + vz * vz);
    if (len > 1e-5f) { vx /= len; vy /= len; vz /= len; }
    out[0] = vx; out[1] = vy; out[2] = vz;
}
static bool wmod_get_camera_pose(void *cpu_ptr, float out_pos[3], float out_fwd[3], float out_right[3]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base) return false;
    const uint8_t *mem = cpu->mem_base;
    uint32_t sys_ptr_va = hm2_rt_get_sys_interface_ptr_va();
    uint32_t fn_get_geom_ref = hm2_rt_get_geom_by_ref_fn_va();
    if (sys_ptr_va < 0x10000u || fn_get_geom_ref < 0x00400000u) return false;
    uint32_t sys_if = *(const uint32_t *)(mem + sys_ptr_va);
    if (sys_if < 0x10000u) return false;
    uint32_t cam_mgr = *(const uint32_t *)(mem + sys_if + 0x170Cu);
    uint32_t eng_db  = *(const uint32_t *)(mem + sys_if + 0x98u);
    if (cam_mgr < 0x10000u || eng_db < 0x10000u) return false;
    uint32_t eng_db_inner = *(const uint32_t *)(mem + eng_db + 4u);
    if (eng_db_inner < 0x10000u) return false;
    uint32_t cm_vtbl    = *(const uint32_t *)(mem + cam_mgr);
    uint32_t fn_get_cam = *(const uint32_t *)(mem + cm_vtbl + 0x84u);
    if (fn_get_cam < 0x00400000u) return false;
    uint32_t zarg = 0u;
    uint32_t cam_ref = hm2_rt_invoke_thiscall(cpu, fn_get_cam, cam_mgr, 1, &zarg);
    if (!cam_ref) return false;
    uint32_t cam_geom = hm2_rt_invoke_thiscall(cpu, fn_get_geom_ref, eng_db_inner, 1, &cam_ref);
    uint32_t cbase = wmod_geom_get_matpos(mem, cam_geom);
    if (!cbase) return false;
    if (out_pos)   wmod_geom_world_pos(mem, cbase, out_pos);
    if (out_fwd)   wmod_geom_world_dir(mem, cbase, 0.0f, 0.0f, 1.0f, out_fwd);
    if (out_right) wmod_geom_world_dir(mem, cbase, 1.0f, 0.0f, 0.0f, out_right);
    return true;
}
static bool wmod_get_player_pos(void *cpu_ptr, uint32_t zplayer_va, float out_pos[3]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base || zplayer_va < 0x10000u || !out_pos) return false;
    const uint8_t *mem = cpu->mem_base;
    uint32_t vtbl = *(const uint32_t *)(mem + zplayer_va);
    if (vtbl < 0x00400000u || vtbl >= 0x00700000u) return false;
    uint32_t fn_get_geom = *(const uint32_t *)(mem + vtbl + 0x24u);
    if (fn_get_geom < 0x00400000u) return false;
    uint32_t pgeom = hm2_rt_invoke_thiscall(cpu, fn_get_geom, zplayer_va, 0, NULL);
    uint32_t pbase = wmod_geom_get_matpos(mem, pgeom);
    if (!pbase) return false;
    wmod_geom_world_pos(mem, pbase, out_pos);
    return true;
}
static bool wmod_teleport_player(void *cpu_ptr, uint32_t zplayer_va, const float pos[3], const float mat3_opt[9]) {
    Hm2CpuState *cpu = (Hm2CpuState *)cpu_ptr;
    if (!cpu || !cpu->mem_base || zplayer_va < 0x10000u || !pos) return false;
    uint8_t *mem = cpu->mem_base;
    uint32_t vtbl = *(const uint32_t *)(mem + zplayer_va);
    if (vtbl < 0x00400000u || vtbl >= 0x00700000u) return false;
    uint32_t fn_get_geom = *(const uint32_t *)(mem + vtbl + 0x24u);
    uint32_t fn_teleport = *(const uint32_t *)(mem + vtbl + 0x34Cu);
    if (fn_get_geom < 0x00400000u || fn_teleport < 0x00400000u) return false;
    if (!g_mod_tp_scratch_va) g_mod_tp_scratch_va = hm2_rt_arena_alloc(cpu, 64);
    if (!g_mod_tp_scratch_va) return false;
    float pmat[9] = { 0,0,1, 0,1,0, 1,0,0 };
    if (mat3_opt) memcpy(pmat, mat3_opt, 36);
    memcpy(mem + g_mod_tp_scratch_va, pmat, 36);
    memcpy(mem + g_mod_tp_scratch_va + 36u, pos, 12);
    uint32_t targs[2] = { g_mod_tp_scratch_va, g_mod_tp_scratch_va + 36u };
    hm2_rt_invoke_thiscall(cpu, fn_teleport, zplayer_va, 2, targs);
    return true;
}
static void wmod_get_mouse_delta(int32_t *dx, int32_t *dy, int32_t *dz) {
    if (dx) *dx = g_mouse_dx;
    if (dy) *dy = g_mouse_dy;
    if (dz) *dz = g_mouse_dz;
}
static uint32_t wmod_get_sys_if(void) {
    if (!g_main_cpu || !g_main_cpu->mem_base) return 0u;
    uint32_t sp = hm2_rt_get_sys_interface_ptr_va();
    return (sp >= 0x10000u) ? *(const uint32_t *)(g_main_cpu->mem_base + sp) : 0u;
}
static uint32_t wmod_get_last_player(void) { return g_mod_last_player_va; }
static float    wmod_get_frame_dt(void)    { return g_mod_frame_dt; }
static int      wmod_get_language(void)    { return (g_main_cpu && g_main_cpu->cfg) ? (int)g_main_cpu->cfg->language : 0; }
static void     wmod_get_mouse_pos(int *ox, int *oy, uint8_t *obtns) {
    if (ox) *ox = g_mouse_x;
    if (oy) *oy = g_mouse_y;
    if (obtns) {
        uint8_t mask = 0;
        if (g_mouse_btns[0] & 0x80u) mask |= 1u;
        if (g_mouse_btns[1] & 0x80u) mask |= 2u;
        if (g_mouse_btns[2] & 0x80u) mask |= 4u;
        *obtns = mask;
    }
}
static bool        wmod_is_key_down(uint8_t dik) { return (g_dik_state[dik] & 0x80u) != 0; }
static void        wmod_inject_key(uint8_t dik, bool down) { if (dik) push_dik_event(dik, down); }
static const char *wmod_get_active_scene(void) { return g_active_scene; }
static void        wmod_set_save_blocked(bool b) { g_save_blocked = b; }
static void        wmod_draw_3d_avatar(const float pos[3], float yaw_rad, uint32_t flags, const char *lbl, float hp) {
    (void)hp;
    hm2_gl1_mod_queue_avatar_3d(pos, yaw_rad, flags, lbl);
}
static void        wmod_draw_3d_item(const float pos[3], uint32_t item_type, const char *lbl) {
    hm2_gl1_mod_queue_item_3d(pos, item_type, lbl);
}

static bool wasm_mods_on_key_event(uint8_t dik, bool down, uint32_t ascii) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_key_event && g_mod_plugins[i].cb.on_key_event(dik, down, ascii)) {
            return true;
        }
    }
    return false;
}
static bool wasm_mods_on_mouse_event(int x, int y, int button, bool down) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_mouse_event && g_mod_plugins[i].cb.on_mouse_event(x, y, button, down)) {
            return true;
        }
    }
    return false;
}
static bool wasm_mods_should_suppress_dik(uint8_t dik) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.should_suppress_dik && g_mod_plugins[i].cb.should_suppress_dik(dik)) {
            return true;
        }
    }
    return false;
}

static void load_enabled_wasm_mod_plugins(Hm2CpuState *cpu) {
    g_mod_plugin_count = 0;
    if (!cpu || !cpu->cfg) return;

    Hm2ModHostApi api;
    memset(&api, 0, sizeof(api));
    api.api_version           = HM2_MOD_API_VERSION;
    api.mem_base              = cpu->mem_base;
    api.arena_alloc           = wmod_arena_alloc;
    api.invoke_thiscall       = wmod_invoke_thiscall;
    api.invoke_stdcall        = wmod_invoke_stdcall;
    api.get_hwnd              = wmod_get_hwnd;
    api.set_window_title      = wmod_set_title;
    api.host_struct_size      = (uint32_t)sizeof(Hm2ModHostApi);
    api.hud_draw_rect         = hm2_gl1_mod_queue_rect;
    api.hud_draw_text         = hm2_gl1_mod_queue_text;
    api.get_framebuffer_size  = wmod_get_fb_size;
    api.get_camera_pose       = wmod_get_camera_pose;
    api.get_player_pos        = wmod_get_player_pos;
    api.teleport_player       = wmod_teleport_player;
    api.get_mouse_delta       = wmod_get_mouse_delta;
    api.get_sys_interface_va  = wmod_get_sys_if;
    api.get_last_player_va    = wmod_get_last_player;
    api.get_frame_dt          = wmod_get_frame_dt;
    api.get_language          = wmod_get_language;
    api.get_mouse_pos         = wmod_get_mouse_pos;
    api.is_key_down           = wmod_is_key_down;
    api.inject_key            = wmod_inject_key;
    api.get_active_scene      = wmod_get_active_scene;
    api.set_save_blocked      = wmod_set_save_blocked;
    api.hud_draw_3d_avatar    = wmod_draw_3d_avatar;
    api.hud_draw_3d_item      = wmod_draw_3d_item;
    api.register_fn_hook      = wmod_register_fn_hook;
    api.unregister_fn_hook    = wmod_unregister_fn_hook;
    api.call_original_fn      = wmod_call_original_fn;
    api.patch_memory          = wmod_patch_memory;
    api.revert_memory_patches = wmod_revert_memory_patches;
    api.hud_draw_text_styled  = hm2_gl1_mod_queue_text_styled;

    hm2_mod_hooks_reset();

    for (int i = 0; i < cpu->cfg->mod_count && g_mod_plugin_count < HM2_MAX_MODS; ++i) {
        const Hm2ModEntry *m = &cpu->cfg->mods[i];
        if (!m->enabled) continue;

        char wasm_name[128];
        if (m->plugin[0]) {
            snprintf(wasm_name, sizeof(wasm_name), "%s", m->plugin);
            size_t len = strlen(wasm_name);
            if (len > 4 && (hm2_stricmp(wasm_name + len - 4, ".dll") == 0)) {
                snprintf(wasm_name + len - 4, sizeof(wasm_name) - (len - 4), ".wasm");
            } else if (len > 3 && (hm2_stricmp(wasm_name + len - 3, ".so") == 0)) {
                snprintf(wasm_name + len - 3, sizeof(wasm_name) - (len - 3), ".wasm");
            }
        } else {
            snprintf(wasm_name, sizeof(wasm_name), "%s.wasm", m->id);
        }

        char wasm_path[HM2_MAX_PATH];
        snprintf(wasm_path, sizeof(wasm_path), "%s/%s/%s", cpu->cfg->mods_dir, m->id, wasm_name);
        if (!hm2_path_exists(wasm_path)) continue;

#ifdef HM2_WASM_MODS_DLOPEN
        void *h = dlopen(wasm_path, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "[HM2 MODS] Failed to load WASM plugin %s: %s\n", wasm_path, dlerror());
            continue;
        }
        PFN_hm2_mod_init init_fn = (PFN_hm2_mod_init)dlsym(h, "hm2_mod_init");
        if (!init_fn) {
            fprintf(stderr, "[HM2 MODS] Missing hm2_mod_init export in %s\n", wasm_path);
            dlclose(h);
            continue;
        }
        Hm2ModCallbacks cb;
        memset(&cb, 0, sizeof(cb));
        if (init_fn(&api, &cb)) {
            g_mod_plugins[g_mod_plugin_count].dl_handle = h;
            g_mod_plugins[g_mod_plugin_count].cb        = cb;
            g_mod_plugin_count++;
            printf("[HM2 MODS] Loaded WebAssembly plugin: %s\n", wasm_path);
        } else {
            dlclose(h);
        }
#else
        (void)api;
        printf("[HM2 MODS] Found %s (rebuild with MAIN_MODULE=2 / build_wasm.sh to enable native .wasm plugins; VFS/locale overrides remain active)\n", wasm_path);
#endif
    }
}

static void unload_wasm_mod_plugins(void) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_shutdown) g_mod_plugins[i].cb.on_shutdown();
#ifdef HM2_WASM_MODS_DLOPEN
        if (g_mod_plugins[i].dl_handle) dlclose(g_mod_plugins[i].dl_handle);
#endif
    }
    if (g_main_cpu) hm2_mod_revert_all_patches(g_main_cpu->mem_base);
    hm2_mod_hooks_reset();
    g_mod_plugin_count = 0;
}

static void wasm_mods_collect_frame_overlays(Hm2CpuState *cpu) {
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_frame_present) {
            g_mod_plugins[i].cb.on_frame_present(cpu, g_fb_w, g_fb_h);
        }
    }
}

/* ============================================================================
 * Bridge Lifecycle & SwapBuffers
 * ============================================================================ */
void hm2_mods_on_player_update(Hm2CpuState *cpu) {
    static bool s_in_hook = false;
    if (s_in_hook || g_mod_plugin_count <= 0 || !cpu) return;
    uint32_t zplayer = cpu->ecx;
    if (zplayer < 0x10000u) return;
    g_mod_last_player_va = zplayer;
    s_in_hook = true;
    for (int i = 0; i < g_mod_plugin_count; ++i) {
        if (g_mod_plugins[i].cb.on_player_update)    g_mod_plugins[i].cb.on_player_update(cpu, zplayer);
        if (g_mod_plugins[i].cb.on_camera_update)    g_mod_plugins[i].cb.on_camera_update(cpu, zplayer, g_mod_frame_dt);
        if (g_mod_plugins[i].cb.on_inventory_update) g_mod_plugins[i].cb.on_inventory_update(cpu, zplayer);
        if (g_mod_plugins[i].cb.on_physics_update)   g_mod_plugins[i].cb.on_physics_update(cpu, zplayer, g_mod_frame_dt);
    }
    s_in_hook = false;
}

void hm2_win32_bridge_init(Hm2CpuState *cpu) {
    g_main_cpu = cpu;
    cpu->thread_id = 1;
    hm2_mutex_init(&g_handle_cs);
    hm2_mutex_init(&g_cs_table_lock);
    hm2_mutex_init(&g_ds_cs);
    memset((void *)g_cs_va, 0, sizeof(g_cs_va));
    memset(g_coop_threads, 0, sizeof(g_coop_threads));
    memset(g_tls_used, 0, sizeof(g_tls_used));
    memset(g_tls_values, 0, sizeof(g_tls_values));
    g_coop_exit_va = hm2_rt_register_thunk("KERNEL32.dll!_CoopThreadExit");
    init_handle_pool();
    init_ds_pool();
    memset(g_dik_state, 0, sizeof(g_dik_state));
    memset(g_mouse_btns, 0, sizeof(g_mouse_btns));
    g_com_obj_bump = HM2_COM_VTABLE_BASE + 0x10000u;

    g_fb_w = cpu->cfg->width;
    g_fb_h = cpu->cfg->height;
    if (!hm2_gl1_init(g_fb_w, g_fb_h)) {
        fprintf(stderr, "[HM2] WebGL 2.0 initialization failed!\n");
    }
    hm2_gl1_set_arena_bounds(cpu->mem_base, (size_t)HM2_ARENA_SIZE);
    hm2_gl1_set_aspect(cpu->cfg->aspect_mode, g_fb_w, g_fb_h);
    hm2_webaudio_init(cpu->mem_base, cpu->cfg->master_volume, on_webaudio_notify);

    g_vt_dinput8   = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0000u, "DI8",      12);
    g_vt_didevice8 = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0100u, "DIDev",    32);
    g_vt_dsound8   = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0200u, "DS8",      12);
    g_vt_dsbuf     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0300u, "DSB",      24);
    g_vt_ds3db     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0400u, "DS3DB",    21);
    g_vt_ds3dl     = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0500u, "DS3DL",    18);
    g_vt_dsnotify  = build_com_vtable(cpu, HM2_COM_VTABLE_BASE + 0x0600u, "DSNotify",  4);

    memset(&g_shared_inp, 0, sizeof(g_shared_inp));
    hm2_js_init_input_shared(g_shared_inp.i32, g_shared_inp.btns, &g_shared_inp.vsync_seq,
                             g_shared_inp.key_rw, g_shared_inp.key_down, &g_shared_inp.key_code[0][0],
                             g_shared_inp.dim_rw, g_shared_inp.dim_ofs, g_shared_inp.dim_data);
    load_enabled_wasm_mod_plugins(cpu);
}

void hm2_win32_bridge_shutdown(void) {
    unload_wasm_mod_plugins();
#if HM2_HAVE_PTHREADS
    pthread_mutex_lock(&g_ev_mtx);
    g_bridge_shutting_down = true;
    pthread_cond_broadcast(&g_ev_cv);
    pthread_mutex_unlock(&g_ev_mtx);
#endif
    hm2_webaudio_shutdown();
    hm2_gl1_shutdown();
    flush_zip_cache();
    hm2_mutex_destroy(&g_ds_cs);
    hm2_mutex_destroy(&g_cs_table_lock);
    hm2_mutex_destroy(&g_handle_cs);
}

EM_JS(void, hm2_js_update_hud_perf_impl, (int fps, int live_mb, int tex_cnt), {
    var el = document.getElementById('stage-title');
    if (el) el.textContent = 'Hitman 2: Silent Assassin (WebGL2) — ' + fps + ' FPS | ' + live_mb + ' MB | ' + tex_cnt + ' tex';
});

static void hm2_js_update_hud_perf(int fps, int live_mb, int tex_cnt) {
#ifdef __EMSCRIPTEN_PTHREADS__
    emscripten_async_run_in_main_runtime_thread(EM_FUNC_SIG_VIII, hm2_js_update_hud_perf_impl, fps, live_mb, tex_cnt);
#else
    hm2_js_update_hud_perf_impl(fps, live_mb, tex_cnt);
#endif
}

EM_JS(void, hm2_js_mark_fs_dirty_impl, (void), {
    window._hm2FsDirty = true;
});

static void hm2_js_mark_fs_dirty(void) {
#ifdef __EMSCRIPTEN_PTHREADS__
    emscripten_async_run_in_main_runtime_thread(EM_FUNC_SIG_V, hm2_js_mark_fs_dirty_impl);
#else
    hm2_js_mark_fs_dirty_impl();
#endif
}

/* Early Memory Leak Detector, Subsystem Micro-Profiler (Phase O1) & Anti-Swapping Watchdog */
static void hm2_perf_and_leak_watchdog(double now_ms) {
    static double   s_last_hud_ms  = 0.0;
    static double   s_last_chk_ms  = 0.0;
    static uint64_t s_last_frames  = 0;
    static uint64_t s_chk_frames   = 0;
    static double   s_prev_frame_ms = 0.0;
    static uint32_t s_stutter_cnt  = 0;

    if (s_prev_frame_ms > 0.0 && (now_ms - s_prev_frame_ms) > 50.0) {
        s_stutter_cnt++;
    }
    s_prev_frame_ms = now_ms;

    /* Sample GL draw timing on 1 out of every 8 frames (virtually zero overhead) */
    hm2_gl1_set_prof_timing((g_frames_swapped & 7ULL) == 0ULL);

    if (s_last_hud_ms == 0.0) {
        s_last_hud_ms = now_ms;
        s_last_chk_ms = now_ms;
        s_last_frames = g_frames_swapped;
        s_chk_frames  = g_frames_swapped;
        return;
    }

    double dt_hud = now_ms - s_last_hud_ms;
    if (dt_hud >= 1000.0) {
        uint64_t df = g_frames_swapped - s_last_frames;
        int fps = (int)((double)df * 1000.0 / dt_hud + 0.5);
        uint32_t bump_b = 0, live_b = 0;
        hm2_rt_arena_get_stats(&bump_b, &live_b);
        int live_mb = (int)(live_b / (1024u * 1024u));
        uint32_t tex_cnt = hm2_gl1_get_live_texture_count();
        hm2_js_update_hud_perf(fps, live_mb, (int)tex_cnt);
        s_last_hud_ms = now_ms;
        s_last_frames = g_frames_swapped;

        double dt_chk = now_ms - s_last_chk_ms;
        if (dt_chk >= 5000.0) {
            uint64_t f5 = g_frames_swapped - s_chk_frames;
            if (f5 == 0) f5 = 1;
            uint64_t tot_draws = 0, tot_verts = 0;
            double sampled_gl_ms = 0.0;
            hm2_gl1_consume_prof_stats(&tot_draws, &tot_verts, &sampled_gl_ms);

            double avg_frame_ms = dt_chk / (double)f5;
            double avg_gl_ms    = (sampled_gl_ms * 8.0) / (double)f5;
            double avg_aud_ms   = g_prof_audio_ms / (double)f5;
            double avg_coop_ms  = g_prof_coop_ms  / (double)f5;
            double avg_yld_ms   = g_prof_yield_ms / (double)f5;
            double avg_x86_ms   = avg_frame_ms - avg_gl_ms - avg_aud_ms - avg_coop_ms - avg_yld_ms;
            if (avg_x86_ms < 0.0) avg_x86_ms = 0.0;
            int active_hdls = (MAX_HANDLES - 4) - g_hdl_free_top;
            int active_ds   = (MAX_DS_BUFS - 1) - g_ds_free_top;
            int avg_fps     = (int)((double)f5 * 1000.0 / dt_chk + 0.5);

            int bump_mb = (int)(bump_b / (1024u * 1024u));
            printf("[HM2 PROF] %d FPS (%.1fms/f) | x86=%.1fms gl=%.1fms audio=%.1fms coop=%.1fms yield=%.1fms | draws=%u verts=%u | heap=%d/%dMB tex=%u ds=%d hdls=%d stut=%u\n",
                   avg_fps, avg_frame_ms, avg_x86_ms, avg_gl_ms, avg_aud_ms, avg_coop_ms, avg_yld_ms,
                   (unsigned)(tot_draws / f5), (unsigned)(tot_verts / f5),
                   live_mb, bump_mb, tex_cnt, active_ds, active_hdls, s_stutter_cnt);
            fflush(stdout);

            /* Anti-swapping & early leak pressure relief: flush idle patched ZIP cache if live heap > 256 MB */
            if (live_mb > 256) {
                flush_zip_cache();
            }
            if (live_mb > 384 || active_hdls > 1024 || active_ds > 512) {
                printf("[HM2 MEM WATCH] Early pressure alert: heap=%d/%dMB (limit=%uMB) handles=%d ds_slots=%d gl_tex=%u\n",
                       live_mb, bump_mb, (unsigned)((HM2_HEAP32_LIMIT - HM2_HEAP32_BASE) / (1024u * 1024u)),
                       active_hdls, active_ds, tex_cnt);
                fflush(stdout);
            }
            g_prof_audio_ms = 0.0;
            g_prof_coop_ms  = 0.0;
            g_prof_yield_ms = 0.0;
            s_stutter_cnt   = 0;
            s_last_chk_ms   = now_ms;
            s_chk_frames    = g_frames_swapped;
        }
    }
}

#if !HM2_HAVE_PTHREADS && defined(HM2_USE_ASYNCIFY)
EM_ASYNC_JS(void, hm2_js_yield_raf, (void), {
    await new Promise(function(resolve) {
        if (typeof requestAnimationFrame === 'function') {
            requestAnimationFrame(function() { resolve(); });
        } else {
            setTimeout(resolve, 0);
        }
    });
});
#endif

static __attribute__((noinline)) void handle_swap_buffers(Hm2CpuState *c) {
    static double s_prev_mod_ms = 0.0;
    double cur_mod_ms = emscripten_get_now();
    if (s_prev_mod_ms > 0.0) {
        double dt_s = (cur_mod_ms - s_prev_mod_ms) * 0.001;
        if (dt_s > 0.0005 && dt_s < 0.25) g_mod_frame_dt = (float)dt_s;
    }
    s_prev_mod_ms = cur_mod_ms;
    wasm_mods_collect_frame_overlays(c);
    hm2_gl1_commit_frame();
    g_frames_swapped++;
    hm2_gl1_clear_front_dirty();
    if (c->step_budget > 0 && (g_frames_swapped == 15 || g_frames_swapped == 45 || g_frames_swapped == 85 || g_frames_swapped == 205)) {
        push_dik_event(0x01, true);
        push_dik_event(0x39, true);
    } else if (c->step_budget > 0 && (g_frames_swapped == 18 || g_frames_swapped == 48 || g_frames_swapped == 88 || g_frames_swapped == 208)) {
        push_dik_event(0x01, false);
        push_dik_event(0x39, false);
    }
    double ta0 = emscripten_get_now();
    hm2_webaudio_pump();
    g_prof_audio_ms += (emscripten_get_now() - ta0);
    step_coop_threads();

    if (g_postload_warmup < 5) {
        g_postload_warmup++;
    } else if (g_postload_t0_ns == 0) {
        g_postload_t0_ns = hm2_qpc_now();
        g_postload_t1_ns = g_postload_t0_ns;
    } else {
        g_postload_t1_ns = hm2_qpc_now();
        g_postload_frames++;
    }

    double now_ms = emscripten_get_now();
    g_last_swap_ms = now_ms;
    hm2_perf_and_leak_watchdog(now_ms);

#if HM2_HAVE_PTHREADS
    if (c == g_main_cpu && c->step_budget == 0 && c->cfg && c->cfg->vsync) {
        static int32_t s_last_vsync = 0;
        int32_t cur_vsync = __atomic_load_n(&g_shared_inp.vsync_seq, __ATOMIC_ACQUIRE);
        if (cur_vsync == s_last_vsync) {
            double ty0 = emscripten_get_now();
            emscripten_futex_wait(&g_shared_inp.vsync_seq, cur_vsync, 17.0);
            g_prof_yield_ms += (emscripten_get_now() - ty0);
            cur_vsync = __atomic_load_n(&g_shared_inp.vsync_seq, __ATOMIC_ACQUIRE);
        }
        s_last_vsync = cur_vsync;
    }
#elif defined(HM2_USE_ASYNCIFY)
    if (c == g_main_cpu && c->step_budget == 0) {
        double ty0 = emscripten_get_now();
        hm2_js_yield_raf();
        g_prof_yield_ms += (emscripten_get_now() - ty0);
    }
#endif
}

/* ============================================================================
 * O(1) Thunk Jump-Table Dispatch
 * ============================================================================ */
typedef enum Hm2ThunkOp {
    TK_FALLBACK = 0,
    TK_COM,
    TK_GL_BEGIN, TK_GL_END, TK_GL_VERTEX3F, TK_GL_VERTEX2F, TK_GL_VERTEX3FV,
    TK_GL_TEXCOORD2F, TK_GL_COLOR4F, TK_GL_COLOR4UB,
    TK_GL_BIND_TEXTURE, TK_GL_TEX_PARAM_I, TK_GL_TEX_ENV_I, TK_GL_TEX_ENV_F, TK_GL_TEX_GEN_F,
    TK_GL_ENABLE, TK_GL_DISABLE, TK_GL_BLEND_FUNC, TK_GL_ALPHA_FUNC,
    TK_GL_DEPTH_FUNC, TK_GL_DEPTH_MASK, TK_GL_CULL_FACE, TK_GL_SHADE_MODEL,
    TK_GL_POLYGON_MODE, TK_GL_COLOR_MATERIAL, TK_GL_CLEAR_COLOR, TK_GL_CLEAR,
    TK_GL_VIEWPORT, TK_GL_SCISSOR, TK_GL_MATRIX_MODE, TK_GL_LOAD_IDENTITY, TK_GL_LOAD_MATRIXF,
    TK_GL_ENABLE_CLIENT_STATE, TK_GL_DISABLE_CLIENT_STATE,
    TK_GL_VERTEX_POINTER, TK_GL_NORMAL_POINTER, TK_GL_COLOR_POINTER, TK_GL_TEXCOORD_POINTER,
    TK_GL_DRAW_ELEMENTS, TK_GL_FOGI, TK_GL_FOGF, TK_GL_FOGFV,
    TK_GL_LIGHTF, TK_GL_LIGHTFV, TK_GL_LIGHTMODELFV, TK_GL_MATERIALFV,
    TK_GL_DRAW_PIXELS, TK_GL_DRAW_BUFFER, TK_GL_READ_BUFFER, TK_GL_PIXEL_STORE_I,
    TK_GL_FLUSH, TK_GL_FINISH, TK_GL_BLEND_EQUATION, TK_GL_COMPRESSED_TEX2D,
    TK_SWAP_BUFFERS,
    TK_ENTER_CS, TK_LEAVE_CS,
    TK_GET_TICK_COUNT, TK_QPC, TK_SLEEP,
    TK_HEAP_ALLOC, TK_HEAP_FREE, TK_HEAP_REALLOC, TK_HEAP_SIZE,
    TK_READ_FILE, TK_SET_FILE_POINTER, TK_GET_LAST_ERROR,
    TK_PEEK_MESSAGE_A, TK_GET_CURSOR_POS, TK_GET_ASYNC_KEY_STATE, TK_WAIT_SINGLE_OBJ
} Hm2ThunkOp;

int hm2_win32_resolve_thunk_op(const char *thunk_name) {
    if (!thunk_name) return TK_FALLBACK;
    if (strncmp(thunk_name, "COM!", 4) == 0) return TK_COM;
    const char *bang = strchr(thunk_name, '!');
    const char *fn = bang ? (bang + 1) : thunk_name;

    if (hm2_strnicmp(thunk_name, "OPENGL32", 8) == 0) {
        if (strcmp(fn, "glBindTexture") == 0)        return TK_GL_BIND_TEXTURE;
        if (strcmp(fn, "glDrawElements") == 0)       return TK_GL_DRAW_ELEMENTS;
        if (strcmp(fn, "glVertexPointer") == 0)      return TK_GL_VERTEX_POINTER;
        if (strcmp(fn, "glTexCoordPointer") == 0)    return TK_GL_TEXCOORD_POINTER;
        if (strcmp(fn, "glNormalPointer") == 0)      return TK_GL_NORMAL_POINTER;
        if (strcmp(fn, "glColorPointer") == 0)       return TK_GL_COLOR_POINTER;
        if (strcmp(fn, "glEnable") == 0)             return TK_GL_ENABLE;
        if (strcmp(fn, "glDisable") == 0)            return TK_GL_DISABLE;
        if (strcmp(fn, "glEnableClientState") == 0)  return TK_GL_ENABLE_CLIENT_STATE;
        if (strcmp(fn, "glDisableClientState") == 0) return TK_GL_DISABLE_CLIENT_STATE;
        if (strcmp(fn, "glLoadMatrixf") == 0)        return TK_GL_LOAD_MATRIXF;
        if (strcmp(fn, "glMatrixMode") == 0)         return TK_GL_MATRIX_MODE;
        if (strcmp(fn, "glLoadIdentity") == 0)       return TK_GL_LOAD_IDENTITY;
        if (strcmp(fn, "glBegin") == 0)              return TK_GL_BEGIN;
        if (strcmp(fn, "glEnd") == 0)                return TK_GL_END;
        if (strcmp(fn, "glVertex3f") == 0)           return TK_GL_VERTEX3F;
        if (strcmp(fn, "glVertex2f") == 0)           return TK_GL_VERTEX2F;
        if (strcmp(fn, "glVertex3fv") == 0)          return TK_GL_VERTEX3FV;
        if (strcmp(fn, "glTexCoord2f") == 0)         return TK_GL_TEXCOORD2F;
        if (strcmp(fn, "glColor4f") == 0)            return TK_GL_COLOR4F;
        if (strcmp(fn, "glColor4ub") == 0)           return TK_GL_COLOR4UB;
        if (strcmp(fn, "glBlendFunc") == 0)          return TK_GL_BLEND_FUNC;
        if (strcmp(fn, "glAlphaFunc") == 0)          return TK_GL_ALPHA_FUNC;
        if (strcmp(fn, "glDepthFunc") == 0)          return TK_GL_DEPTH_FUNC;
        if (strcmp(fn, "glDepthMask") == 0)          return TK_GL_DEPTH_MASK;
        if (strcmp(fn, "glCullFace") == 0)           return TK_GL_CULL_FACE;
        if (strcmp(fn, "glShadeModel") == 0)         return TK_GL_SHADE_MODEL;
        if (strcmp(fn, "glPolygonMode") == 0)        return TK_GL_POLYGON_MODE;
        if (strcmp(fn, "glColorMaterial") == 0)      return TK_GL_COLOR_MATERIAL;
        if (strcmp(fn, "glTexParameteri") == 0)      return TK_GL_TEX_PARAM_I;
        if (strcmp(fn, "glTexEnvi") == 0)            return TK_GL_TEX_ENV_I;
        if (strcmp(fn, "glTexEnvf") == 0)            return TK_GL_TEX_ENV_F;
        if (strcmp(fn, "glTexGenf") == 0)            return TK_GL_TEX_GEN_F;
        if (strcmp(fn, "glClearColor") == 0)         return TK_GL_CLEAR_COLOR;
        if (strcmp(fn, "glClear") == 0)              return TK_GL_CLEAR;
        if (strcmp(fn, "glViewport") == 0)           return TK_GL_VIEWPORT;
        if (strcmp(fn, "glScissor") == 0)            return TK_GL_SCISSOR;
        if (strcmp(fn, "glFogi") == 0)               return TK_GL_FOGI;
        if (strcmp(fn, "glFogf") == 0)               return TK_GL_FOGF;
        if (strcmp(fn, "glFogfv") == 0)              return TK_GL_FOGFV;
        if (strcmp(fn, "glLightf") == 0)             return TK_GL_LIGHTF;
        if (strcmp(fn, "glLightfv") == 0)            return TK_GL_LIGHTFV;
        if (strcmp(fn, "glLightModelfv") == 0)       return TK_GL_LIGHTMODELFV;
        if (strcmp(fn, "glMaterialfv") == 0)         return TK_GL_MATERIALFV;
        if (strcmp(fn, "glDrawPixels") == 0)         return TK_GL_DRAW_PIXELS;
        if (strcmp(fn, "glDrawBuffer") == 0)         return TK_GL_DRAW_BUFFER;
        if (strcmp(fn, "glReadBuffer") == 0)         return TK_GL_READ_BUFFER;
        if (strcmp(fn, "glPixelStorei") == 0)        return TK_GL_PIXEL_STORE_I;
        if (strcmp(fn, "glFlush") == 0)              return TK_GL_FLUSH;
        if (strcmp(fn, "glFinish") == 0)             return TK_GL_FINISH;
        if (strcmp(fn, "glBlendEquationEXT") == 0)   return TK_GL_BLEND_EQUATION;
        if (strcmp(fn, "glCompressedTexImage2DARB") == 0) return TK_GL_COMPRESSED_TEX2D;
        return TK_FALLBACK;
    }
    if (hm2_strnicmp(thunk_name, "GDI32", 5) == 0 && strcmp(fn, "SwapBuffers") == 0) return TK_SWAP_BUFFERS;
    if (hm2_strnicmp(thunk_name, "USER32", 6) == 0) {
        if (strcmp(fn, "PeekMessageA") == 0)     return TK_PEEK_MESSAGE_A;
        if (strcmp(fn, "GetCursorPos") == 0)     return TK_GET_CURSOR_POS;
        if (strcmp(fn, "GetAsyncKeyState") == 0) return TK_GET_ASYNC_KEY_STATE;
        return TK_FALLBACK;
    }
    if (strcmp(fn, "EnterCriticalSection") == 0) return TK_ENTER_CS;
    if (strcmp(fn, "LeaveCriticalSection") == 0) return TK_LEAVE_CS;
    if (strcmp(fn, "GetTickCount") == 0 || strcmp(fn, "timeGetTime") == 0) return TK_GET_TICK_COUNT;
    if (strcmp(fn, "QueryPerformanceCounter") == 0) return TK_QPC;
    if (strcmp(fn, "HeapAlloc") == 0)            return TK_HEAP_ALLOC;
    if (strcmp(fn, "HeapFree") == 0)             return TK_HEAP_FREE;
    if (strcmp(fn, "HeapReAlloc") == 0)          return TK_HEAP_REALLOC;
    if (strcmp(fn, "HeapSize") == 0)             return TK_HEAP_SIZE;
    if (strcmp(fn, "ReadFile") == 0)             return TK_READ_FILE;
    if (strcmp(fn, "SetFilePointer") == 0)       return TK_SET_FILE_POINTER;
    if (strcmp(fn, "Sleep") == 0)                return TK_SLEEP;
    if (strcmp(fn, "GetLastError") == 0)         return TK_GET_LAST_ERROR;
    if (strcmp(fn, "WaitForSingleObject") == 0)  return TK_WAIT_SINGLE_OBJ;
    return TK_FALLBACK;
}

static void execute_thunk_cold(Hm2CpuState *c, const char *thunk_name);

void hm2_win32_execute_thunk_op(Hm2CpuState *c, int thunk_op, const char *thunk_name) {
    switch ((Hm2ThunkOp)thunk_op) {
        case TK_COM:                   handle_com_thunk(c, thunk_name + 4); return;
        case TK_GL_BIND_TEXTURE:       hm2_gl1_bind_texture(arg32(c,0), arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_DRAW_ELEMENTS: {
            static bool s_logged = false;
            if (!s_logged) { s_logged = true; printf("[HM2 GL] First glDrawElements (count=%d)!\n", (int)arg32(c,1)); fflush(stdout); }
            uint32_t idx_va = arg32(c, 3);
            if (idx_va != 0 && idx_va < HM2_ARENA_SIZE) {
                hm2_gl1_draw_elements(arg32(c,0), (int32_t)arg32(c,1), arg32(c,2), c->mem_base + idx_va);
            }
            stdcall_ret(c, 4, 0); return;
        }
        case TK_GL_VERTEX_POINTER:     { uint32_t va = arg32(c,3); hm2_gl1_vertex_pointer((int32_t)arg32(c,0), arg32(c,1), (int32_t)arg32(c,2), (va && va < HM2_ARENA_SIZE) ? (c->mem_base + va) : NULL); stdcall_ret(c, 4, 0); return; }
        case TK_GL_TEXCOORD_POINTER:   { uint32_t va = arg32(c,3); hm2_gl1_tex_coord_pointer((int32_t)arg32(c,0), arg32(c,1), (int32_t)arg32(c,2), (va && va < HM2_ARENA_SIZE) ? (c->mem_base + va) : NULL); stdcall_ret(c, 4, 0); return; }
        case TK_GL_NORMAL_POINTER:     { uint32_t va = arg32(c,2); hm2_gl1_normal_pointer(arg32(c,0), (int32_t)arg32(c,1), (va && va < HM2_ARENA_SIZE) ? (c->mem_base + va) : NULL); stdcall_ret(c, 3, 0); return; }
        case TK_GL_COLOR_POINTER:      { uint32_t va = arg32(c,3); hm2_gl1_color_pointer((int32_t)arg32(c,0), arg32(c,1), (int32_t)arg32(c,2), (va && va < HM2_ARENA_SIZE) ? (c->mem_base + va) : NULL); stdcall_ret(c, 4, 0); return; }
        case TK_GL_ENABLE:             hm2_gl1_enable(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_DISABLE:            hm2_gl1_disable(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_ENABLE_CLIENT_STATE:  hm2_gl1_enable_client_state(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_DISABLE_CLIENT_STATE: hm2_gl1_disable_client_state(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_BEGIN:              hm2_gl1_begin(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_END:                hm2_gl1_end(); stdcall_ret(c, 0, 0); return;
        case TK_GL_VERTEX3F:           hm2_gl1_vertex3f(argf32(c,0), argf32(c,1), argf32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_VERTEX2F:           hm2_gl1_vertex2f(argf32(c,0), argf32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_VERTEX3FV:          { uint32_t va = arg32(c,0); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 12u)) hm2_gl1_vertex3fv((const float *)(c->mem_base + va)); stdcall_ret(c, 1, 0); return; }
        case TK_GL_TEXCOORD2F:         hm2_gl1_tex_coord2f(argf32(c,0), argf32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_COLOR4F:            hm2_gl1_color4f(argf32(c,0), argf32(c,1), argf32(c,2), argf32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_COLOR4UB:           hm2_gl1_color4ub((uint8_t)arg32(c,0), (uint8_t)arg32(c,1), (uint8_t)arg32(c,2), (uint8_t)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_BLEND_FUNC:         hm2_gl1_blend_func(arg32(c,0), arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_ALPHA_FUNC:         hm2_gl1_alpha_func(arg32(c,0), argf32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_DEPTH_FUNC:         hm2_gl1_depth_func(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_DEPTH_MASK:         hm2_gl1_depth_mask((uint8_t)arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_CULL_FACE:          hm2_gl1_cull_face(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_SHADE_MODEL:        hm2_gl1_shade_model(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_BLEND_EQUATION:     hm2_gl1_blend_equation(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_COMPRESSED_TEX2D: {
            uint32_t pix = arg32(c, 7);
            hm2_gl1_compressed_tex_image_2d(arg32(c,0), (int32_t)arg32(c,1), arg32(c,2), (int32_t)arg32(c,3),
                                            (int32_t)arg32(c,4), (int32_t)arg32(c,5), (int32_t)arg32(c,6),
                                            pix ? (const void *)(c->mem_base + pix) : NULL);
            stdcall_ret(c, 8, 0); return;
        }
        case TK_GL_POLYGON_MODE:       hm2_gl1_polygon_mode(arg32(c,0), arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_COLOR_MATERIAL:     hm2_gl1_color_material(arg32(c,0), arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_TEX_PARAM_I:        hm2_gl1_tex_parameter_i(arg32(c,0), arg32(c,1), (int32_t)arg32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_ENV_I:          hm2_gl1_tex_env_i(arg32(c,0), arg32(c,1), (int32_t)arg32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_ENV_F:          hm2_gl1_tex_env_f(arg32(c,0), arg32(c,1), argf32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_TEX_GEN_F:          hm2_gl1_tex_gen_f(arg32(c,0), arg32(c,1), argf32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_CLEAR_COLOR:        hm2_gl1_clear_color(argf32(c,0), argf32(c,1), argf32(c,2), argf32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_CLEAR:              hm2_gl1_clear(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_VIEWPORT:           hm2_gl1_viewport((int32_t)arg32(c,0), (int32_t)arg32(c,1), (int32_t)arg32(c,2), (int32_t)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_SCISSOR:            hm2_gl1_scissor((int32_t)arg32(c,0), (int32_t)arg32(c,1), (int32_t)arg32(c,2), (int32_t)arg32(c,3)); stdcall_ret(c, 4, 0); return;
        case TK_GL_MATRIX_MODE:        hm2_gl1_matrix_mode(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_LOAD_IDENTITY:      hm2_gl1_load_identity(); stdcall_ret(c, 0, 0); return;
        case TK_GL_LOAD_MATRIXF:       { uint32_t va = arg32(c,0); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 64u)) hm2_gl1_load_matrixf((const float *)(c->mem_base + va)); stdcall_ret(c, 1, 0); return; }
        case TK_GL_FOGI:               hm2_gl1_fogi(arg32(c,0), (int32_t)arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FOGF:               hm2_gl1_fogf(arg32(c,0), argf32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FOGFV:              { uint32_t va = arg32(c,1); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 16u)) hm2_gl1_fogfv(arg32(c,0), (const float *)(c->mem_base + va)); stdcall_ret(c, 2, 0); return; }
        case TK_GL_LIGHTF:             hm2_gl1_lightf(arg32(c,0), arg32(c,1), argf32(c,2)); stdcall_ret(c, 3, 0); return;
        case TK_GL_LIGHTFV:            { uint32_t va = arg32(c,2); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 16u)) hm2_gl1_lightfv(arg32(c,0), arg32(c,1), (const float *)(c->mem_base + va)); stdcall_ret(c, 3, 0); return; }
        case TK_GL_LIGHTMODELFV:       { uint32_t va = arg32(c,1); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 16u)) hm2_gl1_light_modelfv(arg32(c,0), (const float *)(c->mem_base + va)); stdcall_ret(c, 2, 0); return; }
        case TK_GL_MATERIALFV:         { uint32_t va = arg32(c,2); if (va && va <= (uint32_t)(HM2_ARENA_SIZE - 16u)) hm2_gl1_materialfv(arg32(c,0), arg32(c,1), (const float *)(c->mem_base + va)); stdcall_ret(c, 3, 0); return; }
        case TK_GL_DRAW_PIXELS: {
            static bool s_logged = false;
            if (!s_logged) { s_logged = true; printf("[HM2 GL] First glDrawPixels (%dx%d)!\n", (int)arg32(c,0), (int)arg32(c,1)); fflush(stdout); }
            hm2_gl1_draw_pixels((int32_t)arg32(c,0), (int32_t)arg32(c,1), arg32(c,2), arg32(c,3), c->mem_base + arg32(c,4));
            if (hm2_gl1_is_front_dirty()) {
                hm2_gl1_flush();
                hm2_gl1_clear_front_dirty();
            }
            stdcall_ret(c, 5, 0); return;
        }
        case TK_GL_DRAW_BUFFER:        hm2_gl1_draw_buffer(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_READ_BUFFER:        hm2_gl1_read_buffer(arg32(c,0)); stdcall_ret(c, 1, 0); return;
        case TK_GL_PIXEL_STORE_I:      hm2_gl1_pixel_store_i(arg32(c,0), (int32_t)arg32(c,1)); stdcall_ret(c, 2, 0); return;
        case TK_GL_FLUSH:              hm2_gl1_flush();
    hm2_webaudio_pump();
    step_coop_threads(); stdcall_ret(c, 0, 0); return;
        case TK_GL_FINISH:             hm2_gl1_finish(); stdcall_ret(c, 0, 0); return;
        case TK_SWAP_BUFFERS:          handle_swap_buffers(c); stdcall_ret(c, 1, 1u); return;
        case TK_ENTER_CS:              hm2_mutex_lock(get_or_init_cs(arg32(c,0))); stdcall_ret(c, 1, 0); return;
        case TK_LEAVE_CS:              hm2_mutex_unlock(get_or_init_cs(arg32(c,0))); stdcall_ret(c, 1, 0); return;
        case TK_GET_TICK_COUNT:        stdcall_ret(c, 0, (uint32_t)hm2_time_ms()); return;
        case TK_QPC:                   if (arg32(c,0)) hm2_w64(c, arg32(c,0), hm2_qpc_now()); stdcall_ret(c, 1, 1); return;
        case TK_SLEEP: {
            uint32_t ms = arg32(c, 0);
#if HM2_HAVE_PTHREADS
            if (c == g_main_cpu) hm2_webaudio_pump();
            if (ms > 0) hm2_sleep_ms(ms > 50u ? 50u : ms);
            stdcall_ret(c, 1, 0); return;
#else
            if (c != g_main_cpu) {
                CoopThread *t = find_coop_by_cpu(c);
                if (t && ms > 0) {
                    t->wait_until_ms = emscripten_get_now() + (double)(ms > 50u ? 50u : ms);
                }
                stdcall_ret(c, 1, 0);
                c->halted = true;
                return;
            }
            hm2_webaudio_pump();
            step_coop_threads();
            stdcall_ret(c, 1, 0); return;
#endif
        }
        case TK_HEAP_ALLOC:            stdcall_ret(c, 3, hm2_rt_arena_alloc(c, arg32(c,2))); return;
        case TK_HEAP_FREE:             hm2_rt_arena_free(arg32(c,2)); stdcall_ret(c, 3, 1); return;
        case TK_HEAP_REALLOC:          stdcall_ret(c, 4, hm2_rt_arena_realloc(c, arg32(c,2), arg32(c,3))); return;
        case TK_HEAP_SIZE:             stdcall_ret(c, 3, hm2_rt_arena_msize(c, arg32(c,2))); return;
        case TK_READ_FILE: {
            int hi = lookup_handle_idx(arg32(c,0));
            uint32_t buf = arg32(c,1), to_read = arg32(c,2), pread = arg32(c,3);
            if (hi < 0) { stdcall_ret(c, 5, 0); return; }
            if (is_mem_hdl(g_hdl_kind[hi])) {
                size_t avail = (g_hdl_mem[hi].pos < g_hdl_mem[hi].size) ? (g_hdl_mem[hi].size - g_hdl_mem[hi].pos) : 0;
                size_t n = (to_read < avail) ? to_read : avail;
                if (n && buf) memcpy(c->mem_base + buf, g_hdl_mem[hi].data + g_hdl_mem[hi].pos, n);
                g_hdl_mem[hi].pos += n;
                if (pread) hm2_w32(c, pread, (uint32_t)n);
                stdcall_ret(c, 5, 1); return;
            }
            ssize_t rd = (g_hdl_kind[hi] == HK_POSIX_FD) ? read(g_hdl_fd[hi], buf ? (c->mem_base + buf) : NULL, to_read) : -1;
            if (pread) hm2_w32(c, pread, (rd >= 0) ? (uint32_t)rd : 0u);
            stdcall_ret(c, 5, (rd >= 0) ? 1u : 0u); return;
        }
        case TK_SET_FILE_POINTER: {
            int hi = lookup_handle_idx(arg32(c,0));
            int32_t dist = (int32_t)arg32(c,1);
            uint32_t phigh = arg32(c,2), method = arg32(c,3);
            if (hi < 0) { stdcall_ret(c, 4, 0xFFFFFFFFu); return; }
            if (is_mem_hdl(g_hdl_kind[hi])) {
                int64_t base = (method == 1) ? (int64_t)g_hdl_mem[hi].pos : ((method == 2) ? (int64_t)g_hdl_mem[hi].size : 0);
                int64_t np = base + dist;
                if (np < 0) np = 0;
                g_hdl_mem[hi].pos = (size_t)np;
                if (phigh) hm2_w32(c, phigh, 0);
                stdcall_ret(c, 4, (uint32_t)g_hdl_mem[hi].pos); return;
            }
            int whence = (method == 1) ? SEEK_CUR : ((method == 2) ? SEEK_END : SEEK_SET);
            off_t off = lseek(g_hdl_fd[hi], (off_t)dist, whence);
            if (phigh) hm2_w32(c, phigh, 0);
            stdcall_ret(c, 4, (off >= 0) ? (uint32_t)off : 0xFFFFFFFFu); return;
        }
        case TK_GET_LAST_ERROR:        stdcall_ret(c, 0, g_last_error); return;
        case TK_PEEK_MESSAGE_A: {
            if (c == g_main_cpu) {
                hm2_webaudio_pump();
                step_coop_threads();
            }
            stdcall_ret(c, 5, 0u); return;
        }
        case TK_GET_CURSOR_POS: {
            pump_js_input();
            uint32_t p32 = arg32(c, 0);
            if (p32) { hm2_w32(c, p32, (uint32_t)g_mouse_x); hm2_w32(c, p32 + 4, (uint32_t)g_mouse_y); }
            stdcall_ret(c, 1, 1); return;
        }
        case TK_GET_ASYNC_KEY_STATE:   stdcall_ret(c, 1, 0u); return;
        case TK_WAIT_SINGLE_OBJ: {
            uint32_t h = arg32(c, 0), ms = arg32(c, 1);
            if (c == g_main_cpu) hm2_webaudio_pump();
#if HM2_HAVE_PTHREADS
            uint32_t res = 0x102u; /* WAIT_TIMEOUT */
            pthread_mutex_lock(&g_ev_mtx);
            int hi = lookup_handle_idx(h);
            if (hi < 0 || g_hdl_kind[hi] != HK_EVENT) {
                static int s_inv_wait_logs = 0;
                if (s_inv_wait_logs < 5) {
                    s_inv_wait_logs++;
                    fprintf(stderr, "[HM2 WAIT INVALID] h=0x%08X eip=0x%08X\n", h, c->eip);
                }
                res = 0xFFFFFFFFu; /* WAIT_FAILED */
            } else {
                struct timespec deadline;
                bool infinite = (ms == 0xFFFFFFFFu);
                if (!infinite && ms > 0) {
                    clock_gettime(CLOCK_REALTIME, &deadline);
                    deadline.tv_sec  += (time_t)(ms / 1000u);
                    deadline.tv_nsec += (long)((ms % 1000u) * 1000000u);
                    if (deadline.tv_nsec >= 1000000000L) {
                        deadline.tv_sec  += 1;
                        deadline.tv_nsec -= 1000000000L;
                    }
                }
                for (;;) {
                    if (g_hdl_event_sig[hi]) {
                        res = 0u;
                        if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                        break;
                    }
                    if (ms == 0 || g_bridge_shutting_down) {
                        res = 0x102u;
                        break;
                    }
                    if (infinite) {
                        static uint32_t s_wait_iters = 0;
                        struct timespec step_ts;
                        clock_gettime(CLOCK_REALTIME, &step_ts);
                        step_ts.tv_nsec += 50000000L; /* 50ms check */
                        if (step_ts.tv_nsec >= 1000000000L) {
                            step_ts.tv_sec  += 1;
                            step_ts.tv_nsec -= 1000000000L;
                        }
                        pthread_cond_timedwait(&g_ev_cv, &g_ev_mtx, &step_ts);
                        if (c == g_main_cpu) {
                            if (++s_wait_iters == 60u) {
                                fprintf(stderr, "[HM2 MAIN WAIT] stuck >3s waiting on handle=0x%08X\n", h);
                                fflush(stderr);
                            }
                            pthread_mutex_unlock(&g_ev_mtx);
                            hm2_webaudio_pump();
                            pthread_mutex_lock(&g_ev_mtx);
                        }
                    } else {
                        int rc = pthread_cond_timedwait(&g_ev_cv, &g_ev_mtx, &deadline);
                        if (rc == ETIMEDOUT) {
                            if (g_hdl_event_sig[hi]) {
                                res = 0u;
                                if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                            } else {
                                res = 0x102u;
                            }
                            break;
                        }
                    }
                }
            }
            pthread_mutex_unlock(&g_ev_mtx);
            stdcall_ret(c, 2, res);
            return;
#else
            if (c == g_main_cpu) {
                /* If main thread is waiting on an event or joining a worker thread (e.g. Exit to Main Menu), wake and step workers until signaled */
                int max_spins = (ms > 0) ? 64 : 1;
                for (int sp = 0; sp < max_spins; ++sp) {
                    int hi_chk = lookup_handle_idx(h);
                    if (hi_chk < 0 || g_hdl_kind[hi_chk] != HK_EVENT || g_hdl_event_sig[hi_chk]) break;
                    if (sp > 0) {
                        for (int ti = 0; ti < MAX_COOP_THREADS; ++ti) {
                            if (g_coop_threads[ti].used && g_coop_threads[ti].active && !g_coop_threads[ti].finished) {
                                g_coop_threads[ti].wait_until_ms = 0.0;
                            }
                        }
                    }
                    step_coop_threads();
                }
            }
            int hi = lookup_handle_idx(h);
            uint32_t res = 0u;
            if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) {
                CoopThread *wt = (c != g_main_cpu) ? find_coop_by_cpu(c) : NULL;
                if (g_hdl_event_sig[hi]) {
                    res = 0u;
                    if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                    if (wt) { wt->in_timed_wait = false; wt->wait_until_ms = 0.0; }
                } else if (wt && ms > 0) {
                    if (ms == 0xFFFFFFFFu) {
                        /* Infinite wait: block at thunk EIP until signaled */
                        c->halted = true;
                        return;
                    }
                    double now_ms = emscripten_get_now();
                    if (!wt->in_timed_wait) {
                        wt->in_timed_wait = true;
                        wt->wait_until_ms = now_ms + (double)ms;
                        c->halted = true;
                        return;
                    }
                    if (now_ms < wt->wait_until_ms) {
                        c->halted = true;
                        return;
                    }
                    /* Finite wait expired -> return WAIT_TIMEOUT so audio streaming loop refills streams.wav! */
                    wt->in_timed_wait = false;
                    wt->wait_until_ms = 0.0;
                    res = 0x102u; /* WAIT_TIMEOUT */
                } else {
                    res = 0x102u; /* WAIT_TIMEOUT */
                }
            }
            stdcall_ret(c, 2, res);
            return;
#endif
        }
        default:                       execute_thunk_cold(c, thunk_name); return;
    }
}

static void fill_win32_find_data(uint8_t *dst32, const Hm2DirEntry *ent) {
    memset(dst32, 0, 320);
    uint32_t attr = ent->is_dir ? 0x10u : 0x80u;
    memcpy(dst32 + 0,  &attr, 4);
    uint32_t sz_hi = (uint32_t)(ent->size >> 32);
    uint32_t sz_lo = (uint32_t)(ent->size & 0xFFFFFFFFu);
    memcpy(dst32 + 28, &sz_hi, 4);
    memcpy(dst32 + 32, &sz_lo, 4);
    snprintf((char *)(dst32 + 44), 260, "%s", ent->name);
}

static void execute_thunk_cold(Hm2CpuState *c, const char *thunk_name) {
    const char *bang = strchr(thunk_name, '!');
    const char *fn = bang ? (bang + 1) : thunk_name;

    if (strcmp(fn, "TlsGetValue") != 0 && strcmp(fn, "TlsSetValue") != 0 &&
        strcmp(fn, "HeapAlloc") != 0 && strcmp(fn, "HeapFree") != 0 &&
        strcmp(fn, "EnterCriticalSection") != 0 && strcmp(fn, "LeaveCriticalSection") != 0) {
        char buf[64];
        snprintf(buf, sizeof(buf), "ret=0x%08X a0=0x%08X", hm2_r32(c, c->esp), arg32(c, 0));
        trace_push(thunk_name, buf);
    }

    if (strncmp(thunk_name, "COM!", 4) == 0) { handle_com_thunk(c, fn); return; }

    /* ---- OPENGL32.dll ---- */
    if (hm2_strnicmp(thunk_name, "OPENGL32", 8) == 0) {
        if (strcmp(fn, "glGenTextures") == 0) {
            hm2_gl1_gen_textures((int32_t)arg32(c,0), (uint32_t *)(c->mem_base + arg32(c,1)));
            stdcall_ret(c, 2, 0); return;
        }
        if (strcmp(fn, "glDeleteTextures") == 0) {
            hm2_gl1_delete_textures((int32_t)arg32(c,0), (const uint32_t *)(c->mem_base + arg32(c,1)));
            stdcall_ret(c, 2, 0); return;
        }
        if (strcmp(fn, "glTexImage2D") == 0) {
            uint32_t pix = arg32(c, 8);
            hm2_gl1_tex_image_2d(arg32(c,0), (int32_t)arg32(c,1), (int32_t)arg32(c,2), (int32_t)arg32(c,3),
                                 (int32_t)arg32(c,4), (int32_t)arg32(c,5), arg32(c,6), arg32(c,7),
                                 pix ? (const void *)(c->mem_base + pix) : NULL);
            stdcall_ret(c, 9, 0); return;
        }
        if (strcmp(fn, "glTexSubImage2D") == 0) {
            uint32_t pix = arg32(c, 8);
            hm2_gl1_tex_sub_image_2d(arg32(c,0), (int32_t)arg32(c,1), (int32_t)arg32(c,2), (int32_t)arg32(c,3),
                                     (int32_t)arg32(c,4), (int32_t)arg32(c,5), arg32(c,6), arg32(c,7),
                                     pix ? (const void *)(c->mem_base + pix) : NULL);
            stdcall_ret(c, 9, 0); return;
        }
        if (strcmp(fn, "glFrustum") == 0) {
            hm2_gl1_frustum(argf64_slot(c,0), argf64_slot(c,2), argf64_slot(c,4), argf64_slot(c,6), argf64_slot(c,8), argf64_slot(c,10));
            stdcall_ret(c, 12, 0); return;
        }
        if (strcmp(fn, "glOrtho") == 0) {
            hm2_gl1_ortho(argf64_slot(c,0), argf64_slot(c,2), argf64_slot(c,4), argf64_slot(c,6), argf64_slot(c,8), argf64_slot(c,10));
            stdcall_ret(c, 12, 0); return;
        }
        if (strcmp(fn, "glRasterPos2i") == 0) { hm2_gl1_raster_pos2i((int32_t)arg32(c,0), (int32_t)arg32(c,1)); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glReadPixels") == 0)  { hm2_gl1_read_pixels((int32_t)arg32(c,0), (int32_t)arg32(c,1), (int32_t)arg32(c,2), (int32_t)arg32(c,3), arg32(c,4), arg32(c,5), c->mem_base + arg32(c,6)); stdcall_ret(c, 7, 0); return; }
        if (strcmp(fn, "glGetIntegerv") == 0) { hm2_gl1_get_integerv(arg32(c,0), (int32_t *)(c->mem_base + arg32(c,1))); stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "glGetString") == 0) {
            uint32_t sname = arg32(c, 0);
            uint32_t *slot = &g_gl_str_vendor;
            if (sname == 0x1F01u) slot = &g_gl_str_renderer;
            else if (sname == 0x1F02u) slot = &g_gl_str_version;
            else if (sname == 0x1F03u) slot = &g_gl_str_exts;
            if (*slot == 0) {
                const char *val = hm2_gl1_get_string(sname);
                size_t sl = strlen(val) + 1;
                *slot = hm2_rt_arena_alloc(c, (uint32_t)sl);
                memcpy(c->mem_base + *slot, val, sl);
            }
            stdcall_ret(c, 1, *slot); return;
        }
        if (strcmp(fn, "wglCreateContext") == 0) { stdcall_ret(c, 1, 0x00C00001u); return; }
        if (strcmp(fn, "wglMakeCurrent") == 0)   { hm2_gl1_reset_state_shadow(); stdcall_ret(c, 2, 1u); return; }
        if (strcmp(fn, "wglDeleteContext") == 0) { stdcall_ret(c, 1, 1u); return; }
        if (strcmp(fn, "wglGetProcAddress") == 0) {
            const char *proc = arg32(c,0) ? (const char *)(c->mem_base + arg32(c,0)) : "";
            if (strcmp(proc, "glCompressedTexImage2DARB") == 0 || strcmp(proc, "glCompressedTexImage2D") == 0) {
                stdcall_ret(c, 1, hm2_rt_register_thunk("OPENGL32.dll!glCompressedTexImage2DARB")); return;
            }
            if (strcmp(proc, "glBlendEquationEXT") == 0 || strcmp(proc, "glBlendEquation") == 0) {
                stdcall_ret(c, 1, hm2_rt_register_thunk("OPENGL32.dll!glBlendEquationEXT")); return;
            }
            stdcall_ret(c, 1, 0u); return;
        }
    }

    /* ---- GDI32 / DINPUT8 / DSOUND / EAX / ADVAPI32 ---- */
    if (hm2_strnicmp(thunk_name, "GDI32", 5) == 0) {
        if (strcmp(fn, "GetStockObject") == 0)      { stdcall_ret(c, 1, 0x00030001u); return; }
        if (strcmp(fn, "ChoosePixelFormat") == 0)   { stdcall_ret(c, 2, 1u); return; }
        if (strcmp(fn, "DescribePixelFormat") == 0) {
            uint32_t ppfd = arg32(c, 3);
            if (ppfd) {
                uint8_t pfd[40];
                memset(pfd, 0, sizeof(pfd));
                /* nSize=40, nVersion=1, dwFlags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER (0x25) */
                pfd[0] = 40; pfd[2] = 1;
                pfd[4] = 0x25;
                pfd[8] = 0;   /* PFD_TYPE_RGBA */
                pfd[9] = 32;  /* cColorBits */
                pfd[10] = 8; pfd[11] = 16; /* Red */
                pfd[12] = 8; pfd[13] = 8;  /* Green */
                pfd[14] = 8; pfd[15] = 0;  /* Blue */
                pfd[16] = 8; pfd[17] = 24; /* Alpha */
                pfd[23] = 24; /* cDepthBits */
                pfd[24] = 8;  /* cStencilBits */
                memcpy(c->mem_base + ppfd, pfd, sizeof(pfd));
            }
            stdcall_ret(c, 4, 1u); return;
        }
        if (strcmp(fn, "GetPixelFormat") == 0)      { stdcall_ret(c, 1, 1u); return; }
        if (strcmp(fn, "SetPixelFormat") == 0)      { stdcall_ret(c, 3, 1u); return; }
        if (strcmp(fn, "SetDeviceGammaRamp") == 0)  { stdcall_ret(c, 2, 1u); return; }
        if (strcmp(fn, "GetDeviceCaps") == 0) {
            int cap = (int)arg32(c, 1);
            int val = (cap == 12 /* BITSPIXEL */) ? 32 : ((cap == 8 /* HORZRES */) ? g_fb_w : ((cap == 10 /* VERTRES */) ? g_fb_h : 1));
            stdcall_ret(c, 2, (uint32_t)val); return;
        }
        if (strcmp(fn, "SwapBuffers") == 0) { handle_swap_buffers(c); stdcall_ret(c, 1, 1u); return; }
    }
    if (hm2_strnicmp(thunk_name, "DINPUT8", 7) == 0) {
        if (arg32(c, 3)) hm2_w32(c, arg32(c, 3), create_com_obj(c, g_vt_dinput8, 0, 0));
        stdcall_ret(c, 5, 0); return;
    }
    if (hm2_strnicmp(thunk_name, "DSOUND", 6) == 0 || hm2_strnicmp(thunk_name, "EAX", 3) == 0) {
        if (strcmp(fn, "ord_2") == 0 || strcmp(fn, "DirectSoundEnumerateA") == 0) {
            uint32_t cb_va = arg32(c, 0), ctx = arg32(c, 1);
            if (cb_va) {
                uint32_t dstr = hm2_rt_arena_alloc(c, 64);
                memcpy(c->mem_base + dstr, "WebAudio Driver", 16);
                uint32_t args[4] = { 0u, dstr, dstr, ctx };
                hm2_rt_invoke_stdcall_callback(c, cb_va, 4, args);
            }
            stdcall_ret(c, 2, 0); return;
        }
        if (arg32(c, 1)) hm2_w32(c, arg32(c, 1), create_com_obj(c, g_vt_dsound8, 0, 0));
        stdcall_ret(c, 3, 0); return;
    }
    if (hm2_strnicmp(thunk_name, "ADVAPI32", 8) == 0) {
        if (strcmp(fn, "RegOpenKeyExA") == 0)   { if (arg32(c,4)) hm2_w32(c, arg32(c,4), 0x5001u); stdcall_ret(c, 5, 0); return; }
        if (strcmp(fn, "RegCreateKeyExA") == 0) { if (arg32(c,7)) hm2_w32(c, arg32(c,7), 0x5001u); stdcall_ret(c, 9, 0); return; }
        if (strcmp(fn, "RegQueryValueExA") == 0){ stdcall_ret(c, 6, 2u); return; }
        if (strcmp(fn, "RegCloseKey") == 0)     { stdcall_ret(c, 1, 0); return; }
    }

    /* ---- USER32.dll ---- */
    if (hm2_strnicmp(thunk_name, "USER32", 6) == 0) {
        static bool s_in_wndproc = false;
        if (strcmp(fn, "RegisterClassExA") == 0) { uint32_t wcx = arg32(c,0); if (wcx) g_guest_wndproc_va = hm2_r32(c, wcx+8); stdcall_ret(c, 1, 0xC001u); return; }
        if (strcmp(fn, "GetClassInfoExA") == 0)  { stdcall_ret(c, 3, 0); return; }
        if (strcmp(fn, "UnregisterClassA") == 0) { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "CreateWindowExA") == 0)  { stdcall_ret(c, 12, 0x00020001u); return; }
        if (strcmp(fn, "DestroyWindow") == 0)    { stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "ShowWindow") == 0) {
            uint32_t ncmd = arg32(c, 1);
            if (ncmd != 0 && g_guest_wndproc_va && !s_in_wndproc) {
                s_in_wndproc = true;
                uint32_t a_sz[4]  = { 0x00020001u, 0x0005u /* WM_SIZE */, 0u, ((uint32_t)g_fb_h << 16) | (uint32_t)g_fb_w };
                uint32_t a_aa[4]  = { 0x00020001u, 0x001Cu /* WM_ACTIVATEAPP */, 1u, 0u };
                uint32_t a_ac[4]  = { 0x00020001u, 0x0006u /* WM_ACTIVATE */, 1u, 0u };
                uint32_t a_fc[4]  = { 0x00020001u, 0x0007u /* WM_SETFOCUS */, 0u, 0u };
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_sz);
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_aa);
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_ac);
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_fc);
                s_in_wndproc = false;
            }
            stdcall_ret(c, 2, 1); return;
        }
        if (strcmp(fn, "SetForegroundWindow") == 0 || strcmp(fn, "SetFocus") == 0) {
            if (g_guest_wndproc_va && !s_in_wndproc) {
                s_in_wndproc = true;
                uint32_t a_aa[4] = { 0x00020001u, 0x001Cu /* WM_ACTIVATEAPP */, 1u, 0u };
                uint32_t a_ac[4] = { 0x00020001u, 0x0006u /* WM_ACTIVATE */, 1u, 0u };
                uint32_t a_fc[4] = { 0x00020001u, 0x0007u /* WM_SETFOCUS */, 0u, 0u };
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_aa);
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_ac);
                hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, a_fc);
                s_in_wndproc = false;
            }
            stdcall_ret(c, 1, 0x00020001u); return;
        }
        if (strcmp(fn, "SetCapture") == 0 || strcmp(fn, "GetActiveWindow") == 0) { stdcall_ret(c, (strcmp(fn,"GetActiveWindow")==0)?0:1, 0x00020001u); return; }
        if (strcmp(fn, "GetDesktopWindow") == 0) { stdcall_ret(c, 0, 0x00020000u); return; }
        if (strcmp(fn, "GetLastActivePopup") == 0) { stdcall_ret(c, 1, arg32(c,0)); return; }
        if (strcmp(fn, "GetParent") == 0 || strcmp(fn, "FindWindowA") == 0) { stdcall_ret(c, (strcmp(fn,"GetParent")==0)?1:2, 0); return; }
        if (strcmp(fn, "GetDC") == 0 || strcmp(fn, "GetWindowDC") == 0) { stdcall_ret(c, 1, 0x00040001u); return; }
        if (strcmp(fn, "ReleaseDC") == 0)        { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "GetClientRect") == 0 || strcmp(fn, "GetWindowRect") == 0) {
            uint32_t rc = arg32(c, 1);
            if (rc) { hm2_w32(c, rc, 0); hm2_w32(c, rc+4, 0); hm2_w32(c, rc+8, (uint32_t)g_fb_w); hm2_w32(c, rc+12, (uint32_t)g_fb_h); }
            stdcall_ret(c, 2, 1); return;
        }
        if (strcmp(fn, "AdjustWindowRectEx") == 0) { stdcall_ret(c, 4, 1); return; }
        if (strcmp(fn, "MoveWindow") == 0)         { stdcall_ret(c, 6, 1); return; }
        if (strcmp(fn, "SetWindowPos") == 0)       { stdcall_ret(c, 7, 1); return; }
        if (strcmp(fn, "SetWindowTextA") == 0)     { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "SetWindowLongA") == 0) {
            int idx = (int)arg32(c,1); uint32_t val = arg32(c,2);
            uint32_t prev = (idx == -4) ? g_guest_wndproc_va : 0;
            if (idx == -4 && val) g_guest_wndproc_va = val;
            stdcall_ret(c, 3, prev); return;
        }
        if (strcmp(fn, "GetWindowLongA") == 0) { stdcall_ret(c, 2, (arg32(c,1) == (uint32_t)-4) ? g_guest_wndproc_va : 0x80000000u); return; }
        if (strcmp(fn, "DefWindowProcA") == 0) { stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "GetSystemMetrics") == 0) {
            int idx = (int)arg32(c, 0);
            stdcall_ret(c, 1, (uint32_t)((idx == 0) ? g_fb_w : ((idx == 1) ? g_fb_h : 0))); return;
        }
        if (strcmp(fn, "SystemParametersInfoA") == 0) { stdcall_ret(c, 4, 1); return; }
        if (strcmp(fn, "EnumDisplaySettingsA") == 0) {
            uint32_t modeNum = arg32(c,1), devm = arg32(c,2);
            if (modeNum > 4) { stdcall_ret(c, 3, 0); return; }
            if (devm) {
                memset(c->mem_base + devm, 0, 156);
                hm2_w16(c, devm + 36, 156);
                hm2_w32(c, devm + 104, 32);
                hm2_w32(c, devm + 108, (uint32_t)g_fb_w);
                hm2_w32(c, devm + 112, (uint32_t)g_fb_h);
                hm2_w32(c, devm + 120, 60);
            }
            stdcall_ret(c, 3, 1); return;
        }
        if (strcmp(fn, "ChangeDisplaySettingsA") == 0) { stdcall_ret(c, 2, 0); return; }
        if (strcmp(fn, "LoadCursorA") == 0 || strcmp(fn, "LoadIconA") == 0) { stdcall_ret(c, 2, 0x00050001u); return; }
        if (strcmp(fn, "GetCursor") == 0 || strcmp(fn, "SetCursor") == 0) { stdcall_ret(c, (strcmp(fn,"SetCursor")==0)?1:0, 0x00050001u); return; }
        if (strcmp(fn, "ShowCursor") == 0) { int sh = (int)arg32(c,0); stdcall_ret(c, 1, sh ? 1u : (uint32_t)-1); return; }
        if (strcmp(fn, "ReleaseCapture") == 0) { stdcall_ret(c, 0, 1); return; }
        if (strcmp(fn, "ClipCursor") == 0)     { stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "SetCursorPos") == 0)   { g_mouse_x = (int32_t)arg32(c,0); g_mouse_y = (int32_t)arg32(c,1); stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "ScreenToClient") == 0 || strcmp(fn, "ClientToScreen") == 0) { stdcall_ret(c, 2, 1); return; }
        if (strcmp(fn, "GetKeyboardState") == 0) { memset(c->mem_base + arg32(c,0), 0, 256); stdcall_ret(c, 1, 1); return; }
        if (strcmp(fn, "MapVirtualKeyA") == 0) { stdcall_ret(c, 2, arg32(c,0)); return; }
        if (strcmp(fn, "GetKeyNameTextA") == 0) {
            uint32_t lparam = arg32(c,0), buf = arg32(c,1), cap = arg32(c,2);
            uint32_t sc = (lparam >> 16) & 0xFFu;
            const char *kn = "Key";
            switch (sc) {
                case 0x01: kn = "Esc"; break;
                case 0x02: kn = "1"; break; case 0x03: kn = "2"; break; case 0x04: kn = "3"; break;
                case 0x05: kn = "4"; break; case 0x06: kn = "5"; break; case 0x07: kn = "6"; break;
                case 0x08: kn = "7"; break; case 0x09: kn = "8"; break; case 0x0A: kn = "9"; break;
                case 0x0B: kn = "0"; break; case 0x0E: kn = "Backspace"; break; case 0x0F: kn = "Tab"; break;
                case 0x10: kn = "Q"; break; case 0x11: kn = "W"; break; case 0x12: kn = "E"; break;
                case 0x13: kn = "R"; break; case 0x14: kn = "T"; break; case 0x15: kn = "Y"; break;
                case 0x16: kn = "U"; break; case 0x17: kn = "I"; break; case 0x18: kn = "O"; break;
                case 0x19: kn = "P"; break; case 0x1C: kn = "Enter"; break; case 0x1D: kn = "Ctrl"; break;
                case 0x1E: kn = "A"; break; case 0x1F: kn = "S"; break; case 0x20: kn = "D"; break;
                case 0x21: kn = "F"; break; case 0x22: kn = "G"; break; case 0x23: kn = "H"; break;
                case 0x24: kn = "J"; break; case 0x25: kn = "K"; break; case 0x26: kn = "L"; break;
                case 0x2A: kn = "Shift"; break; case 0x2C: kn = "Z"; break; case 0x2D: kn = "X"; break;
                case 0x2E: kn = "C"; break; case 0x2F: kn = "V"; break; case 0x30: kn = "B"; break;
                case 0x31: kn = "N"; break; case 0x32: kn = "M"; break; case 0x36: kn = "RShift"; break;
                case 0x38: kn = "Alt"; break; case 0x39: kn = "Space"; break; case 0x3A: kn = "CapsLock"; break;
                case 0xC8: case 0x48: kn = "Up"; break;
                case 0xD0: case 0x50: kn = "Down"; break;
                case 0xCB: case 0x4B: kn = "Left"; break;
                case 0xCD: case 0x4D: kn = "Right"; break;
                default: break;
            }
            size_t kl = strlen(kn);
            if (buf && cap > 1) {
                if (kl >= cap) kl = cap - 1;
                memcpy(c->mem_base + buf, kn, kl);
                c->mem_base[buf + kl] = '\0';
            }
            stdcall_ret(c, 3, (uint32_t)kl); return;
        }
        if (strcmp(fn, "ToAscii") == 0) { stdcall_ret(c, 5, 0); return; }
        if (strcmp(fn, "GetMessageA") == 0) { stdcall_ret(c, 4, 0); return; }
        if (strcmp(fn, "TranslateMessage") == 0 || strcmp(fn, "WaitMessage") == 0) { stdcall_ret(c, (strcmp(fn,"WaitMessage")==0)?0:1, 1); return; }
        if (strcmp(fn, "DispatchMessageA") == 0 || strcmp(fn, "RegisterWindowMessageA") == 0) { stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "PostMessageA") == 0) { stdcall_ret(c, 4, 1); return; }
        if (strcmp(fn, "SendMessageA") == 0) {
            uint32_t hwnd = arg32(c,0), msg = arg32(c,1), wp = arg32(c,2), lp = arg32(c,3);
            uint32_t res = 0;
            if (hwnd == 0x00020001u && g_guest_wndproc_va) {
                uint32_t args[4] = { hwnd, msg, wp, lp };
                res = hm2_rt_invoke_stdcall_callback(c, g_guest_wndproc_va, 4, args);
            }
            stdcall_ret(c, 4, res); return;
        }
        if (strcmp(fn, "PostQuitMessage") == 0) { c->halted = true; stdcall_ret(c, 1, 0); return; }
        if (strcmp(fn, "MessageBoxA") == 0) {
            const char *txt = arg32(c,1) ? (const char *)(c->mem_base + arg32(c,1)) : "";
            fprintf(stderr, "[HM2 MessageBoxA] %s\n[HM2 MSGBOX STACK]", txt);
            for (uint32_t off = 0; off < 0xC00u; off += 4u) {
                uint32_t v = hm2_r32(c, c->esp + off);
                if (v >= 0x00401000u && v < 0x00638000u) {
                    fprintf(stderr, " +0x%X:0x%08X", off, v);
                }
            }
            fprintf(stderr, "\n");
            fflush(stderr);
            stdcall_ret(c, 4, 1); return;
        }
        if (strcmp(fn, "wsprintfA") == 0 || strcmp(fn, "wvsprintfA") == 0) {
            bool is_va = (strcmp(fn, "wvsprintfA") == 0);
            uint32_t dst32 = is_va ? arg32(c, 0) : hm2_r32(c, c->esp + 4);
            uint32_t fmt32 = is_va ? arg32(c, 1) : hm2_r32(c, c->esp + 8);
            uint32_t vap   = is_va ? arg32(c, 2) : (c->esp + 12);
            char *dst = (char *)(c->mem_base + dst32);
            const char *fmt = fmt32 ? (const char *)(c->mem_base + fmt32) : "";
            size_t o = 0;
            for (size_t i = 0; fmt[i] && o < 1000; ++i) {
                if (fmt[i] != '%') { dst[o++] = fmt[i]; continue; }
                i++;
                if (fmt[i] == '%') { dst[o++] = '%'; continue; }
                char spec[32] = "%";
                size_t si = 1;
                while (fmt[i] && strchr("-+0 #0123456789.hlI", fmt[i]) && si < 28) {
                    if (fmt[i] != 'h' && fmt[i] != 'l' && fmt[i] != 'I') spec[si++] = fmt[i];
                    i++;
                }
                char conv = fmt[i];
                if (!conv) break;
                spec[si++] = conv; spec[si] = '\0';
                uint32_t av = hm2_r32(c, vap); vap += 4;
                char chunk[512] = {0};
                if (conv == 's' || conv == 'S') snprintf(chunk, sizeof(chunk), spec, av ? (const char *)(c->mem_base + av) : "(null)");
                else if (conv == 'c') snprintf(chunk, sizeof(chunk), spec, (int)(av & 0xFFu));
                else if (conv == 'd' || conv == 'i') snprintf(chunk, sizeof(chunk), spec, (int32_t)av);
                else snprintf(chunk, sizeof(chunk), spec, av);
                size_t cl = strlen(chunk);
                if (o + cl < 1020) { memcpy(dst + o, chunk, cl); o += cl; }
            }
            dst[o] = '\0';
            if (is_va) stdcall_ret(c, 3, (uint32_t)o);
            else { uint32_t rip = hm2_pop32(c); c->eax = (uint32_t)o; c->eip = rip; }
            return;
        }
    }

    /* ---- KERNEL32.dll ---- */
    if (strcmp(fn, "GetVersion") == 0) { stdcall_ret(c, 0, 0x0A280105u); return; }
    if (strcmp(fn, "IsProcessorFeaturePresent") == 0) { stdcall_ret(c, 1, 0u); return; }
    if (strcmp(fn, "GetTickCount") == 0 || strcmp(fn, "timeGetTime") == 0) { stdcall_ret(c, 0, (uint32_t)hm2_time_ms()); return; }
    if (strcmp(fn, "GetVersionExA") == 0) {
        uint32_t lp = arg32(c,0);
        if (lp) { hm2_w32(c, lp+4, 5); hm2_w32(c, lp+8, 1); hm2_w32(c, lp+12, 2600); hm2_w32(c, lp+16, 2); }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "GetCommandLineA") == 0) {
        static uint32_t s_cmd = 0;
        if (!s_cmd) { s_cmd = hm2_rt_arena_alloc(c, 64); memcpy(c->mem_base + s_cmd, "hitman2.exe", 12); }
        stdcall_ret(c, 0, s_cmd); return;
    }
    if (strcmp(fn, "GetStartupInfoA") == 0) { if (arg32(c,0)) memset(c->mem_base + arg32(c,0), 0, 68); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "GetModuleHandleA") == 0) {
        uint32_t nm = arg32(c,0);
        if (!nm) { stdcall_ret(c, 1, 0x00400000u); return; }
        stdcall_ret(c, 1, hm2_rt_load_pe_dll(c, (const char *)(c->mem_base + nm), false)); return;
    }
    if (strcmp(fn, "GetModuleFileNameA") == 0) {
        uint32_t buf = arg32(c,1), cap = arg32(c,2);
        const char *fake = "C:\\hm2\\game_files\\hitman2.exe";
        size_t l = strlen(fake);
        if (buf && cap > l) memcpy(c->mem_base + buf, fake, l + 1);
        stdcall_ret(c, 3, (uint32_t)l); return;
    }
    if (strcmp(fn, "LoadLibraryA") == 0) {
        const char *nm = (const char *)(c->mem_base + arg32(c,0));
        uint32_t hmod = hm2_rt_load_pe_dll(c, nm, true);
        char buf[128];
        snprintf(buf, sizeof(buf), "%s -> 0x%08X", nm, hmod);
        trace_push("LoadLibraryA", buf);
        stdcall_ret(c, 1, hmod); return;
    }
    if (strcmp(fn, "FreeLibrary") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetProcAddress") == 0) {
        uint32_t hmod = arg32(c,0), p = arg32(c,1);
        uint32_t res = (p < 0x10000u)
            ? hm2_rt_get_proc_address(c, hmod, (const char *)(uintptr_t)p, true)
            : hm2_rt_get_proc_address(c, hmod, (const char *)(c->mem_base + p), false);
        stdcall_ret(c, 2, res); return;
    }
    if (strcmp(fn, "HeapCreate") == 0)     { stdcall_ret(c, 3, 0x00BEEF01u); return; }
    if (strcmp(fn, "HeapDestroy") == 0)    { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetProcessHeap") == 0) { stdcall_ret(c, 0, 0x00BEEF01u); return; }
    if (strcmp(fn, "HeapAlloc") == 0)      { stdcall_ret(c, 3, hm2_rt_arena_alloc(c, arg32(c,2))); return; }
    if (strcmp(fn, "HeapReAlloc") == 0)    { stdcall_ret(c, 4, hm2_rt_arena_realloc(c, arg32(c,2), arg32(c,3))); return; }
    if (strcmp(fn, "HeapSize") == 0)       { stdcall_ret(c, 3, hm2_rt_arena_msize(c, arg32(c,2))); return; }
    if (strcmp(fn, "HeapFree") == 0)       { hm2_rt_arena_free(arg32(c,2)); stdcall_ret(c, 3, 1); return; }
    if (strcmp(fn, "LocalFree") == 0)      { hm2_rt_arena_free(arg32(c,0)); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "VirtualAlloc") == 0) {
        uint32_t addr = arg32(c,0), sz = arg32(c,1);
        if (addr != 0 && addr >= HM2_HEAP32_BASE && addr + sz < HM2_HEAP32_LIMIT) {
            stdcall_ret(c, 4, addr); return;
        }
        stdcall_ret(c, 4, hm2_rt_arena_alloc(c, sz)); return;
    }
    if (strcmp(fn, "VirtualFree") == 0) {
        uint32_t addr = arg32(c,0), sz = arg32(c,1), ftype = arg32(c,2);
        if ((ftype & 0x8000u /* MEM_RELEASE */) || sz == 0) hm2_rt_arena_free(addr);
        stdcall_ret(c, 3, 1); return;
    }
    if (strcmp(fn, "VirtualQuery") == 0) {
        uint32_t addr = arg32(c,0), mbi = arg32(c,1), len = arg32(c,2);
        if (mbi && len >= 28) {
            hm2_w32(c, mbi+0, addr & ~0xFFFu); hm2_w32(c, mbi+4, 0x00400000u);
            hm2_w32(c, mbi+8, 4u); hm2_w32(c, mbi+12, 0x10000u);
            hm2_w32(c, mbi+16, 0x1000u); hm2_w32(c, mbi+20, 4u); hm2_w32(c, mbi+24, 0x20000u);
        }
        stdcall_ret(c, 3, 28u); return;
    }
    if (strcmp(fn, "IsBadReadPtr") == 0 || strcmp(fn, "IsBadWritePtr") == 0) { stdcall_ret(c, 2, (arg32(c,0) < 0x10000u) ? 1u : 0u); return; }
    if (strcmp(fn, "IsBadCodePtr") == 0) { stdcall_ret(c, 1, (arg32(c,0) < 0x10000u) ? 1u : 0u); return; }
    if (strcmp(fn, "GetStdHandle") == 0) { stdcall_ret(c, 1, 0x00000010u); return; }
    if (strcmp(fn, "SetStdHandle") == 0) { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "GetFileType") == 0)  { stdcall_ret(c, 1, (lookup_handle_idx(arg32(c,0)) >= 0) ? 1u : 2u); return; }
    if (strcmp(fn, "SetHandleCount") == 0) { stdcall_ret(c, 1, arg32(c,0)); return; }
    if (strcmp(fn, "GetACP") == 0 || strcmp(fn, "GetOEMCP") == 0) { stdcall_ret(c, 0, 1252u); return; }
    if (strcmp(fn, "GetCPInfo") == 0) {
        uint32_t lp = arg32(c,1);
        if (lp) { memset(c->mem_base + lp, 0, 20); hm2_w32(c, lp, 1); hm2_w8(c, lp+4, '?'); }
        stdcall_ret(c, 2, 1); return;
    }
    if (strcmp(fn, "GetEnvironmentStrings") == 0 || strcmp(fn, "GetEnvironmentStringsW") == 0) { stdcall_ret(c, 0, hm2_rt_arena_alloc(c, 8)); return; }
    if (strcmp(fn, "FreeEnvironmentStringsA") == 0 || strcmp(fn, "FreeEnvironmentStringsW") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetEnvironmentVariableA") == 0) { stdcall_ret(c, 3, 0); return; }
    if (strcmp(fn, "SetEnvironmentVariableA") == 0) { stdcall_ret(c, 2, 1); return; }

    /* CP1252 / UTF-16LE NLS helpers */
    if (strcmp(fn, "WideCharToMultiByte") == 0) {
        const uint16_t *ws = arg32(c,2) ? (const uint16_t *)(c->mem_base + arg32(c,2)) : NULL;
        int cch = (int)arg32(c,3);
        char *dst = arg32(c,4) ? (char *)(c->mem_base + arg32(c,4)) : NULL;
        int cb = (int)arg32(c,5);
        int out = 0;
        if (ws) {
            for (int i = 0; (cch < 0 || i < cch); ++i) {
                uint16_t ch = ws[i];
                if (!dst || out < cb) {
                    if (dst) dst[out] = (ch < 0x100u) ? (char)(uint8_t)ch : '?';
                }
                out++;
                if (cch < 0 && ch == 0) break;
            }
        }
        stdcall_ret(c, 8, (uint32_t)out); return;
    }
    if (strcmp(fn, "MultiByteToWideChar") == 0) {
        const uint8_t *src = arg32(c,2) ? (const uint8_t *)(c->mem_base + arg32(c,2)) : NULL;
        int cb = (int)arg32(c,3);
        uint16_t *wdst = arg32(c,4) ? (uint16_t *)(c->mem_base + arg32(c,4)) : NULL;
        int cch = (int)arg32(c,5);
        int out = 0;
        if (src) {
            for (int i = 0; (cb < 0 || i < cb); ++i) {
                uint8_t b = src[i];
                if (!wdst || out < cch) {
                    if (wdst) wdst[out] = (uint16_t)b;
                }
                out++;
                if (cb < 0 && b == 0) break;
            }
        }
        stdcall_ret(c, 6, (uint32_t)out); return;
    }
    if (strcmp(fn, "LCMapStringA") == 0) {
        uint32_t flags = arg32(c,1);
        const char *src = arg32(c,2) ? (const char *)(c->mem_base + arg32(c,2)) : "";
        int cch_src = (int)arg32(c,3);
        char *dst = arg32(c,4) ? (char *)(c->mem_base + arg32(c,4)) : NULL;
        int cch_dst = (int)arg32(c,5);
        int len = (cch_src < 0) ? ((int)strlen(src) + 1) : cch_src;
        if (dst && cch_dst > 0) {
            int n = (len < cch_dst) ? len : cch_dst;
            for (int i = 0; i < n; ++i) {
                unsigned char ch = (unsigned char)src[i];
                if (flags & 0x100u) ch = (unsigned char)tolower(ch);
                else if (flags & 0x200u) ch = (unsigned char)toupper(ch);
                dst[i] = (char)ch;
            }
        }
        stdcall_ret(c, 6, (uint32_t)len); return;
    }
    if (strcmp(fn, "LCMapStringW") == 0) {
        uint32_t flags = arg32(c,1);
        const uint16_t *src = arg32(c,2) ? (const uint16_t *)(c->mem_base + arg32(c,2)) : NULL;
        int cch_src = (int)arg32(c,3);
        uint16_t *dst = arg32(c,4) ? (uint16_t *)(c->mem_base + arg32(c,4)) : NULL;
        int cch_dst = (int)arg32(c,5);
        int len = 0;
        if (src) {
            if (cch_src < 0) { while (src[len]) len++; len++; }
            else len = cch_src;
            if (dst && cch_dst > 0) {
                int n = (len < cch_dst) ? len : cch_dst;
                for (int i = 0; i < n; ++i) {
                    uint16_t ch = src[i];
                    if (ch < 128) {
                        if (flags & 0x100u) ch = (uint16_t)tolower((int)ch);
                        else if (flags & 0x200u) ch = (uint16_t)toupper((int)ch);
                    }
                    dst[i] = ch;
                }
            }
        }
        stdcall_ret(c, 6, (uint32_t)len); return;
    }
    if (strcmp(fn, "GetStringTypeA") == 0) {
        const uint8_t *src = arg32(c,2) ? (c->mem_base + arg32(c,2)) : NULL;
        int cnt = (int)arg32(c,3);
        uint16_t *out = arg32(c,4) ? (uint16_t *)(c->mem_base + arg32(c,4)) : NULL;
        if (src && out) {
            int len = (cnt < 0) ? ((int)strlen((const char *)src) + 1) : cnt;
            for (int i = 0; i < len; ++i) out[i] = ctype1_for_char(src[i]);
        }
        stdcall_ret(c, 5, 1); return;
    }
    if (strcmp(fn, "GetStringTypeW") == 0) {
        const uint16_t *src = arg32(c,1) ? (const uint16_t *)(c->mem_base + arg32(c,1)) : NULL;
        int cnt = (int)arg32(c,2);
        uint16_t *out = arg32(c,3) ? (uint16_t *)(c->mem_base + arg32(c,3)) : NULL;
        if (src && out) {
            int len = 0;
            if (cnt < 0) { while (src[len]) len++; len++; }
            else len = cnt;
            for (int i = 0; i < len; ++i) out[i] = (src[i] < 256) ? ctype1_for_char((unsigned char)src[i]) : 0x0100u;
        }
        stdcall_ret(c, 4, 1); return;
    }
    if (strcmp(fn, "CompareStringA") == 0) {
        const char *s1 = (const char *)(c->mem_base + arg32(c,2));
        const char *s2 = (const char *)(c->mem_base + arg32(c,4));
        int r = (arg32(c,1) & 1u) ? hm2_stricmp(s1, s2) : strcmp(s1, s2);
        stdcall_ret(c, 6, (r < 0) ? 1u : ((r > 0) ? 3u : 2u)); return;
    }
    if (strcmp(fn, "CompareStringW") == 0) { stdcall_ret(c, 6, 2u); return; }

    /* File I/O routed through POSIX/MEMFS/IDBFS + Mod Overlay VFS */
    if (strcmp(fn, "CreateFileA") == 0) {
        const char *fname = (const char *)(c->mem_base + arg32(c,0));
        uint32_t access   = arg32(c,1);
        uint32_t disp     = arg32(c,4);
        char rel[HM2_MAX_PATH];
        normalize_rel_path(c, fname, rel);
        trace_push("CreateFileA", rel);

        if ((hm2_stricmp(rel, "Hitman2.ini") == 0 || hm2_stricmp(rel, "main.ini") == 0) && !(access & 0x40000000u /* GENERIC_WRITE */)) {
            size_t ini_sz = 0;
            uint8_t *ini_buf = build_virtual_hitman2_ini(c->cfg, c->boot_scene_override, &ini_sz);
            stdcall_ret(c, 7, alloc_mem_handle(ini_buf, ini_sz)); return;
        }

        char real_path[HM2_MAX_PATH];
        int oflags = O_RDONLY;
        if (access & 0x40000000u) {
            snprintf(real_path, sizeof(real_path), "%s/%s", c->cfg->userdata_dir, rel);
            hm2_normalize_slashes(real_path);
            ensure_parent_dirs_posix(real_path);
            oflags = (access & 0x80000000u) ? O_RDWR : O_WRONLY;
            if (disp == 2 /* CREATE_ALWAYS */) oflags |= O_CREAT | O_TRUNC;
            else if (disp == 1 /* CREATE_NEW */) oflags |= O_CREAT | O_EXCL;
            else if (disp == 4 /* OPEN_ALWAYS */) oflags |= O_CREAT;
            else if (disp == 5 /* TRUNCATE_EXISTING */) oflags |= O_TRUNC;
        } else {
            snprintf(real_path, sizeof(real_path), "%s/%s", c->cfg->userdata_dir, rel);
            hm2_normalize_slashes(real_path);
            if (!hm2_path_exists(real_path)) {
                if (!hm2_vfs_resolve_read(c->vfs, rel, real_path, NULL)) {
                    g_last_error = 2u; /* ERROR_FILE_NOT_FOUND */
                    stdcall_ret(c, 7, 0xFFFFFFFFu); return;
                }
                size_t rlen = strlen(real_path);
                if (rlen > 4 && hm2_stricmp(real_path + rlen - 4, ".ZIP") == 0) {
                    uint32_t mh = open_or_cache_patched_zip(c->i18n, c->vfs, real_path);
                    if (mh != 0 && mh != 0xFFFFFFFFu) { stdcall_ret(c, 7, mh); return; }
                }
            }
        }
        int fd = open(real_path, oflags, 0644);
        if (fd < 0) { g_last_error = 2u; stdcall_ret(c, 7, 0xFFFFFFFFu); return; }
        g_last_error = 0;
        stdcall_ret(c, 7, alloc_fd_handle(fd)); return;
    }
    if (strcmp(fn, "WriteFile") == 0) {
        int hi = lookup_handle_idx(arg32(c,0));
        uint32_t buf = arg32(c,1), to_wr = arg32(c,2), pwr = arg32(c,3);
        if (hi < 0 || g_hdl_kind[hi] != HK_POSIX_FD) { if (pwr) hm2_w32(c, pwr, to_wr); stdcall_ret(c, 5, 1); return; }
        ssize_t wr = write(g_hdl_fd[hi], buf ? (c->mem_base + buf) : NULL, to_wr);
        if (wr > 0) hm2_js_mark_fs_dirty();
        if (pwr) hm2_w32(c, pwr, (wr >= 0) ? (uint32_t)wr : 0u);
        stdcall_ret(c, 5, (wr >= 0) ? 1u : 0u); return;
    }
    if (strcmp(fn, "GetFileSize") == 0) {
        int hi = lookup_handle_idx(arg32(c,0));
        uint32_t phigh = arg32(c,1);
        if (hi < 0) { stdcall_ret(c, 2, 0xFFFFFFFFu); return; }
        if (is_mem_hdl(g_hdl_kind[hi])) { if (phigh) hm2_w32(c, phigh, 0); stdcall_ret(c, 2, (uint32_t)g_hdl_mem[hi].size); return; }
        struct stat st;
        if (g_hdl_kind[hi] == HK_POSIX_FD && fstat(g_hdl_fd[hi], &st) == 0) {
            if (phigh) hm2_w32(c, phigh, 0);
            stdcall_ret(c, 2, (uint32_t)st.st_size); return;
        }
        stdcall_ret(c, 2, 0xFFFFFFFFu); return;
    }
    if (strcmp(fn, "SetEndOfFile") == 0 || strcmp(fn, "FlushFileBuffers") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetFileTime") == 0) { stdcall_ret(c, 4, 1); return; }
    if (strcmp(fn, "CloseHandle") == 0) {
        int hi = lookup_handle_idx(arg32(c,0));
        if (hi >= 0) {
            if (g_hdl_kind[hi] == HK_POSIX_FD && g_hdl_fd[hi] >= 0) close(g_hdl_fd[hi]);
            else if (g_hdl_kind[hi] == HK_MEM_STREAM) { free(g_hdl_mem[hi].data); g_hdl_mem[hi].data = NULL; }
            else if (g_hdl_kind[hi] == HK_MEM_BORROWED) {
                hm2_mutex_lock(&g_handle_cs);
                int cs = g_hdl_mem[hi].cache_slot;
                if (cs >= 0 && cs < ZIP_CACHE_SLOTS && g_zip_cache[cs].refcnt > 0) g_zip_cache[cs].refcnt--;
                hm2_mutex_unlock(&g_handle_cs);
            } else if (g_hdl_kind[hi] == HK_FIND_FILE && g_hdl_find[hi].dir) {
                hm2_dir_close(g_hdl_find[hi].dir);
                g_hdl_find[hi].dir = NULL;
            }
            free_handle_idx(hi);
        }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "FindFirstFileA") == 0) {
        const char *pat = (const char *)(c->mem_base + arg32(c,0));
        uint32_t fd32 = arg32(c,1);
        char rel[HM2_MAX_PATH];
        normalize_rel_path(c, pat, rel);
        char dir_rel[HM2_MAX_PATH] = {0}, file_pat[128] = "*";
        char *sl = strrchr(rel, '/');
        if (sl) {
            size_t dlen = (size_t)(sl - rel);
            if (dlen < sizeof(dir_rel)) { memcpy(dir_rel, rel, dlen); dir_rel[dlen] = '\0'; }
            snprintf(file_pat, sizeof(file_pat), "%s", sl + 1);
        } else {
            snprintf(file_pat, sizeof(file_pat), "%s", rel[0] ? rel : "*");
        }
        char search_dir[HM2_MAX_PATH];
        Hm2Dir *d = NULL;
        Hm2DirEntry ent;
        bool found = false;
        if (hm2_resolve_path_ci(c->cfg->userdata_dir, dir_rel, search_dir, sizeof(search_dir))) {
            d = hm2_dir_open(search_dir);
            if (d) {
                while (hm2_dir_next(d, &ent)) {
                    if (hm2_wildcard_match_ci(file_pat, ent.name)) { found = true; break; }
                }
                if (!found) { hm2_dir_close(d); d = NULL; }
            }
        }
        if (!found && hm2_resolve_path_ci(c->cfg->game_dir, dir_rel, search_dir, sizeof(search_dir))) {
            d = hm2_dir_open(search_dir);
            if (d) {
                while (hm2_dir_next(d, &ent)) {
                    if (hm2_wildcard_match_ci(file_pat, ent.name)) { found = true; break; }
                }
                if (!found) { hm2_dir_close(d); d = NULL; }
            }
        }
        if (!found) { g_last_error = 2u; stdcall_ret(c, 2, 0xFFFFFFFFu); return; }
        if (fd32) fill_win32_find_data(c->mem_base + fd32, &ent);
        hm2_mutex_lock(&g_handle_cs);
        uint32_t hid = 0xFFFFFFFFu;
        if (g_hdl_free_top > 0) {
            int idx = g_hdl_free_stack[--g_hdl_free_top];
            g_hdl_kind[idx]     = HK_FIND_FILE;
            g_hdl_find[idx].dir = d;
            snprintf(g_hdl_find[idx].pattern, sizeof(g_hdl_find[idx].pattern), "%s", file_pat);
            hid = (uint32_t)(0x1000 + idx);
        } else {
            hm2_dir_close(d);
        }
        hm2_mutex_unlock(&g_handle_cs);
        stdcall_ret(c, 2, hid); return;
    }
    if (strcmp(fn, "FindNextFileA") == 0) {
        int hi = lookup_handle_idx(arg32(c,0));
        uint32_t fd32 = arg32(c,1);
        if (hi < 0 || g_hdl_kind[hi] != HK_FIND_FILE || !g_hdl_find[hi].dir) { stdcall_ret(c, 2, 0); return; }
        Hm2DirEntry ent;
        while (hm2_dir_next(g_hdl_find[hi].dir, &ent)) {
            if (hm2_wildcard_match_ci(g_hdl_find[hi].pattern, ent.name)) {
                if (fd32) fill_win32_find_data(c->mem_base + fd32, &ent);
                stdcall_ret(c, 2, 1u); return;
            }
        }
        stdcall_ret(c, 2, 0u); return;
    }
    if (strcmp(fn, "FindClose") == 0) {
        int hi = lookup_handle_idx(arg32(c,0));
        if (hi >= 0) {
            if (g_hdl_kind[hi] == HK_FIND_FILE && g_hdl_find[hi].dir) {
                hm2_dir_close(g_hdl_find[hi].dir);
                g_hdl_find[hi].dir = NULL;
            }
            free_handle_idx(hi);
        }
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "GetCurrentDirectoryA") == 0) {
        uint32_t cap = arg32(c,0), buf = arg32(c,1);
        const char *fake = "C:\\hm2\\game_files";
        size_t l = strlen(fake);
        if (buf && cap > l) memcpy(c->mem_base + buf, fake, l + 1);
        stdcall_ret(c, 2, (uint32_t)l); return;
    }
    if (strcmp(fn, "SetCurrentDirectoryA") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "CreateDirectoryA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c,0)), ud);
        stdcall_ret(c, 2, hm2_mkdir_p(ud) ? 1u : 0u); return;
    }
    if (strcmp(fn, "RemoveDirectoryA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c,0)), ud);
        stdcall_ret(c, 1, (rmdir(ud) == 0) ? 1u : 0u); return;
    }
    if (strcmp(fn, "DeleteFileA") == 0) {
        char ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c,0)), ud);
        stdcall_ret(c, 1, (unlink(ud) == 0) ? 1u : 0u); return;
    }
    if (strcmp(fn, "MoveFileA") == 0) {
        char src_ud[HM2_MAX_PATH], dst_ud[HM2_MAX_PATH];
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c,0)), src_ud);
        make_userdata_path(c, (const char *)(c->mem_base + arg32(c,1)), dst_ud);
        ensure_parent_dirs_posix(dst_ud);
        stdcall_ret(c, 2, (rename(src_ud, dst_ud) == 0) ? 1u : 0u); return;
    }
    if (strcmp(fn, "CopyFileA") == 0) {
        const char *gsrc = (const char *)(c->mem_base + arg32(c,0));
        const char *gdst = (const char *)(c->mem_base + arg32(c,1));
        char src_rel[HM2_MAX_PATH], src_path[HM2_MAX_PATH], dst_ud[HM2_MAX_PATH];
        normalize_rel_path(c, gsrc, src_rel);
        make_userdata_path(c, gsrc, src_path);
        if (!hm2_path_exists(src_path) && !hm2_vfs_resolve_read(c->vfs, src_rel, src_path, NULL)) {
            g_last_error = 2u; stdcall_ret(c, 3, 0u); return;
        }
        make_userdata_path(c, gdst, dst_ud);
        ensure_parent_dirs_posix(dst_ud);
        FILE *fs = fopen(src_path, "rb");
        FILE *fd = fs ? fopen(dst_ud, "wb") : NULL;
        bool ok = false;
        if (fs && fd) {
            uint8_t buf[8192]; size_t n;
            while ((n = fread(buf, 1, sizeof(buf), fs)) > 0) fwrite(buf, 1, n, fd);
            ok = true;
        }
        if (fs) fclose(fs);
        if (fd) fclose(fd);
        stdcall_ret(c, 3, ok ? 1u : 0u); return;
    }
    if (strcmp(fn, "GetFileAttributesA") == 0) {
        const char *gp = (const char *)(c->mem_base + arg32(c,0));
        char rel[HM2_MAX_PATH], path[HM2_MAX_PATH];
        normalize_rel_path(c, gp, rel);
        make_userdata_path(c, gp, path);
        if (!hm2_path_exists(path) && !hm2_vfs_resolve_read(c->vfs, rel, path, NULL)) {
            g_last_error = 2u; stdcall_ret(c, 1, 0xFFFFFFFFu); return;
        }
        stdcall_ret(c, 1, hm2_path_is_dir(path) ? 0x10u : 0x80u); return;
    }
    if (strcmp(fn, "SetFileAttributesA") == 0) { stdcall_ret(c, 2, 1u); return; }
    if (strcmp(fn, "GetDiskFreeSpaceExA") == 0) {
        if (arg32(c,1)) hm2_w64(c, arg32(c,1), 10ULL * 1024 * 1024 * 1024);
        if (arg32(c,2)) hm2_w64(c, arg32(c,2), 100ULL * 1024 * 1024 * 1024);
        if (arg32(c,3)) hm2_w64(c, arg32(c,3), 10ULL * 1024 * 1024 * 1024);
        stdcall_ret(c, 4, 1); return;
    }

    /* Timers & Sync */
    if (strcmp(fn, "QueryPerformanceFrequency") == 0) { if (arg32(c,0)) hm2_w64(c, arg32(c,0), hm2_qpc_freq()); stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "GetSystemTime") == 0 || strcmp(fn, "GetLocalTime") == 0) {
        uint32_t st32 = arg32(c,0);
        if (st32) {
            time_t t = time(NULL); struct tm *tmv = gmtime(&t);
            hm2_w16(c, st32+0, (uint16_t)(tmv->tm_year + 1900));
            hm2_w16(c, st32+2, (uint16_t)(tmv->tm_mon + 1));
            hm2_w16(c, st32+4, (uint16_t)tmv->tm_wday);
            hm2_w16(c, st32+6, (uint16_t)tmv->tm_mday);
            hm2_w16(c, st32+8, (uint16_t)tmv->tm_hour);
            hm2_w16(c, st32+10, (uint16_t)tmv->tm_min);
            hm2_w16(c, st32+12, (uint16_t)tmv->tm_sec);
            hm2_w16(c, st32+14, 0);
        }
        stdcall_ret(c, 1, 0); return;
    }
    if (strcmp(fn, "GetSystemTimeAsFileTime") == 0) {
        if (arg32(c,0)) {
            uint64_t ft = 132000000000000000ULL + (uint64_t)(emscripten_get_now() * 10000.0);
            hm2_w64(c, arg32(c,0), ft);
        }
        stdcall_ret(c, 1, 0); return;
    }
    if (strcmp(fn, "FileTimeToLocalFileTime") == 0 || strcmp(fn, "FileTimeToSystemTime") == 0) { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "FileTimeToDosDateTime") == 0 || strcmp(fn, "DosDateTimeToFileTime") == 0) { stdcall_ret(c, 3, 1); return; }
    if (strcmp(fn, "GetTimeZoneInformation") == 0) { if (arg32(c,0)) memset(c->mem_base + arg32(c,0), 0, 172); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "InitializeCriticalSection") == 0) { (void)get_or_init_cs(arg32(c,0)); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "DeleteCriticalSection") == 0)     { stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "CreateEventA") == 0)  { stdcall_ret(c, 4, alloc_event_handle(arg32(c,1) != 0, arg32(c,2) != 0)); return; }
    if (strcmp(fn, "SetEvent") == 0) {
        signal_event_handle(arg32(c, 0));
        stdcall_ret(c, 1, 1);
        if (c == g_main_cpu) step_coop_threads();
        return;
    }
    if (strcmp(fn, "ResetEvent") == 0) {
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        int hi = lookup_handle_idx(arg32(c, 0));
        if (hi >= 0) g_hdl_event_sig[hi] = false;
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
#endif
        stdcall_ret(c, 1, 1); return;
    }
    if (strcmp(fn, "CreateMutexA") == 0)  { stdcall_ret(c, 3, alloc_event_handle(false, true)); return; }
    if (strcmp(fn, "WaitForMultipleObjects") == 0) {
        if (c == g_main_cpu) hm2_webaudio_pump();
        uint32_t cnt = arg32(c, 0), arr = arg32(c, 1), ms = arg32(c, 3);
#if HM2_HAVE_PTHREADS
        uint32_t res = 0x102u;
        if (cnt > 0 && cnt <= 64 && arr) {
            uint32_t hdls[64];
            for (uint32_t i = 0; i < cnt; ++i) hdls[i] = hm2_r32(c, arr + i * 4u);
            struct timespec deadline;
            bool infinite = (ms == 0xFFFFFFFFu);
            if (!infinite && ms > 0) {
                clock_gettime(CLOCK_REALTIME, &deadline);
                deadline.tv_sec  += (time_t)(ms / 1000u);
                deadline.tv_nsec += (long)((ms % 1000u) * 1000000u);
                if (deadline.tv_nsec >= 1000000000L) {
                    deadline.tv_sec  += 1;
                    deadline.tv_nsec -= 1000000000L;
                }
            }
            pthread_mutex_lock(&g_ev_mtx);
            for (;;) {
                for (uint32_t i = 0; i < cnt; ++i) {
                    int hi = lookup_handle_idx(hdls[i]);
                    if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT && g_hdl_event_sig[hi]) {
                        if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                        res = i;
                        break;
                    }
                }
                if (res != 0x102u || ms == 0 || g_bridge_shutting_down) break;
                if (infinite) {
                    struct timespec step_ts;
                    clock_gettime(CLOCK_REALTIME, &step_ts);
                    step_ts.tv_nsec += 50000000L;
                    if (step_ts.tv_nsec >= 1000000000L) {
                        step_ts.tv_sec  += 1;
                        step_ts.tv_nsec -= 1000000000L;
                    }
                    pthread_cond_timedwait(&g_ev_cv, &g_ev_mtx, &step_ts);
                } else {
                    int rc = pthread_cond_timedwait(&g_ev_cv, &g_ev_mtx, &deadline);
                    if (rc == ETIMEDOUT) {
                        for (uint32_t i = 0; i < cnt; ++i) {
                            int hi = lookup_handle_idx(hdls[i]);
                            if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT && g_hdl_event_sig[hi]) {
                                if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                                res = i;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            pthread_mutex_unlock(&g_ev_mtx);
        } else {
            res = 0u;
        }
        stdcall_ret(c, 4, res);
        return;
#else
        if (c == g_main_cpu) step_coop_threads();
        uint32_t res = 0x102u;
        CoopThread *wt = (c != g_main_cpu) ? find_coop_by_cpu(c) : NULL;
        if (cnt > 0 && cnt <= 64 && arr) {
            for (uint32_t i = 0; i < cnt; ++i) {
                int hi = lookup_handle_idx(hm2_r32(c, arr + i * 4u));
                if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT && g_hdl_event_sig[hi]) {
                    if (!g_hdl_event_manual[hi]) g_hdl_event_sig[hi] = false;
                    res = i;
                    break;
                }
            }
        } else {
            res = 0u;
        }
        if (res != 0x102u) {
            if (wt) { wt->in_timed_wait = false; wt->wait_until_ms = 0.0; }
        } else if (wt && ms > 0) {
            if (ms == 0xFFFFFFFFu) {
                c->halted = true;
                return;
            }
            double now_ms = emscripten_get_now();
            if (!wt->in_timed_wait) {
                wt->in_timed_wait = true;
                wt->wait_until_ms = now_ms + (double)ms;
                c->halted = true;
                return;
            }
            if (now_ms < wt->wait_until_ms) {
                c->halted = true;
                return;
            }
            wt->in_timed_wait = false;
            wt->wait_until_ms = 0.0;
        }
        stdcall_ret(c, 4, res);
        return;
#endif
    }
    if (strcmp(fn, "CreateThread") == 0) {
        uint32_t start_va = arg32(c, 2), param32 = arg32(c, 3), flags = arg32(c, 4), ptid = arg32(c, 5);
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        int slot = -1;
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (!g_coop_threads[i].used || g_coop_threads[i].finished) { slot = i; break; }
        }
        if (slot < 0) {
#if HM2_HAVE_PTHREADS
            pthread_mutex_unlock(&g_ev_mtx);
#endif
            g_last_error = 164u; stdcall_ret(c, 6, 0u); return;
        }
        CoopThread *t = &g_coop_threads[slot];
        memset(t, 0, sizeof(*t));
        memset(g_tls_values[slot + 1], 0, sizeof(g_tls_values[slot + 1]));
        t->used     = true;
        t->active   = ((flags & 4u /* CREATE_SUSPENDED */) == 0);
        t->finished = false;
#if HM2_HAVE_PTHREADS
        t->suspended  = ((flags & 4u) != 0);
        t->terminated = false;
#endif
        t->handle   = alloc_event_handle(true, false);
        uint32_t tid      = (uint32_t)(0x100 + slot);
        uint32_t teb_va   = HM2_TEB32_VA + (uint32_t)(slot + 1) * 0x1000u;
        uint32_t stk_base = HM2_WORKER_STACK_BASE + (uint32_t)slot * 0x80000u;
        uint32_t stk_top  = stk_base + 0x80000u - 64u;
        t->cpu.mem_base   = c->mem_base;
        t->cpu.teb32_va   = teb_va;
        t->cpu.thread_id  = (int)tid;
        t->cpu.vfs        = c->vfs;
        t->cpu.cfg        = c->cfg;
        t->cpu.i18n       = c->i18n;
        t->cpu.fpu_cw     = 0x037Fu;
        memset(c->mem_base + teb_va, 0, 0x1000u);
        hm2_w32(c, teb_va + 0x00, 0xFFFFFFFFu);
        hm2_w32(c, teb_va + 0x04, stk_base + 0x80000u);
        hm2_w32(c, teb_va + 0x08, stk_base);
        hm2_w32(c, teb_va + 0x18, teb_va);
        hm2_w32(c, teb_va + 0x24, tid);
        t->cpu.esp = stk_top;
        t->cpu.ebp = stk_top;
        hm2_push32(&t->cpu, param32);
        hm2_push32(&t->cpu, g_coop_exit_va);
        t->cpu.eip = start_va;
        uint32_t ret_hdl = t->handle;
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
        if (pthread_create(&t->pt, NULL, worker_pthread_entry, t) == 0) {
            pthread_detach(t->pt);
        } else {
            pthread_mutex_lock(&g_ev_mtx);
            t->finished = true;
            t->active   = false;
            pthread_mutex_unlock(&g_ev_mtx);
        }
#endif
        if (ptid) hm2_w32(c, ptid, tid);
        stdcall_ret(c, 6, ret_hdl);
#if !HM2_HAVE_PTHREADS
        /* Give newly created thread an initial quantum immediately if not suspended */
        if (t->active && c == g_main_cpu) step_coop_threads();
#endif
        return;
    }
    if (strcmp(fn, "ResumeThread") == 0) {
        uint32_t h = arg32(c, 0);
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (g_coop_threads[i].used && g_coop_threads[i].handle == h) {
                g_coop_threads[i].active = true;
#if HM2_HAVE_PTHREADS
                g_coop_threads[i].suspended = false;
                pthread_cond_broadcast(&g_ev_cv);
#endif
                break;
            }
        }
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
#endif
        stdcall_ret(c, 1, 1u);
        if (c == g_main_cpu) step_coop_threads();
        return;
    }
    if (strcmp(fn, "SuspendThread") == 0) {
        uint32_t h = arg32(c, 0);
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (g_coop_threads[i].used && g_coop_threads[i].handle == h) {
                g_coop_threads[i].active = false;
#if HM2_HAVE_PTHREADS
                g_coop_threads[i].suspended = true;
#endif
                break;
            }
        }
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
#endif
        stdcall_ret(c, 1, 0u); return;
    }
    if (strcmp(fn, "TerminateThread") == 0) {
        uint32_t h = arg32(c, 0);
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (g_coop_threads[i].used && g_coop_threads[i].handle == h) {
                g_coop_threads[i].finished = true;
                g_coop_threads[i].active   = false;
#if HM2_HAVE_PTHREADS
                g_coop_threads[i].terminated = true;
                g_coop_threads[i].cpu.halted = true;
                pthread_cond_broadcast(&g_ev_cv);
#endif
                int hi = lookup_handle_idx(h);
                if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) g_hdl_event_sig[hi] = true;
                break;
            }
        }
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
#endif
        stdcall_ret(c, 2, 1u); return;
    }
    if (strcmp(fn, "GetExitCodeThread") == 0) {
        uint32_t h = arg32(c, 0), pcode = arg32(c, 1);
        uint32_t code = 0u;
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (g_coop_threads[i].used && g_coop_threads[i].handle == h) {
                code = g_coop_threads[i].finished ? 0u : 259u /* STILL_ACTIVE */;
                break;
            }
        }
        if (pcode) hm2_w32(c, pcode, code);
        stdcall_ret(c, 2, 1u); return;
    }
    if (strcmp(fn, "ExitThread") == 0 || strcmp(fn, "_CoopThreadExit") == 0) {
#if HM2_HAVE_PTHREADS
        pthread_mutex_lock(&g_ev_mtx);
#endif
        for (int i = 0; i < MAX_COOP_THREADS; ++i) {
            if (&g_coop_threads[i].cpu == c) {
                g_coop_threads[i].finished = true;
                g_coop_threads[i].active   = false;
                int hi = lookup_handle_idx(g_coop_threads[i].handle);
                if (hi >= 0 && g_hdl_kind[hi] == HK_EVENT) {
                    g_hdl_event_sig[hi] = true;
#if HM2_HAVE_PTHREADS
                    pthread_cond_broadcast(&g_ev_cv);
#endif
                }
                break;
            }
        }
#if HM2_HAVE_PTHREADS
        pthread_mutex_unlock(&g_ev_mtx);
#endif
        c->halted = true;
        return;
    }
    if (strcmp(fn, "GetCurrentProcess") == 0) { stdcall_ret(c, 0, 0x7FFFFFFFu); return; }
    if (strcmp(fn, "GetCurrentThread") == 0)  { stdcall_ret(c, 0, 0x7FFFFFFEu); return; }
    if (strcmp(fn, "GetCurrentThreadId") == 0){ stdcall_ret(c, 0, c->thread_id ? (uint32_t)c->thread_id : 1u); return; }
    if (strcmp(fn, "SetLastError") == 0)      { g_last_error = arg32(c, 0); stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "TlsAlloc") == 0) {
        uint32_t idx = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < MAX_TLS_SLOTS; ++i) {
            if (!g_tls_used[i]) {
                g_tls_used[i] = true;
                for (int ti = 0; ti <= MAX_COOP_THREADS; ++ti) g_tls_values[ti][i] = 0u;
                idx = i;
                break;
            }
        }
        stdcall_ret(c, 0, idx); return;
    }
    if (strcmp(fn, "TlsGetValue") == 0) {
        uint32_t idx = arg32(c, 0);
        g_last_error = 0u;
        uint32_t val = (idx < MAX_TLS_SLOTS) ? g_tls_values[get_tls_thread_idx(c)][idx] : 0u;
        stdcall_ret(c, 1, val); return;
    }
    if (strcmp(fn, "TlsSetValue") == 0) {
        uint32_t idx = arg32(c, 0), val = arg32(c, 1);
        if (idx < MAX_TLS_SLOTS) {
            g_tls_values[get_tls_thread_idx(c)][idx] = val;
            stdcall_ret(c, 2, 1u); return;
        }
        stdcall_ret(c, 2, 0u); return;
    }
    if (strcmp(fn, "TlsFree") == 0) {
        uint32_t idx = arg32(c, 0);
        if (idx < MAX_TLS_SLOTS) g_tls_used[idx] = false;
        stdcall_ret(c, 1, 1u); return;
    }
    if (strcmp(fn, "InterlockedIncrement") == 0) {
        uint32_t va = arg32(c, 0);
        uint32_t nv = va ? __atomic_add_fetch((uint32_t *)(c->mem_base + va), 1u, __ATOMIC_SEQ_CST) : 1u;
        stdcall_ret(c, 1, nv); return;
    }
    if (strcmp(fn, "InterlockedDecrement") == 0) {
        uint32_t va = arg32(c, 0);
        uint32_t nv = va ? __atomic_sub_fetch((uint32_t *)(c->mem_base + va), 1u, __ATOMIC_SEQ_CST) : 0u;
        stdcall_ret(c, 1, nv); return;
    }
    if (strcmp(fn, "InterlockedExchange") == 0) {
        uint32_t va = arg32(c, 0), nv = arg32(c, 1);
        uint32_t ov = va ? __atomic_exchange_n((uint32_t *)(c->mem_base + va), nv, __ATOMIC_SEQ_CST) : 0u;
        stdcall_ret(c, 2, ov); return;
    }
    if (strcmp(fn, "SetThreadPriority") == 0 || strcmp(fn, "SetThreadPriorityBoost") == 0) { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "DisableThreadLibraryCalls") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "FormatMessageA") == 0) { stdcall_ret(c, 7, 0); return; }
    if (strcmp(fn, "OutputDebugStringA") == 0 || strcmp(fn, "SetUnhandledExceptionFilter") == 0) { stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "UnhandledExceptionFilter") == 0) { stdcall_ret(c, 1, 1); return; }
    if (strcmp(fn, "SetConsoleCtrlHandler") == 0) { stdcall_ret(c, 2, 1); return; }
    if (strcmp(fn, "RtlUnwind") == 0) { stdcall_ret(c, 4, 0); return; }
    if (strcmp(fn, "ReadProcessMemory") == 0) {
        uint32_t src = arg32(c,1), dst = arg32(c,2), sz = arg32(c,3), prd = arg32(c,4);
        if (src && dst && sz) memcpy(c->mem_base + dst, c->mem_base + src, sz);
        if (prd) hm2_w32(c, prd, sz);
        stdcall_ret(c, 5, 1); return;
    }
    if (strcmp(fn, "GlobalAddAtomA") == 0)     { stdcall_ret(c, 1, atom_add((const char *)(c->mem_base + arg32(c,0)))); return; }
    if (strcmp(fn, "GlobalDeleteAtom") == 0)   { stdcall_ret(c, 1, atom_del((uint16_t)arg32(c,0))); return; }
    if (strcmp(fn, "GlobalGetAtomNameA") == 0) { stdcall_ret(c, 3, (uint32_t)atom_get((uint16_t)arg32(c,0), (char *)(c->mem_base + arg32(c,1)), (int)arg32(c,2))); return; }
    if (strcmp(fn, "ExitProcess") == 0)      { c->exit_code = (int)arg32(c,0); c->halted = true; stdcall_ret(c, 1, 0); return; }
    if (strcmp(fn, "TerminateProcess") == 0) { c->exit_code = (int)arg32(c,1); c->halted = true; stdcall_ret(c, 2, 1); return; }

    fprintf(stderr, "[HM2 WASM] Unhandled thunk: %s (ret=0x%08X arg0=0x%08X arg1=0x%08X arg2=0x%08X arg3=0x%08X)\n",
            thunk_name, hm2_r32(c, c->esp), arg32(c,0), arg32(c,1), arg32(c,2), arg32(c,3));
    trace_dump();
    c->halted = true;
}

#endif /* __EMSCRIPTEN__ */
