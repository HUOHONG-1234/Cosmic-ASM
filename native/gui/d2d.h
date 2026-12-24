#ifndef COSMIC_D2D_H
#define COSMIC_D2D_H

#include <stddef.h>
#include <stdint.h>

/* v16: minimal Direct2D/DirectWrite/WIC runtime. Colors are 0xAARRGGBB. */

int d2d_open(const char *title, int width, int height);
int d2d_open_offscreen(int width, int height);
void d2d_close(void);
int d2d_is_open(void);
int d2d_is_window(void);
int d2d_should_close(void);
int d2d_resize(int width, int height);
int d2d_fullscreen(int on);
void d2d_set_title(const char *title);
int d2d_present(void);

void d2d_clear(uint32_t argb);
void d2d_fill_rect(float x, float y, float w, float h, uint32_t argb);
void d2d_draw_rect(float x, float y, float w, float h, uint32_t argb, float thickness);
void d2d_fill_round_rect(float x, float y, float w, float h, float radius, uint32_t argb);
void d2d_fill_rect_gradient(float x, float y, float w, float h, uint32_t c1, uint32_t c2, int vertical);
void d2d_line(float x1, float y1, float x2, float y2, uint32_t argb, float thickness);
void d2d_fill_circle(float cx, float cy, float radius, uint32_t argb);
void d2d_stroke_circle(float cx, float cy, float radius, uint32_t argb, float thickness);
void d2d_push_clip(float x, float y, float w, float h);
void d2d_pop_clip(void);
void d2d_push_transform(float tx, float ty, float angle_deg, float scale);
void d2d_pop_transform(void);

int d2d_image_load(const char *path);
int d2d_image_load_bytes(const unsigned char *data, size_t len);
void d2d_image_free(int handle);
int d2d_image_width(int handle);
int d2d_image_height(int handle);
void d2d_draw_image(int handle, float x, float y, float w, float h, float alpha);
void d2d_draw_image_region(int handle, float sx, float sy, float sw, float sh,
                           float dx, float dy, float dw, float dh, float alpha);

void d2d_text(const char *text, float x, float y, float size, uint32_t argb, const char *font);
void d2d_text_wrapped(const char *text, float x, float y, float width, float line_height,
                      float size, uint32_t argb, const char *font);
float d2d_text_width(const char *text, float size, const char *font);
float d2d_text_height(const char *text, float width, float size, const char *font);
void d2d_text_align(int align);

float d2d_mouse_x(void);
float d2d_mouse_y(void);
int d2d_mouse_wheel(void);
int d2d_mouse_down(int button);
int d2d_mouse_clicked(int button);
int d2d_key_down(int vk);
int d2d_key_pressed(int vk);

double d2d_time(void);
double d2d_dt(void);
double d2d_fps(void);
int64_t d2d_frame_count(void);

int d2d_screenshot(const char *path);
const char *d2d_last_error(void);
void d2d_set_error(const char *message);
void d2d_await_pump(int ms);
void d2d_shutdown(void);

#endif
