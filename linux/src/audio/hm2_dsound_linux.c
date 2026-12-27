/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_dsound_linux.c — Native Linux SDL2 Audio Software Mixer for DirectSound8 / DS3D / DSNotify
 *
 * Implements the hm2_webaudio_* interface using SDL2's audio callback (PipeWire/PulseAudio/ALSA)
 * with graceful monotonic-clock fallback when running headless.
 */
#if defined(__linux__) && !defined(__EMSCRIPTEN__)

#include "hm2/hm2_dsound_webaudio.h"
#include "hm2/hm2_sdl2_dyn.h"
#include "hm2/hm2_platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HM2_DS_MAX_SLOTS   2048
#define HM2_DS_MAX_NOTIFY  16
#define HM2_MIX_RATE       44100

typedef struct DsLinuxSlot {
    bool     active;
    uint32_t shadow_va;
    uint32_t buf_bytes;
    uint32_t sample_rate;
    uint32_t freq_hz;
    uint16_t channels;
    uint16_t bits_per_sample;
    bool     is_3d;
    bool     mute_at_max_dist;

    bool     playing;
    bool     looping;
    double   play_frame;     /* fractional sample-frame position */
    uint32_t prev_byte_pos;

    int32_t  vol_mb;         /* -10000..0 */
    int32_t  pan_mb;         /* -10000..+10000 */
    float    gain_l;
    float    gain_r;

    /* 3D spatialization */
    float    px, py, pz;
    float    min_dist, max_dist;
    uint32_t mode_3d;        /* 0=normal, 1=head-relative, 2=disabled */

    /* DirectSoundNotify */
    int      notify_count;
    uint32_t notify_offs[HM2_DS_MAX_NOTIFY];
    uint32_t notify_evs[HM2_DS_MAX_NOTIFY];
} DsLinuxSlot;

static DsLinuxSlot         g_slots[HM2_DS_MAX_SLOTS];
static uint8_t            *g_arena_base = NULL;
static float               g_master_gain = 0.85f;
static Hm2DsNotifyCallback g_on_notify = NULL;
static uint32_t            g_audio_dev = 0;
static Hm2Mutex            g_mix_mtx;
static bool                g_inited = false;
static uint64_t            g_last_pump_ns = 0;

/* Listener state */
static float g_lis_pos[3]   = { 0.0f, 0.0f, 0.0f };
static float g_lis_front[3] = { 0.0f, 0.0f, 1.0f };
static float g_lis_top[3]   = { 0.0f, 1.0f, 0.0f };
static float g_lis_rolloff  = 1.0f;

/* Pending notify events raised by mixer thread, flushed on main/pump thread */
#define PENDING_EV_CAP 256
static uint32_t g_pending_evs[PENDING_EV_CAP];
static int      g_pending_ev_cnt = 0;

static void push_pending_ev_locked(uint32_t ev) {
    if (ev && g_pending_ev_cnt < PENDING_EV_CAP) {
        g_pending_evs[g_pending_ev_cnt++] = ev;
    }
}

static float mb_to_gain(int32_t mb) {
    if (mb <= -10000) return 0.0f;
    if (mb >= 0) return 1.0f;
    return powf(10.0f, (float)mb / 2000.0f);
}

static void recompute_slot_gains(DsLinuxSlot *s) {
    float g = mb_to_gain(s->vol_mb) * g_master_gain;
    float pan = 0.0f; /* -1 (left) .. +1 (right) */

    if (s->is_3d && s->mode_3d != 2u) {
        float dx = (s->mode_3d == 1u) ? s->px : (s->px - g_lis_pos[0]);
        float dy = (s->mode_3d == 1u) ? s->py : (s->py - g_lis_pos[1]);
        float dz = (s->mode_3d == 1u) ? s->pz : (s->pz - g_lis_pos[2]);
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        float min_d = (s->min_dist > 0.01f) ? s->min_dist : 1.0f;
        float max_d = (s->max_dist > min_d) ? s->max_dist : 10000.0f;
        if (dist >= max_d && s->mute_at_max_dist) {
            g = 0.0f;
        } else if (dist > min_d) {
            float eff = (dist > max_d) ? max_d : dist;
            float att = min_d / (min_d + g_lis_rolloff * (eff - min_d));
            g *= att;
        }
        /* Compute right vector = cross(top, front) in left-handed DirectSound coords */
        float rx = g_lis_top[1] * g_lis_front[2] - g_lis_top[2] * g_lis_front[1];
        float ry = g_lis_top[2] * g_lis_front[0] - g_lis_top[0] * g_lis_front[2];
        float rz = g_lis_top[0] * g_lis_front[1] - g_lis_top[1] * g_lis_front[0];
        float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
        if (dist > 0.001f && rlen > 0.001f) {
            pan = (dx * rx + dy * ry + dz * rz) / (dist * rlen);
            if (pan < -1.0f) pan = -1.0f;
            if (pan >  1.0f) pan =  1.0f;
        }
    } else if (s->pan_mb != 0) {
        pan = (float)s->pan_mb / 10000.0f;
        if (pan < -1.0f) pan = -1.0f;
        if (pan >  1.0f) pan =  1.0f;
    }

    s->gain_l = g * (pan > 0.0f ? (1.0f - pan * 0.7f) : 1.0f);
    s->gain_r = g * (pan < 0.0f ? (1.0f + pan * 0.7f) : 1.0f);
}

static void check_notify_crossed(DsLinuxSlot *s, uint32_t old_b, uint32_t new_b, bool wrapped, bool stopped) {
    if (s->notify_count <= 0) return;
    for (int i = 0; i < s->notify_count; ++i) {
        uint32_t off = s->notify_offs[i];
        if (off == 0xFFFFFFFFu) {
            if (stopped) push_pending_ev_locked(s->notify_evs[i]);
        } else if (!wrapped) {
            if (old_b <= off && new_b > off) push_pending_ev_locked(s->notify_evs[i]);
        } else {
            if (old_b <= off || new_b > off) push_pending_ev_locked(s->notify_evs[i]);
        }
    }
}

static void advance_and_mix(int16_t *out_stereo, int frames, bool write_audio) {
    float mix_buf[2048 * 2];
    if (frames > 2048) frames = 2048;
    if (write_audio) memset(mix_buf, 0, (size_t)frames * 2u * sizeof(float));

    hm2_mutex_lock(&g_mix_mtx);
    for (int i = 1; i < HM2_DS_MAX_SLOTS; ++i) {
        DsLinuxSlot *s = &g_slots[i];
        if (!s->active || !s->playing || !s->buf_bytes || !s->shadow_va) continue;

        uint32_t bytes_per_frame = (uint32_t)(s->channels * (s->bits_per_sample / 8u));
        if (bytes_per_frame == 0) continue;
        uint32_t total_frames = s->buf_bytes / bytes_per_frame;
        if (total_frames == 0) continue;

        double step = (double)(s->freq_hz ? s->freq_hz : s->sample_rate) / (double)HM2_MIX_RATE;
        uint32_t old_byte_pos = s->prev_byte_pos;
        bool wrapped = false;
        bool stopped = false;

        const uint8_t *pcm = g_arena_base ? (g_arena_base + s->shadow_va) : NULL;
        bool audible = write_audio && pcm && (s->gain_l > 0.0005f || s->gain_r > 0.0005f);

        for (int f = 0; f < frames; ++f) {
            uint32_t idx = (uint32_t)s->play_frame;
            if (idx >= total_frames) {
                if (s->looping) {
                    s->play_frame = fmod(s->play_frame, (double)total_frames);
                    idx = (uint32_t)s->play_frame;
                    wrapped = true;
                } else {
                    s->playing = false;
                    s->play_frame = 0.0;
                    stopped = true;
                    break;
                }
            }

            if (audible) {
                float sl = 0.0f, sr = 0.0f;
                const uint8_t *p = pcm + idx * bytes_per_frame;
                if (s->bits_per_sample == 16) {
                    int16_t l16;
                    memcpy(&l16, p, 2);
                    sl = (float)l16 * (1.0f / 32768.0f);
                    if (s->channels >= 2) {
                        int16_t r16;
                        memcpy(&r16, p + 2, 2);
                        sr = (float)r16 * (1.0f / 32768.0f);
                    } else {
                        sr = sl;
                    }
                } else {
                    sl = ((float)p[0] - 128.0f) * (1.0f / 128.0f);
                    sr = (s->channels >= 2) ? (((float)p[1] - 128.0f) * (1.0f / 128.0f)) : sl;
                }
                mix_buf[f * 2 + 0] += sl * s->gain_l;
                mix_buf[f * 2 + 1] += sr * s->gain_r;
            }

            s->play_frame += step;
        }

        uint32_t new_frame = (uint32_t)s->play_frame;
        if (new_frame >= total_frames) {
            if (s->looping) {
                s->play_frame = fmod(s->play_frame, (double)total_frames);
                new_frame = (uint32_t)s->play_frame;
                wrapped = true;
            } else {
                s->playing = false;
                s->play_frame = 0.0;
                new_frame = 0;
                stopped = true;
            }
        }
        uint32_t new_byte_pos = new_frame * bytes_per_frame;
        check_notify_crossed(s, old_byte_pos, new_byte_pos, wrapped, stopped);
        s->prev_byte_pos = new_byte_pos;
    }
    hm2_mutex_unlock(&g_mix_mtx);

    if (write_audio && out_stereo) {
        for (int i = 0; i < frames * 2; ++i) {
            float v = mix_buf[i];
            if (v >  1.0f) v =  1.0f;
            if (v < -1.0f) v = -1.0f;
            out_stereo[i] = (int16_t)(v * 32767.0f);
        }
    }
}

static void sdl_audio_callback(void *userdata, uint8_t *stream, int len) {
    (void)userdata;
    int frames = len / 4; /* stereo S16 = 4 bytes/frame */
    int16_t *out = (int16_t *)stream;
    while (frames > 0) {
        int chunk = (frames > 2048) ? 2048 : frames;
        advance_and_mix(out, chunk, true);
        out += chunk * 2;
        frames -= chunk;
    }
}

void hm2_webaudio_init(uint8_t *arena_base, int master_volume_pct, Hm2DsNotifyCallback on_notify) {
    if (g_inited) return;
    hm2_mutex_init(&g_mix_mtx);
    memset(g_slots, 0, sizeof(g_slots));
    g_arena_base  = arena_base;
    g_on_notify   = on_notify;
    g_pending_ev_cnt = 0;
    g_last_pump_ns = hm2_qpc_now();
    hm2_webaudio_set_master_volume(master_volume_pct);

    if (g_hm2_sdl.OpenAudioDevice) {
        Hm2SdlAudioSpec want, have;
        memset(&want, 0, sizeof(want));
        memset(&have, 0, sizeof(have));
        want.freq     = HM2_MIX_RATE;
        want.format   = HM2_AUDIO_S16LSB;
        want.channels = 2;
        want.samples  = 1024;
        want.callback = sdl_audio_callback;
        g_audio_dev = g_hm2_sdl.OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (g_audio_dev != 0) {
            g_hm2_sdl.PauseAudioDevice(g_audio_dev, 0);
            printf("[HM2 LINUX] SDL2 Audio Mixer ready (%d Hz, %d ch, %u samples)\n",
                   have.freq, have.channels, have.samples);
        } else {
            fprintf(stderr, "[HM2 LINUX] Audio device unavailable (%s) — running with silent clock fallback\n",
                    g_hm2_sdl.GetError ? g_hm2_sdl.GetError() : "?");
        }
    }
    g_inited = true;
}

void hm2_webaudio_shutdown(void) {
    if (!g_inited) return;
    if (g_audio_dev != 0 && g_hm2_sdl.CloseAudioDevice) {
        g_hm2_sdl.CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
    }
    hm2_mutex_destroy(&g_mix_mtx);
    g_inited = false;
}

void hm2_webaudio_set_master_volume(int master_volume_pct) {
    if (master_volume_pct < 0) master_volume_pct = 0;
    if (master_volume_pct > 100) master_volume_pct = 100;
    g_master_gain = (float)master_volume_pct / 100.0f;
    if (!g_inited) return;
    hm2_mutex_lock(&g_mix_mtx);
    for (int i = 1; i < HM2_DS_MAX_SLOTS; ++i) {
        if (g_slots[i].active) recompute_slot_gains(&g_slots[i]);
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_pump(void) {
    if (!g_inited) return;
    /* Headless fallback: advance cursors using monotonic clock if no audio device opened */
    if (g_audio_dev == 0) {
        uint64_t now = hm2_qpc_now();
        double dt = (double)(now - g_last_pump_ns) * 1e-9;
        g_last_pump_ns = now;
        if (dt > 0.0 && dt < 0.25) {
            int frames = (int)(dt * (double)HM2_MIX_RATE);
            if (frames > 0) advance_and_mix(NULL, frames, false);
        }
    }

    uint32_t local_evs[PENDING_EV_CAP];
    int cnt = 0;
    hm2_mutex_lock(&g_mix_mtx);
    cnt = g_pending_ev_cnt;
    if (cnt > 0) {
        memcpy(local_evs, g_pending_evs, (size_t)cnt * sizeof(uint32_t));
        g_pending_ev_cnt = 0;
    }
    hm2_mutex_unlock(&g_mix_mtx);

    if (g_on_notify) {
        for (int i = 0; i < cnt; ++i) g_on_notify(local_evs[i]);
    }
}

void hm2_webaudio_create_slot(uint32_t slot, uint32_t shadow_va, uint32_t buf_bytes,
                              uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample,
                              bool is_3d, bool mute_at_max_dist) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsLinuxSlot *s = &g_slots[slot];
    memset(s, 0, sizeof(*s));
    s->active           = true;
    s->shadow_va        = shadow_va;
    s->buf_bytes        = buf_bytes;
    s->sample_rate      = sample_rate ? sample_rate : 22050u;
    s->freq_hz          = s->sample_rate;
    s->channels         = channels ? channels : 1u;
    s->bits_per_sample  = (bits_per_sample == 8) ? 8u : 16u;
    s->is_3d            = is_3d;
    s->mute_at_max_dist = mute_at_max_dist;
    s->min_dist         = 1.0f;
    s->max_dist         = 10000.0f;
    recompute_slot_gains(s);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_dup_slot(uint32_t dst_slot, uint32_t src_slot, uint32_t dst_shadow_va) {
    if (!g_inited || dst_slot == 0 || dst_slot >= HM2_DS_MAX_SLOTS || src_slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[dst_slot] = g_slots[src_slot];
    g_slots[dst_slot].shadow_va     = dst_shadow_va;
    g_slots[dst_slot].playing       = false;
    g_slots[dst_slot].play_frame    = 0.0;
    g_slots[dst_slot].prev_byte_pos = 0;
    g_slots[dst_slot].notify_count  = 0;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_release_slot(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].active  = false;
    g_slots[slot].playing = false;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_play(uint32_t slot, bool looping) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    if (g_slots[slot].active) {
        g_slots[slot].playing = true;
        g_slots[slot].looping = looping;
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_stop(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].playing = false;
    hm2_mutex_unlock(&g_mix_mtx);
}

bool hm2_webaudio_is_playing(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return false;
    return g_slots[slot].playing;
}

bool hm2_webaudio_is_looping(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return false;
    return g_slots[slot].looping;
}

uint32_t hm2_webaudio_get_freq(uint32_t slot) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return 22050u;
    return g_slots[slot].freq_hz ? g_slots[slot].freq_hz : 22050u;
}

void hm2_webaudio_get_format(uint32_t slot, uint32_t *out_srate, uint16_t *out_ch, uint16_t *out_bits) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) {
        if (out_srate) *out_srate = 22050u;
        if (out_ch)    *out_ch    = 1u;
        if (out_bits)  *out_bits  = 16u;
        return;
    }
    if (out_srate) *out_srate = g_slots[slot].sample_rate;
    if (out_ch)    *out_ch    = g_slots[slot].channels;
    if (out_bits)  *out_bits  = g_slots[slot].bits_per_sample;
}

void hm2_webaudio_get_pos(uint32_t slot, uint32_t *out_play, uint32_t *out_write) {
    uint32_t p = 0, w = 0;
    if (g_inited && slot > 0 && slot < HM2_DS_MAX_SLOTS && g_slots[slot].active) {
        hm2_mutex_lock(&g_mix_mtx);
        DsLinuxSlot *s = &g_slots[slot];
        uint32_t bpf = (uint32_t)(s->channels * (s->bits_per_sample / 8u));
        p = (uint32_t)s->play_frame * bpf;
        if (s->buf_bytes) {
            p %= s->buf_bytes;
            w = (p + 2048u) % s->buf_bytes;
        }
        hm2_mutex_unlock(&g_mix_mtx);
    }
    if (out_play)  *out_play  = p;
    if (out_write) *out_write = w;
}

void hm2_webaudio_set_pos(uint32_t slot, uint32_t byte_pos) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsLinuxSlot *s = &g_slots[slot];
    uint32_t bpf = (uint32_t)(s->channels * (s->bits_per_sample / 8u));
    if (bpf > 0 && s->buf_bytes > 0) {
        byte_pos %= s->buf_bytes;
        s->play_frame    = (double)(byte_pos / bpf);
        s->prev_byte_pos = byte_pos;
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_volume(uint32_t slot, int32_t guest_vol_mb) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].vol_mb = guest_vol_mb;
    recompute_slot_gains(&g_slots[slot]);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_pan(uint32_t slot, int32_t pan_mb) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].pan_mb = pan_mb;
    recompute_slot_gains(&g_slots[slot]);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_freq(uint32_t slot, uint32_t freq_hz) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_slots[slot].freq_hz = (freq_hz >= 100u && freq_hz <= 200000u) ? freq_hz : g_slots[slot].sample_rate;
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_notify(uint32_t slot, int count, const uint32_t *offsets, const uint32_t *event_hdls) {
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsLinuxSlot *s = &g_slots[slot];
    if (count < 0) count = 0;
    if (count > HM2_DS_MAX_NOTIFY) count = HM2_DS_MAX_NOTIFY;
    s->notify_count = count;
    for (int i = 0; i < count; ++i) {
        s->notify_offs[i] = offsets[i];
        s->notify_evs[i]  = event_hdls[i];
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_3d_params(uint32_t slot, float px, float py, float pz,
                                float min_dist, float max_dist, uint32_t mode_3d, bool apply_now) {
    (void)apply_now;
    if (!g_inited || slot == 0 || slot >= HM2_DS_MAX_SLOTS) return;
    hm2_mutex_lock(&g_mix_mtx);
    DsLinuxSlot *s = &g_slots[slot];
    s->px = px; s->py = py; s->pz = pz;
    s->min_dist = min_dist;
    s->max_dist = max_dist;
    s->mode_3d  = mode_3d;
    recompute_slot_gains(s);
    hm2_mutex_unlock(&g_mix_mtx);
}

void hm2_webaudio_set_listener(float px, float py, float pz,
                               float fx, float fy, float fz,
                               float tx, float ty, float tz,
                               float rolloff, bool apply_now) {
    (void)apply_now;
    if (!g_inited) return;
    hm2_mutex_lock(&g_mix_mtx);
    g_lis_pos[0]   = px; g_lis_pos[1]   = py; g_lis_pos[2]   = pz;
    g_lis_front[0] = fx; g_lis_front[1] = fy; g_lis_front[2] = fz;
    g_lis_top[0]   = tx; g_lis_top[1]   = ty; g_lis_top[2]   = tz;
    g_lis_rolloff  = rolloff;
    for (int i = 1; i < HM2_DS_MAX_SLOTS; ++i) {
        if (g_slots[i].active && g_slots[i].is_3d) recompute_slot_gains(&g_slots[i]);
    }
    hm2_mutex_unlock(&g_mix_mtx);
}

#endif /* __linux__ && !__EMSCRIPTEN__ */
