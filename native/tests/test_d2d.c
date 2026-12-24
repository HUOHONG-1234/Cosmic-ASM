#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include "d2d.h"

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static uint32_t rgb(int r, int g, int b) {
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

int main(void) {
    const char *shot = "test_d2d_shot.png";
    remove(shot);
    CHECK(d2d_open_offscreen(200, 120) == 1);
    CHECK(d2d_is_open() == 1);
    d2d_clear(rgb(20, 30, 40));
    d2d_fill_rect(10, 10, 40, 30, rgb(255, 0, 0));
    d2d_draw_rect(60, 10, 40, 30, rgb(0, 255, 0), 2);
    d2d_fill_round_rect(110, 10, 50, 30, 6, rgb(0, 0, 255));
    d2d_fill_rect_gradient(10, 50, 80, 20, rgb(255, 0, 0), rgb(0, 0, 255), 0);
    d2d_line(0, 0, 199, 119, rgb(255, 255, 255), 1);
    d2d_fill_circle(160, 65, 15, rgb(255, 255, 0));
    d2d_stroke_circle(160, 65, 18, rgb(0, 0, 0), 2);
    d2d_push_clip(0, 0, 100, 100);
    d2d_push_transform(5, 5, 10, 1.0f);
    d2d_text("Hello World", 12, 78, 18, rgb(255, 255, 255), NULL);
    d2d_pop_transform();
    d2d_pop_clip();
    CHECK(d2d_text_width("Hello World", 18, NULL) > 10.0f);
    CHECK(d2d_text_height("Hello World wrapped", 100, 18, NULL) > 5.0f);
    d2d_text_wrapped("line one line two line three", 100, 55, 90, 18, 14, rgb(255, 255, 255), NULL);
    CHECK(d2d_present() == 1);
    CHECK(d2d_frame_count() == 1);
    CHECK(d2d_time() >= 0.0);
    CHECK(d2d_screenshot(shot) == 1);
    CHECK(d2d_last_error()[0] == 0);

    FILE *f = fopen(shot, "rb");
    CHECK(f != NULL);
    long sz = 0;
    if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET); fclose(f); }
    CHECK(sz > 100);

    int img = d2d_image_load(shot);
    CHECK(img > 0);
    CHECK(d2d_image_width(img) == 200);
    CHECK(d2d_image_height(img) == 120);
    unsigned char *data = (unsigned char *)malloc((size_t)sz);
    if (f && data) {
        f = fopen(shot, "rb");
        if (f) { fread(data, 1, (size_t)sz, f); fclose(f); }
        int img2 = d2d_image_load_bytes(data, (size_t)sz);
        CHECK(img2 > 0);
        if (img2 > 0) {
            d2d_draw_image(img2, 20, 20, 80, 48, 1.0f);
            d2d_draw_image_region(img2, 10, 10, 20, 20, 120, 80, 20, 20, 0.5f);
            d2d_image_free(img2);
        }
    }
    free(data);
    d2d_image_free(img);
    CHECK(d2d_image_width(img) == 0);
    CHECK(d2d_present() == 1);
    CHECK(d2d_image_load("no_such_image_file.png") == 0);
    CHECK(strlen(d2d_last_error()) > 0);
    d2d_close();
    CHECK(d2d_is_open() == 0);
    d2d_close();
    remove(shot);
    if (failures) { fprintf(stderr, "test_d2d: %d failure(s)\n", failures); return 1; }
    printf("test_d2d: ok\n");
    return 0;
}
#else
int main(void) {
    printf("test_d2d: skipped (Direct2D is Windows-only)\n");
    return 0;
}
#endif



