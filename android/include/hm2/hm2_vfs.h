/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_VFS_H
#define HM2_VFS_H

#include "hm2_types.h"
#include "hm2_config.h"

/* RFC-1951 raw DEFLATE decompressor + PKZIP reader */
bool hm2_inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap, size_t *out_len);

typedef struct Hm2ZipEntry {
    char     name[256];
    uint16_t method;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_hdr_offset;
} Hm2ZipEntry;

#include <stdio.h>

typedef struct Hm2ZipArchive {
    char         zip_path[HM2_MAX_PATH];
    FILE        *fp;       /* Disk-backed stream handle (0 MB raw ZIP in RAM!) */
    uint8_t     *raw_file; /* NULL in streaming mode (reserved for legacy callers) */
    size_t       raw_size;
    int          entry_count;
    Hm2ZipEntry *entries;
} Hm2ZipArchive;

bool     hm2_zip_open(Hm2ZipArchive *za, const char *path);
void     hm2_zip_close(Hm2ZipArchive *za);
bool     hm2_zip_read_raw_range(const Hm2ZipArchive *za, size_t offset, void *dst, size_t len);
uint8_t *hm2_zip_extract_index(const Hm2ZipArchive *za, int index, size_t *out_size);
uint8_t *hm2_zip_extract_by_ext(const Hm2ZipArchive *za, const char *ext, char *out_entry_name, size_t *out_size);

/* Virtual File System with non-destructive Mod Overlay */
typedef struct Hm2VfsSceneInfo {
    char name[64];               /* e.g. "MainMenu", "C1-1/C1-1__MAIN" */
    char rel_zip[256];           /* e.g. "Scenes/C1-1/C1-1__MAIN.ZIP"  */
    char resolved_zip[HM2_MAX_PATH];
    char resolved_whd[HM2_MAX_PATH];
    char resolved_wav[HM2_MAX_PATH];
    bool overridden_by_mod;
    char mod_source[128];
} Hm2VfsSceneInfo;

typedef struct Hm2Vfs {
    char             game_dir[HM2_MAX_PATH];
    char             mods_dir[HM2_MAX_PATH];
    char             userdata_dir[HM2_MAX_PATH];
    int              active_mod_count;
    char             active_mods[HM2_MAX_MODS][128]; /* Ordered highest-priority last or first */
    int              scene_count;
    Hm2VfsSceneInfo *scenes;
} Hm2Vfs;

bool     hm2_vfs_init(Hm2Vfs *vfs, const Hm2Config *cfg);
void     hm2_vfs_shutdown(Hm2Vfs *vfs);
bool     hm2_vfs_resolve_read(const Hm2Vfs *vfs, const char *virtual_rel_path,
                              char out_real_path[HM2_MAX_PATH], char out_source_mod[128]);
uint8_t *hm2_vfs_read_file(const Hm2Vfs *vfs, const char *virtual_rel_path,
                           size_t *out_size, char out_source_mod[128]);
/* Intra-ZIP virtual read: checks mods/<mod>/<virtual_entry> first, falls back to base .ZIP! */
uint8_t *hm2_vfs_read_scene_entry(const Hm2Vfs *vfs, int scene_idx, const char *ext,
                                  char out_entry_name[256], size_t *out_size, bool *out_from_mod);

#endif /* HM2_VFS_H */
