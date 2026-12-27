/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_CONFIG_H
#define HM2_CONFIG_H

#include "hm2_types.h"

#define HM2_MAX_MODS 64
#define HM2_MAX_PATH 520

typedef struct Hm2ModEntry {
    char id[128];
    char name[128];
    char author[64];
    char version[32];
    char description[256];
    char plugin[128]; /* Optional standalone x64 DLL filename inside mods/<id>/ */
    bool enabled;
} Hm2ModEntry;

typedef struct Hm2Config {
    int           width;
    int           height;
    Hm2WindowMode window_mode;
    Hm2AspectMode aspect_mode;
    float         hud_scale;      /* 0.50f .. 2.00f (default 1.0f) */
    float         fov_degrees;    /* Base vertical FOV (default 65.0f) */
    Hm2RenderApi  render_api;     /* D3D11, Vulkan, or OpenGL 3.3+ */
    Hm2LangId     language;       /* Active external game language (6 Latin supported) */
    Hm2LangId     launcher_language;     /* UI language of hm2_launcher.exe (en/pt/fr/es/it) */
    bool          launcher_language_set; /* True once chosen & saved in hm2_config.ini */
    bool          vsync;
    int           fps_limit;      /* Frame pacing target (60 default, 0=unlimited) */
    int           gfx_quality;    /* 0=Low/MaxFPS (Shadows Off), 1=Medium, 2=High */
    int           master_volume;  /* 0..100 */
    char          game_dir[HM2_MAX_PATH];
    char          mods_dir[HM2_MAX_PATH];
    char          locales_dir[HM2_MAX_PATH];
    char          userdata_dir[HM2_MAX_PATH];
    int           mod_count;
    Hm2ModEntry   mods[HM2_MAX_MODS];
} Hm2Config;

void        hm2_config_init_defaults(Hm2Config *cfg, const char *base_root);
bool        hm2_config_load(Hm2Config *cfg, const char *config_path);
bool        hm2_config_save(const Hm2Config *cfg, const char *config_path);
void        hm2_config_scan_mods(Hm2Config *cfg);

const char *hm2_render_api_name(Hm2RenderApi api);
const char *hm2_render_api_code(Hm2RenderApi api);
Hm2RenderApi hm2_render_api_from_code(const char *code);

const char *hm2_lang_code(Hm2LangId lang);
const char *hm2_lang_native_name(Hm2LangId lang);
Hm2LangId   hm2_lang_from_code(const char *code);

/* Minimal dependency-free SHA-256 */
void hm2_sha256_bytes(const void *data, size_t len, uint8_t out_hash[32]);
bool hm2_sha256_file(const char *filepath, char out_hex[65], uint64_t *out_size);

/* Original game files integrity & DRM validator */
typedef enum Hm2ValidationStatus {
    HM2_VAL_OK              = 0,
    HM2_VAL_EMPTY_FOLDER    = 1,
    HM2_VAL_MISSING_FILES   = 2,
    HM2_VAL_DRM_SECUROM     = 3,
    HM2_VAL_CORRUPTED_HASH  = 4
} Hm2ValidationStatus;

typedef struct Hm2ValidationReport {
    Hm2ValidationStatus status;
    bool                has_exe;
    bool                has_render_d3d;
    bool                has_render_gl;
    bool                has_streams_wav;
    int                 scene_zip_count;
    uint64_t            exe_size;
    char                exe_sha256[65];
    char                detected_edition[128];
    char                summary[512];
} Hm2ValidationReport;

Hm2ValidationStatus hm2_validate_game_files(const char *game_dir, Hm2ValidationReport *report);

#endif /* HM2_CONFIG_H */
