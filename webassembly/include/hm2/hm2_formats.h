/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_FORMATS_H
#define HM2_FORMATS_H

#include "hm2_types.h"

/* ---- .TEX Texture Pack ---- */
typedef struct Hm2Texture {
    char     name[128];
    char     format_tag[8]; /* "DXT1", "DXT3", "PALN", "ABGR" */
    uint16_t width;
    uint16_t height;
    uint32_t mip_count;
    uint8_t *rgba8;         /* Decoded top-level RGBA8 pixels (width * height * 4) */
    uint32_t gpu_handle;    /* Renderer-assigned texture ID */
    bool     from_mod;
} Hm2Texture;

typedef struct Hm2TexPack {
    int         count;
    Hm2Texture *textures;
} Hm2TexPack;

bool hm2_tex_parse(const uint8_t *data, size_t size, Hm2TexPack *out_pack);
void hm2_tex_free(Hm2TexPack *pack);

/* ---- .PRM 3D Geometry Pack ---- */
typedef struct Hm2Vertex {
    float    px, py, pz;
    float    nx, ny, nz;
    uint32_t color;
    float    u, v;
} Hm2Vertex;

typedef struct Hm2Mesh {
    uint32_t   chunk_offset;
    uint32_t   prim_type;
    bool       is_lines;
    uint16_t   tex_index;
    Hm2Vec3    bbox_min;
    Hm2Vec3    bbox_max;
    uint32_t   vertex_count;
    Hm2Vertex *vertices;
    uint32_t   index_count;  /* Expanded triangle (3*N) or line (2*N) indices */
    uint16_t  *indices;
} Hm2Mesh;

typedef struct Hm2PrmPack {
    int      count;
    Hm2Mesh *meshes;
    Hm2Vec3  scene_min;
    Hm2Vec3  scene_max;
} Hm2PrmPack;

bool hm2_prm_parse(const uint8_t *data, size_t size, Hm2PrmPack *out_pack);
void hm2_prm_free(Hm2PrmPack *pack);

/* ---- .LOC Compiled Scene String Table ---- */
typedef struct Hm2LocEntry {
    char key_path[256]; /* e.g. "AllLevels/Actions/ClimbOverWall" */
    char value[1024];   /* Original decoded UTF-8 text */
} Hm2LocEntry;

typedef struct Hm2LocPack {
    int          count;
    int          capacity;
    Hm2LocEntry *entries;
} Hm2LocPack;

bool hm2_loc_parse(const uint8_t *data, size_t size, Hm2LocPack *out_pack);
void hm2_loc_free(Hm2LocPack *pack);

/* ---- .WHD + .WAV Audio Bank ---- */
typedef struct Hm2SoundEntry {
    char     virtual_path[256];
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t wav_offset;
    uint32_t byte_length;
} Hm2SoundEntry;

typedef struct Hm2AudioBank {
    char           wav_filepath[520];
    int            count;
    Hm2SoundEntry *entries;
} Hm2AudioBank;

bool hm2_whd_parse(const uint8_t *whd_data, size_t whd_size, const char *wav_path, Hm2AudioBank *out_bank);
void hm2_whd_free(Hm2AudioBank *bank);

/* ---- .ZGF / .GMS Raw Deflate Container Helper ---- */
uint8_t *hm2_glacier_decompress_container(const uint8_t *data, size_t size, size_t *out_size);

#endif /* HM2_FORMATS_H */
