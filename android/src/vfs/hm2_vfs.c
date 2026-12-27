/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hm2/hm2_vfs.h"
#include "hm2/hm2_platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Dependency-Free RFC-1951 Raw DEFLATE Decompressor (for .ZIP, .ZGF, .GMS)
 * ============================================================================ */
typedef struct BitReader {
    const uint8_t *src;
    size_t         len;
    size_t         pos;
    uint32_t       bitbuf;
    int            bitcnt;
} BitReader;

static inline uint32_t br_bits(BitReader *br, int n) {
    while (br->bitcnt < n) {
        uint8_t b = (br->pos < br->len) ? br->src[br->pos++] : 0;
        br->bitbuf |= ((uint32_t)b << br->bitcnt);
        br->bitcnt += 8;
    }
    uint32_t val = br->bitbuf & ((1u << n) - 1u);
    br->bitbuf >>= n;
    br->bitcnt -= n;
    return val;
}

typedef struct HuffTable {
    uint16_t counts[16];
    uint16_t symbols[288];
} HuffTable;

static bool huff_build(HuffTable *ht, const uint8_t *lengths, int num_syms) {
    memset(ht->counts, 0, sizeof(ht->counts));
    for (int i = 0; i < num_syms; ++i) {
        if (lengths[i] > 15) return false;
        ht->counts[lengths[i]]++;
    }
    ht->counts[0] = 0;
    uint16_t offs[16];
    uint16_t sum = 0;
    for (int len = 1; len <= 15; ++len) {
        offs[len] = sum;
        sum += ht->counts[len];
    }
    for (int i = 0; i < num_syms; ++i) {
        if (lengths[i] != 0) {
            ht->symbols[offs[lengths[i]]++] = (uint16_t)i;
        }
    }
    return true;
}

static int huff_decode(BitReader *br, const HuffTable *ht) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= (int)br_bits(br, 1);
        int count = ht->counts[len];
        if (code - count < first) {
            return ht->symbols[index + (code - first)];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

bool hm2_inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap, size_t *out_len) {
    static const uint16_t len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t len_ext[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t dist_ext[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t clen_order[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    BitReader br = { src, src_len, 0, 0, 0 };
    size_t out = 0;
    uint32_t bfinal = 0;

    do {
        bfinal = br_bits(&br, 1);
        uint32_t btype = br_bits(&br, 2);
        if (btype == 0) {
            /* Uncompressed block */
            br.bitbuf = 0;
            br.bitcnt = 0;
            if (br.pos + 4 > br.len) return false;
            uint16_t blk_len = (uint16_t)(br.src[br.pos] | (br.src[br.pos + 1] << 8));
            br.pos += 4;
            if (br.pos + blk_len > br.len || out + blk_len > dst_cap) return false;
            memcpy(dst + out, br.src + br.pos, blk_len);
            br.pos += blk_len;
            out += blk_len;
        } else if (btype == 1 || btype == 2) {
            HuffTable litlen_ht, dist_ht;
            uint8_t lengths[320];
            if (btype == 1) {
                for (int i = 0; i <= 143; ++i)   lengths[i] = 8;
                for (int i = 144; i <= 255; ++i) lengths[i] = 9;
                for (int i = 256; i <= 279; ++i) lengths[i] = 7;
                for (int i = 280; i <= 287; ++i) lengths[i] = 8;
                huff_build(&litlen_ht, lengths, 288);
                for (int i = 0; i < 30; ++i) lengths[i] = 5;
                huff_build(&dist_ht, lengths, 30);
            } else {
                int hlit  = (int)br_bits(&br, 5) + 257;
                int hdist = (int)br_bits(&br, 5) + 1;
                int hclen = (int)br_bits(&br, 4) + 4;
                uint8_t clens[19] = {0};
                for (int i = 0; i < hclen; ++i) clens[clen_order[i]] = (uint8_t)br_bits(&br, 3);
                HuffTable code_ht;
                if (!huff_build(&code_ht, clens, 19)) return false;

                int idx = 0;
                int total = hlit + hdist;
                while (idx < total) {
                    int sym = huff_decode(&br, &code_ht);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        lengths[idx++] = (uint8_t)sym;
                    } else {
                        uint8_t rep_val = 0;
                        int rep_cnt = 0;
                        if (sym == 16) {
                            if (idx == 0) return false;
                            rep_val = lengths[idx - 1];
                            rep_cnt = 3 + (int)br_bits(&br, 2);
                        } else if (sym == 17) {
                            rep_cnt = 3 + (int)br_bits(&br, 3);
                        } else {
                            rep_cnt = 11 + (int)br_bits(&br, 7);
                        }
                        if (idx + rep_cnt > total) return false;
                        while (rep_cnt-- > 0) lengths[idx++] = rep_val;
                    }
                }
                if (!huff_build(&litlen_ht, lengths, hlit)) return false;
                if (!huff_build(&dist_ht, lengths + hlit, hdist)) return false;
            }

            for (;;) {
                int sym = huff_decode(&br, &litlen_ht);
                if (sym < 0) return false;
                if (sym < 256) {
                    if (out >= dst_cap) return false;
                    dst[out++] = (uint8_t)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    sym -= 257;
                    if (sym >= 29) return false;
                    size_t copy_len = len_base[sym] + br_bits(&br, len_ext[sym]);
                    int dsym = huff_decode(&br, &dist_ht);
                    if (dsym < 0 || dsym >= 30) return false;
                    size_t dist = dist_base[dsym] + br_bits(&br, dist_ext[dsym]);
                    if (dist > out || out + copy_len > dst_cap) return false;
                    for (size_t k = 0; k < copy_len; ++k) {
                        dst[out] = dst[out - dist];
                        out++;
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    if (out_len) *out_len = out;
    return true;
}

/* ============================================================================
 * Streaming Disk-Backed PKZIP Archive Reader (Zero Full-Archive RAM Copy!)
 * Reads ONLY the EOCD + Central Directory index (a few KB) into RAM and streams
 * compressed entries on-demand via fseek/fread — critical for 1.3 GB RAM devices.
 * ============================================================================ */
static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool hm2_zip_read_raw_range(const Hm2ZipArchive *za, size_t offset, void *dst, size_t len) {
    if (!za || !dst || offset + len > za->raw_size) return false;
    if (len == 0) return true;
    if (za->raw_file) {
        memcpy(dst, za->raw_file + offset, len);
        return true;
    }
    if (!za->fp) return false;
    if (fseek(za->fp, (long)offset, SEEK_SET) != 0) return false;
    return fread(dst, 1, len, za->fp) == len;
}

bool hm2_zip_open(Hm2ZipArchive *za, const char *path) {
    memset(za, 0, sizeof(*za));
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long fsz = ftell(fp);
    if (fsz < 22) { fclose(fp); return false; }

    za->fp       = fp;
    za->raw_file = NULL;
    za->raw_size = (size_t)fsz;
    snprintf(za->zip_path, sizeof(za->zip_path), "%s", path);

    /* Read only the tail (<= 65557 bytes) to locate End of Central Directory (PK\x05\x06) */
    size_t tail_len = (za->raw_size > 65557u) ? 65557u : za->raw_size;
    size_t tail_off = za->raw_size - tail_len;
    uint8_t *tail = (uint8_t *)malloc(tail_len);
    if (!tail || !hm2_zip_read_raw_range(za, tail_off, tail, tail_len)) {
        free(tail);
        hm2_zip_close(za);
        return false;
    }

    size_t eocd_rel = tail_len;
    for (size_t p = tail_len - 22u; ; --p) {
        if (rd_le32(tail + p) == 0x06054b50u) {
            eocd_rel = p;
            break;
        }
        if (p == 0) break;
    }
    if (eocd_rel == tail_len) {
        free(tail);
        hm2_zip_close(za);
        return false;
    }

    uint16_t num_entries = rd_le16(tail + eocd_rel + 10);
    uint32_t cd_size     = rd_le32(tail + eocd_rel + 12);
    uint32_t cd_offset   = rd_le32(tail + eocd_rel + 16);
    free(tail);

    if (num_entries == 0 || cd_offset >= za->raw_size || cd_size == 0 || (size_t)cd_offset + cd_size > za->raw_size) {
        hm2_zip_close(za);
        return false;
    }

    /* Read ONLY the Central Directory bytes (typically 2-16 KB), never the compressed assets */
    uint8_t *cd_buf = (uint8_t *)malloc(cd_size);
    if (!cd_buf || !hm2_zip_read_raw_range(za, cd_offset, cd_buf, cd_size)) {
        free(cd_buf);
        hm2_zip_close(za);
        return false;
    }

    za->entries = (Hm2ZipEntry *)calloc(num_entries, sizeof(Hm2ZipEntry));
    if (!za->entries) {
        free(cd_buf);
        hm2_zip_close(za);
        return false;
    }

    size_t p = 0;
    int valid = 0;
    for (uint16_t i = 0; i < num_entries && p + 46u <= cd_size; ++i) {
        if (rd_le32(cd_buf + p) != 0x02014b50u) break;
        Hm2ZipEntry *e = &za->entries[valid++];
        e->method           = rd_le16(cd_buf + p + 10);
        e->comp_size        = rd_le32(cd_buf + p + 20);
        e->uncomp_size      = rd_le32(cd_buf + p + 24);
        uint16_t fn_len     = rd_le16(cd_buf + p + 28);
        uint16_t ex_len     = rd_le16(cd_buf + p + 30);
        uint16_t cm_len     = rd_le16(cd_buf + p + 32);
        e->local_hdr_offset = rd_le32(cd_buf + p + 42);
        size_t copy_fn = (fn_len < sizeof(e->name) - 1) ? fn_len : (sizeof(e->name) - 1);
        if (p + 46u + copy_fn <= cd_size) {
            memcpy(e->name, cd_buf + p + 46u, copy_fn);
            e->name[copy_fn] = '\0';
        }
        p += 46u + fn_len + ex_len + cm_len;
    }
    free(cd_buf);
    za->entry_count = valid;
    if (valid <= 0) {
        hm2_zip_close(za);
        return false;
    }
    return true;
}

void hm2_zip_close(Hm2ZipArchive *za) {
    if (!za) return;
    if (za->fp) fclose(za->fp);
    free(za->raw_file);
    free(za->entries);
    memset(za, 0, sizeof(*za));
}

uint8_t *hm2_zip_extract_index(const Hm2ZipArchive *za, int index, size_t *out_size) {
    if (!za || index < 0 || index >= za->entry_count) return NULL;
    const Hm2ZipEntry *e = &za->entries[index];
    size_t lhof = e->local_hdr_offset;
    uint8_t lhdr[30];
    if (!hm2_zip_read_raw_range(za, lhof, lhdr, 30u)) return NULL;
    if (rd_le32(lhdr) != 0x04034b50u) return NULL;
    uint16_t fn_len = rd_le16(lhdr + 26);
    uint16_t ex_len = rd_le16(lhdr + 28);
    size_t data_off = lhof + 30u + fn_len + ex_len;
    if (data_off + e->comp_size > za->raw_size) return NULL;

    uint8_t *buf = (uint8_t *)malloc(e->uncomp_size + 1u);
    if (!buf) return NULL;

    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size || !hm2_zip_read_raw_range(za, data_off, buf, e->uncomp_size)) {
            free(buf);
            return NULL;
        }
    } else if (e->method == 8) {
        uint8_t *comp = (uint8_t *)malloc(e->comp_size);
        if (!comp || !hm2_zip_read_raw_range(za, data_off, comp, e->comp_size)) {
            free(comp);
            free(buf);
            return NULL;
        }
        size_t actual = 0;
        bool ok = hm2_inflate_raw(comp, e->comp_size, buf, e->uncomp_size, &actual);
        free(comp);
        if (!ok) {
            free(buf);
            return NULL;
        }
    } else {
        free(buf);
        return NULL;
    }
    buf[e->uncomp_size] = '\0';
    if (out_size) *out_size = e->uncomp_size;
    return buf;
}

uint8_t *hm2_zip_extract_by_ext(const Hm2ZipArchive *za, const char *ext, char *out_entry_name, size_t *out_size) {
    if (!za || !ext) return NULL;
    size_t ext_len = strlen(ext);
    for (int i = 0; i < za->entry_count; ++i) {
        size_t nlen = strlen(za->entries[i].name);
        if (nlen >= ext_len && hm2_stricmp(za->entries[i].name + nlen - ext_len, ext) == 0) {
            if (out_entry_name) snprintf(out_entry_name, 256, "%s", za->entries[i].name);
            return hm2_zip_extract_index(za, i, out_size);
        }
    }
    return NULL;
}

/* ============================================================================
 * Non-Destructive Mod Overlay VFS (mods/<mod>/ > game_files/ Read-Only)
 * ============================================================================ */
static bool file_exists_ro(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fclose(fp);
    return true;
}

static uint8_t *read_entire_file(const char *path, size_t *out_size) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[rd] = '\0';
    if (out_size) *out_size = rd;
    return buf;
}

static void discover_scenes_rec(Hm2Vfs *vfs, const char *base_scenes_dir, const char *rel_prefix, int *cap) {
    Hm2Dir *dir = hm2_dir_open(base_scenes_dir);
    if (!dir) return;
    Hm2DirEntry ent;
    while (hm2_dir_next(dir, &ent)) {
        char full[HM2_MAX_PATH];
        snprintf(full, sizeof(full), "%s" HM2_PATH_SEP_STR "%s", base_scenes_dir, ent.name);
        if (ent.is_dir) {
            char next_rel[256];
            if (rel_prefix[0]) snprintf(next_rel, sizeof(next_rel), "%s/%s", rel_prefix, ent.name);
            else snprintf(next_rel, sizeof(next_rel), "%s", ent.name);
            discover_scenes_rec(vfs, full, next_rel, cap);
        } else {
            size_t len = strlen(ent.name);
            if (len > 4 && hm2_stricmp(ent.name + len - 4, ".ZIP") == 0) {
                if (vfs->scene_count >= *cap) {
                    *cap = (*cap == 0) ? 128 : (*cap * 2);
                    vfs->scenes = (Hm2VfsSceneInfo *)realloc(vfs->scenes, sizeof(Hm2VfsSceneInfo) * (size_t)(*cap));
                }
                Hm2VfsSceneInfo *sc = &vfs->scenes[vfs->scene_count++];
                memset(sc, 0, sizeof(*sc));
                char stem[128];
                snprintf(stem, sizeof(stem), "%.*s", (int)(len - 4), ent.name);
                if (rel_prefix[0]) {
                    snprintf(sc->name, sizeof(sc->name), "%s/%s", rel_prefix, stem);
                    snprintf(sc->rel_zip, sizeof(sc->rel_zip), "Scenes/%s/%s", rel_prefix, ent.name);
                } else {
                    snprintf(sc->name, sizeof(sc->name), "%s", stem);
                    snprintf(sc->rel_zip, sizeof(sc->rel_zip), "Scenes/%s", ent.name);
                }

                char mod_src[128] = {0};
                hm2_vfs_resolve_read(vfs, sc->rel_zip, sc->resolved_zip, mod_src);
                if (mod_src[0]) {
                    sc->overridden_by_mod = true;
                    snprintf(sc->mod_source, sizeof(sc->mod_source), "%s", mod_src);
                }

                char rel_whd[256], rel_wav[256];
                snprintf(rel_whd, sizeof(rel_whd), "%.*s.WHD", (int)(strlen(sc->rel_zip) - 4), sc->rel_zip);
                snprintf(rel_wav, sizeof(rel_wav), "%.*s.WAV", (int)(strlen(sc->rel_zip) - 4), sc->rel_zip);
                hm2_vfs_resolve_read(vfs, rel_whd, sc->resolved_whd, NULL);
                hm2_vfs_resolve_read(vfs, rel_wav, sc->resolved_wav, NULL);
            }
        }
    }
    hm2_dir_close(dir);
}

bool hm2_vfs_init(Hm2Vfs *vfs, const Hm2Config *cfg) {
    memset(vfs, 0, sizeof(*vfs));
    snprintf(vfs->game_dir,     sizeof(vfs->game_dir),     "%s", cfg->game_dir);
    snprintf(vfs->mods_dir,     sizeof(vfs->mods_dir),     "%s", cfg->mods_dir);
    snprintf(vfs->userdata_dir, sizeof(vfs->userdata_dir), "%s", cfg->userdata_dir);

    for (int i = 0; i < cfg->mod_count && vfs->active_mod_count < HM2_MAX_MODS; ++i) {
        if (cfg->mods[i].enabled) {
            snprintf(vfs->active_mods[vfs->active_mod_count++], 128, "%s", cfg->mods[i].id);
        }
    }

    char scenes_root[HM2_MAX_PATH];
    snprintf(scenes_root, sizeof(scenes_root), "%s" HM2_PATH_SEP_STR "Scenes", vfs->game_dir);
    hm2_normalize_slashes(scenes_root);
    int cap = 0;
    discover_scenes_rec(vfs, scenes_root, "", &cap);
    return true;
}

void hm2_vfs_shutdown(Hm2Vfs *vfs) {
    if (!vfs) return;
    free(vfs->scenes);
    memset(vfs, 0, sizeof(*vfs));
}

bool hm2_vfs_resolve_read(const Hm2Vfs *vfs, const char *virtual_rel_path,
                          char out_real_path[HM2_MAX_PATH], char out_source_mod[128]) {
    if (out_source_mod) out_source_mod[0] = '\0';
    /* 1. Highest priority: enabled mods in order (index 0 = top priority in Launcher) */
    for (int i = 0; i < vfs->active_mod_count; ++i) {
        char mod_root[HM2_MAX_PATH], candidate[HM2_MAX_PATH];
        snprintf(mod_root, sizeof(mod_root), "%s" HM2_PATH_SEP_STR "%s", vfs->mods_dir, vfs->active_mods[i]);
        hm2_normalize_slashes(mod_root);
        if (hm2_resolve_path_ci(mod_root, virtual_rel_path, candidate, sizeof(candidate)) && file_exists_ro(candidate)) {
            if (out_real_path) snprintf(out_real_path, HM2_MAX_PATH, "%s", candidate);
            if (out_source_mod) snprintf(out_source_mod, 128, "%s", vfs->active_mods[i]);
            return true;
        }
    }
    /* 2. Fallback: immutable original game_files/ directory */
    char orig[HM2_MAX_PATH];
    if (hm2_resolve_path_ci(vfs->game_dir, virtual_rel_path, orig, sizeof(orig)) && file_exists_ro(orig)) {
        if (out_real_path) snprintf(out_real_path, HM2_MAX_PATH, "%s", orig);
        return true;
    }
    if (out_real_path) out_real_path[0] = '\0';
    return false;
}

uint8_t *hm2_vfs_read_file(const Hm2Vfs *vfs, const char *virtual_rel_path,
                           size_t *out_size, char out_source_mod[128]) {
    char resolved[HM2_MAX_PATH];
    if (!hm2_vfs_resolve_read(vfs, virtual_rel_path, resolved, out_source_mod)) return NULL;
    return read_entire_file(resolved, out_size);
}

uint8_t *hm2_vfs_read_scene_entry(const Hm2Vfs *vfs, int scene_idx, const char *ext,
                                  char out_entry_name[256], size_t *out_size, bool *out_from_mod) {
    if (!vfs || scene_idx < 0 || scene_idx >= vfs->scene_count) return NULL;
    if (out_from_mod) *out_from_mod = false;

    const Hm2VfsSceneInfo *sc = &vfs->scenes[scene_idx];
    Hm2ZipArchive za;
    if (!hm2_zip_open(&za, sc->resolved_zip)) return NULL;

    char entry_name[256] = {0};
    size_t ext_len = strlen(ext);
    int found_idx = -1;
    for (int i = 0; i < za.entry_count; ++i) {
        size_t nlen = strlen(za.entries[i].name);
        if (nlen >= ext_len && hm2_stricmp(za.entries[i].name + nlen - ext_len, ext) == 0) {
            found_idx = i;
            snprintf(entry_name, sizeof(entry_name), "%s", za.entries[i].name);
            break;
        }
    }
    if (found_idx < 0) {
        hm2_zip_close(&za);
        return NULL;
    }
    if (out_entry_name) snprintf(out_entry_name, 256, "%s", entry_name);

    /* Intra-ZIP loose file override check inside enabled mods! */
    for (int m = 0; m < vfs->active_mod_count; ++m) {
        char loose_mod_path[HM2_MAX_PATH];
        snprintf(loose_mod_path, sizeof(loose_mod_path), "%s" HM2_PATH_SEP_STR "%s" HM2_PATH_SEP_STR "%s",
                 vfs->mods_dir, vfs->active_mods[m], entry_name);
        hm2_normalize_slashes(loose_mod_path);
        if (file_exists_ro(loose_mod_path)) {
            hm2_zip_close(&za);
            if (out_from_mod) *out_from_mod = true;
            return read_entire_file(loose_mod_path, out_size);
        }
    }

    if (sc->overridden_by_mod && out_from_mod) *out_from_mod = true;
    uint8_t *buf = hm2_zip_extract_index(&za, found_idx, out_size);
    hm2_zip_close(&za);
    return buf;
}
