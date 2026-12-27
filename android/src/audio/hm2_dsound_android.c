/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_dsound_android.c — Native Android AAudio Low-Latency DirectSound8/DS3D/DSNotify Mixer
 *
 * Dynamically loads libaaudio.so (Android 8.1+ / API 27+, ideal for Android 13 MT6833P)
 * with zero compile-time SDK coupling, pins the audio callback thread to MediaTek's
 * Cortex-A55 LITTLE cores, uses ARM64 NEON + O(active) 64-bit voice bitmask mixing,
 * and gracefully falls back to monotonic-clock silent advancement on headless Linux tests.
 */
#include "hm2/hm2_dsound_webaudio.h"
#include "hm2/hm2_platform.h"
#include "hm2/hm2_mediatek_opt.h"
#include "hm2/hm2_mobile_mem.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define HM2_AUDIO_NEON 1
#else
#define HM2_AUDIO_NEON 0
#endif

/* ---- Minimal Android AAudio C ABI (dlopen("libaaudio.so")) ---- */
typedef int32_t aaudio_result_t;
typedef int32_t aaudio_format_t;
typedef int32_t aaudio_direction_t;
typedef int32_t aaudio_sharing_mode_t;
typedef int32_t aaudio_performance_mode_t;
typedef int32_t aaudio_data_callback_result_t;
typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
typedef struct AAudioStreamStruct        AAudioStream;

#define AAUDIO_OK                          0
#define AAUDIO_DIRECTION_OUTPUT            0
#define AAUDIO_FORMAT_PCM_I16              1
#define AAUDIO_FORMAT_PCM_FLOAT            2
#define AAUDIO_SHARING_MODE_SHARED         1
#define AAUDIO_PERFORMANCE_MODE_LOW_LATENCY 12
#define AAUDIO_CALLBACK_RESULT_CONTINUE    0
#define AAUDIO_CALLBACK_RESULT_STOP        1

typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(
    AAudioStream *stream, void *userData, void *audioData, int32_t numFrames);

typedef aaudio_result_t (*PFN_AAudio_createStreamBuilder)(AAudioStreamBuilder **builder);
typedef aaudio_result_t (*PFN_AAudioStreamBuilder_delete)(AAudioStreamBuilder *builder);
typedef void (*PFN_AAudioStreamBuilder_setDirection)(AAudioStreamBuilder *, aaudio_direction_t);
typedef void (*PFN_AAudioStreamBuilder_setSampleRate)(AAudioStreamBuilder *, int32_t);
typedef void (*PFN_AAudioStreamBuilder_setChannelCount)(AAudioStreamBuilder *, int32_t);
typedef void (*PFN_AAudioStreamBuilder_setFormat)(AAudioStreamBuilder *, aaudio_format_t);
typedef void (*PFN_AAudioStreamBuilder_setSharingMode)(AAudioStreamBuilder *, aaudio_sharing_mode_t);
typedef void (*PFN_AAudioStreamBuilder_setPerformanceMode)(AAudioStreamBuilder *, aaudio_performance_mode_t);
typedef void (*PFN_AAudioStreamBuilder_setFramesPerDataCallback)(AAudioStreamBuilder *, int32_t);
typedef void (*PFN_AAudioStreamBuilder_setDataCallback)(AAudioStreamBuilder *, AAudioStream_dataCallback, void *);
typedef aaudio_result_t (*PFN_AAudioStreamBuilder_openStream)(AAudioStreamBuilder *, AAudioStream **);
typedef aaudio_result_t (*PFN_AAudioStream_requestStart)(AAudioStream *);
typedef aaudio_result_t (*PFN_AAudioStream_requestStop)(AAudioStream *);
typedef aaudio_result_t (*PFN_AAudioStream_close)(AAudioStream *);
typedef int32_t (*PFN_AAudioStream_getSampleRate)(AAudioStream *);
typedef int32_t (*PFN_AAudioStream_getFramesPerBurst)(AAudioStream *);
typedef aaudio_result_t (*PFN_AAudioStream_setBufferSizeInFrames)(AAudioStream *, int32_t);

#define DS_MAX_SLOTS    2048
#define DS_MAX_NOTIFIES 16
#define DS_DEFAULT_RATE 48000

typedef struct DsSlot {
    bool     active;
    bool     playing;
    bool     looping;
    bool     is_3d;
    bool     mute_at_max;
    uint32_t shadow_va;
    uint32_t buf_bytes;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits;
    uint16_t block_align;
    double   play_sample_pos;
    int32_t  guest_vol_mb;
    float    cached_vol_gain;
    int32_t  pan_mb;
    float    pos[3];
    float    min_dist;
    float    max_dist;
    uint32_t mode_3d;
    int      notify_count;
    uint32_t notify_offsets[DS_MAX_NOTIFIES];
    uint32_t notify_events[DS_MAX_NOTIFIES];
} DsSlot;

static uint8_t            *g_arena_base = NULL;
static int                 g_master_vol_pct = 85;
static Hm2DsNotifyCallback g_notify_cb = NULL;
static DsSlot              g_slots[DS_MAX_SLOTS];
static uint64_t            g_playing_mask[DS_MAX_SLOTS / 64];
static float               g_lis_pos[3]   = { 0.0f, 0.0f, 0.0f };
static float               g_lis_front[3] = { 0.0f, 0.0f, 1.0f };
static float               g_lis_top[3]   = { 0.0f, 1.0f, 0.0f };
static float               g_lis_rolloff  = 1.0f;
static int                 g_host_srate   = DS_DEFAULT_RATE;
static Hm2Mutex            g_mix_mtx;
static bool                g_inited       = false;
static bool                g_cb_pinned    = false;
static uint64_t            g_last_pump_ms = 0;
static uint64_t            g_total_shadow_bytes = 0;

/* AAudio runtime handles */
static void         *g_aaudio_so = NULL;
static AAudioStream *g_aaudio_stream = NULL;
static PFN_AAudioStream_requestStop pfn_aaudio_stop = NULL;
static PFN_AAudioStream_close       pfn_aaudio_close = NULL;

static float mb_to_gain(int32_t mb) {
    if (mb <= -10000) return 0.0f;
    if (mb >= 0) return 1.0f;
    return powf(10.0f, (float)mb / 2000.0f);
}

static void compute_slot_gains(const DsSlot *s, float *out_l, float *out_r) {
    float master = (g_master_vol_pct <= 0) ? 0.0f : ((float)g_master_vol_pct / 100.0f);
    float gain = master * s->cached_vol_gain;
    float pan  = (float)s->pan_mb / 10000.0f;

    if (s->is_3d && s->mode_3d != 2u && gain > 0.0f) {
        float dx = isfinite(s->pos[0]) ? s->pos[0] : 0.0f;
        float dy = isfinite(s->pos[1]) ? s->pos[1] : 0.0f;
        float dz = isfinite(s->pos[2]) ? s->pos[2] : 0.0f;
        if (s->mode_3d == 0u) {
            if (isfinite(g_lis_pos[0])) dx -= g_lis_pos[0];
            if (isfinite(g_lis_pos[1])) dy -= g_lis_pos[1];
            if (isfinite(g_lis_pos[2])) dz -= g_lis_pos[2];
        }
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        float min_d = (isfinite(s->min_dist) && s->min_dist > 0.001f) ? s->min_dist : 1.0f;
        float max_d = (isfinite(s->max_dist) && s->max_dist > min_d) ? s->max_dist : (min_d * 10000.0f);
        float roll  = (isfinite(g_lis_rolloff) && g_lis_rolloff >= 0.0f) ? g_lis_rolloff : 1.0f;

        if (s->mute_at_max && dist >= max_d) {
            gain = 0.0f;
        } else {
            if (dist > min_d && roll > 0.0f) {
                float d_clamp = (dist > max_d) ? max_d : dist;
                float eff = min_d + (d_clamp - min_d) * roll;
                if (eff > 0.0001f) gain *= (min_d / eff);
            }
            if (dist > 0.0001f && isfinite(g_lis_front[0]) && isfinite(g_lis_top[0])) {
                float rx = g_lis_top[1] * g_lis_front[2] - g_lis_top[2] * g_lis_front[1];
                float ry = g_lis_top[2] * g_lis_front[0] - g_lis_top[0] * g_lis_front[2];
                float rz = g_lis_top[0] * g_lis_front[1] - g_lis_top[1] * g_lis_front[0];
                float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
                if (isfinite(rlen) && rlen > 0.0001f) {
                    pan = (dx * rx + dy * ry + dz * rz) / (dist * rlen);
                }
            }
        }
    }

    if (!isfinite(gain) || gain < 0.0f) gain = 0.0f;
    if (!isfinite(pan)) pan = 0.0f;
    if (pan < -1.0f) pan = -1.0f;
    if (pan >  1.0f) pan =  1.0f;
    *out_l = gain * ((pan > 0.0f) ? (1.0f - 0.7f * pan) : 1.0f);
    *out_r = gain * ((pan < 0.0f) ? (1.0f + 0.7f * pan) : 1.0f);
}

static inline float read_sample_norm(const uint8_t *pcm, uint32_t sample_idx, uint16_t ch, uint16_t channels, uint16_t bits) {
    uint32_t c = (ch < channels) ? ch : 0;
    if (bits == 8) {
        return ((float)pcm[sample_idx * channels + c] - 128.0f) / 128.0f;
    }
    const int16_t *s16 = (const int16_t *)pcm;
    return (float)s16[sample_idx * channels + c] * (1.0f / 32768.0f);
}

static void collect_notifies_crossed(DsSlot *s, uint32_t prev_byte, uint32_t new_byte, bool stopped,
                                     uint32_t *out_evs, int *io_count, int max_evs) {
    if (!g_notify_cb || s->notify_count <= 0) return;
    for (int i = 0; i < s->notify_count; ++i) {
        uint32_t off = s->notify_offsets[i];
        uint32_t ev  = s->notify_events[i];
        if (!ev) continue;
        bool fire = false;
        if (off == 0xFFFFFFFFu) {
            if (stopped) fire = true;
        } else if (new_byte >= prev_byte) {
            if (off >= prev_byte && off < new_byte) fire = true;
        } else {
            if (off >= prev_byte || off < new_byte) fire = true;
        }
        if (fire && *io_count < max_evs) {
            out_evs[(*io_count)++] = ev;
        }
    }
}

/* Real-time software mixer (stereo float interleaved) */
static void mix_interleaved_f32(float *out_lr, int num_frames) {
    if (!out_lr || num_frames <= 0) return;
    memset(out_lr, 0, (size_t)num_frames * 2u * sizeof(float));
    if (!g_arena_base) return;

    uint32_t fired_evs[64];
    int fired_count = 0;

    hm2_mutex_lock(&g_mix_mtx);
    for (uint32_t w = 0; w < (DS_MAX_SLOTS / 64); ++w) {
        uint64_t bits = g_playing_mask[w];
        while (bits) {
            uint32_t b = (uint32_t)__builtin_ctzll(bits);
            bits &= (bits - 1ULL);
            uint32_t idx = (w << 6) + b;
            if (idx == 0) continue;
            DsSlot *s = &g_slots[idx];
            if (!s->active || !s->playing || !s->shadow_va || s->buf_bytes < s->block_align) {
                g_playing_mask[w] &= ~(1ULL << b);
                continue;
            }

            uint32_t total_samples = s->buf_bytes / s->block_align;
            if (total_samples == 0) continue;

            float gl = 1.0f, gr = 1.0f;
            compute_slot_gains(s, &gl, &gr);
            double step = (double)s->sample_rate / (double)g_host_srate;
            const uint8_t *pcm = g_arena_base + s->shadow_va;

            double pos = s->play_sample_pos;
            uint32_t prev_byte = ((uint32_t)pos % total_samples) * s->block_align;
            bool stopped = false;

            /* Fast-path 1: Silent or distant 3D voice -> O(1) cursor advance */
            if (gl <= 0.0001f && gr <= 0.0001f) {
                pos += step * (double)num_frames;
                if (pos >= (double)total_samples) {
                    if (s->looping) {
                        pos = fmod(pos, (double)total_samples);
                    } else {
                        s->playing = false;
                        pos = 0.0;
                        g_playing_mask[w] &= ~(1ULL << b);
                        stopped = true;
                    }
                }
                s->play_sample_pos = pos;
                uint32_t new_byte = stopped ? s->buf_bytes : (((uint32_t)pos % total_samples) * s->block_align);
                collect_notifies_crossed(s, prev_byte, new_byte, stopped, fired_evs, &fired_count, 64);
                continue;
            }

            const bool looping = s->looping;
            const uint32_t last_s = total_samples - 1u;

            if (s->bits == 16 && s->channels == 1) {
                const int16_t * __restrict s16 = (const int16_t *)pcm;
                const float gls = gl * (1.0f / 32768.0f);
                const float grs = gr * (1.0f / 32768.0f);
                for (int f = 0; f < num_frames; ++f) {
                    uint32_t s0 = (uint32_t)pos;
                    if (__builtin_expect(s0 >= total_samples, 0)) {
                        if (looping) {
                            pos = fmod(pos, (double)total_samples);
                            s0 = (uint32_t)pos;
                        } else {
                            s->playing = false;
                            pos = 0.0;
                            g_playing_mask[w] &= ~(1ULL << b);
                            stopped = true;
                            break;
                        }
                    }
                    uint32_t s1 = (s0 < last_s) ? (s0 + 1u) : (looping ? 0u : s0);
                    float frac = (float)(pos - (double)s0);
                    float v0 = (float)s16[s0];
                    float sv = v0 + ((float)s16[s1] - v0) * frac;
                    out_lr[f * 2 + 0] += sv * gls;
                    out_lr[f * 2 + 1] += sv * grs;
                    pos += step;
                }
            } else if (s->bits == 16 && s->channels == 2) {
                const int16_t * __restrict s16 = (const int16_t *)pcm;
                const float gls = gl * (1.0f / 32768.0f);
                const float grs = gr * (1.0f / 32768.0f);
                for (int f = 0; f < num_frames; ++f) {
                    uint32_t s0 = (uint32_t)pos;
                    if (__builtin_expect(s0 >= total_samples, 0)) {
                        if (looping) {
                            pos = fmod(pos, (double)total_samples);
                            s0 = (uint32_t)pos;
                        } else {
                            s->playing = false;
                            pos = 0.0;
                            g_playing_mask[w] &= ~(1ULL << b);
                            stopped = true;
                            break;
                        }
                    }
                    uint32_t s1 = (s0 < last_s) ? (s0 + 1u) : (looping ? 0u : s0);
                    float frac = (float)(pos - (double)s0);
                    float l0 = (float)s16[s0 * 2u + 0u];
                    float r0 = (float)s16[s0 * 2u + 1u];
                    float sl = l0 + ((float)s16[s1 * 2u + 0u] - l0) * frac;
                    float sr = r0 + ((float)s16[s1 * 2u + 1u] - r0) * frac;
                    out_lr[f * 2 + 0] += sl * gls;
                    out_lr[f * 2 + 1] += sr * grs;
                    pos += step;
                }
            } else {
                for (int f = 0; f < num_frames; ++f) {
                    uint32_t s0 = (uint32_t)pos;
                    if (s0 >= total_samples) {
                        if (looping) {
                            pos = fmod(pos, (double)total_samples);
                            s0 = (uint32_t)pos;
                        } else {
                            s->playing = false;
                            pos = 0.0;
                            g_playing_mask[w] &= ~(1ULL << b);
                            stopped = true;
                            break;
                        }
                    }
                    float sl = read_sample_norm(pcm, s0, 0, s->channels, s->bits);
                    float sr = (s->channels >= 2) ? read_sample_norm(pcm, s0, 1, s->channels, s->bits) : sl;
                    out_lr[f * 2 + 0] += sl * gl;
                    out_lr[f * 2 + 1] += sr * gr;
                    pos += step;
                }
            }

            s->play_sample_pos = pos;
            uint32_t new_byte = stopped ? s->buf_bytes : (((uint32_t)pos % total_samples) * s->block_align);
            collect_notifies_crossed(s, prev_byte, new_byte, stopped, fired_evs, &fired_count, 64);
        }
    }
    hm2_mutex_unlock(&g_mix_mtx);

    /* Soft-clip output [-1.0, +1.0] using NEON when on ARM64 */
    int total_f = num_frames * 2;
    int i = 0;
#if HM2_AUDIO_NEON
    float32x4_t vmin = vdupq_n_f32(-1.0f);
    float32x4_t vmax = vdupq_n_f32(1.0f);
    for (; i + 4 <= total_f; i += 4) {
        float32x4_t v = vld1q_f32(&out_lr[i]);
        v = vminq_f32(vmaxq_f32(v, vmin), vmax);
        vst1q_f32(&out_lr[i], v);
    }
#endif
    for (; i < total_f; ++i) {
        if (out_lr[i] > 1.0f) out_lr[i] = 1.0f;
        else if (out_lr[i] < -1.0f) out_lr[i] = -1.0f;
    }

    for (int k = 0; k < fired_count; ++k) {
        if (g_notify_cb) g_notify_cb(fired_evs[k]);
    }
}

static aaudio_data_callback_result_t aaudio_callback(AAudioStream *stream, void *userData,
                                                     void *audioData, int32_t numFrames) {
    (void)stream; (void)userData;
    if (!g_cb_pinned) {
        g_cb_pinned = true;
        /* Keep real-time audio mixing on MediaTek's Cortex-A55 LITTLE cores */
        hm2_mtk_pin_little_cores();
    }
    if (!g_inited || !audioData || numFrames <= 0) {
        return AAUDIO_CALLBACK_RESULT_STOP;
    }
    mix_interleaved_f32((float *)audioData, numFrames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static bool try_init_aaudio(void) {
    g_aaudio_so = dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_aaudio_so) return false;

    PFN_AAudio_createStreamBuilder createBuilder = (PFN_AAudio_createStreamBuilder)dlsym(g_aaudio_so, "AAudio_createStreamBuilder");
    PFN_AAudioStreamBuilder_delete deleteBuilder = (PFN_AAudioStreamBuilder_delete)dlsym(g_aaudio_so, "AAudioStreamBuilder_delete");
    PFN_AAudioStreamBuilder_setDirection setDir  = (PFN_AAudioStreamBuilder_setDirection)dlsym(g_aaudio_so, "AAudioStreamBuilder_setDirection");
    PFN_AAudioStreamBuilder_setSampleRate setSr  = (PFN_AAudioStreamBuilder_setSampleRate)dlsym(g_aaudio_so, "AAudioStreamBuilder_setSampleRate");
    PFN_AAudioStreamBuilder_setChannelCount setCh = (PFN_AAudioStreamBuilder_setChannelCount)dlsym(g_aaudio_so, "AAudioStreamBuilder_setChannelCount");
    PFN_AAudioStreamBuilder_setFormat setFmt     = (PFN_AAudioStreamBuilder_setFormat)dlsym(g_aaudio_so, "AAudioStreamBuilder_setFormat");
    PFN_AAudioStreamBuilder_setSharingMode setSh = (PFN_AAudioStreamBuilder_setSharingMode)dlsym(g_aaudio_so, "AAudioStreamBuilder_setSharingMode");
    PFN_AAudioStreamBuilder_setPerformanceMode setPm = (PFN_AAudioStreamBuilder_setPerformanceMode)dlsym(g_aaudio_so, "AAudioStreamBuilder_setPerformanceMode");
    PFN_AAudioStreamBuilder_setDataCallback setCb = (PFN_AAudioStreamBuilder_setDataCallback)dlsym(g_aaudio_so, "AAudioStreamBuilder_setDataCallback");
    PFN_AAudioStreamBuilder_openStream openStream = (PFN_AAudioStreamBuilder_openStream)dlsym(g_aaudio_so, "AAudioStreamBuilder_openStream");
    PFN_AAudioStream_requestStart reqStart       = (PFN_AAudioStream_requestStart)dlsym(g_aaudio_so, "AAudioStream_requestStart");
    PFN_AAudioStream_getSampleRate getSr         = (PFN_AAudioStream_getSampleRate)dlsym(g_aaudio_so, "AAudioStream_getSampleRate");
    PFN_AAudioStream_getFramesPerBurst getBurst  = (PFN_AAudioStream_getFramesPerBurst)dlsym(g_aaudio_so, "AAudioStream_getFramesPerBurst");
    PFN_AAudioStream_setBufferSizeInFrames setBuf = (PFN_AAudioStream_setBufferSizeInFrames)dlsym(g_aaudio_so, "AAudioStream_setBufferSizeInFrames");
    pfn_aaudio_stop  = (PFN_AAudioStream_requestStop)dlsym(g_aaudio_so, "AAudioStream_requestStop");
    pfn_aaudio_close = (PFN_AAudioStream_close)dlsym(g_aaudio_so, "AAudioStream_close");

    if (!createBuilder || !deleteBuilder || !openStream || !reqStart || !setCb || !pfn_aaudio_close) {
        dlclose(g_aaudio_so);
        g_aaudio_so = NULL;
        return false;
    }

    AAudioStreamBuilder *builder = NULL;
    if (createBuilder(&builder) != AAUDIO_OK || !builder) {
        dlclose(g_aaudio_so);
        g_aaudio_so = NULL;
        return false;
    }

    if (setDir) setDir(builder, AAUDIO_DIRECTION_OUTPUT);
    if (setSr)  setSr(builder, DS_DEFAULT_RATE);
    if (setCh)  setCh(builder, 2);
    if (setFmt) setFmt(builder, AAUDIO_FORMAT_PCM_FLOAT);
    if (setSh)  setSh(builder, AAUDIO_SHARING_MODE_SHARED);
    if (setPm)  setPm(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    setCb(builder, aaudio_callback, NULL);

    aaudio_result_t rc = openStream(builder, &g_aaudio_stream);
    deleteBuilder(builder);
    if (rc != AAUDIO_OK || !g_aaudio_stream) {
        g_aaudio_stream = NULL;
        dlclose(g_aaudio_so);
        g_aaudio_so = NULL;
        return false;
    }

    if (getSr) {
        int32_t actual = getSr(g_aaudio_stream);
        if (actual >= 8000 && actual <= 192000) g_host_srate = actual;
    }
    if (getBurst && setBuf) {
        int32_t burst = getBurst(g_aaudio_stream);
        if (burst > 0) setBuf(g_aaudio_stream, burst * 2); /* Double-buffered low-latency ring */
    }
    if (reqStart(g_aaudio_stream) != AAUDIO_OK) {
        pfn_aaudio_close(g_aaudio_stream);
        g_aaudio_stream = NULL;
        dlclose(g_aaudio_so);
        g_aaudio_so = NULL;
        return false;
    }

    printf("[HM2 AUDIO] Android AAudio active (%d Hz stereo float, LITTLE-core pinned, NEON=%d)\n",
           g_host_srate, HM2_AUDIO_NEON);
    return true;
}

void hm2_webaudio_init(uint8_t *arena_base, int master_volume_pct, Hm2DsNotifyCallback on_notify) {
    if (g_inited) return;
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_playing_mask, 0, sizeof(g_playing_mask));
    hm2_mutex_init(&g_mix_mtx);
    g_arena_base = arena_base;
    g_master_vol_pct = master_volume_pct;
    g_notify_cb = on_notify;
    g_host_srate = DS_DEFAULT_RATE;
    g_cb_pinned = false;
    g_last_pump_ms = hm2_time_ms();
    g_total_shadow_bytes = 0;
    g_inited = true;

    if (!try_init_aaudio()) {
        printf("[HM2 AUDIO] AAudio unavailable (host/headless mode) -> monotonic clock fallback active\n");
    }
}

void hm2_webaudio_shutdown(void) {
    if (!g_inited) return;
    g_inited = false;
    if (g_aaudio_stream) {
        if (pfn_aaudio_stop)  pfn_aaudio_stop(g_aaudio_stream);
        if (pfn_aaudio_close) pfn_aaudio_close(g_aaudio_stream);
        g_aaudio_stream = NULL;
    }
    if (g_aaudio_so) {
        dlclose(g_aaudio_so);
        g_aaudio_so = NULL;
    }
    hm2_mutex_destroy(&g_mix_mtx);
    g_arena_base = NULL;
    g_notify_cb = NULL;
}

void hm2_webaudio_set_master_volume(int master_volume_pct) {
    if (master_volume_pct < 0) master_volume_pct = 0;
    if (master_volume_pct > 100) master_volume_pct = 100;
    g_master_vol_pct = master_volume_pct;
}

void hm2_webaudio_pump(void) {
    /* When real AAudio hardware stream is running, callback advances playback automatically! */
    if (!g_inited || g_aaudio_stream != NULL) return;

    /* Headless/desktop fallback: advance cursors & fire DirectSoundNotify events monotonically */
    uint64_t now = hm2_time_ms();
    uint64_t dt_ms = (now > g_last_pump_ms) ? (now - g_last_pump_ms) : 0;
    if (dt_ms == 0) return;
    if (dt_ms > 50) dt_ms = 50;
    g_last_pump_ms = now;

    int frames = (int)((dt_ms * (uint64_t)g_host_srate) / 1000ULL);
    if (frames <= 0) return;
    if (frames > 2048) frames = 2048;
    float dummy[2048 * 2];
    mix_interleaved_f32(dummy, frames);
}

void hm2_webaudio_create_slot(uint32_t slot, uint32_t shadow_va, uint32_t buf_bytes,
                              uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample,
                              bool is_3d, bool mute_at_max_dist) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    if (s->active && g_total_shadow_bytes >= s->buf_bytes) g_total_shadow_bytes -= s->buf_bytes;
    memset(s, 0, sizeof(*s));
    s->active          = true;
    s->shadow_va       = shadow_va;
    s->buf_bytes       = buf_bytes;
    s->sample_rate     = sample_rate ? sample_rate : 22050u;
    s->channels        = channels ? channels : 1u;
    s->bits            = (bits_per_sample == 8) ? 8u : 16u;
    s->block_align     = (uint16_t)(s->channels * (s->bits / 8u));
    if (s->block_align == 0) s->block_align = 2;
    s->is_3d           = is_3d;
    s->mute_at_max     = mute_at_max_dist;
    s->cached_vol_gain = 1.0f;
    s->min_dist        = 1.0f;
    s->max_dist        = 10000.0f;
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63));
    g_total_shadow_bytes += buf_bytes;
    hm2_mobile_mem_set_partition_bytes(HM2_PART_AUDIO_STREAM, g_total_shadow_bytes);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_dup_slot(uint32_t dst_slot, uint32_t src_slot, uint32_t dst_shadow_va) {
    if (!g_inited || dst_slot == 0 || dst_slot >= DS_MAX_SLOTS || src_slot == 0 || src_slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *src = &g_slots[src_slot];
    DsSlot *dst = &g_slots[dst_slot];
    *dst = *src;
    dst->shadow_va = dst_shadow_va ? dst_shadow_va : src->shadow_va;
    dst->playing = false;
    dst->play_sample_pos = 0.0;
    dst->notify_count = 0;
    g_playing_mask[dst_slot >> 6] &= ~(1ULL << (dst_slot & 63));
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_release_slot(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    if (s->active) {
        if (g_total_shadow_bytes >= s->buf_bytes) g_total_shadow_bytes -= s->buf_bytes;
        else g_total_shadow_bytes = 0;
        hm2_mobile_mem_set_partition_bytes(HM2_PART_AUDIO_STREAM, g_total_shadow_bytes);
    }
    memset(s, 0, sizeof(*s));
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63));
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_play(uint32_t slot, bool looping) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    if (s->active) {
        s->playing = true;
        s->looping = looping;
        g_playing_mask[slot >> 6] |= (1ULL << (slot & 63));
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_stop(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].playing = false;
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63));
    hm2_mutex_unlock(&g_mix_mtx);
}

bool hm2_webaudio_is_playing(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return false;
    return g_slots[slot].active && g_slots[slot].playing;
}

bool hm2_webaudio_is_looping(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return false;
    return g_slots[slot].active && g_slots[slot].looping;
}

uint32_t hm2_webaudio_get_freq(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return 22050u;
    return g_slots[slot].sample_rate ? g_slots[slot].sample_rate : 22050u;
}

void hm2_webaudio_get_format(uint32_t slot, uint32_t *out_srate, uint16_t *out_ch, uint16_t *out_bits) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    DsSlot *s = &g_slots[slot];
    if (out_srate) *out_srate = s->sample_rate ? s->sample_rate : 22050u;
    if (out_ch)    *out_ch    = s->channels ? s->channels : 1u;
    if (out_bits)  *out_bits  = s->bits ? s->bits : 16u;
}

void hm2_webaudio_get_pos(uint32_t slot, uint32_t *out_play, uint32_t *out_write) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) {
        if (out_play) *out_play = 0;
        if (out_write) *out_write = 0;
        return;
    }
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    uint32_t play_b = 0;
    if (s->active && s->buf_bytes > 0 && s->block_align > 0) {
        uint32_t total_s = s->buf_bytes / s->block_align;
        if (total_s > 0) {
            play_b = ((uint32_t)s->play_sample_pos % total_s) * s->block_align;
        }
    }
    uint32_t lead = (s->buf_bytes > 4096u) ? 2048u : (s->buf_bytes / 4u);
    uint32_t write_b = s->buf_bytes ? ((play_b + lead) % s->buf_bytes) : 0u;
    hm2_mutex_unlock(&g_mix_mtx);
    if (out_play)  *out_play  = play_b;
    if (out_write) *out_write = write_b;
}

void hm2_webaudio_set_pos(uint32_t slot, uint32_t byte_pos) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    if (s->active && s->block_align > 0 && s->buf_bytes > 0) {
        s->play_sample_pos = (double)((byte_pos % s->buf_bytes) / s->block_align);
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_volume(uint32_t slot, int32_t guest_vol_mb) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].guest_vol_mb    = guest_vol_mb;
    g_slots[slot].cached_vol_gain = mb_to_gain(guest_vol_mb);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_pan(uint32_t slot, int32_t pan_mb) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].pan_mb = pan_mb;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_freq(uint32_t slot, uint32_t freq_hz) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS || freq_hz < 100u || freq_hz > 200000u) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].sample_rate = freq_hz;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_notify(uint32_t slot, int count, const uint32_t *offsets, const uint32_t *event_hdls) {
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    if (count < 0) count = 0;
    if (count > DS_MAX_NOTIFIES) count = DS_MAX_NOTIFIES;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    s->notify_count = count;
    for (int i = 0; i < count; ++i) {
        s->notify_offsets[i] = offsets ? offsets[i] : 0u;
        s->notify_events[i]  = event_hdls ? event_hdls[i] : 0u;
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_3d_params(uint32_t slot, float px, float py, float pz,
                                float min_dist, float max_dist, uint32_t mode_3d, bool apply_now) {
    (void)apply_now;
    if (!g_inited || slot == 0 || slot >= DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsSlot *s = &g_slots[slot];
    s->pos[0]   = px; s->pos[1] = py; s->pos[2] = pz;
    s->min_dist = min_dist;
    s->max_dist = max_dist;
    s->mode_3d  = mode_3d;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_listener(float px, float py, float pz,
                               float fx, float fy, float fz,
                               float tx, float ty, float tz,
                               float rolloff, bool apply_now) {
    (void)apply_now;
    hm2_mutex_lock(&g_mix_mtx);
    g_lis_pos[0] = px; g_lis_pos[1] = py; g_lis_pos[2] = pz;
    g_lis_front[0] = fx; g_lis_front[1] = fy; g_lis_front[2] = fz;
    g_lis_top[0] = tx; g_lis_top[1] = ty; g_lis_top[2] = tz;
    g_lis_rolloff = rolloff;
    hm2_mutex_unlock(&g_mix_mtx);
}
