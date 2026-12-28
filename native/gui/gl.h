#ifndef COSMIC_GL_H
#define COSMIC_GL_H

#include <stddef.h>
#include <stdint.h>

/* v23.6 "Youmu": OpenGL 1.1 (fixed-function pipeline) host layer.
 * Windows: real WGL contexts through dynamically loaded opengl32/gdi32/user32
 * (no new import-library dependency, so AOT images keep linking the same way).
 * Other platforms: unavailable stubs that set gl_last_error() and return 0/"".
 * All entry points expect the caller (the VM builtins) to run on the main
 * thread; the WGL context is bound to the thread that called gl_open*. */

int gl_available(void);
int gl_open(const char *title, int width, int height);
int gl_open_offscreen(int width, int height);
void gl_close(void);
int gl_is_open(void);
int gl_is_window(void);
int gl_should_close(void);
int gl_poll(void); /* 1 = still open, 0 = closed */
void gl_swap(void);
int gl_resize(int width, int height);
void gl_set_title(const char *title);
int gl_width(void);
int gl_height(void);
const char *gl_last_error(void);
void gl_set_error(const char *message);
void gl_shutdown(void);

void gl_clear_color(float r, float g, float b, float a);
void gl_clear(unsigned int mask);
void gl_viewport(int x, int y, int w, int h);
void gl_enable(int cap);
void gl_disable(int cap);
void gl_depth_func(int func);
void gl_depth_mask(int on);
void gl_cull_face(int mode);
void gl_front_face(int dir);
void gl_blend_func(int src, int dst);
void gl_shade_model(int mode);
void gl_polygon_mode(int face, int mode);
void gl_line_width(float w);
void gl_point_size(float s);
void gl_matrix_mode(int mode);
void gl_load_identity(void);
void gl_push_matrix(void);
void gl_pop_matrix(void);
void gl_load_matrix(const double *m16);
void gl_mult_matrix(const double *m16);
void gl_translate(double x, double y, double z);
void gl_rotate(double deg, double x, double y, double z);
void gl_scale(double x, double y, double z);
void gl_ortho(double l, double r, double b, double t, double n, double f);
void gl_frustum(double l, double r, double b, double t, double n, double f);
void gl_begin(int mode);
void gl_end(void);
void gl_vertex(double x, double y, double z);
void gl_color(double r, double g, double b, double a);
void gl_tex_coord(double s, double t);
void gl_normal(double x, double y, double z);
unsigned int gl_texture_create(void);
void gl_texture_bind(unsigned int id);
void gl_texture_delete(unsigned int id);
void gl_texture_image_2d(int width, int height, const unsigned char *rgba);
void gl_texture_param(int pname, int param);
void gl_texture_env(int mode);
int gl_get_error(void);
const char *gl_version(void);
const char *gl_renderer(void);
const char *gl_vendor(void);
int gl_read_pixels(int x, int y, int width, int height, unsigned char *out_rgba);
int gl_screenshot(const char *path);
void gl_finish(void);
void gl_flush(void);

#endif
