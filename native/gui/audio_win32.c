#include "audio.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>

static char g_error[1024];
static void set_error(const char *msg) { snprintf(g_error, sizeof(g_error), "%s", msg ? msg : ""); }
const char *audio_last_error(void) { return g_error; }

#ifndef _WIN32

int audio_bgm(const char *p, int v) { (void)p; (void)v; set_error("Audio is only available on Windows"); return 0; }
void audio_bgm_stop(void) {}
int audio_se(const char *p, int v) { (void)p; (void)v; set_error("Audio is only available on Windows"); return 0; }
void audio_stop_all(void) {}
int audio_set_volume(int v) { (void)v; return 0; }
int audio_master_volume(int v) { (void)v; return 0; }
void audio_poll(void) {}
void audio_close(void) {}

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define MAX_SE 8
static struct {
    int loaded, ok;
    HMODULE winmm;
    UINT (WINAPI *send)(LPCSTR, LPSTR, UINT, HWND);
    BOOL (WINAPI *err_text)(UINT, LPSTR, UINT);
    int bgm_active;
    int se_active[MAX_SE];
    int volume;
    int master;
} A;

static int audio_init(void) {
    if (A.loaded) return A.ok;
    A.loaded = 1;
    A.ok = 0;
    A.winmm = LoadLibraryA("winmm.dll");
    if (!A.winmm) { set_error("cannot load winmm.dll"); return 0; }
    A.send = (UINT (WINAPI *)(LPCSTR, LPSTR, UINT, HWND))GetProcAddress(A.winmm, "mciSendStringA");
    A.err_text = (BOOL (WINAPI *)(UINT, LPSTR, UINT))GetProcAddress(A.winmm, "mciGetErrorStringA");
    if (!A.send) { set_error("mciSendStringA is unavailable"); return 0; }
    A.volume = 100;
    A.master = 100;
    A.ok = 1;
    return 1;
}

static int mci(const char *cmd) {
    if (!audio_init()) return 0;
    char result[256];
    result[0] = 0;
    UINT rc = A.send(cmd, result, sizeof(result) - 1, NULL);
    if (rc) {
        char msg[512];
        msg[0] = 0;
        if (A.err_text) A.err_text(rc, msg, sizeof(msg) - 1);
        if (!msg[0]) snprintf(msg, sizeof(msg), "MCI error %u", (unsigned)rc);
        snprintf(g_error, sizeof(g_error), "%s", msg);
        return 0;
    }
    return 1;
}

static int mci_query(const char *cmd, char *out, size_t cap) {
    if (!audio_init()) return 0;
    out[0] = 0;
    UINT rc = A.send(cmd, out, (UINT)cap, NULL);
    return rc == 0;
}

static const char *type_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return NULL;
    if (_stricmp(dot, ".wav") == 0) return "waveaudio";
    if (_stricmp(dot, ".mp3") == 0) return "mpegvideo";
    if (_stricmp(dot, ".mid") == 0 || _stricmp(dot, ".midi") == 0) return "sequencer";
    if (_stricmp(dot, ".avi") == 0) return "avivideo";
    return NULL;
}

static int clamp_vol(int v) { return v < 0 ? 0 : (v > 100 ? 100 : v); }

static int effective_volume(int channel) {
    int v = channel * A.master / 100;
    return clamp_vol(v);
}

static void apply_volume(const char *alias, int vol) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "setaudio %s volume to %d", alias, effective_volume(vol));
    mci(cmd);
}

static int open_alias(const char *alias, const char *path) {
    char cmd[1024];
    const char *type = type_for_path(path);
    if (type) snprintf(cmd, sizeof(cmd), "open \"%s\" type %s alias %s", path, type, alias);
    else snprintf(cmd, sizeof(cmd), "open \"%s\" alias %s", path, alias);
    return mci(cmd);
}

int audio_bgm(const char *path, int volume) {
    if (!path || !path[0]) { set_error("empty audio path"); return 0; }
    if (!audio_init()) return 0;
    A.volume = clamp_vol(volume);
    if (A.bgm_active) { mci("stop cosmic_bgm"); mci("close cosmic_bgm"); A.bgm_active = 0; }
    if (!open_alias("cosmic_bgm", path)) return 0;
    A.bgm_active = 1;
    apply_volume("cosmic_bgm", A.volume);
    if (!mci("play cosmic_bgm repeat")) { mci("close cosmic_bgm"); A.bgm_active = 0; return 0; }
    set_error("");
    return 1;
}

void audio_bgm_stop(void) {
    if (!A.ok) return;
    if (A.bgm_active) { mci("stop cosmic_bgm"); mci("close cosmic_bgm"); A.bgm_active = 0; }
}

int audio_se(const char *path, int volume) {
    if (!path || !path[0]) { set_error("empty audio path"); return 0; }
    if (!audio_init()) return 0;
    int slot = -1;
    for (int i = 0; i < MAX_SE; i++) if (!A.se_active[i]) { slot = i; break; }
    if (slot < 0) {
        slot = 0;
        char a[32]; snprintf(a, sizeof(a), "cosmic_se%d", slot);
        char stopcmd[64], closecmd[64];
        snprintf(stopcmd, sizeof(stopcmd), "stop %s", a);
        snprintf(closecmd, sizeof(closecmd), "close %s", a);
        mci(stopcmd); mci(closecmd);
        A.se_active[slot] = 0;
    }
    char alias[32];
    snprintf(alias, sizeof(alias), "cosmic_se%d", slot);
    if (!open_alias(alias, path)) return 0;
    A.se_active[slot] = 1;
    apply_volume(alias, clamp_vol(volume));
    char play[64];
    snprintf(play, sizeof(play), "play %s", alias);
    if (!mci(play)) {
        char closecmd[64];
        snprintf(closecmd, sizeof(closecmd), "close %s", alias);
        mci(closecmd);
        A.se_active[slot] = 0;
        return 0;
    }
    set_error("");
    return 1;
}

void audio_stop_all(void) {
    if (!A.ok) return;
    audio_bgm_stop();
    for (int i = 0; i < MAX_SE; i++) {
        if (!A.se_active[i]) continue;
        char alias[32], cmd[64];
        snprintf(alias, sizeof(alias), "cosmic_se%d", i);
        snprintf(cmd, sizeof(cmd), "stop %s", alias);
        mci(cmd);
        snprintf(cmd, sizeof(cmd), "close %s", alias);
        mci(cmd);
        A.se_active[i] = 0;
    }
}

int audio_set_volume(int volume) {
    A.volume = clamp_vol(volume);
    if (!A.ok) return A.volume;
    if (A.bgm_active) apply_volume("cosmic_bgm", A.volume);
    for (int i = 0; i < MAX_SE; i++) {
        if (!A.se_active[i]) continue;
        char alias[32];
        snprintf(alias, sizeof(alias), "cosmic_se%d", i);
        apply_volume(alias, A.volume);
    }
    return A.volume;
}

int audio_master_volume(int volume) {
    A.master = clamp_vol(volume);
    if (!A.ok) return A.master;
    if (A.bgm_active) apply_volume("cosmic_bgm", A.volume);
    for (int i = 0; i < MAX_SE; i++) {
        if (!A.se_active[i]) continue;
        char alias[32];
        snprintf(alias, sizeof(alias), "cosmic_se%d", i);
        apply_volume(alias, A.volume);
    }
    return A.master;
}

void audio_poll(void) {
    if (!A.ok) return;
    for (int i = 0; i < MAX_SE; i++) {
        if (!A.se_active[i]) continue;
        char alias[32], cmd[64], out[64];
        snprintf(alias, sizeof(alias), "cosmic_se%d", i);
        snprintf(cmd, sizeof(cmd), "status %s mode", alias);
        if (!mci_query(cmd, out, sizeof(out)) || strncmp(out, "playing", 7) != 0) {
            snprintf(cmd, sizeof(cmd), "close %s", alias);
            mci(cmd);
            A.se_active[i] = 0;
        }
    }
    if (A.bgm_active) {
        char out[64];
        if (!mci_query("status cosmic_bgm mode", out, sizeof(out)) || strncmp(out, "playing", 7) != 0) {
            if (strncmp(out, "paused", 6) != 0) {
                mci("close cosmic_bgm");
                A.bgm_active = 0;
            }
        }
    }
}

void audio_close(void) {
    audio_stop_all();
    if (A.winmm) FreeLibrary(A.winmm);
    A.winmm = NULL;
    A.loaded = 0;
    A.ok = 0;
    A.bgm_active = 0;
    memset(A.se_active, 0, sizeof(A.se_active));
    set_error("");
}

#endif
