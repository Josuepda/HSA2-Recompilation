/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hm2/hm2_formats.h"
#include "hm2/hm2_vfs.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <float.h>

static inline uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline float rd_f32(const uint8_t *p) {
    float f;
    memcpy(&f, p, 4);
    return f;
}

/* ============================================================================
 * .TEX Texture Pack Decoder (Supports DXT1, DXT3, PALN 8-bit, and ABGR 32-bit)
 * ============================================================================ */
static void rgb565_to_rgb8(uint16_t c, uint8_t *r, uint8_t *g, uint8_t *b) {
    uint32_t rv = (c >> 11) & 31u;
    uint32_t gv = (c >> 5)  & 63u;
    uint32_t bv =  c        & 31u;
    *r = (uint8_t)((rv * 255u + 15u) / 31u);
    *g = (uint8_t)((gv * 255u + 31u) / 63u);
    *b = (uint8_t)((bv * 255u + 15u) / 31u);
}

static void decode_dxt1(const uint8_t *src, size_t src_len, int w, int h, uint8_t *rgba) {
    int bw = (w + 3) / 4;
    int bh = (h + 3) / 4;
    size_t pos = 0;
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            if (pos + 8 > src_len) return;
            uint16_t c0 = rd_u16(src + pos + 0);
            uint16_t c1 = rd_u16(src + pos + 2);
            uint32_t bits = rd_u32(src + pos + 4);
            pos += 8;

            uint8_t pal[4][4];
            rgb565_to_rgb8(c0, &pal[0][0], &pal[0][1], &pal[0][2]); pal[0][3] = 255;
            rgb565_to_rgb8(c1, &pal[1][0], &pal[1][1], &pal[1][2]); pal[1][3] = 255;
            if (c0 > c1) {
                for (int k = 0; k < 3; ++k) {
                    pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
                    pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
                }
                pal[2][3] = 255;
                pal[3][3] = 255;
            } else {
                for (int k = 0; k < 3; ++k) {
                    pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
                    pal[3][k] = 0;
                }
                pal[2][3] = 255;
                pal[3][3] = 0;
            }

            for (int py = 0; py < 4; ++py) {
                int y = by * 4 + py;
                if (y >= h) continue;
                for (int px = 0; px < 4; ++px) {
                    int x = bx * 4 + px;
                    uint32_t idx = (bits >> (2 * (py * 4 + px))) & 3u;
                    if (x < w) {
                        uint8_t *dst = rgba + ((size_t)y * w + x) * 4;
                        memcpy(dst, pal[idx], 4);
                    }
                }
            }
        }
    }
}

static void decode_dxt3(const uint8_t *src, size_t src_len, int w, int h, uint8_t *rgba) {
    int bw = (w + 3) / 4;
    int bh = (h + 3) / 4;
    size_t pos = 0;
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            if (pos + 16 > src_len) return;
            const uint8_t *alpha_blk = src + pos;
            uint16_t c0 = rd_u16(src + pos + 8);
            uint16_t c1 = rd_u16(src + pos + 10);
            uint32_t bits = rd_u32(src + pos + 12);
            pos += 16;

            uint8_t pal[4][3];
            rgb565_to_rgb8(c0, &pal[0][0], &pal[0][1], &pal[0][2]);
            rgb565_to_rgb8(c1, &pal[1][0], &pal[1][1], &pal[1][2]);
            for (int k = 0; k < 3; ++k) {
                pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
                pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
            }

            for (int py = 0; py < 4; ++py) {
                int y = by * 4 + py;
                if (y >= h) continue;
                uint16_t arow = rd_u16(alpha_blk + py * 2);
                for (int px = 0; px < 4; ++px) {
                    int x = bx * 4 + px;
                    uint32_t idx = (bits >> (2 * (py * 4 + px))) & 3u;
                    uint8_t a4 = (uint8_t)((arow >> (px * 4)) & 0xFu);
                    if (x < w) {
                        uint8_t *dst = rgba + ((size_t)y * w + x) * 4;
                        dst[0] = pal[idx][0];
                        dst[1] = pal[idx][1];
                        dst[2] = pal[idx][2];
                        dst[3] = (uint8_t)(a4 * 17u);
                    }
                }
            }
        }
    }
}

bool hm2_tex_parse(const uint8_t *data, size_t size, Hm2TexPack *out_pack) {
    memset(out_pack, 0, sizeof(*out_pack));
    if (!data || size < 32) return false;

    uint32_t off1 = rd_u32(data + 0);
    if (off1 > size || off1 < 0x10) off1 = (uint32_t)size;

    int cap = 64;
    out_pack->textures = (Hm2Texture *)calloc((size_t)cap, sizeof(Hm2Texture));
    size_t pos = 0x10;

    while (pos + 40 < off1) {
        uint32_t esz = rd_u32(data + pos);
        if (esz <= 40 || pos + esz > size) break;

        char f1[5] = { (char)data[pos+4], (char)data[pos+5], (char)data[pos+6], (char)data[pos+7], 0 };
        bool is_dxt1 = (memcmp(f1, "1TXD", 4) == 0);
        bool is_dxt3 = (memcmp(f1, "3TXD", 4) == 0);
        bool is_paln = (memcmp(f1, "NLAP", 4) == 0);
        bool is_abgr = (memcmp(f1, "ABGR", 4) == 0);

        if (!is_dxt1 && !is_dxt3 && !is_paln && !is_abgr) {
            pos += esz;
            continue;
        }

        uint16_t h = rd_u16(data + pos + 16);
        uint16_t w = rd_u16(data + pos + 18);
        uint32_t mips = rd_u32(data + pos + 20);
        if (w == 0 || h == 0 || w > 4096 || h > 4096) {
            pos += esz;
            continue;
        }

        size_t nstart = pos + 36;
        size_t nend = nstart;
        while (nend < pos + esz && data[nend] != 0) nend++;
        if (nend >= pos + esz - 4) {
            pos += esz;
            continue;
        }

        if (out_pack->count >= cap) {
            cap *= 2;
            out_pack->textures = (Hm2Texture *)realloc(out_pack->textures, (size_t)cap * sizeof(Hm2Texture));
        }
        Hm2Texture *t = &out_pack->textures[out_pack->count++];
        memset(t, 0, sizeof(*t));
        size_t nlen = nend - nstart;
        if (nlen >= sizeof(t->name)) nlen = sizeof(t->name) - 1;
        memcpy(t->name, data + nstart, nlen);
        t->name[nlen] = '\0';
        t->width = w;
        t->height = h;
        t->mip_count = mips;

        size_t p = nend + 1;
        uint32_t dsz = rd_u32(data + p);
        p += 4;
        if (p + dsz > pos + esz) {
            out_pack->count--;
            pos += esz;
            continue;
        }

        t->rgba8 = (uint8_t *)calloc((size_t)w * h, 4);
        if (is_dxt1) {
            snprintf(t->format_tag, sizeof(t->format_tag), "DXT1");
            decode_dxt1(data + p, dsz, w, h, t->rgba8);
        } else if (is_dxt3) {
            snprintf(t->format_tag, sizeof(t->format_tag), "DXT3");
            decode_dxt3(data + p, dsz, w, h, t->rgba8);
        } else if (is_abgr) {
            snprintf(t->format_tag, sizeof(t->format_tag), "RGBA8");
            size_t npx = (size_t)w * h;
            size_t avail = dsz / 4;
            if (avail > npx) avail = npx;
            /* Glacier ABGR tag stores R, G, B, A bytes in little-endian uint32 (0xAABBGGRR) */
            memcpy(t->rgba8, data + p, avail * 4);
        } else if (is_paln) {
            snprintf(t->format_tag, sizeof(t->format_tag), "PAL8");
            const uint8_t *indices = data + p;
            /* Skip mipmaps to reach trailing palette: each mip has uint32 byte_size + bytes */
            size_t pal_pos = p + dsz;
            for (uint32_t m = 1; m < mips && pal_pos + 4 <= pos + esz; ++m) {
                uint32_t msz = rd_u32(data + pal_pos);
                pal_pos += 4 + msz;
            }
            uint8_t palette[256][4];
            for (int c = 0; c < 256; ++c) {
                palette[c][0] = palette[c][1] = palette[c][2] = (uint8_t)c;
                palette[c][3] = 255;
            }
            if (pal_pos + 4 <= pos + esz) {
                uint32_t pcnt = rd_u32(data + pal_pos);
                pal_pos += 4;
                if (pcnt > 256) pcnt = 256;
                for (uint32_t c = 0; c < pcnt && pal_pos + 4 <= pos + esz; ++c, pal_pos += 4) {
                    memcpy(palette[c], data + pal_pos, 4);
                }
            }
            size_t npx = (size_t)w * h;
            if (dsz < npx) npx = dsz;
            for (size_t i = 0; i < npx; ++i) {
                memcpy(t->rgba8 + i * 4, palette[indices[i]], 4);
            }
        }
        pos += esz;
    }
    return out_pack->count > 0;
}

void hm2_tex_free(Hm2TexPack *pack) {
    if (!pack) return;
    for (int i = 0; i < pack->count; ++i) {
        free(pack->textures[i].rgba8);
    }
    free(pack->textures);
    memset(pack, 0, sizeof(*pack));
}

/* ============================================================================
 * .PRM 3D Geometry Decoder (Triangle Strips + Wireframe Splines)
 * ============================================================================ */
static int cmp_u32(const void *a, const void *b) {
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

bool hm2_prm_parse(const uint8_t *data, size_t size, Hm2PrmPack *out_pack) {
    memset(out_pack, 0, sizeof(*out_pack));
    if (!data || size < 32) return false;

    uint32_t poff2 = rd_u32(data + 4);
    uint32_t pcnt  = rd_u32(data + 12);
    if (pcnt == 0 || pcnt > 65535 || poff2 + pcnt * 4 > size) return false;

    uint32_t *offs = (uint32_t *)malloc(pcnt * sizeof(uint32_t));
    for (uint32_t i = 0; i < pcnt; ++i) offs[i] = rd_u32(data + poff2 + i * 4);
    qsort(offs, pcnt, sizeof(uint32_t), cmp_u32);

    out_pack->meshes = (Hm2Mesh *)calloc(pcnt, sizeof(Hm2Mesh));
    out_pack->scene_min = (Hm2Vec3){  FLT_MAX,  FLT_MAX,  FLT_MAX };
    out_pack->scene_max = (Hm2Vec3){ -FLT_MAX, -FLT_MAX, -FLT_MAX };

    for (uint32_t i = 0; i < pcnt; ++i) {
        uint32_t o = offs[i];
        if (i > 0 && o == offs[i - 1]) continue;
        if (o + 76 > size) continue;

        uint32_t ptype    = rd_u32(data + o + 0);
        uint16_t nvtx     = rd_u16(data + o + 22);
        uint32_t bbox_off = rd_u32(data + o + 24);
        uint32_t voff     = rd_u32(data + o + 28);
        uint16_t tex_idx  = rd_u16(data + o + 66);
        uint32_t ioff     = rd_u32(data + o + 68);
        uint32_t icnt     = rd_u32(data + o + 72);

        if (nvtx == 0 || nvtx > 32768 || voff < 0x10 || voff + (size_t)nvtx * 36 > size) continue;
        if (icnt < 3 || ioff < 0x10 || ioff + (size_t)icnt * 2 > size) continue;

        Hm2Mesh *m = &out_pack->meshes[out_pack->count];
        memset(m, 0, sizeof(*m));
        m->chunk_offset = o;
        m->prim_type    = ptype;
        m->is_lines     = ((ptype & 0x30000u) != 0);
        m->tex_index    = tex_idx;
        m->vertex_count = nvtx;
        m->vertices     = (Hm2Vertex *)malloc((size_t)nvtx * sizeof(Hm2Vertex));

        m->bbox_min = (Hm2Vec3){  FLT_MAX,  FLT_MAX,  FLT_MAX };
        m->bbox_max = (Hm2Vec3){ -FLT_MAX, -FLT_MAX, -FLT_MAX };

        for (uint16_t v = 0; v < nvtx; ++v) {
            const uint8_t *vp = data + voff + (size_t)v * 36;
            Hm2Vertex *vx = &m->vertices[v];
            vx->px    = rd_f32(vp + 0);
            vx->py    = rd_f32(vp + 4);
            vx->pz    = rd_f32(vp + 8);
            vx->nx    = rd_f32(vp + 12);
            vx->ny    = rd_f32(vp + 16);
            vx->nz    = rd_f32(vp + 20);
            vx->color = rd_u32(vp + 24);
            vx->u     = rd_f32(vp + 28);
            vx->v     = rd_f32(vp + 32);

            if (vx->px < m->bbox_min.x) m->bbox_min.x = vx->px;
            if (vx->py < m->bbox_min.y) m->bbox_min.y = vx->py;
            if (vx->pz < m->bbox_min.z) m->bbox_min.z = vx->pz;
            if (vx->px > m->bbox_max.x) m->bbox_max.x = vx->px;
            if (vx->py > m->bbox_max.y) m->bbox_max.y = vx->py;
            if (vx->pz > m->bbox_max.z) m->bbox_max.z = vx->pz;
        }
        (void)bbox_off;

        /* Expand Glacier triangle strips or line primitives into flat GPU index buffers */
        const uint8_t *ib = data + ioff;
        uint16_t num_prims = rd_u16(ib);
        uint32_t ipos = 1;
        size_t max_idx = (size_t)icnt * 3 + 16;
        m->indices = (uint16_t *)malloc(max_idx * sizeof(uint16_t));
        uint32_t out_i = 0;

        if (m->is_lines) {
            for (uint16_t p = 0; p < num_prims && ipos < icnt; ++p) {
                uint16_t plen = rd_u16(ib + ipos * 2);
                ipos++;
                if (ipos + plen > icnt) break;
                for (uint16_t k = 0; k + 1 < plen && out_i + 2 <= max_idx; ++k) {
                    uint16_t i0 = rd_u16(ib + (ipos + k) * 2);
                    uint16_t i1 = rd_u16(ib + (ipos + k + 1) * 2);
                    if (i0 < nvtx && i1 < nvtx) {
                        m->indices[out_i++] = i0;
                        m->indices[out_i++] = i1;
                    }
                }
                ipos += plen;
            }
        } else {
            for (uint16_t s = 0; s < num_prims && ipos < icnt; ++s) {
                uint16_t slen = rd_u16(ib + ipos * 2);
                ipos++;
                if (ipos + slen > icnt) break;
                for (uint16_t k = 0; k + 2 < slen && out_i + 3 <= max_idx; ++k) {
                    uint16_t i0 = rd_u16(ib + (ipos + k + 0) * 2);
                    uint16_t i1 = rd_u16(ib + (ipos + k + 1) * 2);
                    uint16_t i2 = rd_u16(ib + (ipos + k + 2) * 2);
                    if (i0 >= nvtx || i1 >= nvtx || i2 >= nvtx) continue;
                    if (i0 == i1 || i1 == i2 || i0 == i2) continue; /* Degenerate strip stitch */
                    if (k & 1) {
                        m->indices[out_i++] = i1;
                        m->indices[out_i++] = i0;
                        m->indices[out_i++] = i2;
                    } else {
                        m->indices[out_i++] = i0;
                        m->indices[out_i++] = i1;
                        m->indices[out_i++] = i2;
                    }
                }
                ipos += slen;
            }
        }

        if (out_i == 0) {
            free(m->vertices);
            free(m->indices);
            continue;
        }
        m->index_count = out_i;
        if (!m->is_lines) {
            if (m->bbox_min.x < out_pack->scene_min.x) out_pack->scene_min.x = m->bbox_min.x;
            if (m->bbox_min.y < out_pack->scene_min.y) out_pack->scene_min.y = m->bbox_min.y;
            if (m->bbox_min.z < out_pack->scene_min.z) out_pack->scene_min.z = m->bbox_min.z;
            if (m->bbox_max.x > out_pack->scene_max.x) out_pack->scene_max.x = m->bbox_max.x;
            if (m->bbox_max.y > out_pack->scene_max.y) out_pack->scene_max.y = m->bbox_max.y;
            if (m->bbox_max.z > out_pack->scene_max.z) out_pack->scene_max.z = m->bbox_max.z;
        }
        out_pack->count++;
    }

    free(offs);
    return out_pack->count > 0;
}

void hm2_prm_free(Hm2PrmPack *pack) {
    if (!pack) return;
    for (int i = 0; i < pack->count; ++i) {
        free(pack->meshes[i].vertices);
        free(pack->meshes[i].indices);
    }
    free(pack->meshes);
    memset(pack, 0, sizeof(*pack));
}

/* ============================================================================
 * .LOC Recursive String Table Parser (CP1252 -> UTF-8)
 * ============================================================================ */
static void latin1_to_utf8(const uint8_t *src, size_t len, char *dst, size_t dst_cap) {
    size_t o = 0;
    for (size_t i = 0; i < len && o + 4 < dst_cap; ++i) {
        uint8_t c = src[i];
        if (c == 0) break;
        if (c < 0x80u) {
            dst[o++] = (char)c;
        } else {
            dst[o++] = (char)(0xC0u | (c >> 6));
            dst[o++] = (char)(0x80u | (c & 0x3Fu));
        }
    }
    dst[o] = '\0';
}

static void loc_push(Hm2LocPack *pack, const char *key_path, const uint8_t *val_bytes, size_t val_len) {
    if (pack->count >= pack->capacity) {
        pack->capacity = (pack->capacity == 0) ? 128 : (pack->capacity * 2);
        pack->entries = (Hm2LocEntry *)realloc(pack->entries, (size_t)pack->capacity * sizeof(Hm2LocEntry));
    }
    Hm2LocEntry *e = &pack->entries[pack->count++];
    snprintf(e->key_path, sizeof(e->key_path), "%s", key_path);
    latin1_to_utf8(val_bytes, val_len, e->value, sizeof(e->value));
}

static void loc_walk_node(const uint8_t *buf, size_t start, size_t end,
                          const char *prefix, Hm2LocPack *pack, int depth) {
    if (depth > 12 || start >= end) return;
    size_t k_end = start;
    while (k_end < end && buf[k_end] != 0) k_end++;
    if (k_end >= end || k_end == start) return;

    char key[128];
    size_t klen = k_end - start;
    if (klen >= sizeof(key)) klen = sizeof(key) - 1;
    memcpy(key, buf + start, klen);
    key[klen] = '\0';

    char full_path[256];
    if (prefix[0]) snprintf(full_path, sizeof(full_path), "%s/%s", prefix, key);
    else           snprintf(full_path, sizeof(full_path), "%s", key);

    size_t p = k_end + 1;
    if (p >= end) return;
    uint8_t cnt = buf[p++];
    if (cnt == 0) return;

    if (cnt == 1) {
        /* Check if leaf string fills until end (or null terminator at end - 1) */
        size_t s_end = p;
        while (s_end < end && buf[s_end] != 0) s_end++;
        if (s_end + 1 >= end) {
            loc_push(pack, full_path, buf + p, s_end - p);
            return;
        }
        /* Single-child sub-folder */
        loc_walk_node(buf, p, end, full_path, pack, depth + 1);
        return;
    }

    size_t table_bytes = (size_t)(cnt - 1) * 4;
    if (p + table_bytes > end) return;
    size_t children_base = p + table_bytes;

    for (uint8_t i = 0; i < cnt; ++i) {
        size_t c_start = (i == 0) ? children_base : (children_base + rd_u32(buf + p + (size_t)(i - 1) * 4));
        size_t c_end   = (i + 1 < cnt) ? (children_base + rd_u32(buf + p + (size_t)i * 4)) : end;
        if (c_start < c_end && c_end <= end) {
            loc_walk_node(buf, c_start, c_end, full_path, pack, depth + 1);
        }
    }
}

bool hm2_loc_parse(const uint8_t *data, size_t size, Hm2LocPack *out_pack) {
    memset(out_pack, 0, sizeof(*out_pack));
    if (!data || size < 4) return false;
    uint8_t root_cnt = data[0];
    if (root_cnt == 1) {
        loc_walk_node(data, 1, size, "", out_pack, 0);
    } else if (root_cnt > 1 && 1 + (size_t)(root_cnt - 1) * 4 < size) {
        size_t p = 1;
        size_t base = p + (size_t)(root_cnt - 1) * 4;
        for (uint8_t i = 0; i < root_cnt; ++i) {
            size_t cs = (i == 0) ? base : (base + rd_u32(data + p + (size_t)(i - 1) * 4));
            size_t ce = (i + 1 < root_cnt) ? (base + rd_u32(data + p + (size_t)i * 4)) : size;
            if (cs < ce && ce <= size) loc_walk_node(data, cs, ce, "", out_pack, 0);
        }
    }
    return out_pack->count > 0;
}

void hm2_loc_free(Hm2LocPack *pack) {
    if (!pack) return;
    free(pack->entries);
    memset(pack, 0, sizeof(*pack));
}

/* ============================================================================
 * .WHD Audio Directory Parser
 * ============================================================================ */
bool hm2_whd_parse(const uint8_t *whd_data, size_t whd_size, const char *wav_path, Hm2AudioBank *out_bank) {
    memset(out_bank, 0, sizeof(*out_bank));
    if (!whd_data || whd_size < 24) return false;
    if (wav_path) snprintf(out_bank->wav_filepath, sizeof(out_bank->wav_filepath), "%s", wav_path);

    int cap = 64;
    out_bank->entries = (Hm2SoundEntry *)calloc((size_t)cap, sizeof(Hm2SoundEntry));

    /* Scan entries starting at offset 0x10: null-terminated Sound\*.wav path + header struct */
    size_t p = 0x10;
    uint32_t running_wav_off = 0;
    while (p + 32 < whd_size) {
        /* Find printable path containing .wav or .WAV */
        while (p < whd_size && (whd_data[p] < 32 || whd_data[p] > 126)) p++;
        if (p + 28 >= whd_size) break;
        size_t end = p;
        while (end < whd_size && whd_data[end] >= 32 && whd_data[end] <= 126) end++;
        if (end >= whd_size || whd_data[end] != 0 || end - p < 5) { p = end + 1; continue; }

        char name[256];
        size_t nlen = end - p;
        if (nlen >= sizeof(name)) nlen = sizeof(name) - 1;
        memcpy(name, whd_data + p, nlen);
        name[nlen] = '\0';

        if (!strstr(name, ".wav") && !strstr(name, ".WAV") && !strstr(name, "Sound") && !strstr(name, "Waves")) {
            p = end + 1;
            continue;
        }

        size_t h = end + 1;
        /* Align / read metadata fields after string */
        if (h + 28 > whd_size) break;
        uint32_t bits    = rd_u32(whd_data + h + 4);
        uint32_t srate   = rd_u32(whd_data + h + 12);
        uint32_t byte_sz = rd_u32(whd_data + h + 20);
        uint32_t wav_off = rd_u32(whd_data + h + 24);

        if (srate < 4000 || srate > 96000) srate = 22050;
        if (bits != 8 && bits != 16) bits = 16;
        if (byte_sz == 0 || byte_sz > 64 * 1024 * 1024) byte_sz = 44100;

        if (out_bank->count >= cap) {
            cap *= 2;
            out_bank->entries = (Hm2SoundEntry *)realloc(out_bank->entries, (size_t)cap * sizeof(Hm2SoundEntry));
        }
        Hm2SoundEntry *se = &out_bank->entries[out_bank->count++];
        snprintf(se->virtual_path, sizeof(se->virtual_path), "%s", name);
        se->sample_rate     = srate;
        se->channels        = 1;
        se->bits_per_sample = (uint16_t)bits;
        se->wav_offset      = (wav_off > 0 && wav_off < 512 * 1024 * 1024) ? wav_off : running_wav_off;
        se->byte_length     = byte_sz;
        running_wav_off += byte_sz;

        p = h + 28;
    }
    return out_bank->count > 0;
}

void hm2_whd_free(Hm2AudioBank *bank) {
    if (!bank) return;
    free(bank->entries);
    memset(bank, 0, sizeof(*bank));
}

uint8_t *hm2_glacier_decompress_container(const uint8_t *data, size_t size, size_t *out_size) {
    if (!data || size <= 9) return NULL;
    uint32_t usz = rd_u32(data + 0);
    if (usz == 0 || usz > 128 * 1024 * 1024) return NULL;
    uint8_t *dst = (uint8_t *)malloc(usz + 1);
    if (!dst) return NULL;
    size_t actual = 0;
    if (!hm2_inflate_raw(data + 9, size - 9, dst, usz, &actual)) {
        free(dst);
        return NULL;
    }
    dst[actual] = '\0';
    if (out_size) *out_size = actual;
    return dst;
}
