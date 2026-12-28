#include "gl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_last_error[1024];

void gl_set_error(const char *message) {
    if (!message) message = "";
    snprintf(g_last_error, sizeof(g_last_error), "%s", message);
}
const char *gl_last_error(void) { return g_last_error; }

#ifndef _WIN32

int gl_available(void) { gl_set_error("OpenGL is not available on this platform build"); return 0; }
int gl_open(const char *t, int w, int h) { (void)t; (void)w; (void)h; gl_set_error("OpenGL is not available on this platform build"); return 0; }
int gl_open_offscreen(int w, int h) { (void)w; (void)h; gl_set_error("OpenGL is not available on this platform build"); return 0; }
void gl_close(void) {}
int gl_is_open(void) { return 0; }
int gl_is_window(void) { return 0; }
int gl_should_close(void) { return 0; }
int gl_poll(void) { return 0; }
void gl_swap(void) {}
int gl_resize(int w, int h) { (void)w; (void)h; gl_set_error("OpenGL is not available on this platform build"); return 0; }
void gl_set_title(const char *t) { (void)t; gl_set_error("OpenGL is not available on this platform build"); }
int gl_width(void) { return 0; }
int gl_height(void) { return 0; }
void gl_shutdown(void) {}

void gl_clear_color(float r, float g, float b, float a) { (void)r; (void)g; (void)b; (void)a; }
void gl_clear(unsigned int m) { (void)m; }
void gl_viewport(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void gl_enable(int c) { (void)c; }
void gl_disable(int c) { (void)c; }
void gl_depth_func(int f) { (void)f; }
void gl_depth_mask(int on) { (void)on; }
void gl_cull_face(int m) { (void)m; }
void gl_front_face(int d) { (void)d; }
void gl_blend_func(int s, int d) { (void)s; (void)d; }
void gl_shade_model(int m) { (void)m; }
void gl_polygon_mode(int f, int m) { (void)f; (void)m; }
void gl_line_width(float w) { (void)w; }
void gl_point_size(float s) { (void)s; }
void gl_matrix_mode(int m) { (void)m; }
void gl_load_identity(void) {}
void gl_push_matrix(void) {}
void gl_pop_matrix(void) {}
void gl_load_matrix(const double *m) { (void)m; }
void gl_mult_matrix(const double *m) { (void)m; }
void gl_translate(double x, double y, double z) { (void)x; (void)y; (void)z; }
void gl_rotate(double a, double x, double y, double z) { (void)a; (void)x; (void)y; (void)z; }
void gl_scale(double x, double y, double z) { (void)x; (void)y; (void)z; }
void gl_ortho(double l, double r, double b, double t, double n, double f) { (void)l; (void)r; (void)b; (void)t; (void)n; (void)f; }
void gl_frustum(double l, double r, double b, double t, double n, double f) { (void)l; (void)r; (void)b; (void)t; (void)n; (void)f; }
void gl_begin(int m) { (void)m; }
void gl_end(void) {}
void gl_vertex(double x, double y, double z) { (void)x; (void)y; (void)z; }
void gl_color(double r, double g, double b, double a) { (void)r; (void)g; (void)b; (void)a; }
void gl_tex_coord(double s, double t) { (void)s; (void)t; }
void gl_normal(double x, double y, double z) { (void)x; (void)y; (void)z; }
unsigned int gl_texture_create(void) { return 0; }
void gl_texture_bind(unsigned int id) { (void)id; }
void gl_texture_delete(unsigned int id) { (void)id; }
void gl_texture_image_2d(int w, int h, const unsigned char *rgba) { (void)w; (void)h; (void)rgba; gl_set_error("OpenGL is not available on this platform build"); }
void gl_texture_param(int p, int v) { (void)p; (void)v; }
void gl_texture_env(int m) { (void)m; }
int gl_get_error(void) { return 0; }
const char *gl_version(void) { return ""; }
const char *gl_renderer(void) { return ""; }
const char *gl_vendor(void) { return ""; }
int gl_read_pixels(int x, int y, int w, int h, unsigned char *out) {
    (void)x; (void)y; (void)w; (void)h; (void)out;
    gl_set_error("OpenGL is not available on this platform build");
    return 0;
}
int gl_screenshot(const char *path) { (void)path; gl_set_error("OpenGL is not available on this platform build"); return 0; }
void gl_finish(void) {}
void gl_flush(void) {}

#else /* _WIN32 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "cb.h"

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef double GLdouble;

#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_BACK 0x0405
#define GL_TEXTURE_2D 0x0DE1
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100

typedef struct {
    int initialized, failed;
    HMODULE opengl32, gdi32, user32;
    /* WGL */
    HGLRC (WINAPI *wglCreateContext)(HDC);
    BOOL (WINAPI *wglMakeCurrent)(HDC, HGLRC);
    BOOL (WINAPI *wglDeleteContext)(HGLRC);
    HGLRC (WINAPI *wglGetCurrentContext)(void);
    /* gdi32 */
    HDC (WINAPI *GetDC)(HWND);
    int (WINAPI *ReleaseDC)(HWND, HDC);
    int (WINAPI *ChoosePixelFormat)(HDC, const PIXELFORMATDESCRIPTOR *);
    BOOL (WINAPI *SetPixelFormat)(HDC, int, const PIXELFORMATDESCRIPTOR *);
    BOOL (WINAPI *SwapBuffers)(HDC);
    /* user32 */
    ATOM (WINAPI *RegisterClassExW)(const WNDCLASSEXW *);
    HWND (WINAPI *CreateWindowExW)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
    LRESULT (WINAPI *DefWindowProcW)(HWND, UINT, WPARAM, LPARAM);
    BOOL (WINAPI *DestroyWindow)(HWND);
    BOOL (WINAPI *ShowWindow)(HWND, int);
    BOOL (WINAPI *UpdateWindow)(HWND);
    BOOL (WINAPI *PeekMessageW)(LPMSG, HWND, UINT, UINT, UINT);
    BOOL (WINAPI *TranslateMessage)(const MSG *);
    LRESULT (WINAPI *DispatchMessageW)(const MSG *);
    BOOL (WINAPI *AdjustWindowRect)(LPRECT, DWORD, BOOL);
    HCURSOR (WINAPI *LoadCursorW)(HINSTANCE, LPCWSTR);
    BOOL (WINAPI *SetWindowTextW)(HWND, LPCWSTR);
    BOOL (WINAPI *GetClientRect)(HWND, LPRECT);
    void (WINAPI *PostQuitMessage)(int);
    /* opengl32 */
    void (WINAPI *Clear)(GLbitfield);
    void (WINAPI *ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (WINAPI *ClearDepth)(GLdouble);
    void (WINAPI *ClearStencil)(GLint);
    void (WINAPI *Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (WINAPI *Scissor)(GLint, GLint, GLsizei, GLsizei);
    void (WINAPI *Enable)(GLenum);
    void (WINAPI *Disable)(GLenum);
    void (WINAPI *DepthFunc)(GLenum);
    void (WINAPI *DepthMask)(GLboolean);
    void (WINAPI *CullFace)(GLenum);
    void (WINAPI *FrontFace)(GLenum);
    void (WINAPI *BlendFunc)(GLenum, GLenum);
    void (WINAPI *ShadeModel)(GLenum);
    void (WINAPI *PolygonMode)(GLenum, GLenum);
    void (WINAPI *LineWidth)(GLfloat);
    void (WINAPI *PointSize)(GLfloat);
    void (WINAPI *MatrixMode)(GLenum);
    void (WINAPI *LoadIdentity)(void);
    void (WINAPI *LoadMatrixd)(const GLdouble *);
    void (WINAPI *MultMatrixd)(const GLdouble *);
    void (WINAPI *PushMatrix)(void);
    void (WINAPI *PopMatrix)(void);
    void (WINAPI *Translated)(GLdouble, GLdouble, GLdouble);
    void (WINAPI *Rotated)(GLdouble, GLdouble, GLdouble, GLdouble);
    void (WINAPI *Scaled)(GLdouble, GLdouble, GLdouble);
    void (WINAPI *Ortho)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
    void (WINAPI *Frustum)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
    void (WINAPI *Begin)(GLenum);
    void (WINAPI *End)(void);
    void (WINAPI *Vertex3d)(GLdouble, GLdouble, GLdouble);
    void (WINAPI *Color4f)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (WINAPI *TexCoord2f)(GLfloat, GLfloat);
    void (WINAPI *Normal3f)(GLfloat, GLfloat, GLfloat);
    void (WINAPI *GenTextures)(GLsizei, GLuint *);
    void (WINAPI *BindTexture)(GLenum, GLuint);
    void (WINAPI *DeleteTextures)(GLsizei, const GLuint *);
    void (WINAPI *TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (WINAPI *TexParameteri)(GLenum, GLenum, GLint);
    void (WINAPI *TexEnvi)(GLenum, GLenum, GLint);
    void (WINAPI *PixelStorei)(GLenum, GLint);
    void (WINAPI *ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
    void (WINAPI *ReadBuffer)(GLenum);
    void (WINAPI *Finish)(void);
    void (WINAPI *Flush)(void);
    GLenum (WINAPI *GetError)(void);
    const GLubyte *(WINAPI *GetString)(GLenum);
    void (WINAPI *GetIntegerv)(GLenum, GLint *);
    void (WINAPI *Hint)(GLenum, GLenum);
} GlApi;
static GlApi A;

static struct {
    int open, is_window, should_close, class_registered;
    int width, height;
    DWORD owner_tid;
    HWND hwnd;
    HDC hdc;
    HGLRC hglrc;
    char version[256], renderer[256], vendor[256];
    int info_loaded;
} G;

static int gl_tls_ready(void) {
    if (!A.initialized) return 0;
    return A.failed ? 0 : 1;
}

static int resolve_fn(HMODULE mod, const char *name, void **out) {
    *out = (void *)GetProcAddress(mod, name);
    return *out ? 0 : -1;
}

static int runtime_init(void) {
    if (A.initialized) return A.failed ? 0 : 1;
    A.initialized = 1;
    A.failed = 1;
    A.opengl32 = LoadLibraryA("opengl32.dll");
    A.gdi32 = LoadLibraryA("gdi32.dll");
    A.user32 = LoadLibraryA("user32.dll");
    if (!A.opengl32 || !A.gdi32 || !A.user32) {
        gl_set_error("cannot load opengl32/gdi32/user32");
        return 0;
    }
#define REQ(mod, name, field)                                                    \
    if (resolve_fn(mod, name, (void **)&A.field)) {                              \
        gl_set_error("missing runtime symbol: " name);                           \
        return 0;                                                                \
    }
    REQ(A.opengl32, "wglCreateContext", wglCreateContext);
    REQ(A.opengl32, "wglMakeCurrent", wglMakeCurrent);
    REQ(A.opengl32, "wglDeleteContext", wglDeleteContext);
    REQ(A.opengl32, "wglGetCurrentContext", wglGetCurrentContext);
    REQ(A.user32, "GetDC", GetDC);
    REQ(A.user32, "ReleaseDC", ReleaseDC);
    REQ(A.gdi32, "ChoosePixelFormat", ChoosePixelFormat);
    REQ(A.gdi32, "SetPixelFormat", SetPixelFormat);
    REQ(A.gdi32, "SwapBuffers", SwapBuffers);
    REQ(A.user32, "RegisterClassExW", RegisterClassExW);
    REQ(A.user32, "CreateWindowExW", CreateWindowExW);
    REQ(A.user32, "DefWindowProcW", DefWindowProcW);
    REQ(A.user32, "DestroyWindow", DestroyWindow);
    REQ(A.user32, "ShowWindow", ShowWindow);
    REQ(A.user32, "UpdateWindow", UpdateWindow);
    REQ(A.user32, "PeekMessageW", PeekMessageW);
    REQ(A.user32, "TranslateMessage", TranslateMessage);
    REQ(A.user32, "DispatchMessageW", DispatchMessageW);
    REQ(A.user32, "AdjustWindowRect", AdjustWindowRect);
    REQ(A.user32, "LoadCursorW", LoadCursorW);
    REQ(A.user32, "SetWindowTextW", SetWindowTextW);
    REQ(A.user32, "GetClientRect", GetClientRect);
    REQ(A.user32, "PostQuitMessage", PostQuitMessage);
    REQ(A.opengl32, "glClear", Clear);
    REQ(A.opengl32, "glClearColor", ClearColor);
    REQ(A.opengl32, "glClearDepth", ClearDepth);
    REQ(A.opengl32, "glClearStencil", ClearStencil);
    REQ(A.opengl32, "glViewport", Viewport);
    REQ(A.opengl32, "glScissor", Scissor);
    REQ(A.opengl32, "glEnable", Enable);
    REQ(A.opengl32, "glDisable", Disable);
    REQ(A.opengl32, "glDepthFunc", DepthFunc);
    REQ(A.opengl32, "glDepthMask", DepthMask);
    REQ(A.opengl32, "glCullFace", CullFace);
    REQ(A.opengl32, "glFrontFace", FrontFace);
    REQ(A.opengl32, "glBlendFunc", BlendFunc);
    REQ(A.opengl32, "glShadeModel", ShadeModel);
    REQ(A.opengl32, "glPolygonMode", PolygonMode);
    REQ(A.opengl32, "glLineWidth", LineWidth);
    REQ(A.opengl32, "glPointSize", PointSize);
    REQ(A.opengl32, "glMatrixMode", MatrixMode);
    REQ(A.opengl32, "glLoadIdentity", LoadIdentity);
    REQ(A.opengl32, "glLoadMatrixd", LoadMatrixd);
    REQ(A.opengl32, "glMultMatrixd", MultMatrixd);
    REQ(A.opengl32, "glPushMatrix", PushMatrix);
    REQ(A.opengl32, "glPopMatrix", PopMatrix);
    REQ(A.opengl32, "glTranslated", Translated);
    REQ(A.opengl32, "glRotated", Rotated);
    REQ(A.opengl32, "glScaled", Scaled);
    REQ(A.opengl32, "glOrtho", Ortho);
    REQ(A.opengl32, "glFrustum", Frustum);
    REQ(A.opengl32, "glBegin", Begin);
    REQ(A.opengl32, "glEnd", End);
    REQ(A.opengl32, "glVertex3d", Vertex3d);
    REQ(A.opengl32, "glColor4f", Color4f);
    REQ(A.opengl32, "glTexCoord2f", TexCoord2f);
    REQ(A.opengl32, "glNormal3f", Normal3f);
    REQ(A.opengl32, "glGenTextures", GenTextures);
    REQ(A.opengl32, "glBindTexture", BindTexture);
    REQ(A.opengl32, "glDeleteTextures", DeleteTextures);
    REQ(A.opengl32, "glTexImage2D", TexImage2D);
    REQ(A.opengl32, "glTexParameteri", TexParameteri);
    REQ(A.opengl32, "glTexEnvi", TexEnvi);
    REQ(A.opengl32, "glPixelStorei", PixelStorei);
    REQ(A.opengl32, "glReadPixels", ReadPixels);
    REQ(A.opengl32, "glReadBuffer", ReadBuffer);
    REQ(A.opengl32, "glFinish", Finish);
    REQ(A.opengl32, "glFlush", Flush);
    REQ(A.opengl32, "glGetError", GetError);
    REQ(A.opengl32, "glGetString", GetString);
    REQ(A.opengl32, "glGetIntegerv", GetIntegerv);
    REQ(A.opengl32, "glHint", Hint);
#undef REQ
    A.failed = 0;
    return 1;
}

int gl_available(void) { return runtime_init(); }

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

static LRESULT CALLBACK gl_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        G.should_close = 1;
        return 0;
    case WM_DESTROY:
        G.should_close = 1;
        A.PostQuitMessage(0);
        return 0;
    case WM_SIZE:
        if (G.is_window && G.open) {
            int w = (int)LOWORD(lp), h = (int)HIWORD(lp);
            if (w > 0 && h > 0) { G.width = w; G.height = h; }
        }
        return 0;
    }
    return A.DefWindowProcW ? A.DefWindowProcW(hwnd, msg, wp, lp) : 0;
}

static void reset_state(void) {
    G.open = G.is_window = G.should_close = 0;
    G.width = G.height = 0;
    G.hwnd = NULL;
    G.hdc = NULL;
    G.hglrc = NULL;
    G.info_loaded = 0;
    G.version[0] = G.renderer[0] = G.vendor[0] = 0;
}

void gl_close(void) {
    if (G.hglrc) {
        A.wglMakeCurrent(NULL, NULL);
        A.wglDeleteContext(G.hglrc);
    }
    if (G.hdc && G.hwnd) A.ReleaseDC(G.hwnd, G.hdc);
    if (G.hwnd) A.DestroyWindow(G.hwnd);
    reset_state();
}

void gl_shutdown(void) { gl_close(); }

static int register_window_class(void) {
    if (G.class_registered) return 1;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = gl_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = A.LoadCursorW(NULL, (LPCWSTR)(uintptr_t)32512 /* IDC_ARROW */);
    wc.lpszClassName = L"CosmicGLWindow";
    if (!A.RegisterClassExW(&wc)) {
        if (GetLastError() != 1410 /* ERROR_CLASS_ALREADY_EXISTS */) {
            gl_set_error("RegisterClassExW failed");
            return 0;
        }
    }
    G.class_registered = 1;
    return 1;
}

static int open_common(const char *title, int w, int h, int visible) {
    if (!runtime_init()) return 0;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        gl_set_error("invalid window size");
        return 0;
    }
    gl_close();
    if (!register_window_class()) return 0;
    G.owner_tid = GetCurrentThreadId();
    WCHAR *wt = utf8_to_wide(title ? title : "Cosmic GL");
    if (!wt) { gl_set_error("out of memory"); return 0; }
    DWORD style = visible ? (WS_OVERLAPPEDWINDOW | WS_VISIBLE) : WS_POPUP;
    int win_w = w, win_h = h;
    if (visible) {
        RECT rc = {0, 0, w, h};
        A.AdjustWindowRect(&rc, style, FALSE);
        win_w = rc.right - rc.left;
        win_h = rc.bottom - rc.top;
    }
    G.hwnd = A.CreateWindowExW(0, L"CosmicGLWindow", wt, style, CW_USEDEFAULT, CW_USEDEFAULT,
                               win_w, win_h, NULL, NULL, GetModuleHandleA(NULL), NULL);
    free(wt);
    if (!G.hwnd) { gl_set_error("CreateWindowExW failed"); return 0; }
    if (visible) {
        A.ShowWindow(G.hwnd, 5 /* SW_SHOW */);
        A.UpdateWindow(G.hwnd);
    }
    G.hdc = A.GetDC(G.hwnd);
    if (!G.hdc) { gl_set_error("GetDC failed"); gl_close(); return 0; }
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = A.ChoosePixelFormat(G.hdc, &pfd);
    if (!pf) { gl_set_error("ChoosePixelFormat failed"); gl_close(); return 0; }
    if (!A.SetPixelFormat(G.hdc, pf, &pfd)) { gl_set_error("SetPixelFormat failed"); gl_close(); return 0; }
    G.hglrc = A.wglCreateContext(G.hdc);
    if (!G.hglrc) { gl_set_error("wglCreateContext failed"); gl_close(); return 0; }
    if (!A.wglMakeCurrent(G.hdc, G.hglrc)) { gl_set_error("wglMakeCurrent failed"); gl_close(); return 0; }
    G.open = 1;
    G.is_window = visible;
    G.should_close = 0;
    G.width = w;
    G.height = h;
    gl_set_error("");
    return 1;
}

int gl_open(const char *title, int width, int height) { return open_common(title, width, height, 1); }
int gl_open_offscreen(int width, int height) { return open_common("Cosmic GL (offscreen)", width, height, 0); }
int gl_is_open(void) { return G.open; }
int gl_is_window(void) { return G.is_window; }
int gl_should_close(void) { return G.should_close; }
int gl_width(void) { return G.width; }
int gl_height(void) { return G.height; }

int gl_poll(void) {
    if (!G.open) return 0;
    if (!G.hwnd || !A.PeekMessageW) return G.should_close ? 0 : 1;
    MSG msg;
    while (A.PeekMessageW(&msg, NULL, 0, 0, 1 /* PM_REMOVE */)) {
        A.TranslateMessage(&msg);
        A.DispatchMessageW(&msg);
    }
    return (G.open && !G.should_close) ? 1 : 0;
}

void gl_swap(void) {
    if (G.open && G.hdc && A.SwapBuffers) A.SwapBuffers(G.hdc);
}
void gl_finish(void) { if (G.hglrc) A.Finish(); }
void gl_flush(void) { if (G.hglrc) A.Flush(); }

int gl_resize(int width, int height) {
    if (!G.open) { gl_set_error("no open OpenGL context"); return 0; }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        gl_set_error("invalid window size");
        return 0;
    }
    G.width = width;
    G.height = height;
    return 1;
}

void gl_set_title(const char *title) {
    if (!G.hwnd || !A.SetWindowTextW) { gl_set_error("no open OpenGL window"); return; }
    WCHAR *wt = utf8_to_wide(title ? title : "");
    if (!wt) return;
    A.SetWindowTextW(G.hwnd, wt);
    free(wt);
}

static int require_ctx(void) {
    if (!G.open || !G.hglrc) {
        gl_set_error("no open OpenGL context (call gl_open or gl_open_offscreen first)");
        return 0;
    }
    return 1;
}

void gl_clear_color(float r, float g, float b, float a) { if (G.hglrc) A.ClearColor(r, g, b, a); }
void gl_clear(unsigned int mask) { if (G.hglrc) A.Clear((GLbitfield)mask); }
void gl_viewport(int x, int y, int w, int h) { if (G.hglrc) A.Viewport(x, y, w, h); }
void gl_enable(int cap) { if (G.hglrc) A.Enable((GLenum)cap); }
void gl_disable(int cap) { if (G.hglrc) A.Disable((GLenum)cap); }
void gl_depth_func(int func) { if (G.hglrc) A.DepthFunc((GLenum)func); }
void gl_depth_mask(int on) { if (G.hglrc) A.DepthMask((GLboolean)(on ? 1 : 0)); }
void gl_cull_face(int mode) { if (G.hglrc) A.CullFace((GLenum)mode); }
void gl_front_face(int dir) { if (G.hglrc) A.FrontFace((GLenum)dir); }
void gl_blend_func(int src, int dst) { if (G.hglrc) A.BlendFunc((GLenum)src, (GLenum)dst); }
void gl_shade_model(int mode) { if (G.hglrc) A.ShadeModel((GLenum)mode); }
void gl_polygon_mode(int face, int mode) { if (G.hglrc) A.PolygonMode((GLenum)face, (GLenum)mode); }
void gl_line_width(float w) { if (G.hglrc) A.LineWidth(w); }
void gl_point_size(float s) { if (G.hglrc) A.PointSize(s); }
void gl_matrix_mode(int mode) { if (G.hglrc) A.MatrixMode((GLenum)mode); }
void gl_load_identity(void) { if (G.hglrc) A.LoadIdentity(); }
void gl_push_matrix(void) { if (G.hglrc) A.PushMatrix(); }
void gl_pop_matrix(void) { if (G.hglrc) A.PopMatrix(); }
void gl_load_matrix(const double *m16) { if (G.hglrc && m16) A.LoadMatrixd((const GLdouble *)m16); }
void gl_mult_matrix(const double *m16) { if (G.hglrc && m16) A.MultMatrixd((const GLdouble *)m16); }
void gl_translate(double x, double y, double z) { if (G.hglrc) A.Translated(x, y, z); }
void gl_rotate(double deg, double x, double y, double z) { if (G.hglrc) A.Rotated(deg, x, y, z); }
void gl_scale(double x, double y, double z) { if (G.hglrc) A.Scaled(x, y, z); }
void gl_ortho(double l, double r, double b, double t, double n, double f) { if (G.hglrc) A.Ortho(l, r, b, t, n, f); }
void gl_frustum(double l, double r, double b, double t, double n, double f) { if (G.hglrc) A.Frustum(l, r, b, t, n, f); }
void gl_begin(int mode) { if (G.hglrc) A.Begin((GLenum)mode); }
void gl_end(void) { if (G.hglrc) A.End(); }
void gl_vertex(double x, double y, double z) { if (G.hglrc) A.Vertex3d(x, y, z); }
void gl_color(double r, double g, double b, double a) { if (G.hglrc) A.Color4f(r, g, b, a); }
void gl_tex_coord(double s, double t) { if (G.hglrc) A.TexCoord2f((GLfloat)s, (GLfloat)t); }
void gl_normal(double x, double y, double z) { if (G.hglrc) A.Normal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }

unsigned int gl_texture_create(void) {
    if (!G.hglrc) return 0;
    GLuint id = 0;
    A.GenTextures(1, &id);
    return (unsigned int)id;
}
void gl_texture_bind(unsigned int id) { if (G.hglrc) A.BindTexture(GL_TEXTURE_2D, (GLuint)id); }
void gl_texture_delete(unsigned int id) {
    if (!G.hglrc || id == 0) return;
    GLuint v = (GLuint)id;
    A.DeleteTextures(1, &v);
}
void gl_texture_image_2d(int width, int height, const unsigned char *rgba) {
    if (!require_ctx()) return;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192 || !rgba) {
        gl_set_error("invalid texture size or data");
        return;
    }
    A.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    A.TexImage2D(GL_TEXTURE_2D, 0, (GLint)GL_RGBA, (GLsizei)width, (GLsizei)height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}
void gl_texture_param(int pname, int param) { if (G.hglrc) A.TexParameteri(GL_TEXTURE_2D, (GLenum)pname, (GLint)param); }
void gl_texture_env(int mode) { if (G.hglrc) A.TexEnvi(0x2300 /* GL_TEXTURE_ENV */, 0x2200 /* GL_TEXTURE_ENV_MODE */, (GLint)mode); }

int gl_get_error(void) { return G.hglrc ? (int)A.GetError() : 0; }

static void load_info(void) {
    if (G.info_loaded || !G.hglrc) return;
    G.info_loaded = 1;
    const GLubyte *v = A.GetString(0x1F02 /* GL_VERSION */);
    const GLubyte *r = A.GetString(0x1F01 /* GL_RENDERER */);
    const GLubyte *d = A.GetString(0x1F00 /* GL_VENDOR */);
    snprintf(G.version, sizeof(G.version), "%s", v ? (const char *)v : "");
    snprintf(G.renderer, sizeof(G.renderer), "%s", r ? (const char *)r : "");
    snprintf(G.vendor, sizeof(G.vendor), "%s", d ? (const char *)d : "");
}

const char *gl_version(void) { load_info(); return G.version; }
const char *gl_renderer(void) { load_info(); return G.renderer; }
const char *gl_vendor(void) { load_info(); return G.vendor; }

int gl_read_pixels(int x, int y, int width, int height, unsigned char *out_rgba) {
    if (!require_ctx()) return 0;
    if (width <= 0 || height <= 0 || !out_rgba) {
        gl_set_error("invalid read_pixels size");
        return 0;
    }
    A.PixelStorei(GL_PACK_ALIGNMENT, 1);
    A.ReadBuffer(GL_BACK);
    A.ReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, out_rgba);
    return 1;
}

/* ---------- PNG writer (RGBA8, filter 0) ---------- */

static void png_put32(unsigned char *p, unsigned int v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static int png_chunk(FILE *f, const char *type, const unsigned char *data, size_t len) {
    unsigned char hdr[8], crc[4];
    png_put32(hdr, (unsigned int)len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, f) != 8) return 0;
    if (len && fwrite(data, 1, len, f) != len) return 0;
    uint32_t c;
    if (len) {
        unsigned char *tmp = (unsigned char *)malloc(4 + len);
        if (!tmp) return 0;
        memcpy(tmp, type, 4);
        memcpy(tmp + 4, data, len);
        c = crc32_compute(tmp, 4 + len);
        free(tmp);
    } else {
        c = crc32_compute(type, 4);
    }
    png_put32(crc, c);
    if (fwrite(crc, 1, 4, f) != 4) return 0;
    return 1;
}

static int gl_write_png(const char *path, const unsigned char *rgba, int w, int h) {
    size_t stride = (size_t)w * 4;
    size_t rawlen = (size_t)h * (stride + 1);
    unsigned char *raw = (unsigned char *)malloc(rawlen);
    if (!raw) return 0;
    for (int y = 0; y < h; y++) {
        unsigned char *dst = raw + (size_t)y * (stride + 1);
        dst[0] = 0; /* filter: none */
        memcpy(dst + 1, rgba + (size_t)y * stride, stride);
    }
    unsigned char *z = NULL;
    size_t zlen = 0;
    if (cosmic_zlib_compress(raw, rawlen, &z, &zlen) != 0) {
        free(raw);
        return 0;
    }
    free(raw);
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return 0; }
    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    int ok = fwrite(sig, 1, 8, f) == 8;
    unsigned char ihdr[13];
    png_put32(ihdr + 0, (unsigned int)w);
    png_put32(ihdr + 4, (unsigned int)h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 6;  /* RGBA */
    ihdr[10] = 0; /* deflate */
    ihdr[11] = 0; /* filter method */
    ihdr[12] = 0; /* no interlace */
    if (ok) ok = png_chunk(f, "IHDR", ihdr, 13);
    if (ok) ok = png_chunk(f, "IDAT", z, zlen);
    if (ok) ok = png_chunk(f, "IEND", NULL, 0);
    free(z);
    if (fclose(f) != 0) ok = 0;
    if (!ok) gl_set_error("failed to write PNG");
    return ok;
}

int gl_screenshot(const char *path) {
    if (!require_ctx()) return 0;
    if (!path || !path[0]) { gl_set_error("empty screenshot path"); return 0; }
    int w = G.width, h = G.height;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { gl_set_error("invalid framebuffer size"); return 0; }
    size_t stride = (size_t)w * 4;
    unsigned char *buf = (unsigned char *)malloc(stride * (size_t)h);
    unsigned char *flip = (unsigned char *)malloc(stride * (size_t)h);
    if (!buf || !flip) { free(buf); free(flip); gl_set_error("out of memory"); return 0; }
    A.PixelStorei(GL_PACK_ALIGNMENT, 1);
    A.ReadBuffer(GL_BACK);
    A.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    for (int y = 0; y < h; y++)
        memcpy(flip + (size_t)y * stride, buf + (size_t)(h - 1 - y) * stride, stride);
    free(buf);
    int ok = gl_write_png(path, flip, w, h);
    free(flip);
    return ok;
}

#endif /* _WIN32 */
