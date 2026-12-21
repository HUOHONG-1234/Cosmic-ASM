/* Platform GUI backend for .cgui forms.
 * Windows: classic Win32 controls. Other platforms: headless (no display). */
#include "gui.h"

#ifdef _WIN32
#include <windows.h>

#define MAX_CONTROLS 96
#define CTRL_ID_BASE 1000

/* user32/gdi32 are loaded on demand: a process that never opens a form must not
 * pay for importing the GUI DLLs at startup (v12 startup budget). */
static struct {
    HMODULE user32, gdi32;
    BOOL (WINAPI *AdjustWindowRect)(LPRECT, DWORD, BOOL);
    HWND (WINAPI *CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
    LRESULT (WINAPI *DefWindowProcA)(HWND, UINT, WPARAM, LPARAM);
    BOOL (WINAPI *DestroyWindow)(HWND);
    LRESULT (WINAPI *DispatchMessageA)(const MSG *);
    int (WINAPI *GetWindowTextA)(HWND, LPSTR, int);
    HCURSOR (WINAPI *LoadCursorA)(HINSTANCE, LPCSTR);
    DWORD (WINAPI *MsgWaitForMultipleObjects)(DWORD, const HANDLE *, BOOL, DWORD, DWORD);
    BOOL (WINAPI *PeekMessageA)(LPMSG, HWND, UINT, UINT, UINT);
    ATOM (WINAPI *RegisterClassExA)(const WNDCLASSEXA *);
    LRESULT (WINAPI *SendMessageA)(HWND, UINT, WPARAM, LPARAM);
    BOOL (WINAPI *SetWindowTextA)(HWND, LPCSTR);
    BOOL (WINAPI *ShowWindow)(HWND, int);
    BOOL (WINAPI *TranslateMessage)(const MSG *);
    BOOL (WINAPI *UpdateWindow)(HWND);
    HGDIOBJ (WINAPI *GetStockObject)(int);
} g_api;
static int g_api_state; /* 0 = untouched, 1 = ready, -1 = unavailable */

static int gui_api_resolve(HMODULE mod, const char *name, void **out) {
    *out = (void *)GetProcAddress(mod, name);
    return *out ? 0 : -1;
}

static int gui_api_init(void) {
    if (g_api_state) return g_api_state > 0 ? 0 : -1;
    g_api_state = -1;
    g_api.user32 = LoadLibraryA("user32.dll");
    g_api.gdi32 = LoadLibraryA("gdi32.dll");
    if (!g_api.user32 || !g_api.gdi32) return -1;
    if (gui_api_resolve(g_api.user32, "AdjustWindowRect", (void **)&g_api.AdjustWindowRect)) return -1;
    if (gui_api_resolve(g_api.user32, "CreateWindowExA", (void **)&g_api.CreateWindowExA)) return -1;
    if (gui_api_resolve(g_api.user32, "DefWindowProcA", (void **)&g_api.DefWindowProcA)) return -1;
    if (gui_api_resolve(g_api.user32, "DestroyWindow", (void **)&g_api.DestroyWindow)) return -1;
    if (gui_api_resolve(g_api.user32, "DispatchMessageA", (void **)&g_api.DispatchMessageA)) return -1;
    if (gui_api_resolve(g_api.user32, "GetWindowTextA", (void **)&g_api.GetWindowTextA)) return -1;
    if (gui_api_resolve(g_api.user32, "LoadCursorA", (void **)&g_api.LoadCursorA)) return -1;
    if (gui_api_resolve(g_api.user32, "MsgWaitForMultipleObjects", (void **)&g_api.MsgWaitForMultipleObjects)) return -1;
    if (gui_api_resolve(g_api.user32, "PeekMessageA", (void **)&g_api.PeekMessageA)) return -1;
    if (gui_api_resolve(g_api.user32, "RegisterClassExA", (void **)&g_api.RegisterClassExA)) return -1;
    if (gui_api_resolve(g_api.user32, "SendMessageA", (void **)&g_api.SendMessageA)) return -1;
    if (gui_api_resolve(g_api.user32, "SetWindowTextA", (void **)&g_api.SetWindowTextA)) return -1;
    if (gui_api_resolve(g_api.user32, "ShowWindow", (void **)&g_api.ShowWindow)) return -1;
    if (gui_api_resolve(g_api.user32, "TranslateMessage", (void **)&g_api.TranslateMessage)) return -1;
    if (gui_api_resolve(g_api.user32, "UpdateWindow", (void **)&g_api.UpdateWindow)) return -1;
    if (gui_api_resolve(g_api.gdi32, "GetStockObject", (void **)&g_api.GetStockObject)) return -1;
    g_api_state = 1;
    return 0;
}

static GuiForm *g_form;
static HWND g_hwnd;
static HWND g_ctrl[MAX_CONTROLS];
static int g_nctrl;
static int g_closed;
static int g_has_event;
static GuiEvent g_ev;
static int g_suppress;

static void sync_control_text(int index) {
    GuiControl *c = &g_form->controls[index];
    if (str_ieq(c->type, "textbox")) {
        char buf[1024];
        g_api.GetWindowTextA(g_ctrl[index], buf, sizeof(buf));
        free(c->text);
        c->text = xstrdup(buf);
    } else if (str_ieq(c->type, "checkbox")) {
        int checked = g_api.SendMessageA(g_ctrl[index], BM_GETCHECK, 0, 0) == BST_CHECKED;
        free(c->text);
        c->text = xstrdup(checked ? "1" : "0");
    }
}

static LRESULT CALLBACK cosmic_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id >= CTRL_ID_BASE && id < CTRL_ID_BASE + g_nctrl && !g_suppress) {
                int idx = id - CTRL_ID_BASE;
                GuiControl *c = &g_form->controls[idx];
                int is_click = 0, is_change = 0;
                if (str_ieq(c->type, "button") && code == BN_CLICKED) is_click = 1;
                else if (str_ieq(c->type, "checkbox") && code == BN_CLICKED) is_click = 1;
                else if (str_ieq(c->type, "textbox") && code == EN_CHANGE) is_change = 1;
                if (is_click || is_change) {
                    sync_control_text(idx);
                    snprintf(g_ev.id, sizeof(g_ev.id), "%s", c->id);
                    g_ev.event = is_click ? 0 : 1;
                    g_has_event = 1;
                }
            }
            return 0;
        }
        case WM_CLOSE:
            g_closed = 1;
            g_api.DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_hwnd = NULL;
            return 0;
    }
    return g_api.DefWindowProcA(hwnd, msg, wp, lp);
}

int gui_platform_available(void) { return 1; }

int gui_platform_open(GuiForm *form, char **err) {
    if (err) *err = NULL;
    if (gui_api_init() != 0) {
        if (err) *err = xstrdup("cannot load user32/gdi32");
        return -1;
    }
    if (g_hwnd) { g_form = form; return 0; }
    g_form = form;
    g_closed = 0;
    g_has_event = 0;
    g_nctrl = 0;
    static int registered = 0;
    HINSTANCE inst = GetModuleHandleA(NULL);
    if (!registered) {
        WNDCLASSEXA wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = cosmic_wndproc;
        wc.hInstance = inst;
        wc.hCursor = g_api.LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "CosmicFormWindow";
        if (!g_api.RegisterClassExA(&wc)) {
            if (err) *err = xstrdup("cannot register GUI window class");
            return -1;
        }
        registered = 1;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc;
    rc.left = 0; rc.top = 0;
    rc.right = form->width; rc.bottom = form->height;
    g_api.AdjustWindowRect(&rc, style, FALSE);
    g_hwnd = g_api.CreateWindowExA(0, "CosmicFormWindow", form->title, style,
                             CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top,
                             NULL, NULL, inst, NULL);
    if (!g_hwnd) {
        if (err) *err = xstrdup("cannot create GUI window");
        return -1;
    }
    HFONT font = (HFONT)g_api.GetStockObject(DEFAULT_GUI_FONT);
    for (int i = 0; i < form->ncontrols && i < MAX_CONTROLS; i++) {
        GuiControl *c = &form->controls[i];
        const char *cls = "STATIC";
        DWORD cstyle = WS_CHILD | WS_VISIBLE;
        if (str_ieq(c->type, "button")) { cls = "BUTTON"; cstyle |= BS_PUSHBUTTON; }
        else if (str_ieq(c->type, "checkbox")) { cls = "BUTTON"; cstyle |= BS_AUTOCHECKBOX; }
        else if (str_ieq(c->type, "textbox")) { cls = "EDIT"; cstyle |= WS_BORDER | ES_AUTOHSCROLL; }
        HWND h = g_api.CreateWindowExA(0, cls, c->text ? c->text : "", cstyle,
                                 c->x, c->y, c->width, c->height,
                                 g_hwnd, (HMENU)(INT_PTR)(CTRL_ID_BASE + i), inst, NULL);
        if (!h) continue;
        g_api.SendMessageA(h, WM_SETFONT, (WPARAM)font, TRUE);
        if (str_ieq(c->type, "checkbox") && c->text && strcmp(c->text, "1") == 0)
            g_api.SendMessageA(h, BM_SETCHECK, BST_CHECKED, 0);
        g_ctrl[i] = h;
        g_nctrl = i + 1;
    }
    g_api.ShowWindow(g_hwnd, SW_SHOWNORMAL);
    g_api.UpdateWindow(g_hwnd);
    return 0;
}

int gui_platform_pump(GuiEvent *ev) {
    if (gui_api_init() != 0) return 2;
    MSG msg;
    while (g_api.PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { g_closed = 1; break; }
        g_api.TranslateMessage(&msg);
        g_api.DispatchMessageA(&msg);
    }
    if (g_closed) return 2;
    if (g_has_event) {
        if (ev) *ev = g_ev;
        g_has_event = 0;
        return 1;
    }
    return 0;
}

void gui_platform_wait(void) {
    if (gui_api_init() != 0) return;
    g_api.MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
}

void gui_platform_close(void) {
    if (gui_api_init() != 0) return;
    if (g_hwnd) {
        g_closed = 1;
        g_api.DestroyWindow(g_hwnd);
        g_hwnd = NULL;
    }
    MSG msg;
    while (g_api.PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { g_api.TranslateMessage(&msg); g_api.DispatchMessageA(&msg); }
}

int gui_platform_index(const char *id) {
    if (!g_form || !id) return -1;
    for (int i = 0; i < g_form->ncontrols; i++) {
        if (strcmp(g_form->controls[i].id, id) == 0) return i;
    }
    return -1;
}

const char *gui_platform_get(const char *id) {
    if (gui_api_init() != 0) return "";
    int idx = gui_platform_index(id);
    if (idx < 0 || idx >= g_nctrl || !g_ctrl[idx]) return "";
    sync_control_text(idx);
    return g_form->controls[idx].text ? g_form->controls[idx].text : "";
}

int gui_platform_set(const char *id, const char *text) {
    if (gui_api_init() != 0) return -1;
    int idx = gui_platform_index(id);
    if (idx < 0 || idx >= g_nctrl || !g_ctrl[idx]) return -1;
    g_suppress = 1;
    GuiControl *c = &g_form->controls[idx];
    free(c->text);
    c->text = xstrdup(text ? text : "");
    if (str_ieq(c->type, "textbox")) {
        g_api.SetWindowTextA(g_ctrl[idx], c->text);
    } else if (str_ieq(c->type, "checkbox")) {
        g_api.SendMessageA(g_ctrl[idx], BM_SETCHECK, strcmp(c->text, "1") == 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    } else {
        g_api.SetWindowTextA(g_ctrl[idx], c->text);
    }
    g_suppress = 0;
    return 0;
}

#else /* headless */

int gui_platform_available(void) { return 0; }

int gui_platform_open(GuiForm *form, char **err) {
    (void)form;
    if (err) *err = xstrdup("GUI runtime is not available on this platform build "
                            "(v11 ships the Win32 GUI backend; .cgui files stay usable in CosmicIDE)");
    return -1;
}
int gui_platform_pump(GuiEvent *ev) { (void)ev; return 2; }
void gui_platform_wait(void) {}
void gui_platform_close(void) {}
const char *gui_platform_get(const char *id) { (void)id; return ""; }
int gui_platform_set(const char *id, const char *text) { (void)id; (void)text; return -1; }

#endif
