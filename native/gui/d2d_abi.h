#ifndef COSMIC_D2D_ABI_H
#define COSMIC_D2D_ABI_H

/* Minimal Direct2D 1.0 / DirectWrite / WIC COM ABI used by d2d_win32.c.
 * Only the types, constants and vtable slot indices needed by the runtime
 * are declared; all DLL imports are resolved dynamically. */
#include <windows.h>
#include <stdint.h>

typedef struct { float r, g, b, a; } D2D1_COLOR_F;
typedef struct { float x, y; } D2D1_POINT_2F;
typedef struct { float width, height; } D2D1_SIZE_F;
typedef struct { UINT32 width, height; } D2D1_SIZE_U;
typedef struct { float left, top, right, bottom; } D2D1_RECT_F;
typedef struct { UINT32 left, top, right, bottom; } D2D1_RECT_U;
typedef struct {
    float m11, m12, m21, m22, dx, dy;
} D2D1_MATRIX_3X2_F;
typedef struct { float x, y; } D2D_POINT_2F;
typedef struct {
    int format;
    int alphaMode;
} D2D1_PIXEL_FORMAT;
typedef struct {
    D2D1_RECT_F rect;
    float radiusX, radiusY;
} D2D1_ROUNDED_RECT;
typedef struct {
    D2D1_POINT_2F point;
    float radiusX, radiusY;
} D2D1_ELLIPSE;
typedef struct {
    float position;
    D2D1_COLOR_F color;
} D2D1_GRADIENT_STOP;
typedef struct {
    D2D1_POINT_2F startPoint, endPoint;
} D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES;
typedef struct {
    float opacity;
    D2D1_MATRIX_3X2_F transform;
} D2D1_BRUSH_PROPERTIES;
typedef struct {
    D2D1_PIXEL_FORMAT pixelFormat;
    float dpiX, dpiY;
} D2D1_BITMAP_PROPERTIES;
typedef struct {
    int type;
    D2D1_PIXEL_FORMAT pixelFormat;
    float dpiX, dpiY;
    int usage;
    int minLevel;
} D2D1_RENDER_TARGET_PROPERTIES;
typedef struct {
    HWND hwnd;
    D2D1_SIZE_U pixelSize;
    int presentOptions;
} D2D1_HWND_RENDER_TARGET_PROPERTIES;
typedef struct { int debugLevel; } D2D1_FACTORY_OPTIONS;

#define DXGI_FORMAT_UNKNOWN 0
#define DXGI_FORMAT_B8G8R8A8_UNORM 87
#define D2D1_ALPHA_MODE_UNKNOWN 0
#define D2D1_ALPHA_MODE_PREMULTIPLIED 1
#define D2D1_RENDER_TARGET_TYPE_DEFAULT 0
#define D2D1_RENDER_TARGET_USAGE_NONE 0
#define D2D1_FEATURE_LEVEL_DEFAULT 0
#define D2D1_FACTORY_TYPE_SINGLE_THREADED 0
#define D2D1_ANTIALIAS_MODE_PER_PRIMITIVE 0
#define D2D1_BITMAP_INTERPOLATION_MODE_LINEAR 1
#define D2D1_EXTEND_MODE_CLAMP 0
#define D2D1_GAMMA_2_2 0
#define D2D1_DRAW_TEXT_OPTIONS_NONE 0
#define D2D1_TEXT_ANTIALIAS_MODE_DEFAULT 0
#define D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE 2
#define D2D1_PRESENT_OPTIONS_NONE 0
#define D2D1_TAG UINT64

/* ID2D1Factory vtable slots (IUnknown 0..2) */
#define D2D_FACTORY_CREATE_WIC_TARGET 13
#define D2D_FACTORY_CREATE_HWND_TARGET 14

/* ID2D1RenderTarget vtable slots (IUnknown 0..2, GetFactory 3) */
#define D2D_RT_CREATE_BITMAP_FROM_WIC 5
#define D2D_RT_CREATE_SOLID_BRUSH 8
#define D2D_RT_CREATE_GRADIENT_STOPS 9
#define D2D_RT_CREATE_LINEAR_GRADIENT 10
#define D2D_RT_DRAW_LINE 15
#define D2D_RT_DRAW_RECT 16
#define D2D_RT_FILL_RECT 17
#define D2D_RT_DRAW_ROUND_RECT 18
#define D2D_RT_FILL_ROUND_RECT 19
#define D2D_RT_DRAW_ELLIPSE 20
#define D2D_RT_FILL_ELLIPSE 21
#define D2D_RT_DRAW_BITMAP 26
#define D2D_RT_DRAW_TEXT_LAYOUT 28
#define D2D_RT_SET_TRANSFORM 30
#define D2D_RT_SET_TEXT_ANTIALIAS 34
#define D2D_RT_PUSH_CLIP 45
#define D2D_RT_POP_CLIP 46
#define D2D_RT_CLEAR 47
#define D2D_RT_BEGIN_DRAW 48
#define D2D_RT_END_DRAW 49

/* ID2D1HwndRenderTarget extra slots */
#define D2D_HWND_CHECK_STATE 57
#define D2D_HWND_RESIZE 58
#define D2D_HWND_GET_HWND 59

/* ID2D1Bitmap / brush extra slots */
#define D2D_BRUSH_SET_COLOR 8
#define D2D_STOPS_GET_COUNT 4

/* DirectWrite constants */
#define DWRITE_FACTORY_TYPE_SHARED 0
#define DWRITE_TEXT_ALIGNMENT_LEADING 0
#define DWRITE_TEXT_ALIGNMENT_TRAILING 1
#define DWRITE_TEXT_ALIGNMENT_CENTER 2
#define DWRITE_PARAGRAPH_ALIGNMENT_NEAR 0
#define DWRITE_WORD_WRAPPING_WRAP 0
#define DWRITE_WORD_WRAPPING_NO_WRAP 1
#define DWRITE_FONT_WEIGHT_NORMAL 400
#define DWRITE_FONT_STYLE_NORMAL 0
#define DWRITE_FONT_STRETCH_NORMAL 5
#define DWRITE_LINE_SPACING_METHOD_UNIFORM 1
#define DWRITE_MEASURING_MODE_NATURAL 0

typedef struct {
    float left, top;
    float width, widthIncludingTrailingWhitespace;
    float height;
    float layoutWidth, layoutHeight;
    UINT32 maxBidiReorderingDepth;
    UINT32 lineCount;
} DWRITE_TEXT_METRICS;

#define DW_FACTORY_CREATE_TEXT_FORMAT 15
#define DW_FACTORY_CREATE_TEXT_LAYOUT 18
#define DW_FORMAT_SET_ALIGN 3
#define DW_FORMAT_SET_PARAGRAPH_ALIGN 4
#define DW_FORMAT_SET_WRAPPING 5
#define DW_FORMAT_SET_LINE_SPACING 10
#define DW_LAYOUT_GET_METRICS 60

/* WIC types/constants */
typedef struct { INT left, top; UINT width, height; } WICRect;
#define WIC_DECODE_METADATA_ON_DEMAND 0
#define WIC_DECODE_METADATA_ON_LOAD 1
#define WIC_BITMAP_CACHE_ON_LOAD 2
#define WIC_ENCODER_NO_CACHE 2
#define WIC_BITMAP_DITHER_NONE 0
#define WIC_BITMAP_PALETTE_CUSTOM 0
#define WIC_GENERIC_READ 0x80000000u
#define WIC_GENERIC_WRITE 0x40000000u

#define WIC_FACTORY_CREATE_DECODER_FROM_FILENAME 3
#define WIC_FACTORY_CREATE_DECODER_FROM_STREAM 4
#define WIC_FACTORY_CREATE_ENCODER 8
#define WIC_FACTORY_CREATE_FORMAT_CONVERTER 10
#define WIC_FACTORY_CREATE_STREAM 14
#define WIC_FACTORY_CREATE_BITMAP 17
#define WIC_FACTORY_CREATE_BITMAP_FROM_MEMORY 20

#define WIC_SOURCE_COPY_PIXELS 7
#define WIC_STREAM_INIT_FROM_FILENAME 15
#define WIC_STREAM_INIT_FROM_MEMORY 16
#define WIC_DECODER_GET_FRAME 13
#define WIC_CONVERTER_INITIALIZE 8
#define WIC_ENCODER_INITIALIZE 3
#define WIC_ENCODER_CREATE_NEW_FRAME 10
#define WIC_ENCODER_COMMIT 11
#define WIC_FRAME_INITIALIZE 3
#define WIC_FRAME_SET_SIZE 4
#define WIC_FRAME_SET_RESOLUTION 5
#define WIC_FRAME_SET_PIXEL_FORMAT 6
#define WIC_FRAME_WRITE_PIXELS 10
#define WIC_FRAME_COMMIT 12

#endif
