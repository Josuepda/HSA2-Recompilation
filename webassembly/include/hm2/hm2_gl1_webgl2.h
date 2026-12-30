/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gl1_webgl2.h — OpenGL 1.x Fixed-Function Pipeline Translator over WebGL 2.0 (GLES 3.0)
 *
 * Translates all ~55 legacy OPENGL32.dll calls issued by Hitman 2's RenderOpenGL.dll
 * into WebGL 2.0 VAOs/VBOs + GLSL ES 3.00 shaders, including Hor+ Widescreen FOV,
 * S3TC/DXT textures (with software fallback), fog, alpha test, and glDrawPixels.
 */
#ifndef HM2_GL1_WEBGL2_H
#define HM2_GL1_WEBGL2_H

#include "hm2/hm2_types.h"
#include "hm2/hm2_config.h"

bool hm2_gl1_init(int fb_w, int fb_h);
void hm2_gl1_set_arena_bounds(const uint8_t *arena_base, size_t arena_size);
void hm2_gl1_shutdown(void);
void hm2_gl1_resize(int fb_w, int fb_h);
void hm2_gl1_set_aspect(Hm2AspectMode mode, int fb_w, int fb_h);
void hm2_gl1_reset_state_shadow(void);

/* Texture & Pixel Operations */
void hm2_gl1_gen_textures(int32_t n, uint32_t *out_ids);
void hm2_gl1_delete_textures(int32_t n, const uint32_t *ids);
void hm2_gl1_bind_texture(uint32_t target, uint32_t tex);
void hm2_gl1_tex_parameter_i(uint32_t target, uint32_t pname, int32_t param);
void hm2_gl1_tex_env_i(uint32_t target, uint32_t pname, int32_t param);
void hm2_gl1_tex_env_f(uint32_t target, uint32_t pname, float param);
void hm2_gl1_tex_gen_f(uint32_t coord, uint32_t pname, float param);
void hm2_gl1_tex_image_2d(uint32_t target, int32_t level, int32_t internalformat,
                          int32_t width, int32_t height, int32_t border,
                          uint32_t format, uint32_t type, const void *pixels);
void hm2_gl1_tex_sub_image_2d(uint32_t target, int32_t level, int32_t xoffset, int32_t yoffset,
                              int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels);
void hm2_gl1_compressed_tex_image_2d(uint32_t target, int32_t level, uint32_t internalformat,
                                     int32_t width, int32_t height, int32_t border,
                                     int32_t image_size, const void *data);
void hm2_gl1_pixel_store_i(uint32_t pname, int32_t param);

/* State & Frame Operations */
void hm2_gl1_enable(uint32_t cap);
void hm2_gl1_disable(uint32_t cap);
void hm2_gl1_blend_func(uint32_t sfactor, uint32_t dfactor);
void hm2_gl1_blend_equation(uint32_t mode);
void hm2_gl1_alpha_func(uint32_t func, float ref);
void hm2_gl1_depth_func(uint32_t func);
void hm2_gl1_depth_mask(uint8_t flag);
void hm2_gl1_cull_face(uint32_t mode);
void hm2_gl1_shade_model(uint32_t mode);
void hm2_gl1_polygon_mode(uint32_t face, uint32_t mode);
void hm2_gl1_color_material(uint32_t face, uint32_t mode);
void hm2_gl1_clear_color(float r, float g, float b, float a);
void hm2_gl1_clear(uint32_t mask);
void hm2_gl1_viewport(int32_t x, int32_t y, int32_t w, int32_t h);
void hm2_gl1_scissor(int32_t x, int32_t y, int32_t w, int32_t h);
void hm2_gl1_draw_buffer(uint32_t mode);
void hm2_gl1_read_buffer(uint32_t mode);
void hm2_gl1_flush(void);
void hm2_gl1_finish(void);

/* Matrix Stack */
void hm2_gl1_matrix_mode(uint32_t mode);
void hm2_gl1_load_identity(void);
void hm2_gl1_load_matrixf(const float *m);
void hm2_gl1_frustum(double l, double r, double b, double t, double zn, double zf);
void hm2_gl1_ortho(double l, double r, double b, double t, double zn, double zf);

/* Fog & Lighting */
void hm2_gl1_fogi(uint32_t pname, int32_t param);
void hm2_gl1_fogf(uint32_t pname, float param);
void hm2_gl1_fogfv(uint32_t pname, const float *params);
void hm2_gl1_lightf(uint32_t light, uint32_t pname, float param);
void hm2_gl1_lightfv(uint32_t light, uint32_t pname, const float *params);
void hm2_gl1_light_modelfv(uint32_t pname, const float *params);
void hm2_gl1_materialfv(uint32_t face, uint32_t pname, const float *params);

/* Immediate Mode & Client Arrays */
void hm2_gl1_begin(uint32_t mode);
void hm2_gl1_end(void);
void hm2_gl1_vertex2f(float x, float y);
void hm2_gl1_vertex3f(float x, float y, float z);
void hm2_gl1_vertex3fv(const float *v);
void hm2_gl1_tex_coord2f(float s, float t);
void hm2_gl1_color4f(float r, float g, float b, float a);
void hm2_gl1_color4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a);

void hm2_gl1_enable_client_state(uint32_t cap);
void hm2_gl1_disable_client_state(uint32_t cap);
void hm2_gl1_vertex_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr);
void hm2_gl1_normal_pointer(uint32_t type, int32_t stride, const void *ptr);
void hm2_gl1_color_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr);
void hm2_gl1_tex_coord_pointer(int32_t size, uint32_t type, int32_t stride, const void *ptr);
void hm2_gl1_draw_elements(uint32_t mode, int32_t count, uint32_t type, const void *indices);

/* Pixels & Queries */
void hm2_gl1_raster_pos2i(int32_t x, int32_t y);
void hm2_gl1_draw_pixels(int32_t width, int32_t height, uint32_t format, uint32_t type, const void *pixels);
void hm2_gl1_read_pixels(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t format, uint32_t type, void *pixels);
void hm2_gl1_get_integerv(uint32_t pname, int32_t *params);
const char *hm2_gl1_get_string(uint32_t name);

void     hm2_gl1_flush_pending(void);
void     hm2_gl1_commit_frame(void);
bool     hm2_gl1_is_front_dirty(void);
void     hm2_gl1_clear_front_dirty(void);
uint32_t hm2_gl1_get_live_texture_count(void);
void     hm2_gl1_set_prof_timing(bool enable);
void     hm2_gl1_consume_prof_stats(uint64_t *out_draws, uint64_t *out_verts, double *out_gl_ms);

/* Mod SDK v2.0 2D HUD & 3D Entity Overlay Queue */
void     hm2_gl1_mod_queue_rect(float x, float y, float w, float h, uint32_t rgba);
void     hm2_gl1_mod_queue_text(float x, float y, float px, uint32_t rgba, const char *utf8);
void     hm2_gl1_mod_queue_text_styled(float x, float y, float px, uint32_t rgba, uint32_t style_flags, const char *utf8);
void     hm2_gl1_mod_queue_avatar_3d(const float pos[3], float yaw_rad, uint32_t flags, const char *label);
void     hm2_gl1_mod_queue_item_3d(const float pos[3], uint32_t item_type, const char *label);
void     hm2_gl1_mod_flush_overlays(void);

#endif /* HM2_GL1_WEBGL2_H */
