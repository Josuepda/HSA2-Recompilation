/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HM2_I18N_H
#define HM2_I18N_H

#include "hm2_types.h"
#include "hm2_config.h"
#include "hm2_vfs.h"

/* Struct-of-Arrays (SoA) + Flat String Arena + O(1) FNV-1a Open-Addressing Hash Table */
typedef struct Hm2I18n {
    Hm2LangId  current_lang;
    char       locales_dir[HM2_MAX_PATH];
    int        count;
    int        capacity;
    uint32_t  *key_off;
    uint32_t  *val_off;
    uint64_t  *ht_hash;
    int32_t   *ht_idx;
    int        ht_mask;
    char      *arena;
    size_t     arena_len;
    size_t     arena_cap;
    char      *extra_chars; /* Unique non-ASCII UTF-8 glyphs collected from active catalog */
    size_t     extra_chars_len;
} Hm2I18n;

bool        hm2_i18n_init(Hm2I18n *i18n, const char *locales_dir, Hm2LangId lang, const Hm2Vfs *vfs);
void        hm2_i18n_shutdown(Hm2I18n *i18n);
bool        hm2_i18n_set_language(Hm2I18n *i18n, Hm2LangId lang, const Hm2Vfs *vfs);
const char *hm2_i18n_tr(const Hm2I18n *i18n, const char *key, const char *fallback_utf8);

/* Rebuilds a Glacier .ZIP archive in memory with external UTF-8 translations patched into its .LOC entry */
uint8_t    *hm2_i18n_build_patched_zip(const Hm2I18n *i18n, const Hm2Vfs *vfs,
                                       const char *real_zip_path, size_t *out_zip_size);

/* Low-RAM Mobile Streaming Variant: streams patched .ZIP directly to flash file (< 128 KB peak RAM!) */
bool        hm2_i18n_build_patched_zip_to_file(const Hm2I18n *i18n, const Hm2Vfs *vfs,
                                               const char *real_zip_path, const char *out_file_path);

#endif /* HM2_I18N_H */
