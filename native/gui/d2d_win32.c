#include "d2d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>

static char g_last_error[1024];

void d2d_set_error(const char *message) {
    if (!message) message = "";
    snprintf(g_last_error, sizeof(g_last_error), "%s", message);
}
const char *d2d_last_error(void) { return g_last_error; }

#ifndef _WIN32

void d2d_await_pump(int ms) { (void)ms; }
int d2d_open(const char *t, int w, int h) { (void)t; (void)w; (void)h; d2d_set_error("Direct2D is only available on Windows"); return 0; }
int d2d_open_offscreen(int w, int h) { (void)w; (void)h; d2d_set_error("Direct2D is only available on Windows"); return 0; }
void d2d_close(void) {}
int d2d_is_open(void) { return 0; }
int d2d_is_window(void) { return 0; }
int d2d_should_close(void) { return 0; }
int d2d_resize(int w, int h) { (void)w; (void)h; d2d_set_error("Direct2D is only available on Windows"); return 0; }
int d2d_fullscreen(int on) { (void)on; d2d_set_error("Direct2D is only available on Windows"); return 0; }
void d2d_set_title(const char *t) { (void)t; d2d_set_error("Direct2D is only available on Windows"); }
int d2d_present(void) { d2d_set_error("Direct2D is only available on Windows"); return 0; }
void d2d_clear(uint32_t c) { (void)c; }
void d2d_fill_rect(float x, float y, float w, float h, uint32_t c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
void d2d_draw_rect(float x, float y, float w, float h, uint32_t c, float t) { (void)x; (void)y; (void)w; (void)h; (void)c; (void)t; }
void d2d_fill_round_rect(float x, float y, float w, float h, float r, uint32_t c) { (void)x; (void)y; (void)w; (void)h; (void)r; (void)c; }
void d2d_fill_rect_gradient(float x, float y, float w, float h, uint32_t a, uint32_t b, int v) { (void)x; (void)y; (void)w; (void)h; (void)a; (void)b; (void)v; }
void d2d_line(float x1, float y1, float x2, float y2, uint32_t c, float t) { (void)x1; (void)y1; (void)x2; (void)y2; (void)c; (void)t; }
void d2d_fill_circle(float cx, float cy, float r, uint32_t c) { (void)cx; (void)cy; (void)r; (void)c; }
void d2d_stroke_circle(float cx, float cy, float r, uint32_t c, float t) { (void)cx; (void)cy; (void)r; (void)c; (void)t; }
void d2d_push_clip(float x, float y, float w, float h) { (void)x; (void)y; (void)w; (void)h; }
void d2d_pop_clip(void) {}
void d2d_push_transform(float tx, float ty, float a, float s) { (void)tx; (void)ty; (void)a; (void)s; }
void d2d_pop_transform(void) {}
int d2d_image_load(const char *p) { (void)p; d2d_set_error("Direct2D is only available on Windows"); return 0; }
int d2d_image_load_bytes(const unsigned char *d, size_t n) { (void)d; (void)n; d2d_set_error("Direct2D is only available on Windows"); return 0; }
void d2d_image_free(int h) { (void)h; }
int d2d_image_width(int h) { (void)h; return 0; }
int d2d_image_height(int h) { (void)h; return 0; }
void d2d_draw_image(int h, float x, float y, float w, float hh, float a) { (void)h; (void)x; (void)y; (void)w; (void)hh; (void)a; }
void d2d_draw_image_region(int h, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, float a) { (void)h; (void)sx; (void)sy; (void)sw; (void)sh; (void)dx; (void)dy; (void)dw; (void)dh; (void)a; }
void d2d_text(const char *t, float x, float y, float s, uint32_t c, const char *f) { (void)t; (void)x; (void)y; (void)s; (void)c; (void)f; }
void d2d_text_wrapped(const char *t, float x, float y, float w, float lh, float s, uint32_t c, const char *f) { (void)t; (void)x; (void)y; (void)w; (void)lh; (void)s; (void)c; (void)f; }
float d2d_text_width(const char *t, float s, const char *f) { (void)t; (void)s; (void)f; return 0; }
float d2d_text_height(const char *t, float w, float s, const char *f) { (void)t; (void)w; (void)s; (void)f; return 0; }
void d2d_text_align(int a) { (void)a; }
float d2d_mouse_x(void) { return 0; }
float d2d_mouse_y(void) { return 0; }
int d2d_mouse_wheel(void) { return 0; }
int d2d_mouse_down(int b) { (void)b; return 0; }
int d2d_mouse_clicked(int b) { (void)b; return 0; }
int d2d_key_down(int k) { (void)k; return 0; }
int d2d_key_pressed(int k) { (void)k; return 0; }
double d2d_time(void) { return 0; }
double d2d_dt(void) { return 0; }
double d2d_fps(void) { return 0; }
int64_t d2d_frame_count(void) { return 0; }
int d2d_screenshot(const char *p) { (void)p; d2d_set_error("Direct2D is only available on Windows"); return 0; }
void d2d_shutdown(void) {}

#else /* _WIN32 */

#include "d2d_abi.h"
#include <time.h>

typedef struct {
    int initialized, failed;
    HMODULE user32, ole32, d2d1, dwrite, wicdll;
    HRESULT (WINAPI *D2D1CreateFactory)(int, const GUID *, const D2D1_FACTORY_OPTIONS *, void **);
    HRESULT (WINAPI *DWriteCreateFactory)(int, const GUID *, void **);
    HRESULT (WINAPI *CoInitializeEx)(void *, DWORD);
    HRESULT (WINAPI *CoCreateInstance)(const GUID *, void *, DWORD, const GUID *, void **);
    BOOL (WINAPI *AdjustWindowRect)(LPRECT, DWORD, BOOL);
    ATOM (WINAPI *RegisterClassExW)(const WNDCLASSEXW *);
    HWND (WINAPI *CreateWindowExW)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
    LRESULT (WINAPI *DefWindowProcW)(HWND, UINT, WPARAM, LPARAM);
    BOOL (WINAPI *DestroyWindow)(HWND);
    LRESULT (WINAPI *DispatchMessageW)(const MSG *);
    BOOL (WINAPI *PeekMessageW)(LPMSG, HWND, UINT, UINT, UINT);
    BOOL (WINAPI *TranslateMessage)(const MSG *);
    BOOL (WINAPI *ShowWindow)(HWND, int);
    BOOL (WINAPI *UpdateWindow)(HWND);
    BOOL (WINAPI *SetWindowTextW)(HWND, LPCWSTR);
    HCURSOR (WINAPI *LoadCursorW)(HINSTANCE, LPCWSTR);
    BOOL (WINAPI *SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
    LONG_PTR (WINAPI *SetWindowLongPtrW)(HWND, int, LONG_PTR);
    int (WINAPI *GetSystemMetrics)(int);
    BOOL (WINAPI *GetWindowRect)(HWND, LPRECT);
    BOOL (WINAPI *SetProcessDPIAware)(void);
    BOOL (WINAPI *ValidateRect)(HWND, const RECT *);
} D2DApi;
static D2DApi A;

static const GUID IID_ID2D1Factory = {0x06152247,0x6f50,0x465a,{0x92,0x45,0x11,0x8b,0xfd,0x3b,0x60,0x07}};
static const GUID IID_IDWriteFactory = {0xb859ee5a,0xd838,0x4b5b,{0xa2,0xe8,0x1a,0xdc,0x7d,0x93,0xdb,0x48}};
static const GUID CLSID_WICImagingFactoryC = {0xcacaf262,0x9370,0x4615,{0xa1,0x3b,0x9f,0x55,0x39,0xda,0x4c,0x0a}};
static const GUID IID_IWICImagingFactoryC = {0xec5ec8a9,0xc395,0x4314,{0x9c,0x77,0x54,0xd7,0xa9,0x35,0xff,0x70}};
static const GUID GUID_WICPixelFormat32bppPBGRA_C = {0x6fddc324,0x4e03,0x4bfe,{0xb1,0x85,0x3d,0x77,0x76,0x8d,0xc9,0x10}};
static const GUID GUID_WICPixelFormat32bppBGRA_C = {0x6fddc324,0x4e03,0x4bfe,{0xb1,0x85,0x3d,0x77,0x76,0x8d,0xc9,0x0f}};
static const GUID GUID_ContainerFormatPng_C = {0x1b7cfaf4,0x713f,0x473c,{0xbb,0xcd,0x61,0x37,0x42,0x5f,0xae,0xaf}};

#define VT(o, slot) ((*(void ***)(o))[slot])
#define COMR(o) do { if (o) { typedef ULONG (STDMETHODCALLTYPE *RFn)(void *); ((RFn)VT((o),2))((o)); (o) = NULL; } } while (0)

static int resolve_fn(HMODULE mod, const char *name, void **out) {
    *out = (void *)GetProcAddress(mod, name);
    return *out ? 0 : -1;
}

#define MAX_IMAGES 1024
typedef struct {
    int used, freed;
    int width, height;
    void *wic_bitmap;
    unsigned char *pixels;
    size_t pixels_size;
    void *d2d_bitmap;
    uint64_t target_gen;
} D2DImage;

typedef struct {
    int open, is_window, should_close, fullscreen, in_frame, pending_resize;
    int width, height;
    int saved_client_w, saved_client_h;
    HWND hwnd;
    void *factory, *dwrite, *wic, *target, *bits;
    uint64_t target_gen;
    int clip_depth, transform_depth;
    D2D1_MATRIX_3X2_F cur, xforms[64];
    int text_align;
    int mouse_down[3], mouse_clicked[3], mouse_x, mouse_y, wheel;
    unsigned char key_down[256], key_pressed[256];
    DWORD owner_tid;
    int class_registered;
    int qpf_valid;
    LARGE_INTEGER qpf, start, last;
    double dt, fps;
    int64_t frame_count;
    D2DImage images[MAX_IMAGES];
} D2DState;
static D2DState G;

static double qpc_now(void) {
    if (G.qpf_valid) {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        return (double)(c.QuadPart - G.start.QuadPart) / (double)G.qpf.QuadPart;
    }
    return (double)GetTickCount64() / 1000.0;
}

static void reset_timing(void) {
    QueryPerformanceFrequency(&G.qpf);
    G.qpf_valid = G.qpf.QuadPart > 0;
    QueryPerformanceCounter(&G.start);
    G.last = G.start;
    G.dt = 0;
    G.fps = 0;
    G.frame_count = 0;
}

static D2D1_COLOR_F color_argb(uint32_t c) {
    D2D1_COLOR_F f;
    f.a = (float)((c >> 24) & 255) / 255.0f;
    f.r = (float)((c >> 16) & 255) / 255.0f;
    f.g = (float)((c >> 8) & 255) / 255.0f;
    f.b = (float)(c & 255) / 255.0f;
    return f;
}

static int check_thread(void) {
    if (G.owner_tid && GetCurrentThreadId() != G.owner_tid) {
        d2d_set_error("Direct2D calls must run on the main thread");
        return 0;
    }
    return 1;
}

static void clear_edges(void) {
    memset(G.mouse_clicked, 0, sizeof(G.mouse_clicked));
    memset(G.key_pressed, 0, sizeof(G.key_pressed));
    G.wheel = 0;
}

static void wndproc_mouse(int msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    G.mouse_x = (short)LOWORD(lp);
    G.mouse_y = (short)HIWORD(lp);
    if (msg == WM_LBUTTONDOWN) { G.mouse_down[0] = 1; G.mouse_clicked[0] = 1; }
    else if (msg == WM_LBUTTONUP) G.mouse_down[0] = 0;
    else if (msg == WM_RBUTTONDOWN) { G.mouse_down[1] = 1; G.mouse_clicked[1] = 1; }
    else if (msg == WM_RBUTTONUP) G.mouse_down[1] = 0;
    else if (msg == WM_MBUTTONDOWN) { G.mouse_down[2] = 1; G.mouse_clicked[2] = 1; }
    else if (msg == WM_MBUTTONUP) G.mouse_down[2] = 0;
    else if (msg == WM_MOUSEWHEEL) { G.wheel += (short)HIWORD(wp); }
}

static LRESULT CALLBACK d2d_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            G.should_close = 1;
            if (A.DestroyWindow) A.DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            G.hwnd = NULL;
            G.should_close = 1;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (A.ValidateRect) A.ValidateRect(hwnd, NULL);
            else if (A.DefWindowProcW) return A.DefWindowProcW(hwnd, msg, wp, lp);
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED && G.is_window) {
                G.width = LOWORD(lp);
                G.height = HIWORD(lp);
                if (G.width < 1) G.width = 1;
                if (G.height < 1) G.height = 1;
                G.pending_resize = 1;
            }
            return 0;
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        case WM_MOUSEWHEEL:
            wndproc_mouse((int)msg, wp, lp);
            return 0;
        case WM_KEYDOWN: case WM_SYSKEYDOWN: {
            int vk = (int)wp;
            if (vk >= 0 && vk < 256) {
                if (!G.key_down[vk]) G.key_pressed[vk] = 1;
                G.key_down[vk] = 1;
            }
            return 0;
        }
        case WM_KEYUP: case WM_SYSKEYUP: {
            int vk = (int)wp;
            if (vk >= 0 && vk < 256) G.key_down[vk] = 0;
            return 0;
        }
    }
    return A.DefWindowProcW ? A.DefWindowProcW(hwnd, msg, wp, lp) : 0;
}

static int runtime_init(void) {
    if (G.owner_tid == 0) G.owner_tid = GetCurrentThreadId();
    if (!check_thread()) return 0;
    if (A.initialized) return A.failed ? 0 : 1;
    A.initialized = 1;
    A.failed = 1;
    A.user32 = LoadLibraryA("user32.dll");
    A.ole32 = LoadLibraryA("ole32.dll");
    A.d2d1 = LoadLibraryA("d2d1.dll");
    A.dwrite = LoadLibraryA("dwrite.dll");
    A.wicdll = LoadLibraryA("windowscodecs.dll");
    if (!A.user32 || !A.ole32 || !A.d2d1 || !A.dwrite || !A.wicdll) {
        d2d_set_error("cannot load Direct2D/DirectWrite/WIC runtime DLLs");
        return 0;
    }
#define REQ(mod, name) if (resolve_fn(mod, #name, (void **)&A.name)) { d2d_set_error("missing runtime symbol: " #name); return 0; }
    REQ(A.d2d1, D2D1CreateFactory);
    REQ(A.dwrite, DWriteCreateFactory);
    REQ(A.ole32, CoInitializeEx);
    REQ(A.ole32, CoCreateInstance);
    REQ(A.user32, AdjustWindowRect);
    REQ(A.user32, RegisterClassExW);
    REQ(A.user32, CreateWindowExW);
    REQ(A.user32, DefWindowProcW);
    REQ(A.user32, DestroyWindow);
    REQ(A.user32, DispatchMessageW);
    REQ(A.user32, PeekMessageW);
    REQ(A.user32, TranslateMessage);
    REQ(A.user32, ShowWindow);
    REQ(A.user32, UpdateWindow);
    REQ(A.user32, SetWindowTextW);
    REQ(A.user32, LoadCursorW);
    REQ(A.user32, SetWindowPos);
    REQ(A.user32, SetWindowLongPtrW);
    REQ(A.user32, GetSystemMetrics);
    REQ(A.user32, GetWindowRect);
    resolve_fn(A.user32, "ValidateRect", (void **)&A.ValidateRect);
    resolve_fn(A.user32, "SetProcessDPIAware", (void **)&A.SetProcessDPIAware);
#undef REQ
    HRESULT hr = A.CoInitializeEx(NULL, 2 /* COINIT_APARTMENTTHREADED */);
    if (hr != S_OK && hr != S_FALSE && (unsigned long)hr != 0x80010106u) {
        d2d_set_error("COM initialization failed");
        return 0;
    }
    if (FAILED(A.D2D1CreateFactory(0, &IID_ID2D1Factory, NULL, &G.factory)) || !G.factory) {
        d2d_set_error("D2D1CreateFactory failed");
        return 0;
    }
    if (FAILED(A.DWriteCreateFactory(0, &IID_IDWriteFactory, &G.dwrite)) || !G.dwrite) {
        d2d_set_error("DWriteCreateFactory failed");
        return 0;
    }
    if (FAILED(A.CoCreateInstance(&CLSID_WICImagingFactoryC, NULL, 1 /* CLSCTX_INPROC_SERVER */,
                                  &IID_IWICImagingFactoryC, &G.wic)) || !G.wic) {
        d2d_set_error("WIC imaging factory creation failed");
        return 0;
    }
    if (A.SetProcessDPIAware) A.SetProcessDPIAware();
    A.failed = 0;
    return 1;
}

static WCHAR *utf8_to_wide(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (n <= 0) n = 1;
    WCHAR *w = (WCHAR *)calloc((size_t)n + 1, sizeof(WCHAR));
    if (!w) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n))
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, n);
    w[n] = 0;
    return w;
}

static void release_target_resources(void) {
    if (G.target) {
        typedef void (STDMETHODCALLTYPE *PopFn)(void *);
        if (G.clip_depth > 0) {
            for (int i = 0; i < G.clip_depth; i++) ((PopFn)VT(G.target, D2D_RT_POP_CLIP))(G.target);
            G.clip_depth = 0;
        }
        COMR(G.target);
    }
    if (G.bits) COMR(G.bits);
    G.clip_depth = G.transform_depth = 0;
    G.in_frame = 0;
    G.cur.m11 = 1; G.cur.m12 = 0; G.cur.m21 = 0; G.cur.m22 = 1; G.cur.dx = 0; G.cur.dy = 0;
}

static void release_all_images(void) {
    for (int i = 0; i < MAX_IMAGES; i++) {
        D2DImage *im = &G.images[i];
        if (!im->used) continue;
        if (im->d2d_bitmap) COMR(im->d2d_bitmap);
        if (im->wic_bitmap) COMR(im->wic_bitmap);
        free(im->pixels);
        memset(im, 0, sizeof(*im));
    }
}

static void close_target_only(void) {
    if (G.in_frame && G.target) {
        typedef HRESULT (STDMETHODCALLTYPE *EndFn)(void *, D2D1_TAG *, D2D1_TAG *);
        D2D1_TAG t1 = 0, t2 = 0;
        ((EndFn)VT(G.target, D2D_RT_END_DRAW))(G.target, &t1, &t2);
        G.in_frame = 0;
    }
    for (int i = 0; i < MAX_IMAGES; i++) {
        if (G.images[i].used && G.images[i].d2d_bitmap) COMR(G.images[i].d2d_bitmap);
        G.images[i].target_gen = 0;
    }
    release_target_resources();
    if (G.hwnd && A.DestroyWindow) A.DestroyWindow(G.hwnd);
    G.hwnd = NULL;
    G.open = 0;
    G.is_window = 0;
    G.should_close = 0;
    G.fullscreen = 0;
    G.pending_resize = 0;
    G.width = G.height = 0;
}

static void close_internal(void) {
    close_target_only();
    release_all_images();
}

void d2d_close(void) {
    if (G.owner_tid && !check_thread()) return;
    close_internal();
    G.owner_tid = 0;
    d2d_set_error("");
}

int d2d_is_open(void) { return G.open; }
int d2d_is_window(void) { return G.open && G.is_window; }
int d2d_should_close(void) { return G.should_close; }

static int create_offscreen_surface(int w, int h) {
    typedef HRESULT (STDMETHODCALLTYPE *CreateBitmapFn)(void *, UINT, UINT, const GUID *, int, void **);
    typedef HRESULT (STDMETHODCALLTYPE *CreateWicTargetFn)(void *, void *, const D2D1_RENDER_TARGET_PROPERTIES *, void **);
    typedef void (STDMETHODCALLTYPE *SetTextAAFn)(void *, int);
    typedef void (STDMETHODCALLTYPE *SetTransformFn)(void *, const D2D1_MATRIX_3X2_F *);
    HRESULT hr = ((CreateBitmapFn)VT(G.wic, WIC_FACTORY_CREATE_BITMAP))(
        G.wic, (UINT)w, (UINT)h, &GUID_WICPixelFormat32bppPBGRA_C, WIC_BITMAP_CACHE_ON_LOAD, &G.bits);
    if (FAILED(hr) || !G.bits) { d2d_set_error("CreateBitmap failed"); return 0; }
    D2D1_RENDER_TARGET_PROPERTIES p;
    memset(&p, 0, sizeof(p));
    p.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    p.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    p.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    p.dpiX = 96.0f; p.dpiY = 96.0f;
    p.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    p.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
    hr = ((CreateWicTargetFn)VT(G.factory, D2D_FACTORY_CREATE_WIC_TARGET))(G.factory, G.bits, &p, &G.target);
    if (FAILED(hr) || !G.target) { d2d_set_error("CreateWicBitmapRenderTarget failed"); COMR(G.bits); return 0; }
    ((SetTextAAFn)VT(G.target, D2D_RT_SET_TEXT_ANTIALIAS))(G.target, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    D2D1_MATRIX_3X2_F id = {1, 0, 0, 1, 0, 0};
    G.cur = id;
    ((SetTransformFn)VT(G.target, D2D_RT_SET_TRANSFORM))(G.target, &id);
    G.target_gen++;
    return 1;
}

int d2d_open_offscreen(int w, int h) {
    if (!runtime_init()) return 0;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        d2d_set_error("invalid offscreen size");
        return 0;
    }
    close_target_only();
    G.owner_tid = GetCurrentThreadId();
    if (!create_offscreen_surface(w, h)) return 0;
    G.open = 1;
    G.is_window = 0;
    G.width = w;
    G.height = h;
    reset_timing();
    d2d_set_error("");
    return 1;
}

static int register_window_class(void) {
    if (G.class_registered) return 1;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = d2d_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = A.LoadCursorW(NULL, (LPCWSTR)(uintptr_t)32512 /* IDC_ARROW */);
    wc.lpszClassName = L"CosmicD2DWindow";
    if (!A.RegisterClassExW(&wc)) {
        if (GetLastError() != 1410 /* ERROR_CLASS_ALREADY_EXISTS */) {
            d2d_set_error("RegisterClassExW failed");
            return 0;
        }
    }
    G.class_registered = 1;
    return 1;
}

static int create_hwnd_target(int w, int h) {
    typedef HRESULT (STDMETHODCALLTYPE *CreateHwndTargetFn)(void *, const D2D1_RENDER_TARGET_PROPERTIES *,
                                                            const D2D1_HWND_RENDER_TARGET_PROPERTIES *, void **);
    typedef void (STDMETHODCALLTYPE *SetTransformFn)(void *, const D2D1_MATRIX_3X2_F *);
    D2D1_RENDER_TARGET_PROPERTIES rp;
    memset(&rp, 0, sizeof(rp));
    rp.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rp.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
    rp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_UNKNOWN;
    rp.dpiX = 96.0f; rp.dpiY = 96.0f;
    rp.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    rp.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp;
    memset(&hp, 0, sizeof(hp));
    hp.hwnd = G.hwnd;
    hp.pixelSize.width = (UINT32)w;
    hp.pixelSize.height = (UINT32)h;
    hp.presentOptions = D2D1_PRESENT_OPTIONS_NONE;
    HRESULT hr = ((CreateHwndTargetFn)VT(G.factory, D2D_FACTORY_CREATE_HWND_TARGET))(G.factory, &rp, &hp, &G.target);
    if (FAILED(hr) || !G.target) { d2d_set_error("CreateHwndRenderTarget failed"); return 0; }
    D2D1_MATRIX_3X2_F id = {1, 0, 0, 1, 0, 0};
    G.cur = id;
    ((SetTransformFn)VT(G.target, D2D_RT_SET_TRANSFORM))(G.target, &id);
    G.target_gen++;
    return 1;
}

int d2d_open(const char *title, int w, int h) {
    if (!runtime_init()) return 0;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        d2d_set_error("invalid window size");
        return 0;
    }
    if (!register_window_class()) return 0;
    close_target_only();
    G.owner_tid = GetCurrentThreadId();
    WCHAR *wt = utf8_to_wide(title ? title : "Cosmic ASM");
    if (!wt) { d2d_set_error("out of memory"); return 0; }
    DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    RECT rc = {0, 0, w, h};
    A.AdjustWindowRect(&rc, style, FALSE);
    G.hwnd = A.CreateWindowExW(0, L"CosmicD2DWindow", wt, style, CW_USEDEFAULT, CW_USEDEFAULT,
                               rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, GetModuleHandleA(NULL), NULL);
    free(wt);
    if (!G.hwnd) { d2d_set_error("CreateWindowExW failed"); return 0; }
    A.ShowWindow(G.hwnd, 5 /* SW_SHOW */);
    A.UpdateWindow(G.hwnd);
    G.open = 1;
    G.is_window = 1;
    G.should_close = 0;
    G.width = w;
    G.height = h;
    G.saved_client_w = w;
    G.saved_client_h = h;
    memset(G.mouse_down, 0, sizeof(G.mouse_down));
    clear_edges();
    G.mouse_x = G.mouse_y = 0;
    memset(G.key_down, 0, sizeof(G.key_down));
    G.text_align = 0;
    if (!create_hwnd_target(w, h)) { close_internal(); return 0; }
    reset_timing();
    d2d_set_error("");
    return 1;
}

static void pump_window_messages(void) {
    if (!G.is_window || !G.hwnd || !A.PeekMessageW) return;
    MSG msg;
    while (A.PeekMessageW(&msg, NULL, 0, 0, 1 /* PM_REMOVE */)) {
        A.TranslateMessage(&msg);
        A.DispatchMessageW(&msg);
    }
}

void d2d_await_pump(int ms) {
    if (G.owner_tid == GetCurrentThreadId() && G.is_window && G.hwnd) pump_window_messages();
    if (ms > 0) Sleep((DWORD)ms);
}

static int end_frame_internal(void) {
    if (!G.target) { G.in_frame = 0; return 1; }
    if (!G.in_frame) return 1;
    typedef void (STDMETHODCALLTYPE *PopClipFn)(void *);
    typedef void (STDMETHODCALLTYPE *SetTransformFn)(void *, const D2D1_MATRIX_3X2_F *);
    typedef HRESULT (STDMETHODCALLTYPE *EndDrawFn)(void *, D2D1_TAG *, D2D1_TAG *);
    while (G.clip_depth > 0) { ((PopClipFn)VT(G.target, D2D_RT_POP_CLIP))(G.target); G.clip_depth--; }
    D2D1_MATRIX_3X2_F id = {1, 0, 0, 1, 0, 0};
    ((SetTransformFn)VT(G.target, D2D_RT_SET_TRANSFORM))(G.target, &id);
    G.cur = id;
    G.transform_depth = 0;
    D2D1_TAG t1 = 0, t2 = 0;
    HRESULT hr = ((EndDrawFn)VT(G.target, D2D_RT_END_DRAW))(G.target, &t1, &t2);
    G.in_frame = 0;
    if (hr == (HRESULT)0x8899000Cu /* D2DERR_RECREATE_TARGET */) {
        COMR(G.target);
        for (int i = 0; i < MAX_IMAGES; i++) {
            if (G.images[i].used && G.images[i].d2d_bitmap) COMR(G.images[i].d2d_bitmap);
            G.images[i].target_gen = 0;
        }
        if (G.is_window) {
            G.hwnd = G.hwnd; /* target is recreated on next frame */
        } else {
            COMR(G.bits);
            if (!create_offscreen_surface(G.width, G.height)) return 0;
        }
        G.target_gen++;
        return 1;
    }
    if (FAILED(hr)) { d2d_set_error("EndDraw failed"); return 0; }
    return 1;
}

static void update_timing(void) {
    if (G.qpf_valid) {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        G.dt = (double)(c.QuadPart - G.last.QuadPart) / (double)G.qpf.QuadPart;
        G.last = c;
    } else {
        static ULONGLONG fallback_last = 0;
        ULONGLONG now = GetTickCount64();
        G.dt = fallback_last ? (double)(now - fallback_last) / 1000.0 : 0.0;
        fallback_last = now;
    }
    G.fps = G.dt > 0.000001 ? 1.0 / G.dt : 0.0;
    G.frame_count++;
}

int d2d_present(void) {
    if (!G.open) { d2d_set_error("no Direct2D target is open"); return 0; }
    if (!check_thread()) return 0;
    clear_edges();
    if (G.is_window) {
        pump_window_messages();
        if (G.should_close) return 0;
        if (G.pending_resize && G.target && G.hwnd) {
            typedef HRESULT (STDMETHODCALLTYPE *ResizeFn)(void *, const D2D1_SIZE_U *);
            D2D1_SIZE_U sz;
            sz.width = (UINT32)G.width;
            sz.height = (UINT32)G.height;
            if (FAILED(((ResizeFn)VT(G.target, D2D_HWND_RESIZE))(G.target, &sz))) {
                d2d_set_error("Resize failed");
            }
            G.pending_resize = 0;
        }
    }
    int ok = end_frame_internal();
    if (ok && G.is_window && !G.target && G.hwnd) {
        if (!create_hwnd_target(G.width, G.height)) ok = 0;
    }
    update_timing();
    return ok;
}

int d2d_resize(int w, int h) {
    if (!G.open || !check_thread()) { if (!G.open) d2d_set_error("no Direct2D target is open"); return 0; }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { d2d_set_error("invalid size"); return 0; }
    if (G.is_window) {
        if (!G.hwnd) return 0;
        RECT rc = {0, 0, w, h};
        A.AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        A.SetWindowPos(G.hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                       0x0002 | 0x0004 | 0x0010 /* NOMOVE | NOZORDER | NOACTIVATE */);
        if (G.target) {
            typedef HRESULT (STDMETHODCALLTYPE *ResizeFn)(void *, const D2D1_SIZE_U *);
            D2D1_SIZE_U sz;
            sz.width = (UINT32)w;
            sz.height = (UINT32)h;
            if (FAILED(((ResizeFn)VT(G.target, D2D_HWND_RESIZE))(G.target, &sz))) {
                d2d_set_error("Resize failed");
                return 0;
            }
        }
        G.width = w;
        G.height = h;
        G.saved_client_w = w;
        G.saved_client_h = h;
        G.pending_resize = 0;
        return 1;
    }
    end_frame_internal();
    release_target_resources();
    for (int i = 0; i < MAX_IMAGES; i++) {
        if (G.images[i].used && G.images[i].d2d_bitmap) COMR(G.images[i].d2d_bitmap);
        G.images[i].target_gen = 0;
    }
    if (!create_offscreen_surface(w, h)) return 0;
    G.width = w;
    G.height = h;
    return 1;
}

int d2d_fullscreen(int on) {
    if (!G.open || !G.is_window || !G.hwnd || !check_thread()) {
        if (!G.open) d2d_set_error("no Direct2D target is open");
        return 0;
    }
    on = on ? 1 : 0;
    if (on == G.fullscreen) return 1;
    if (on) {
        RECT r;
        if (A.GetWindowRect) A.GetWindowRect(G.hwnd, &r);
        G.saved_client_w = G.width;
        G.saved_client_h = G.height;
        int sw = A.GetSystemMetrics(0), sh = A.GetSystemMetrics(1);
        A.SetWindowLongPtrW(G.hwnd, -16 /* GWL_STYLE */, (LONG_PTR)(WS_POPUP | WS_VISIBLE));
        A.SetWindowPos(G.hwnd, NULL, 0, 0, sw, sh, 0x0020 | 0x0040 /* FRAMECHANGED|SHOWWINDOW */);
        G.fullscreen = 1;
        G.width = sw;
        G.height = sh;
    } else {
        int cw = G.saved_client_w > 0 ? G.saved_client_w : 1280;
        int ch = G.saved_client_h > 0 ? G.saved_client_h : 720;
        RECT rc = {0, 0, cw, ch};
        A.AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        A.SetWindowLongPtrW(G.hwnd, -16, (LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        A.SetWindowPos(G.hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top, 0x0020 | 0x0040);
        G.fullscreen = 0;
        G.width = cw;
        G.height = ch;
    }
    if (G.target) {
        typedef HRESULT (STDMETHODCALLTYPE *ResizeFn)(void *, const D2D1_SIZE_U *);
        D2D1_SIZE_U sz;
        sz.width = (UINT32)G.width;
        sz.height = (UINT32)G.height;
        ((ResizeFn)VT(G.target, D2D_HWND_RESIZE))(G.target, &sz);
    }
    G.pending_resize = 0;
    return 1;
}

void d2d_set_title(const char *title) {
    if (!G.open || !check_thread()) return;
    if (!G.hwnd) return;
    WCHAR *w = utf8_to_wide(title ? title : "");
    if (w) { A.SetWindowTextW(G.hwnd, w); free(w); }
}

void d2d_shutdown(void) {
    d2d_close();
    COMR(G.factory);
    COMR(G.dwrite);
    COMR(G.wic);
    A.initialized = 0;
    A.failed = 0;
}

double d2d_time(void) { return qpc_now(); }
double d2d_dt(void) { return G.dt; }
double d2d_fps(void) { return G.fps; }
int64_t d2d_frame_count(void) { return G.frame_count; }

float d2d_mouse_x(void) { return (float)G.mouse_x; }
float d2d_mouse_y(void) { return (float)G.mouse_y; }
int d2d_mouse_wheel(void) { return G.wheel; }
int d2d_mouse_down(int b) { return b >= 0 && b < 3 ? G.mouse_down[b] : 0; }
int d2d_mouse_clicked(int b) { return b >= 0 && b < 3 ? G.mouse_clicked[b] : 0; }
int d2d_key_down(int vk) { return vk >= 0 && vk < 256 ? G.key_down[vk] : 0; }
int d2d_key_pressed(int vk) { return vk >= 0 && vk < 256 ? G.key_pressed[vk] : 0; }

static int ensure_frame(void) {
    if (!G.open || !G.target) { d2d_set_error("no Direct2D target is open"); return 0; }
    if (!check_thread()) return 0;
    if (!G.in_frame) {
        typedef void (STDMETHODCALLTYPE *BeginFn)(void *);
        ((BeginFn)VT(G.target, D2D_RT_BEGIN_DRAW))(G.target);
        G.in_frame = 1;
    }
    return 1;
}

static void *solid_brush(uint32_t argb) {
    typedef HRESULT (STDMETHODCALLTYPE *CreateBrushFn)(void *, const D2D1_COLOR_F *, const void *, void **);
    D2D1_COLOR_F c = color_argb(argb);
    void *b = NULL;
    HRESULT hr = ((CreateBrushFn)VT(G.target, D2D_RT_CREATE_SOLID_BRUSH))(G.target, &c, NULL, &b);
    if (FAILED(hr) || !b) { d2d_set_error("CreateSolidColorBrush failed"); return NULL; }
    return b;
}

void d2d_clear(uint32_t argb) {
    if (!ensure_frame()) return;
    typedef void (STDMETHODCALLTYPE *ClearFn)(void *, const D2D1_COLOR_F *);
    D2D1_COLOR_F c = color_argb(argb);
    ((ClearFn)VT(G.target, D2D_RT_CLEAR))(G.target, &c);
}

void d2d_fill_rect(float x, float y, float w, float h, uint32_t argb) {
    if (w <= 0 || h <= 0 || !ensure_frame()) return;
    typedef void (STDMETHODCALLTYPE *FillRectFn)(void *, const D2D1_RECT_F *, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_RECT_F r = {x, y, x + w, y + h};
    ((FillRectFn)VT(G.target, D2D_RT_FILL_RECT))(G.target, &r, b);
    COMR(b);
}

void d2d_draw_rect(float x, float y, float w, float h, uint32_t argb, float thickness) {
    if (w <= 0 || h <= 0 || !ensure_frame()) return;
    if (thickness <= 0) thickness = 1;
    typedef void (STDMETHODCALLTYPE *DrawRectFn)(void *, const D2D1_RECT_F *, void *, float, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_RECT_F r = {x, y, x + w, y + h};
    ((DrawRectFn)VT(G.target, D2D_RT_DRAW_RECT))(G.target, &r, b, thickness, NULL);
    COMR(b);
}

void d2d_fill_round_rect(float x, float y, float w, float h, float radius, uint32_t argb) {
    if (w <= 0 || h <= 0 || !ensure_frame()) return;
    if (radius < 0) radius = 0;
    typedef void (STDMETHODCALLTYPE *FillRoundFn)(void *, const D2D1_ROUNDED_RECT *, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_ROUNDED_RECT rr;
    rr.rect.left = x; rr.rect.top = y; rr.rect.right = x + w; rr.rect.bottom = y + h;
    rr.radiusX = radius; rr.radiusY = radius;
    ((FillRoundFn)VT(G.target, D2D_RT_FILL_ROUND_RECT))(G.target, &rr, b);
    COMR(b);
}

void d2d_fill_rect_gradient(float x, float y, float w, float h, uint32_t c1, uint32_t c2, int vertical) {
    if (w <= 0 || h <= 0 || !ensure_frame()) return;
    typedef HRESULT (STDMETHODCALLTYPE *CreateStopsFn)(void *, const D2D1_GRADIENT_STOP *, UINT, int, int, void **);
    typedef HRESULT (STDMETHODCALLTYPE *CreateLinFn)(void *, const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES *, const void *, void *, void **);
    typedef void (STDMETHODCALLTYPE *FillRectFn)(void *, const D2D1_RECT_F *, void *);
    D2D1_GRADIENT_STOP stops[2];
    stops[0].position = 0.0f; stops[0].color = color_argb(c1);
    stops[1].position = 1.0f; stops[1].color = color_argb(c2);
    void *sc = NULL, *brush = NULL;
    if (FAILED(((CreateStopsFn)VT(G.target, D2D_RT_CREATE_GRADIENT_STOPS))(G.target, stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &sc)) || !sc) {
        d2d_set_error("CreateGradientStopCollection failed");
        return;
    }
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES gp;
    gp.startPoint.x = x; gp.startPoint.y = y;
    if (vertical) { gp.endPoint.x = x; gp.endPoint.y = y + h; }
    else { gp.endPoint.x = x + w; gp.endPoint.y = y; }
    if (FAILED(((CreateLinFn)VT(G.target, D2D_RT_CREATE_LINEAR_GRADIENT))(G.target, &gp, NULL, sc, &brush)) || !brush) {
        d2d_set_error("CreateLinearGradientBrush failed");
        COMR(sc);
        return;
    }
    D2D1_RECT_F r = {x, y, x + w, y + h};
    ((FillRectFn)VT(G.target, D2D_RT_FILL_RECT))(G.target, &r, brush);
    COMR(brush);
    COMR(sc);
}

void d2d_line(float x1, float y1, float x2, float y2, uint32_t argb, float thickness) {
    if (!ensure_frame()) return;
    if (thickness <= 0) thickness = 1;
    typedef void (STDMETHODCALLTYPE *DrawLineFn)(void *, D2D1_POINT_2F, D2D1_POINT_2F, void *, float, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_POINT_2F p0 = {x1, y1}, p1 = {x2, y2};
    ((DrawLineFn)VT(G.target, D2D_RT_DRAW_LINE))(G.target, p0, p1, b, thickness, NULL);
    COMR(b);
}

void d2d_fill_circle(float cx, float cy, float radius, uint32_t argb) {
    if (radius <= 0 || !ensure_frame()) return;
    typedef void (STDMETHODCALLTYPE *FillEllipseFn)(void *, const D2D1_ELLIPSE *, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_ELLIPSE e;
    e.point.x = cx; e.point.y = cy; e.radiusX = radius; e.radiusY = radius;
    ((FillEllipseFn)VT(G.target, D2D_RT_FILL_ELLIPSE))(G.target, &e, b);
    COMR(b);
}

void d2d_stroke_circle(float cx, float cy, float radius, uint32_t argb, float thickness) {
    if (radius <= 0 || !ensure_frame()) return;
    if (thickness <= 0) thickness = 1;
    typedef void (STDMETHODCALLTYPE *DrawEllipseFn)(void *, const D2D1_ELLIPSE *, void *, float, void *);
    void *b = solid_brush(argb);
    if (!b) return;
    D2D1_ELLIPSE e;
    e.point.x = cx; e.point.y = cy; e.radiusX = radius; e.radiusY = radius;
    ((DrawEllipseFn)VT(G.target, D2D_RT_DRAW_ELLIPSE))(G.target, &e, b, thickness, NULL);
    COMR(b);
}

void d2d_push_clip(float x, float y, float w, float h) {
    if (w <= 0 || h <= 0 || !ensure_frame()) return;
    if (G.clip_depth >= 64) { d2d_set_error("clip stack overflow"); return; }
    typedef void (STDMETHODCALLTYPE *PushClipFn)(void *, const D2D1_RECT_F *, int);
    D2D1_RECT_F r = {x, y, x + w, y + h};
    ((PushClipFn)VT(G.target, D2D_RT_PUSH_CLIP))(G.target, &r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    G.clip_depth++;
}

void d2d_pop_clip(void) {
    if (!G.open || !check_thread() || !G.target) return;
    if (G.clip_depth <= 0) return;
    typedef void (STDMETHODCALLTYPE *PopClipFn)(void *);
    ((PopClipFn)VT(G.target, D2D_RT_POP_CLIP))(G.target);
    G.clip_depth--;
}

static D2D1_MATRIX_3X2_F mat_mul(D2D1_MATRIX_3X2_F a, D2D1_MATRIX_3X2_F b) {
    D2D1_MATRIX_3X2_F r;
    r.m11 = a.m11 * b.m11 + a.m12 * b.m21;
    r.m12 = a.m11 * b.m12 + a.m12 * b.m22;
    r.m21 = a.m21 * b.m11 + a.m22 * b.m21;
    r.m22 = a.m21 * b.m12 + a.m22 * b.m22;
    r.dx = a.dx * b.m11 + a.dy * b.m21 + b.dx;
    r.dy = a.dx * b.m12 + a.dy * b.m22 + b.dy;
    return r;
}

void d2d_push_transform(float tx, float ty, float angle_deg, float scale) {
    if (!ensure_frame()) return;
    if (G.transform_depth >= 64) { d2d_set_error("transform stack overflow"); return; }
    G.xforms[G.transform_depth++] = G.cur;
    double rad = (double)angle_deg * 3.14159265358979323846 / 180.0;
    float c = (float)cos(rad), s = (float)sin(rad);
    if (scale == 0) scale = 1;
    D2D1_MATRIX_3X2_F T = {1, 0, 0, 1, tx, ty};
    D2D1_MATRIX_3X2_F R = {c, s, -s, c, 0, 0};
    D2D1_MATRIX_3X2_F S = {scale, 0, 0, scale, 0, 0};
    D2D1_MATRIX_3X2_F local = mat_mul(mat_mul(T, R), S);
    G.cur = mat_mul(local, G.cur);
    typedef void (STDMETHODCALLTYPE *SetTransformFn)(void *, const D2D1_MATRIX_3X2_F *);
    ((SetTransformFn)VT(G.target, D2D_RT_SET_TRANSFORM))(G.target, &G.cur);
}

void d2d_pop_transform(void) {
    if (!G.open || !check_thread() || !G.target) return;
    if (G.transform_depth <= 0) return;
    G.cur = G.xforms[--G.transform_depth];
    typedef void (STDMETHODCALLTYPE *SetTransformFn)(void *, const D2D1_MATRIX_3X2_F *);
    ((SetTransformFn)VT(G.target, D2D_RT_SET_TRANSFORM))(G.target, &G.cur);
}

/* ---------- images ---------- */
static D2DImage *image_get(int handle) {
    if (handle <= 0 || handle > MAX_IMAGES) return NULL;
    D2DImage *im = &G.images[handle - 1];
    if (!im->used || im->freed) return NULL;
    return im;
}

static int image_store(int w, int h, unsigned char *pixels, size_t pixels_size, void *wic_bitmap) {
    for (int i = 0; i < MAX_IMAGES; i++) {
        D2DImage *im = &G.images[i];
        if (im->used && !im->freed) continue;
        memset(im, 0, sizeof(*im));
        im->used = 1;
        im->width = w;
        im->height = h;
        im->pixels = pixels;
        im->pixels_size = pixels_size;
        im->wic_bitmap = wic_bitmap;
        im->target_gen = 0;
        return i + 1;
    }
    d2d_set_error("too many loaded images");
    return 0;
}

static int image_from_decoder(void *decoder) {
    typedef HRESULT (STDMETHODCALLTYPE *GetFrameFn)(void *, UINT, void **);
    typedef HRESULT (STDMETHODCALLTYPE *GetSizeFn)(void *, UINT *, UINT *);
    typedef HRESULT (STDMETHODCALLTYPE *CopyPixelsFn)(void *, const WICRect *, UINT, UINT, BYTE *);
    typedef HRESULT (STDMETHODCALLTYPE *CreateConvFn)(void *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *ConvInitFn)(void *, void *, const GUID *, int, void *, double, int);
    typedef HRESULT (STDMETHODCALLTYPE *CreateMemBmpFn)(void *, UINT, UINT, const GUID *, UINT, UINT, BYTE *, void **);
    void *frame = NULL, *conv = NULL, *wicbmp = NULL;
    HRESULT hr = ((GetFrameFn)VT(decoder, WIC_DECODER_GET_FRAME))(decoder, 0, &frame);
    if (FAILED(hr) || !frame) { d2d_set_error("image decoder returned no frame"); return 0; }
    UINT w = 0, h = 0;
    ((GetSizeFn)VT(frame, 3))(frame, &w, &h);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        d2d_set_error("invalid image dimensions");
        COMR(frame);
        return 0;
    }
    if (FAILED(((CreateConvFn)VT(G.wic, WIC_FACTORY_CREATE_FORMAT_CONVERTER))(G.wic, &conv)) || !conv) {
        d2d_set_error("CreateFormatConverter failed");
        COMR(frame);
        return 0;
    }
    if (FAILED(((ConvInitFn)VT(conv, WIC_CONVERTER_INITIALIZE))(
            conv, frame, &GUID_WICPixelFormat32bppPBGRA_C, 0, NULL, 0.0, 0))) {
        d2d_set_error("image format conversion failed");
        COMR(conv); COMR(frame);
        return 0;
    }
    size_t stride = (size_t)w * 4;
    size_t total = stride * (size_t)h;
    unsigned char *pixels = (unsigned char *)malloc(total ? total : 1);
    if (!pixels) { d2d_set_error("out of memory"); COMR(conv); COMR(frame); return 0; }
    if (FAILED(((CopyPixelsFn)VT(conv, WIC_SOURCE_COPY_PIXELS))(conv, NULL, (UINT)stride, (UINT)total, pixels))) {
        d2d_set_error("image pixel decode failed");
        free(pixels); COMR(conv); COMR(frame);
        return 0;
    }
    hr = ((CreateMemBmpFn)VT(G.wic, WIC_FACTORY_CREATE_BITMAP_FROM_MEMORY))(
        G.wic, w, h, &GUID_WICPixelFormat32bppPBGRA_C, (UINT)stride, (UINT)total, pixels, &wicbmp);
    COMR(conv);
    COMR(frame);
    if (FAILED(hr) || !wicbmp) {
        d2d_set_error("CreateBitmapFromMemory failed");
        free(pixels);
        return 0;
    }
    int handle = image_store((int)w, (int)h, pixels, total, wicbmp);
    if (handle == 0) { free(pixels); COMR(wicbmp); return 0; }
    return handle;
}

int d2d_image_load(const char *path) {
    if (!runtime_init()) return 0;
    if (!check_thread()) return 0;
    if (!path || !path[0]) { d2d_set_error("empty image path"); return 0; }
    typedef HRESULT (STDMETHODCALLTYPE *CreateDecFileFn)(void *, const WCHAR *, const GUID *, DWORD, int, void **);
    WCHAR *wpath = utf8_to_wide(path);
    if (!wpath) { d2d_set_error("out of memory"); return 0; }
    void *decoder = NULL;
    HRESULT hr = ((CreateDecFileFn)VT(G.wic, WIC_FACTORY_CREATE_DECODER_FROM_FILENAME))(
        G.wic, wpath, NULL, WIC_GENERIC_READ, WIC_DECODE_METADATA_ON_DEMAND, &decoder);
    free(wpath);
    if (FAILED(hr) || !decoder) { d2d_set_error("cannot decode image file"); return 0; }
    int handle = image_from_decoder(decoder);
    COMR(decoder);
    if (handle) d2d_set_error("");
    return handle;
}

int d2d_image_load_bytes(const unsigned char *data, size_t len) {
    if (!runtime_init()) return 0;
    if (!check_thread()) return 0;
    if (!data || len == 0) { d2d_set_error("empty image data"); return 0; }
    typedef HRESULT (STDMETHODCALLTYPE *CreateStreamFn)(void *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *InitMemFn)(void *, BYTE *, DWORD);
    typedef HRESULT (STDMETHODCALLTYPE *CreateDecStreamFn)(void *, void *, const GUID *, int, void **);
    BYTE *copy = (BYTE *)malloc(len);
    if (!copy) { d2d_set_error("out of memory"); return 0; }
    memcpy(copy, data, len);
    void *stream = NULL, *decoder = NULL;
    HRESULT hr = ((CreateStreamFn)VT(G.wic, WIC_FACTORY_CREATE_STREAM))(G.wic, &stream);
    if (FAILED(hr) || !stream) { free(copy); d2d_set_error("CreateStream failed"); return 0; }
    if (FAILED(((InitMemFn)VT(stream, WIC_STREAM_INIT_FROM_MEMORY))(stream, copy, (DWORD)len))) {
        COMR(stream); free(copy); d2d_set_error("InitializeFromMemory failed"); return 0;
    }
    hr = ((CreateDecStreamFn)VT(G.wic, WIC_FACTORY_CREATE_DECODER_FROM_STREAM))(
        G.wic, stream, NULL, WIC_DECODE_METADATA_ON_DEMAND, &decoder);
    int handle = 0;
    if (SUCCEEDED(hr) && decoder) handle = image_from_decoder(decoder);
    else d2d_set_error("cannot decode image bytes");
    COMR(decoder);
    COMR(stream);
    free(copy);
    if (handle) d2d_set_error("");
    return handle;
}

void d2d_image_free(int handle) {
    if (!G.owner_tid || !check_thread()) return;
    D2DImage *im = image_get(handle);
    if (!im) return;
    if (im->d2d_bitmap) COMR(im->d2d_bitmap);
    if (im->wic_bitmap) COMR(im->wic_bitmap);
    free(im->pixels);
    memset(im, 0, sizeof(*im));
}

int d2d_image_width(int handle) { D2DImage *im = image_get(handle); return im ? im->width : 0; }
int d2d_image_height(int handle) { D2DImage *im = image_get(handle); return im ? im->height : 0; }

static void *image_d2d_bitmap(D2DImage *im) {
    if (!im || !G.target || !im->wic_bitmap) return NULL;
    if (im->d2d_bitmap && im->target_gen == G.target_gen) return im->d2d_bitmap;
    if (im->d2d_bitmap) COMR(im->d2d_bitmap);
    typedef HRESULT (STDMETHODCALLTYPE *CreateFromWicFn)(void *, void *, const void *, void **);
    HRESULT hr = ((CreateFromWicFn)VT(G.target, D2D_RT_CREATE_BITMAP_FROM_WIC))(
        G.target, im->wic_bitmap, NULL, &im->d2d_bitmap);
    if (FAILED(hr) || !im->d2d_bitmap) { d2d_set_error("CreateBitmapFromWicBitmap failed"); return NULL; }
    im->target_gen = G.target_gen;
    return im->d2d_bitmap;
}

void d2d_draw_image(int handle, float x, float y, float w, float h, float alpha) {
    if (!ensure_frame()) return;
    D2DImage *im = image_get(handle);
    if (!im) { d2d_set_error("invalid image handle"); return; }
    if (w <= 0) w = (float)im->width;
    if (h <= 0) h = (float)im->height;
    void *bm = image_d2d_bitmap(im);
    if (!bm) return;
    if (alpha < 0) alpha = 0;
    if (alpha > 1) alpha = 1;
    typedef void (STDMETHODCALLTYPE *DrawBitmapFn)(void *, void *, const D2D1_RECT_F *, float, int, const D2D1_RECT_F *);
    D2D1_RECT_F dst = {x, y, x + w, y + h};
    ((DrawBitmapFn)VT(G.target, D2D_RT_DRAW_BITMAP))(G.target, bm, &dst, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, NULL);
}

void d2d_draw_image_region(int handle, float sx, float sy, float sw, float sh,
                           float dx, float dy, float dw, float dh, float alpha) {
    if (!ensure_frame()) return;
    D2DImage *im = image_get(handle);
    if (!im) { d2d_set_error("invalid image handle"); return; }
    if (sw <= 0 || sh <= 0) { d2d_set_error("invalid source region"); return; }
    if (dw <= 0) dw = sw;
    if (dh <= 0) dh = sh;
    void *bm = image_d2d_bitmap(im);
    if (!bm) return;
    if (alpha < 0) alpha = 0;
    if (alpha > 1) alpha = 1;
    typedef void (STDMETHODCALLTYPE *DrawBitmapFn)(void *, void *, const D2D1_RECT_F *, float, int, const D2D1_RECT_F *);
    D2D1_RECT_F src = {sx, sy, sx + sw, sy + sh};
    D2D1_RECT_F dst = {dx, dy, dx + dw, dy + dh};
    ((DrawBitmapFn)VT(G.target, D2D_RT_DRAW_BITMAP))(G.target, bm, &dst, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
}

/* ---------- text (DirectWrite) ---------- */
static void *create_text_format(const char *font, float size, int align, int wrap, float line_height) {
    if (!G.dwrite) { d2d_set_error("DirectWrite is not initialized"); return NULL; }
    if (size <= 0) size = 16.0f;
    typedef HRESULT (STDMETHODCALLTYPE *CreateFormatFn)(void *, const WCHAR *, void *, int, int, int, float, const WCHAR *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *SetIntFn)(void *, int);
    typedef HRESULT (STDMETHODCALLTYPE *SetSpacingFn)(void *, int, float, float);
    const char *cands[5];
    int n = 0;
    if (font && font[0]) cands[n++] = font;
    cands[n++] = "Microsoft YaHei UI";
    cands[n++] = "Microsoft YaHei";
    cands[n++] = "Segoe UI";
    cands[n++] = "Arial";
    void *fmt = NULL;
    for (int i = 0; i < n && !fmt; i++) {
        WCHAR *wf = utf8_to_wide(cands[i]);
        if (!wf) continue;
        HRESULT hr = ((CreateFormatFn)VT(G.dwrite, DW_FACTORY_CREATE_TEXT_FORMAT))(
            G.dwrite, wf, NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &fmt);
        free(wf);
        if (FAILED(hr)) fmt = NULL;
    }
    if (!fmt) { d2d_set_error("CreateTextFormat failed"); return NULL; }
    int dw_align = align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER : (align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    ((SetIntFn)VT(fmt, DW_FORMAT_SET_ALIGN))(fmt, dw_align);
    ((SetIntFn)VT(fmt, DW_FORMAT_SET_PARAGRAPH_ALIGN))(fmt, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ((SetIntFn)VT(fmt, DW_FORMAT_SET_WRAPPING))(fmt, wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (line_height > 0)
        ((SetSpacingFn)VT(fmt, DW_FORMAT_SET_LINE_SPACING))(fmt, DWRITE_LINE_SPACING_METHOD_UNIFORM, line_height, line_height * 0.8f);
    return fmt;
}

static void *create_text_layout(void *fmt, const char *text, float max_w, float max_h) {
    typedef HRESULT (STDMETHODCALLTYPE *CreateLayoutFn)(void *, const WCHAR *, UINT, void *, float, float, void **);
    WCHAR *wt = utf8_to_wide(text ? text : "");
    if (!wt) { d2d_set_error("out of memory"); return NULL; }
    UINT len = 0;
    while (wt[len]) len++;
    void *layout = NULL;
    HRESULT hr = ((CreateLayoutFn)VT(G.dwrite, DW_FACTORY_CREATE_TEXT_LAYOUT))(
        G.dwrite, wt, len, fmt, max_w, max_h, &layout);
    free(wt);
    if (FAILED(hr) || !layout) { d2d_set_error("CreateTextLayout failed"); return NULL; }
    return layout;
}

static int layout_metrics(void *layout, DWRITE_TEXT_METRICS *m) {
    typedef HRESULT (STDMETHODCALLTYPE *GetMetricsFn)(void *, DWRITE_TEXT_METRICS *);
    memset(m, 0, sizeof(*m));
    if (!layout) return 0;
    HRESULT hr = ((GetMetricsFn)VT(layout, DW_LAYOUT_GET_METRICS))(layout, m);
    return SUCCEEDED(hr) ? 1 : 0;
}

void d2d_text(const char *text, float x, float y, float size, uint32_t argb, const char *font) {
    if (!text || !text[0] || !ensure_frame()) return;
    void *fmt = create_text_format(font, size, 0, 0, 0);
    if (!fmt) return;
    void *layout = create_text_layout(fmt, text, 1000000.0f, 1000000.0f);
    if (!layout) { COMR(fmt); return; }
    DWRITE_TEXT_METRICS m;
    layout_metrics(layout, &m);
    float ox = x;
    if (G.text_align == 1) ox = x - m.width * 0.5f;
    else if (G.text_align == 2) ox = x - m.width;
    void *brush = solid_brush(argb);
    if (brush) {
        typedef void (STDMETHODCALLTYPE *DrawLayoutFn)(void *, D2D1_POINT_2F, void *, void *, int);
        D2D1_POINT_2F origin = {ox, y};
        ((DrawLayoutFn)VT(G.target, D2D_RT_DRAW_TEXT_LAYOUT))(G.target, origin, layout, brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
        COMR(brush);
    }
    COMR(layout);
    COMR(fmt);
}

void d2d_text_wrapped(const char *text, float x, float y, float width, float line_height,
                      float size, uint32_t argb, const char *font) {
    if (!text || !text[0] || width <= 0 || !ensure_frame()) return;
    void *fmt = create_text_format(font, size, G.text_align, 1, line_height);
    if (!fmt) return;
    void *layout = create_text_layout(fmt, text, width, 1000000.0f);
    if (!layout) { COMR(fmt); return; }
    void *brush = solid_brush(argb);
    if (brush) {
        typedef void (STDMETHODCALLTYPE *DrawLayoutFn)(void *, D2D1_POINT_2F, void *, void *, int);
        D2D1_POINT_2F origin = {x, y};
        ((DrawLayoutFn)VT(G.target, D2D_RT_DRAW_TEXT_LAYOUT))(G.target, origin, layout, brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
        COMR(brush);
    }
    COMR(layout);
    COMR(fmt);
}

float d2d_text_width(const char *text, float size, const char *font) {
    if (!text || !text[0]) return 0;
    if (!G.dwrite) { if (!runtime_init()) return 0; }
    void *fmt = create_text_format(font, size, 0, 0, 0);
    if (!fmt) return 0;
    void *layout = create_text_layout(fmt, text, 1000000.0f, 1000000.0f);
    float w = 0;
    if (layout) {
        DWRITE_TEXT_METRICS m;
        if (layout_metrics(layout, &m)) w = m.width;
        COMR(layout);
    }
    COMR(fmt);
    return w;
}

float d2d_text_height(const char *text, float width, float size, const char *font) {
    if (!text || !text[0] || width <= 0) return 0;
    if (!G.dwrite) { if (!runtime_init()) return 0; }
    void *fmt = create_text_format(font, size, 0, 1, 0);
    if (!fmt) return 0;
    void *layout = create_text_layout(fmt, text, width, 1000000.0f);
    float h = 0;
    if (layout) {
        DWRITE_TEXT_METRICS m;
        if (layout_metrics(layout, &m)) h = m.height;
        COMR(layout);
    }
    COMR(fmt);
    return h;
}

void d2d_text_align(int align) {
    if (align < 0) align = 0;
    if (align > 2) align = 2;
    G.text_align = align;
}

/* ---------- screenshot (offscreen WIC -> PNG) ---------- */
int d2d_screenshot(const char *path) {
    if (!G.open || !check_thread()) { if (!G.open) d2d_set_error("no Direct2D target is open"); return 0; }
    if (!path || !path[0]) { d2d_set_error("empty screenshot path"); return 0; }
    if (G.is_window || !G.bits) { d2d_set_error("d2d_screenshot requires an offscreen target"); return 0; }
    if (!end_frame_internal()) return 0;
    if (!G.bits) { d2d_set_error("offscreen surface is not available"); return 0; }
    typedef HRESULT (STDMETHODCALLTYPE *CopyPixelsFn)(void *, const WICRect *, UINT, UINT, BYTE *);
    typedef HRESULT (STDMETHODCALLTYPE *CreateStreamFn)(void *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *InitFileFn)(void *, const WCHAR *, DWORD);
    typedef HRESULT (STDMETHODCALLTYPE *CreateEncFn)(void *, const GUID *, const GUID *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *EncInitFn)(void *, void *, int);
    typedef HRESULT (STDMETHODCALLTYPE *NewFrameFn)(void *, void **, void **);
    typedef HRESULT (STDMETHODCALLTYPE *FrameInitFn)(void *, void *);
    typedef HRESULT (STDMETHODCALLTYPE *SetSizeFn)(void *, UINT, UINT);
    typedef HRESULT (STDMETHODCALLTYPE *SetResFn)(void *, double, double);
    typedef HRESULT (STDMETHODCALLTYPE *SetPFn)(void *, GUID *);
    typedef HRESULT (STDMETHODCALLTYPE *WritePixFn)(void *, UINT, UINT, UINT, BYTE *);
    typedef HRESULT (STDMETHODCALLTYPE *CommitFn)(void *);
    size_t w = (size_t)G.width, h = (size_t)G.height;
    size_t stride = w * 4, total = stride * h;
    unsigned char *buf = (unsigned char *)malloc(total ? total : 1);
    if (!buf) { d2d_set_error("out of memory"); return 0; }
    HRESULT hr = ((CopyPixelsFn)VT(G.bits, WIC_SOURCE_COPY_PIXELS))(G.bits, NULL, (UINT)stride, (UINT)total, buf);
    if (FAILED(hr)) { free(buf); d2d_set_error("screenshot pixel copy failed"); return 0; }
    for (size_t i = 0; i < w * h; i++) {
        unsigned char *p = buf + i * 4;
        unsigned a = p[3];
        if (a > 0 && a < 255) {
            unsigned b = p[0] * 255u / a; if (b > 255) b = 255; p[0] = (unsigned char)b;
            unsigned g = p[1] * 255u / a; if (g > 255) g = 255; p[1] = (unsigned char)g;
            unsigned r = p[2] * 255u / a; if (r > 255) r = 255; p[2] = (unsigned char)r;
        }
    }
    WCHAR *wpath = utf8_to_wide(path);
    if (!wpath) { free(buf); d2d_set_error("out of memory"); return 0; }
    void *stream = NULL, *encoder = NULL, *frame = NULL;
    hr = ((CreateStreamFn)VT(G.wic, WIC_FACTORY_CREATE_STREAM))(G.wic, &stream);
    if (FAILED(hr) || !stream) goto shot_fail;
    hr = ((InitFileFn)VT(stream, WIC_STREAM_INIT_FROM_FILENAME))(stream, wpath, WIC_GENERIC_WRITE);
    if (FAILED(hr)) goto shot_fail;
    hr = ((CreateEncFn)VT(G.wic, WIC_FACTORY_CREATE_ENCODER))(G.wic, &GUID_ContainerFormatPng_C, NULL, &encoder);
    if (FAILED(hr) || !encoder) goto shot_fail;
    hr = ((EncInitFn)VT(encoder, WIC_ENCODER_INITIALIZE))(encoder, stream, WIC_ENCODER_NO_CACHE);
    if (FAILED(hr)) goto shot_fail;
    hr = ((NewFrameFn)VT(encoder, WIC_ENCODER_CREATE_NEW_FRAME))(encoder, &frame, NULL);
    if (FAILED(hr) || !frame) goto shot_fail;
    hr = ((FrameInitFn)VT(frame, WIC_FRAME_INITIALIZE))(frame, NULL);
    if (FAILED(hr)) goto shot_fail;
    hr = ((SetSizeFn)VT(frame, WIC_FRAME_SET_SIZE))(frame, (UINT)w, (UINT)h);
    if (FAILED(hr)) goto shot_fail;
    ((SetResFn)VT(frame, WIC_FRAME_SET_RESOLUTION))(frame, 96.0, 96.0);
    GUID pf = GUID_WICPixelFormat32bppBGRA_C;
    hr = ((SetPFn)VT(frame, WIC_FRAME_SET_PIXEL_FORMAT))(frame, &pf);
    if (FAILED(hr)) goto shot_fail;
    hr = ((WritePixFn)VT(frame, WIC_FRAME_WRITE_PIXELS))(frame, (UINT)h, (UINT)stride, (UINT)total, buf);
    if (FAILED(hr)) goto shot_fail;
    hr = ((CommitFn)VT(frame, WIC_FRAME_COMMIT))(frame);
    if (FAILED(hr)) goto shot_fail;
    hr = ((CommitFn)VT(encoder, WIC_ENCODER_COMMIT))(encoder);
    if (FAILED(hr)) goto shot_fail;
    COMR(frame); COMR(encoder); COMR(stream);
    free(wpath); free(buf);
    d2d_set_error("");
    return 1;
shot_fail:
    d2d_set_error("screenshot encoding failed");
    COMR(frame); COMR(encoder); COMR(stream);
    free(wpath); free(buf);
    return 0;
}

#endif /* _WIN32 */
