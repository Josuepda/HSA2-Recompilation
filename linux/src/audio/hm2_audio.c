/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hm2/hm2_audio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
EM_JS(void, hm2_js_play_wav_bytes, (const uint8_t *ptr, int len), {
    var AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return;
    if (!Module._hm2SfxCtx) Module._hm2SfxCtx = new AC();
    var ctx = Module._hm2SfxCtx;
    if (ctx.state === 'suspended') ctx.resume().catch(function(){});
    var copy = HEAPU8.slice(ptr, ptr + len).buffer;
    ctx.decodeAudioData(copy, function(buf) {
        if (Module._hm2SfxSrc) { try { Module._hm2SfxSrc.stop(); } catch(e){} }
        var src = ctx.createBufferSource();
        src.buffer = buf;
        src.connect(ctx.destination);
        src.start(0);
        Module._hm2SfxSrc = src;
    });
});
EM_JS(void, hm2_js_stop_wav, (void), {
    if (Module._hm2SfxSrc) { try { Module._hm2SfxSrc.stop(); } catch(e){} Module._hm2SfxSrc = null; }
});
#endif

static int      g_volume_pct = 85;
static uint8_t *g_active_wav = NULL;

bool hm2_audio_init(int master_volume_pct) {
    g_volume_pct = master_volume_pct;
    return true;
}

void hm2_audio_stop_all(void) {
#ifdef _WIN32
    PlaySoundA(NULL, 0, 0);
#elif defined(__EMSCRIPTEN__)
    hm2_js_stop_wav();
#endif
    free(g_active_wav);
    g_active_wav = NULL;
}

void hm2_audio_shutdown(void) {
    hm2_audio_stop_all();
}

void hm2_audio_set_volume(int master_volume_pct) {
    if (master_volume_pct < 0) master_volume_pct = 0;
    if (master_volume_pct > 100) master_volume_pct = 100;
    g_volume_pct = master_volume_pct;
}

bool hm2_audio_play_bank_entry(const Hm2Vfs *vfs, const Hm2AudioBank *bank, int entry_index) {
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    if (!bank || entry_index < 0 || entry_index >= bank->count) return false;
    const Hm2SoundEntry *se = &bank->entries[entry_index];

    /* Check if a mod provides a standalone WAV override by virtual path */
    if (vfs) {
        char mod_src[128] = {0};
        size_t mod_sz = 0;
        uint8_t *mod_wav = hm2_vfs_read_file(vfs, se->virtual_path, &mod_sz, mod_src);
        if (mod_wav && mod_sz > 44 && memcmp(mod_wav, "RIFF", 4) == 0) {
            hm2_audio_stop_all();
            g_active_wav = mod_wav;
#ifdef _WIN32
            return PlaySoundA((LPCSTR)g_active_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != FALSE;
#else
            hm2_js_play_wav_bytes(g_active_wav, (int)mod_sz);
            return true;
#endif
        }
        free(mod_wav);
    }

    FILE *fp = fopen(bank->wav_filepath, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    if (fsz <= 0 || (long)se->wav_offset >= fsz) { fclose(fp); return false; }

    uint32_t max_avail = (uint32_t)(fsz - (long)se->wav_offset);
    uint32_t pcm_len = (se->byte_length <= max_avail) ? se->byte_length : max_avail;
    if (pcm_len == 0) { fclose(fp); return false; }

    /* Construct an in-memory RIFF WAVE header around raw Glacier PCM data */
    uint8_t *riff = (uint8_t *)malloc(44 + pcm_len);
    if (!riff) { fclose(fp); return false; }
    fseek(fp, (long)se->wav_offset, SEEK_SET);
    size_t rd = fread(riff + 44, 1, pcm_len, fp);
    fclose(fp);

    /* Apply software volume scaling */
    if (se->bits_per_sample == 16 && g_volume_pct < 100) {
        int16_t *samples = (int16_t *)(riff + 44);
        size_t n = rd / 2;
        for (size_t i = 0; i < n; ++i) {
            samples[i] = (int16_t)(((int32_t)samples[i] * g_volume_pct) / 100);
        }
    }

    uint16_t ch = se->channels ? se->channels : 1;
    uint16_t bps = (se->bits_per_sample == 8 || se->bits_per_sample == 16) ? se->bits_per_sample : 16;
    uint32_t srate = se->sample_rate ? se->sample_rate : 22050;
    uint16_t blk_align = (uint16_t)(ch * (bps / 8));
    uint32_t byte_rate = srate * blk_align;
    uint32_t chunk_sz = 36 + (uint32_t)rd;
    uint32_t sub1_sz = 16;
    uint16_t pcm_fmt = 1;
    uint32_t data_sz = (uint32_t)rd;

    memcpy(riff + 0,  "RIFF", 4);
    memcpy(riff + 4,  &chunk_sz, 4);
    memcpy(riff + 8,  "WAVEfmt ", 8);
    memcpy(riff + 16, &sub1_sz, 4);
    memcpy(riff + 20, &pcm_fmt, 2);
    memcpy(riff + 22, &ch, 2);
    memcpy(riff + 24, &srate, 4);
    memcpy(riff + 28, &byte_rate, 4);
    memcpy(riff + 32, &blk_align, 2);
    memcpy(riff + 34, &bps, 2);
    memcpy(riff + 36, "data", 4);
    memcpy(riff + 40, &data_sz, 4);

    hm2_audio_stop_all();
    g_active_wav = riff;
#ifdef _WIN32
    return PlaySoundA((LPCSTR)g_active_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != FALSE;
#else
    hm2_js_play_wav_bytes(g_active_wav, (int)(44 + rd));
    return true;
#endif
#else
    (void)vfs; (void)bank; (void)entry_index;
    return false;
#endif
}
