/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl_overlay.h — Self-contained OpenGL 1.x 2D Serif-Style Text & 3D Co-op Entity Renderer
 *
 * Used by both Linux (hm2_gl1_linux.c) and Windows OpenGL mode (hm2_win32_gl_dx.c)
 * to render:
 *  - Crisp Hitman 2 style menu/HUD text (shadowed, proportional stroke glyphs supporting Latin/PT/ES/FR/DE/IT)
 *  - 3D Agent 47 Co-op Partner avatar (black suit, white shirt, crimson tie, posture, muzzle flash)
 *  - 3D Dropped World Items for Player 1 <-> Player 2 interaction
 */
#ifndef HM2_GL_OVERLAY_H
#define HM2_GL_OVERLAY_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>

typedef struct Hm2GlOverlayVtbl {
    void (*Begin)(uint32_t mode);
    void (*End)(void);
    void (*Vertex2f)(float x, float y);
    void (*Vertex3f)(float x, float y, float z);
    void (*Color4ub)(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void (*LineWidth)(float w);
} Hm2GlOverlayVtbl;

/* Minimal 5x7 crisp bitmap font (ASCII 32..95, lowercase mapped to uppercase with small-caps feel) */
static const uint8_t k_hm2_font5x7[64][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x04,0x04,0x04,0x04,0x00,0x04,0x00}, /* '!' */
    {0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x0A,0x1F,0x0A,0x1F,0x0A,0x00,0x00}, /* '#' */
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, /* '$' */
    {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, /* '%' */
    {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, /* '&' */
    {0x04,0x04,0x00,0x00,0x00,0x00,0x00}, /* ''' */
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, /* '(' */
    {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, /* ')' */
    {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, /* '*' */
    {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x04,0x08}, /* ',' */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x04,0x00}, /* '.' */
    {0x01,0x02,0x02,0x04,0x08,0x08,0x10}, /* '/' */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* '0' */
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* '1' */
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* '2' */
    {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}, /* '3' */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* '4' */
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* '5' */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* '6' */
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* '7' */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* '8' */
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* '9' */
    {0x00,0x04,0x00,0x00,0x00,0x04,0x00}, /* ':' */
    {0x00,0x04,0x00,0x00,0x00,0x04,0x08}, /* ';' */
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, /* '<' */
    {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, /* '=' */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, /* '>' */
    {0x0E,0x11,0x01,0x06,0x04,0x00,0x04}, /* '?' */
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, /* '@' */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'A' */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* 'B' */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* 'C' */
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* 'D' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* 'E' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* 'F' */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* 'G' */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'H' */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* 'I' */
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* 'J' */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* 'K' */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* 'L' */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* 'M' */
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* 'N' */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'O' */
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* 'P' */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* 'Q' */
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* 'R' */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* 'S' */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* 'T' */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'U' */
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* 'V' */
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* 'W' */
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* 'X' */
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* 'Y' */
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* 'Z' */
    {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, /* '[' */
    {0x10,0x08,0x08,0x04,0x02,0x02,0x01}, /* '\' */
    {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, /* ']' */
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}  /* '_' */
};

/* Fold UTF-8 accented Latin characters (PT/ES/FR/DE/IT) into crisp uppercase ASCII glyphs */
static inline char hm2_gl_next_glyph(const unsigned char **pp) {
    unsigned char c = *(*pp)++;
    if (c < 0x80u) {
        if (c >= 'a' && c <= 'z') return (char)(c - 32);
        return (char)c;
    }
    if (c == 0xC3u && **pp) {
        unsigned char c2 = *(*pp)++;
        if ((c2 >= 0x80u && c2 <= 0x85u) || (c2 >= 0xA0u && c2 <= 0xA5u)) return 'A';
        if (c2 == 0x87u || c2 == 0xA7u) return 'C';
        if ((c2 >= 0x88u && c2 <= 0x8Bu) || (c2 >= 0xA8u && c2 <= 0xABu)) return 'E';
        if ((c2 >= 0x8Cu && c2 <= 0x8Fu) || (c2 >= 0xACu && c2 <= 0xAFu)) return 'I';
        if (c2 == 0x91u || c2 == 0xB1u) return 'N';
        if ((c2 >= 0x92u && c2 <= 0x96u) || (c2 >= 0xB2u && c2 <= 0xB6u)) return 'O';
        if ((c2 >= 0x99u && c2 <= 0x9Cu) || (c2 >= 0xB9u && c2 <= 0xBCu)) return 'U';
        return '?';
    }
    /* Skip multi-byte UTF-8 continuation bytes */
    while ((**pp & 0xC0u) == 0x80u) (*pp)++;
    return ' ';
}

static inline void hm2_gl_draw_text_2d(const Hm2GlOverlayVtbl *gl,
                                       float x, float y, float pixel_height,
                                       uint32_t rgba, const char *utf8_text) {
    if (!gl || !gl->Begin || !gl->End || !gl->Vertex2f || !gl->Color4ub || !utf8_text) return;
    float s = pixel_height / 7.0f;
    if (s < 1.0f) s = 1.0f;
    uint8_t r = (uint8_t)(rgba & 0xFFu);
    uint8_t g = (uint8_t)((rgba >> 8) & 0xFFu);
    uint8_t b = (uint8_t)((rgba >> 16) & 0xFFu);
    uint8_t a = (uint8_t)((rgba >> 24) & 0xFFu);

    /* Subtle drop shadow (Hitman 2 menu style) + main crisp glyph pass */
    for (int pass = 0; pass < 2; ++pass) {
        float ox = (pass == 0) ? (s * 0.65f) : 0.0f;
        float oy = (pass == 0) ? (s * 0.65f) : 0.0f;
        if (pass == 0) gl->Color4ub(0, 0, 0, (uint8_t)((a * 170u) >> 8));
        else           gl->Color4ub(r, g, b, a);

        float cx = x + ox;
        const unsigned char *p = (const unsigned char *)utf8_text;
        gl->Begin(0x0007u /* GL_QUADS */);
        while (*p) {
            char ch = hm2_gl_next_glyph(&p);
            int idx = (int)ch - 32;
            if (idx >= 0 && idx < 64) {
                for (int row = 0; row < 7; ++row) {
                    uint8_t bits = k_hm2_font5x7[idx][row];
                    for (int col = 0; col < 5; ++col) {
                        if (bits & (1u << (4 - col))) {
                            float px = cx + (float)col * s;
                            float py = y + oy + (float)row * s;
                            gl->Vertex2f(px, py);
                            gl->Vertex2f(px + s, py);
                            gl->Vertex2f(px + s, py + s);
                            gl->Vertex2f(px, py + s);
                        }
                    }
                }
            }
            cx += 6.2f * s;
        }
        gl->End();
    }
}

/* Helper to draw an oriented 3D box in Glacier world units (1 unit ~ 1 cm, Agent 47 ~ 180 units tall) */
static inline void hm2_gl_draw_box_3d(const Hm2GlOverlayVtbl *gl,
                                      const float center[3], float yaw_rad,
                                      float lx, float ly, float lz,
                                      float hx, float hy, float hz,
                                      uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    float cy = cosf(yaw_rad), sy = sinf(yaw_rad);
    float c[8][3];
    static const float sx[8] = {-1, 1, 1,-1,-1, 1, 1,-1};
    static const float syv[8]= {-1,-1, 1, 1,-1,-1, 1, 1};
    static const float sz[8] = {-1,-1,-1,-1, 1, 1, 1, 1};
    for (int i = 0; i < 8; ++i) {
        float px = lx + sx[i] * hx;
        float py = ly + syv[i] * hy;
        float pz = lz + sz[i] * hz;
        c[i][0] = center[0] + px * cy + pz * sy;
        c[i][1] = center[1] + py;
        c[i][2] = center[2] - px * sy + pz * cy;
    }
    static const int faces[6][4] = {
        {0,1,2,3}, {4,5,6,7}, {0,1,5,4}, {2,3,7,6}, {1,2,6,5}, {3,0,4,7}
    };
    gl->Color4ub(r, g, b, a);
    gl->Begin(0x0007u /* GL_QUADS */);
    for (int f = 0; f < 6; ++f) {
        for (int v = 0; v < 4; ++v) {
            const float *p = c[faces[f][v]];
            gl->Vertex3f(p[0], p[1], p[2]);
        }
    }
    gl->End();
}

/* Render the 2nd Hitman (Agent 47 Co-op Partner) in 3D world space */
static inline void hm2_gl_draw_hitman_3d(const Hm2GlOverlayVtbl *gl,
                                         const float pos[3], float yaw_rad, uint32_t flags) {
    if (!gl || !gl->Begin || !gl->End || !gl->Vertex3f || !gl->Color4ub) return;
    bool dead   = (flags & 0x08u) != 0;
    bool crouch = (flags & 0x01u) != 0;
    bool aiming = (flags & 0x02u) != 0;
    bool firing = (flags & 0x04u) != 0;

    if (dead) {
        /* Fallen Agent 47 on the ground */
        hm2_gl_draw_box_3d(gl, pos, yaw_rad, 0.0f, 14.0f, 0.0f, 22.0f, 12.0f, 75.0f, 22, 22, 26, 255);
        hm2_gl_draw_box_3d(gl, pos, yaw_rad, 0.0f, 16.0f, 84.0f, 12.0f, 12.0f, 12.0f, 224, 186, 156, 255);
        return;
    }

    float h_scale = crouch ? 0.68f : 1.0f;
    /* Legs (black suit trousers) */
    hm2_gl_draw_box_3d(gl, pos, yaw_rad, -10.0f, 42.0f * h_scale, 0.0f, 8.0f, 42.0f * h_scale, 9.0f, 18, 18, 22, 255);
    hm2_gl_draw_box_3d(gl, pos, yaw_rad,  10.0f, 42.0f * h_scale, 0.0f, 8.0f, 42.0f * h_scale, 9.0f, 18, 18, 22, 255);
    /* Torso (black tailored suit jacket) */
    hm2_gl_draw_box_3d(gl, pos, yaw_rad,   0.0f, 114.0f * h_scale, 0.0f, 21.0f, 32.0f * h_scale, 12.0f, 24, 24, 30, 255);
    /* White dress shirt V-front */
    hm2_gl_draw_box_3d(gl, pos, yaw_rad,   0.0f, 122.0f * h_scale, 12.4f, 6.5f, 18.0f * h_scale, 1.0f, 235, 238, 242, 255);
    /* Iconic crimson red tie */
    hm2_gl_draw_box_3d(gl, pos, yaw_rad,   0.0f, 118.0f * h_scale, 13.4f, 2.5f, 16.0f * h_scale, 0.8f, 196, 20, 28, 255);
    /* Bald head (Agent 47) */
    hm2_gl_draw_box_3d(gl, pos, yaw_rad,   0.0f, 162.0f * h_scale, 0.0f, 11.5f, 14.0f, 12.5f, 228, 190, 160, 255);
    /* Arms (extended forward if aiming/firing, else at sides) */
    if (aiming || firing) {
        hm2_gl_draw_box_3d(gl, pos, yaw_rad,  14.0f, 126.0f * h_scale, 28.0f, 5.5f, 5.5f, 24.0f, 24, 24, 30, 255);
        hm2_gl_draw_box_3d(gl, pos, yaw_rad, -14.0f, 126.0f * h_scale, 22.0f, 5.5f, 5.5f, 20.0f, 24, 24, 30, 255);
        /* Silverballer pistol */
        hm2_gl_draw_box_3d(gl, pos, yaw_rad,  14.0f, 128.0f * h_scale, 56.0f, 2.2f, 3.2f, 12.0f, 200, 206, 214, 255);
        if (firing) {
            hm2_gl_draw_box_3d(gl, pos, yaw_rad, 14.0f, 128.0f * h_scale, 72.0f, 6.0f, 6.0f, 8.0f, 255, 215, 70, 230);
        }
    } else {
        hm2_gl_draw_box_3d(gl, pos, yaw_rad, -26.0f, 110.0f * h_scale, 0.0f, 6.0f, 28.0f * h_scale, 6.5f, 22, 22, 28, 255);
        hm2_gl_draw_box_3d(gl, pos, yaw_rad,  26.0f, 110.0f * h_scale, 0.0f, 6.0f, 28.0f * h_scale, 6.5f, 22, 22, 28, 255);
    }
    /* Tactical co-op diamond beacon above head */
    uint8_t br = (flags & 0x20u) ? 230 : 80;
    uint8_t bg = (flags & 0x20u) ? 185 : 210;
    uint8_t bb = (flags & 0x20u) ? 55  : 255;
    hm2_gl_draw_box_3d(gl, pos, yaw_rad, 0.0f, 195.0f * h_scale, 0.0f, 6.0f, 6.0f, 6.0f, br, bg, bb, 220);
}

/* Render a dropped interactive world item (weapon/gear dropped by Player 1 or Player 2) */
static inline void hm2_gl_draw_item_3d(const Hm2GlOverlayVtbl *gl, const float pos[3], uint32_t item_type) {
    if (!gl || !gl->Begin || !gl->End || !gl->Vertex3f || !gl->Color4ub) return;
    (void)item_type;
    /* Metallic weapon/gear case + glowing ICA interactive outline */
    hm2_gl_draw_box_3d(gl, pos, 0.4f, 0.0f, 12.0f, 0.0f, 16.0f, 6.0f, 10.0f, 195, 200, 210, 255);
    hm2_gl_draw_box_3d(gl, pos, 0.4f, 0.0f, 26.0f, 0.0f, 4.0f, 4.0f, 4.0f, 255, 210, 60, 230);
}

#endif /* HM2_GL_OVERLAY_H */
