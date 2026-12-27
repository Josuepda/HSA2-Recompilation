/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_dsound_webaudio.c — Real-Time Software PCM Mixer -> WebAudio (AudioWorklet + ScriptProcessor fallback)
 *
 * Emulates DirectSound8 circular buffers, linear resampling (SetFrequency),
 * 3D distance attenuation & stereo panning (DS3DB/DS3DL + MUTE3DATMAXDISTANCE),
 * and sample-accurate IDirectSoundNotify event firing.
 */
#ifdef __EMSCRIPTEN__

#include "hm2/hm2_dsound_webaudio.h"
#include <emscripten/emscripten.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN_PTHREADS__
#include <pthread.h>
#include <emscripten/threading.h>
static pthread_mutex_t g_wa_mtx = PTHREAD_MUTEX_INITIALIZER;
#define WA_LOCK()   pthread_mutex_lock(&g_wa_mtx)
#define WA_UNLOCK() pthread_mutex_unlock(&g_wa_mtx)
#else
#define WA_LOCK()   ((void)0)
#define WA_UNLOCK() ((void)0)
#endif

#define WA_MAX_SLOTS    2048
#define WA_MAX_NOTIFIES 16
#define WA_MIX_CHUNK    512

typedef struct WaSlot {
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
    double   play_sample_pos; /* fractional sample index */
    int32_t  guest_vol_mb;
    float    cached_vol_gain;
    int32_t  pan_mb;
    float    pos[3];
    float    min_dist;
    float    max_dist;
    uint32_t mode_3d;
    int      notify_count;
    uint32_t notify_offsets[WA_MAX_NOTIFIES];
    uint32_t notify_events[WA_MAX_NOTIFIES];
} WaSlot;

static uint8_t            *g_arena_base = NULL;
static int                 g_master_vol_pct = 85;
static Hm2DsNotifyCallback g_notify_cb = NULL;
static WaSlot              g_slots[WA_MAX_SLOTS];
static uint64_t            g_playing_mask[WA_MAX_SLOTS / 64];
static float               g_lis_pos[3]   = { 0.0f, 0.0f, 0.0f };
static float               g_lis_front[3] = { 0.0f, 0.0f, 1.0f };
static float               g_lis_top[3]   = { 0.0f, 1.0f, 0.0f };
static float               g_lis_rolloff  = 1.0f;
static int                 g_host_srate   = 48000;
static float               g_mix_interleaved[WA_MIX_CHUNK * 2];
static bool                g_wa_ready     = false;
static double              g_wa_last_pump_ms = 0.0;

static float mb_to_gain(int32_t mb) {
    if (mb <= -10000) return 0.0f;
    if (mb >= 0) return 1.0f;
    return powf(10.0f, (float)mb / 2000.0f);
}

static void compute_slot_gains(const WaSlot *s, float *out_l, float *out_r) {
    float master = (g_master_vol_pct <= 0) ? 0.0f : ((float)g_master_vol_pct / 100.0f);
    float gain = master * s->cached_vol_gain;
    float pan = (float)s->pan_mb / 10000.0f; /* -1 .. +1 */

    if (s->is_3d && s->mode_3d != 2u /* DS3DMODE_DISABLE */ && gain > 0.0f) {
        float dx = isfinite(s->pos[0]) ? s->pos[0] : 0.0f;
        float dy = isfinite(s->pos[1]) ? s->pos[1] : 0.0f;
        float dz = isfinite(s->pos[2]) ? s->pos[2] : 0.0f;
        if (s->mode_3d == 0u /* DS3DMODE_NORMAL */) {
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
        uint8_t v = pcm[sample_idx * channels + c];
        return ((float)v - 128.0f) / 128.0f;
    }
    const int16_t *s16 = (const int16_t *)pcm;
    return (float)s16[sample_idx * channels + c] / 32768.0f;
}

static void collect_notifies_crossed(WaSlot *s, uint32_t prev_byte, uint32_t new_byte, bool stopped,
                                     uint32_t *out_evs, int *io_count, int max_evs) {
    if (!g_notify_cb || s->notify_count <= 0) return;
    for (int i = 0; i < s->notify_count; ++i) {
        uint32_t off = s->notify_offsets[i];
        uint32_t ev  = s->notify_events[i];
        if (!ev) continue;
        bool fire = false;
        if (off == 0xFFFFFFFFu /* DSBPN_OFFSETSTOP */) {
            if (stopped) fire = true;
        } else if (new_byte >= prev_byte) {
            if (off >= prev_byte && off < new_byte) fire = true;
        } else {
            /* Wrapped around ring buffer end */
            if (off >= prev_byte || off < new_byte) fire = true;
        }
        if (fire && *io_count < max_evs) {
            out_evs[(*io_count)++] = ev;
        }
    }
}

EMSCRIPTEN_KEEPALIVE
void hm2_webaudio_mix_interleaved(float *out_lr, int num_frames, int host_srate) {
    if (!out_lr || num_frames <= 0) return;
    if (host_srate > 0) g_host_srate = host_srate;
    memset(out_lr, 0, (size_t)num_frames * 2u * sizeof(float));
    if (!g_arena_base) return;

    uint32_t fired_evs[64];
    int fired_count = 0;

    WA_LOCK();
    /* O(active_words) bitmask scan instead of scanning all 2048 slots every 10ms! */
    for (uint32_t w = 0; w < (WA_MAX_SLOTS / 64); ++w) {
        uint64_t bits = g_playing_mask[w];
        while (bits) {
            uint32_t b = (uint32_t)__builtin_ctzll(bits);
            bits &= (bits - 1ULL);
            uint32_t idx = (w << 6) + b;
            if (idx == 0) continue;
            WaSlot *s = &g_slots[idx];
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

            /* Fast-path 1: Silent / distant 3D voice -> O(1) cursor advance without 512-sample loop */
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
                /* Fast-path 2: 16-bit PCM Mono (branch-free inner sample loop) */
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
                /* Fast-path 3: 16-bit PCM Stereo (music / streams.wav) */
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
                    uint32_t i0 = s0 * 2u, i1 = s1 * 2u;
                    float l0 = (float)s16[i0],     r0 = (float)s16[i0 + 1u];
                    float sl = l0 + ((float)s16[i1]     - l0) * frac;
                    float sr = r0 + ((float)s16[i1 + 1u] - r0) * frac;
                    out_lr[f * 2 + 0] += sl * gls;
                    out_lr[f * 2 + 1] += sr * grs;
                    pos += step;
                }
            } else {
                /* Generic 8-bit PCM fallback */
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
                    float l0 = read_sample_norm(pcm, s0, 0, s->channels, s->bits);
                    float l1 = read_sample_norm(pcm, s1, 0, s->channels, s->bits);
                    float sl = l0 + (l1 - l0) * frac;
                    float sr = sl;
                    if (s->channels >= 2) {
                        float r0 = read_sample_norm(pcm, s0, 1, s->channels, s->bits);
                        float r1 = read_sample_norm(pcm, s1, 1, s->channels, s->bits);
                        sr = r0 + (r1 - r0) * frac;
                    }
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
    WA_UNLOCK();

    for (int i = 0; i < fired_count; ++i) {
        if (g_notify_cb) g_notify_cb(fired_evs[i]);
    }

    /* NaN-safe soft clip master output (prevents any poisoned float from muting Chrome/Firefox WebAudio) */
    for (int i = 0; i < num_frames * 2; ++i) {
        float v = out_lr[i];
        if (!(v == v)) v = 0.0f;
        else if (v >  1.0f) v =  1.0f;
        else if (v < -1.0f) v = -1.0f;
        out_lr[i] = v;
    }
}

EM_JS(int, hm2_js_webaudio_init_impl, (int chunk_frames), {
    if (Module._hm2WaCtx) return Module._hm2WaCtx.sampleRate | 0;
    var AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) {
        if (Module.printErr) Module.printErr('[HM2 AUDIO] WebAudio API not available in this browser');
        return 0;
    }
    var ctx = window._hm2PreAudioCtx || new AC({ latencyHint: 'interactive' });
    if (ctx.state === 'suspended') ctx.resume().catch(function(){});
    Module._hm2WaCtx = ctx;
    Module._hm2WaUseWorklet = false;
    Module._hm2WaReady = false;
    /* Asyncify-safe pure-JS ring buffer (never calls back into WASM from audio thread/callback) */
    Module._hm2WaRing = {
        cap: 8192,
        L: new Float32Array(8192),
        R: new Float32Array(8192),
        r: 0,
        w: 0
    };

    var unlock = function() {
        if (ctx.state === 'suspended') ctx.resume().catch(function(){});
    };
    window.addEventListener('pointerdown', unlock, true);
    window.addEventListener('mousedown', unlock, true);
    window.addEventListener('keydown', unlock, true);
    window.addEventListener('touchstart', unlock, true);
    window.addEventListener('click', unlock, true);

    Module._hm2WaLastPumpMs = performance.now();

    Module._hm2WaFallback = function(reason) {
        if (Module._hm2WaUseWorklet || Module._hm2WaScriptNode || !ctx.createScriptProcessor) return;
        var bufSz = (chunk_frames >= 1024) ? 1024 : 512;
        var sp = ctx.createScriptProcessor(bufSz, 0, 2);
        sp.onaudioprocess = function(ev) {
            var ring = Module._hm2WaRing;
            var oL = ev.outputBuffer.getChannelData(0);
            var oR = ev.outputBuffer.getChannelData(1);
            var mask = ring.cap - 1;
            for (var i = 0; i < oL.length; i++) {
                if (ring.r !== ring.w) {
                    oL[i] = ring.L[ring.r];
                    oR[i] = ring.R[ring.r];
                    ring.r = (ring.r + 1) & mask;
                } else {
                    oL[i] = 0;
                    oR[i] = 0;
                }
            }
        };
        sp.connect(ctx.destination);
        Module._hm2WaScriptNode = sp;
        Module._hm2WaUseWorklet = false;
        Module._hm2WaReady = true;
        var rmsg = reason ? (", reason=" + reason) : "";
        if (Module.print) Module.print('[HM2 AUDIO] WebAudio ready (ScriptProcessor, ' + (ctx.sampleRate | 0) + 'Hz, state=' + ctx.state + rmsg + ')');
    };

    if (ctx.audioWorklet && typeof Blob !== 'undefined') {
        var wdTimer = setTimeout(function() {
            if (!Module._hm2WaReady) Module._hm2WaFallback('worklet timeout');
        }, 800);
        var code =
            'class Hm2MixProc extends AudioWorkletProcessor {\n' +
            '  constructor() {\n' +
            '    super();\n' +
            '    this.cap = 8192;\n' +
            '    this.L = new Float32Array(this.cap);\n' +
            '    this.R = new Float32Array(this.cap);\n' +
            '    this.r = 0; this.w = 0;\n' +
            '    this.port.onmessage = (e) => {\n' +
            '      var lr = e.data;\n' +
            '      var n = lr.length >> 1;\n' +
            '      var mask = this.cap - 1;\n' +
            '      for (var i = 0; i < n; i++) {\n' +
            '        var nw = (this.w + 1) & mask;\n' +
            '        if (nw === this.r) this.r = (this.r + 1) & mask;\n' +
            '        this.L[this.w] = lr[i * 2];\n' +
            '        this.R[this.w] = lr[i * 2 + 1];\n' +
            '        this.w = nw;\n' +
            '      }\n' +
            '      var q = (this.w - this.r) & mask;\n' +
            '      if (q > 6144) this.r = (this.w - 4096) & mask;\n' +
            '    };\n' +
            '  }\n' +
            '  process(inputs, outputs) {\n' +
            '    var out = outputs[0];\n' +
            '    if (!out || out.length < 2) return true;\n' +
            '    var oL = out[0], oR = out[1];\n' +
            '    var mask = this.cap - 1;\n' +
            '    for (var i = 0; i < oL.length; i++) {\n' +
            '      if (this.r !== this.w) {\n' +
            '        oL[i] = this.L[this.r];\n' +
            '        oR[i] = this.R[this.r];\n' +
            '        this.r = (this.r + 1) & mask;\n' +
            '      } else {\n' +
            '        oL[i] = 0; oR[i] = 0;\n' +
            '      }\n' +
            '    }\n' +
            '    return true;\n' +
            '  }\n' +
            '}\n' +
            'registerProcessor("hm2-mix-proc", Hm2MixProc);\n';
        var url = URL.createObjectURL(new Blob([code], { type: 'application/javascript' }));
        ctx.audioWorklet.addModule(url).then(function() {
            clearTimeout(wdTimer);
            URL.revokeObjectURL(url);
            if (Module._hm2WaScriptNode) return;
            var node = new AudioWorkletNode(ctx, 'hm2-mix-proc', {
                numberOfInputs: 0,
                numberOfOutputs: 1,
                outputChannelCount: [2]
            });
            node.connect(ctx.destination);
            Module._hm2WaNode = node;
            Module._hm2WaUseWorklet = true;
            Module._hm2WaReady = true;
            /* Flush any pre-buffered samples accumulated while addModule was resolving */
            var ring = Module._hm2WaRing;
            if (ring && ring.r !== ring.w) {
                var mask = ring.cap - 1;
                var avail = (ring.w - ring.r) & mask;
                var pre = new Float32Array(avail * 2);
                for (var j = 0; j < avail; j++) {
                    pre[j * 2]     = ring.L[ring.r];
                    pre[j * 2 + 1] = ring.R[ring.r];
                    ring.r = (ring.r + 1) & mask;
                }
                node.port.postMessage(pre, [pre.buffer]);
            }
            if (Module.print) Module.print('[HM2 AUDIO] WebAudio ready (AudioWorklet, ' + (ctx.sampleRate | 0) + 'Hz, state=' + ctx.state + ')');
        }).catch(function(err) {
            clearTimeout(wdTimer);
            URL.revokeObjectURL(url);
            Module._hm2WaFallback(err ? String(err) : 'addModule failed');
        });
    } else {
        Module._hm2WaFallback('no audioWorklet');
    }
    return ctx.sampleRate | 0;
});

static int hm2_js_webaudio_init(int chunk_frames) {
#ifdef __EMSCRIPTEN_PTHREADS__
    return emscripten_sync_run_in_main_runtime_thread(EM_FUNC_SIG_II, hm2_js_webaudio_init_impl, chunk_frames);
#else
    return hm2_js_webaudio_init_impl(chunk_frames);
#endif
}

EM_JS(void, hm2_js_webaudio_push_impl, (int lr_ptr, int num_frames), {
    var ctx = Module._hm2WaCtx;
    if (!ctx) return;
    if (ctx.state === 'suspended') {
        ctx.resume().catch(function(){});
    }
    var base = (lr_ptr >>> 2);
    if (Module._hm2WaUseWorklet && Module._hm2WaNode) {
        var slice = HEAPF32.slice(base, base + num_frames * 2);
        Module._hm2WaNode.port.postMessage(slice, [slice.buffer]);
    } else if (Module._hm2WaRing) {
        var ring = Module._hm2WaRing;
        var mask = ring.cap - 1;
        for (var i = 0; i < num_frames; i++) {
            var nw = (ring.w + 1) & mask;
            if (nw === ring.r) ring.r = (ring.r + 1) & mask;
            ring.L[ring.w] = HEAPF32[base + i * 2];
            ring.R[ring.w] = HEAPF32[base + i * 2 + 1];
            ring.w = nw;
        }
        var q = (ring.w - ring.r) & mask;
        if (q > 6144) ring.r = (ring.w - 4096) & mask;
    }
});

static void hm2_js_webaudio_push(const float *lr_ptr, int num_frames) {
#ifdef __EMSCRIPTEN_PTHREADS__
    emscripten_sync_run_in_main_runtime_thread(EM_FUNC_SIG_VII, hm2_js_webaudio_push_impl, (int)(uintptr_t)lr_ptr, num_frames);
#else
    hm2_js_webaudio_push_impl((int)(uintptr_t)lr_ptr, num_frames);
#endif
}

static bool webaudio_should_pump(int chunk_frames) {
    double sr = (g_host_srate > 0) ? (double)g_host_srate : 48000.0;
    double now = emscripten_get_now();
    double chunk_ms = ((double)chunk_frames * 1000.0) / sr;
#ifdef HM2_USE_ASYNCIFY
    const double lead_chunks = 5.0; /* ~53ms cushion for mobile single-thread Asyncify frame spikes */
#else
    const double lead_chunks = 2.0;
#endif
    if (g_wa_last_pump_ms <= 0.0 || (now - g_wa_last_pump_ms) > chunk_ms * 10.0) {
        g_wa_last_pump_ms = now - chunk_ms * lead_chunks;
    }
    if (now - g_wa_last_pump_ms >= chunk_ms * 0.85) {
        g_wa_last_pump_ms += chunk_ms;
        return true;
    }
    return false;
}

EM_JS(void, hm2_js_webaudio_shutdown_impl, (void), {
    if (Module._hm2WaNode) { Module._hm2WaNode.disconnect(); Module._hm2WaNode = null; }
    if (Module._hm2WaScriptNode) { Module._hm2WaScriptNode.disconnect(); Module._hm2WaScriptNode = null; }
    if (Module._hm2WaCtx) { Module._hm2WaCtx.close().catch(function(){}); Module._hm2WaCtx = null; }
});

static void hm2_js_webaudio_shutdown(void) {
#ifdef __EMSCRIPTEN_PTHREADS__
    emscripten_async_run_in_main_runtime_thread(EM_FUNC_SIG_V, hm2_js_webaudio_shutdown_impl);
#else
    hm2_js_webaudio_shutdown_impl();
#endif
}

void hm2_webaudio_init(uint8_t *arena_base, int master_volume_pct, Hm2DsNotifyCallback on_notify) {
    g_arena_base     = arena_base;
    g_master_vol_pct = (master_volume_pct < 0) ? 0 : ((master_volume_pct > 100) ? 100 : master_volume_pct);
    g_notify_cb      = on_notify;
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_playing_mask, 0, sizeof(g_playing_mask));
    int sr = hm2_js_webaudio_init(WA_MIX_CHUNK);
    if (sr > 0) g_host_srate = sr;
    g_wa_ready = (sr > 0);
}

void hm2_webaudio_shutdown(void) {
    if (g_wa_ready) hm2_js_webaudio_shutdown();
    g_wa_ready   = false;
    g_arena_base = NULL;
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_playing_mask, 0, sizeof(g_playing_mask));
}

void hm2_webaudio_set_master_volume(int master_volume_pct) {
    if (master_volume_pct < 0) master_volume_pct = 0;
    if (master_volume_pct > 100) master_volume_pct = 100;
    g_master_vol_pct = master_volume_pct;
}

void hm2_webaudio_pump(void) {
    if (!g_wa_ready) return;
#ifdef HM2_USE_ASYNCIFY
    const int max_chunks = 8;
#else
    const int max_chunks = 4;
#endif
    for (int p = 0; p < max_chunks && webaudio_should_pump(WA_MIX_CHUNK); ++p) {
        hm2_webaudio_mix_interleaved(g_mix_interleaved, WA_MIX_CHUNK, g_host_srate);
        hm2_js_webaudio_push(g_mix_interleaved, WA_MIX_CHUNK);
    }
}

void hm2_webaudio_create_slot(uint32_t slot, uint32_t shadow_va, uint32_t buf_bytes,
                              uint32_t sample_rate, uint16_t channels, uint16_t bits_per_sample,
                              bool is_3d, bool mute_at_max_dist) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    WaSlot *s = &g_slots[slot];
    memset(s, 0, sizeof(*s));
    s->active          = true;
    s->shadow_va       = shadow_va;
    s->buf_bytes       = buf_bytes ? buf_bytes : 32768u;
    s->sample_rate     = sample_rate ? sample_rate : 22050u;
    s->channels        = (channels == 2) ? 2 : 1;
    s->bits            = (bits_per_sample == 8) ? 8 : 16;
    s->block_align     = (uint16_t)(s->channels * (s->bits / 8u));
    s->is_3d           = is_3d;
    s->mute_at_max     = mute_at_max_dist;
    s->cached_vol_gain = 1.0f;
    s->min_dist        = 1.0f;
    s->max_dist        = 1000000000.0f;
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63u));
    WA_UNLOCK();
}

void hm2_webaudio_dup_slot(uint32_t dst_slot, uint32_t src_slot, uint32_t dst_shadow_va) {
    if (dst_slot == 0 || dst_slot >= WA_MAX_SLOTS || src_slot == 0 || src_slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    g_slots[dst_slot] = g_slots[src_slot];
    g_slots[dst_slot].playing         = false;
    g_slots[dst_slot].play_sample_pos = 0.0;
    g_slots[dst_slot].shadow_va       = dst_shadow_va;
    g_slots[dst_slot].notify_count    = 0;
    g_playing_mask[dst_slot >> 6] &= ~(1ULL << (dst_slot & 63u));
    WA_UNLOCK();
}

void hm2_webaudio_release_slot(uint32_t slot) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63u));
    memset(&g_slots[slot], 0, sizeof(g_slots[slot]));
    WA_UNLOCK();
}

void hm2_webaudio_play(uint32_t slot, bool looping) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    if (!g_slots[slot].active) { WA_UNLOCK(); return; }
    static bool s_logged_play = false;
    if (!s_logged_play) {
        s_logged_play = true;
        printf("[HM2 AUDIO] First Play! slot=%u bytes=%u srate=%u ch=%u bits=%u loop=%d\n",
               slot, g_slots[slot].buf_bytes, g_slots[slot].sample_rate,
               g_slots[slot].channels, g_slots[slot].bits, looping ? 1 : 0);
        fflush(stdout);
    }
    g_slots[slot].looping = looping;
    g_slots[slot].playing = true;
    g_playing_mask[slot >> 6] |= (1ULL << (slot & 63u));
    WA_UNLOCK();
}

void hm2_webaudio_stop(uint32_t slot) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    g_slots[slot].playing = false;
    g_playing_mask[slot >> 6] &= ~(1ULL << (slot & 63u));
    WA_UNLOCK();
}

bool hm2_webaudio_is_playing(uint32_t slot) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return false;
    return g_slots[slot].active && g_slots[slot].playing;
}

bool hm2_webaudio_is_looping(uint32_t slot) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return false;
    return g_slots[slot].active && g_slots[slot].looping;
}

uint32_t hm2_webaudio_get_freq(uint32_t slot) {
    if (slot == 0 || slot >= WA_MAX_SLOTS || !g_slots[slot].active || g_slots[slot].sample_rate == 0) return 44100u;
    return g_slots[slot].sample_rate;
}

void hm2_webaudio_get_format(uint32_t slot, uint32_t *out_srate, uint16_t *out_ch, uint16_t *out_bits) {
    if (slot > 0 && slot < WA_MAX_SLOTS && g_slots[slot].active) {
        if (out_srate) *out_srate = g_slots[slot].sample_rate ? g_slots[slot].sample_rate : 22050u;
        if (out_ch)    *out_ch    = g_slots[slot].channels ? g_slots[slot].channels : 1u;
        if (out_bits)  *out_bits  = g_slots[slot].bits ? g_slots[slot].bits : 16u;
    } else {
        if (out_srate) *out_srate = 44100u;
        if (out_ch)    *out_ch    = 2u;
        if (out_bits)  *out_bits  = 16u;
    }
}

void hm2_webaudio_get_pos(uint32_t slot, uint32_t *out_play, uint32_t *out_write) {
    if (slot == 0 || slot >= WA_MAX_SLOTS || !g_slots[slot].active || g_slots[slot].buf_bytes == 0) {
        if (out_play) *out_play = 0;
        if (out_write) *out_write = 0;
        return;
    }
    const WaSlot *s = &g_slots[slot];
    uint32_t total_samples = s->buf_bytes / s->block_align;
    uint32_t p = total_samples ? (((uint32_t)s->play_sample_pos % total_samples) * s->block_align) : 0u;
    uint32_t safe_lead = s->block_align * 256u;
    if (safe_lead >= s->buf_bytes) safe_lead = s->buf_bytes / 4u;
    uint32_t w = (p + safe_lead) % s->buf_bytes;
    if (out_play)  *out_play  = p;
    if (out_write) *out_write = w;
}

void hm2_webaudio_set_pos(uint32_t slot, uint32_t byte_pos) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    if (g_slots[slot].active && g_slots[slot].block_align != 0) {
        g_slots[slot].play_sample_pos = (double)((byte_pos % g_slots[slot].buf_bytes) / g_slots[slot].block_align);
    }
    WA_UNLOCK();
}

void hm2_webaudio_set_volume(uint32_t slot, int32_t guest_vol_mb) {
    if (slot > 0 && slot < WA_MAX_SLOTS) {
        g_slots[slot].guest_vol_mb    = guest_vol_mb;
        g_slots[slot].cached_vol_gain = mb_to_gain(guest_vol_mb);
    }
}

void hm2_webaudio_set_pan(uint32_t slot, int32_t pan_mb) {
    if (slot > 0 && slot < WA_MAX_SLOTS) g_slots[slot].pan_mb = pan_mb;
}

void hm2_webaudio_set_freq(uint32_t slot, uint32_t freq_hz) {
    if (slot > 0 && slot < WA_MAX_SLOTS && freq_hz >= 100 && freq_hz <= 192000) {
        g_slots[slot].sample_rate = freq_hz;
    }
}

void hm2_webaudio_set_notify(uint32_t slot, int count, const uint32_t *offsets, const uint32_t *event_hdls) {
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WA_LOCK();
    WaSlot *s = &g_slots[slot];
    int n = (count > WA_MAX_NOTIFIES) ? WA_MAX_NOTIFIES : ((count < 0) ? 0 : count);
    s->notify_count = n;
    for (int i = 0; i < n; ++i) {
        s->notify_offsets[i] = offsets[i];
        s->notify_events[i]  = event_hdls[i];
    }
    WA_UNLOCK();
}

void hm2_webaudio_set_3d_params(uint32_t slot, float px, float py, float pz,
                                float min_dist, float max_dist, uint32_t mode_3d, bool apply_now) {
    (void)apply_now;
    if (slot == 0 || slot >= WA_MAX_SLOTS) return;
    WaSlot *s = &g_slots[slot];
    s->pos[0]   = px; s->pos[1] = py; s->pos[2] = pz;
    s->min_dist = min_dist;
    s->max_dist = max_dist;
    s->mode_3d  = mode_3d;
}

void hm2_webaudio_set_listener(float px, float py, float pz,
                               float fx, float fy, float fz,
                               float tx, float ty, float tz,
                               float rolloff, bool apply_now) {
    (void)apply_now;
    g_lis_pos[0]   = px; g_lis_pos[1]   = py; g_lis_pos[2]   = pz;
    g_lis_front[0] = fx; g_lis_front[1] = fy; g_lis_front[2] = fz;
    g_lis_top[0]   = tx; g_lis_top[1]   = ty; g_lis_top[2]   = tz;
    g_lis_rolloff  = rolloff;
}

#endif /* __EMSCRIPTEN__ */
