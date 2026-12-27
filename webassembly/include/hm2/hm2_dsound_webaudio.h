/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_dsound_webaudio.h — WebAudio Mixer Backend for DirectSound8 / DS3D / DSNotify (Emscripten)
 */
#ifndef HM2_DSOUND_WEBAUDIO_H
#define HM2_DSOUND_WEBAUDIO_H

#include "hm2/hm2_types.h"

typedef void (*Hm2DsNotifyCallback)(uint32_t event_handle32);

void hm2_webaudio_init(uint8_t *arena_base, int master_volume_pct, Hm2DsNotifyCallback on_notify);
void hm2_webaudio_shutdown(void);
void hm2_webaudio_set_master_volume(int master_volume_pct);
void hm2_webaudio_pump(void);

/* Slot management (1..2047) */
void hm2_webaudio_create_slot(uint32_t slot, uint32_t shadow_va, uint32_t buf_bytes,
                              uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample,
                              bool is_3d, bool mute_at_max_dist);
void hm2_webaudio_dup_slot(uint32_t dst_slot, uint32_t src_slot, uint32_t dst_shadow_va);
void hm2_webaudio_release_slot(uint32_t slot);

/* Playback & Cursor */
void     hm2_webaudio_play(uint32_t slot, bool looping);
void     hm2_webaudio_stop(uint32_t slot);
bool     hm2_webaudio_is_playing(uint32_t slot);
bool     hm2_webaudio_is_looping(uint32_t slot);
uint32_t hm2_webaudio_get_freq(uint32_t slot);
void     hm2_webaudio_get_format(uint32_t slot, uint32_t *out_srate, uint16_t *out_ch, uint16_t *out_bits);
void     hm2_webaudio_get_pos(uint32_t slot, uint32_t *out_play, uint32_t *out_write);
void hm2_webaudio_set_pos(uint32_t slot, uint32_t byte_pos);
void hm2_webaudio_set_volume(uint32_t slot, int32_t guest_vol_mb);
void hm2_webaudio_set_pan(uint32_t slot, int32_t pan_mb);
void hm2_webaudio_set_freq(uint32_t slot, uint32_t freq_hz);
void hm2_webaudio_set_notify(uint32_t slot, int count, const uint32_t *offsets, const uint32_t *event_hdls);

/* 3D Spatialization */
void hm2_webaudio_set_3d_params(uint32_t slot, float px, float py, float pz,
                                float min_dist, float max_dist, uint32_t mode_3d, bool apply_now);
void hm2_webaudio_set_listener(float px, float py, float pz,
                               float fx, float fy, float fz,
                               float tx, float ty, float tz,
                               float rolloff, bool apply_now);

#endif /* HM2_DSOUND_WEBAUDIO_H */
