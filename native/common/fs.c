#include "cb.h"
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#define strcasecmp _stricmp
#else
#include <dirent.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#endif

char *read_file_text(const char *path, size_t *len_out) {
    char *data = NULL;
    size_t got = 0;
#ifdef _WIN32
    /* direct Win32 read: ~1/3 cheaper than fopen+fseek/ftell/rewind+fread, and this
     * sits on the v12 startup path (source + cached bytecode) */
    HANDLE h = CreateFileA(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER fsize;
    if (!GetFileSizeEx(h, &fsize) || fsize.QuadPart < 0) { CloseHandle(h); return NULL; }
    size_t size = (size_t)fsize.QuadPart;
    data = xmalloc(size + 1);
    while (got < size) {
        DWORD want = (DWORD)((size - got) > 0x10000000u ? 0x10000000u : (size - got));
        DWORD rd = 0;
        if (!ReadFile(h, data + got, want, &rd, NULL) || rd == 0) break;
        got += rd;
    }
    CloseHandle(h);
#else
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size < 0) { fclose(f); return NULL; }
    rewind(f);
    data = xmalloc((size_t)size + 1);
    got = fread(data, 1, (size_t)size, f);
    fclose(f);
#endif
    data[got] = 0;
    /* strip UTF-8 BOM */
    if (got >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) {
        memmove(data, data + 3, got - 3 + 1);
        got -= 3;
    }
    if (len_out) *len_out = got;
    return data;
}

int write_file_text(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    if (fclose(f) != 0) return -1;
    return 0;
}

int path_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}
int path_is_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFMT) == S_IFDIR;
}
int path_is_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFMT) == S_IFREG;
}

char *path_join(const char *a, const char *b) {
    if (!a || !*a) return xstrdup(b ? b : "");
    if (!b || !*b) return xstrdup(a);
    if (b[0] == '/' || b[0] == '\\') return xstrdup(b);
#ifdef _WIN32
    if (b[1] == ':') return xstrdup(b);
#endif
    size_t la = strlen(a);
    int needs = a[la - 1] != '/' && a[la - 1] != '\\';
    size_t lb = strlen(b);
    char *out = xmalloc(la + (size_t)needs + lb + 1);
    memcpy(out, a, la);
    size_t pos = la;
    if (needs) out[pos++] = '/';
    memcpy(out + pos, b, lb + 1);
    return out;
}

char *path_dirname(const char *p) {
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) n--;
    size_t i = n;
    while (i > 0 && p[i - 1] != '/' && p[i - 1] != '\\') i--;
    if (i == 0) return xstrdup(".");
    while (i > 1 && (p[i - 1] == '/' || p[i - 1] == '\\')) i--;
    if (i == 0) return xstrdup("/");
    if (i == 2 && p[1] == ':') return xstrndup(p, 3);
    return xstrndup(p, i);
}

char *path_basename(const char *p) {
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\')) n--;
    size_t i = n;
    while (i > 0 && p[i - 1] != '/' && p[i - 1] != '\\') i--;
    return xstrndup(p + i, n - i);
}

char *path_absolute(const char *p) {
#ifdef _WIN32
    char buf[_MAX_PATH * 4];
    if (_fullpath(buf, p, sizeof(buf))) return xstrdup(buf);
    return xstrdup(p);
#else
    char *r = realpath(p, NULL);
    if (r) { char *out = xstrdup(r); free(r); return out; }
    return xstrdup(p);
#endif
}

static char *path_with_parent(const char *path, size_t cut) {
    if (cut == 0) return xstrdup(".");
    while (cut > 1 && (path[cut - 1] == '/' || path[cut - 1] == '\\')) cut--;
    return xstrndup(path, cut);
}

int mkdir_p(const char *path) {
    if (!path || !*path) return -1;
    size_t n = strlen(path);
    char *tmp = xstrdup(path);
    for (size_t i = 0; i < n; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            if (i == 0) continue;
#ifdef _WIN32
            if (i == 2 && tmp[1] == ':') continue;
#endif
            char saved = tmp[i];
            tmp[i] = 0;
            if (tmp[0] && !path_is_dir(tmp)) {
#ifdef _WIN32
                if (_mkdir(tmp) != 0 && errno != EEXIST) { tmp[i] = saved; free(tmp); return -1; }
#else
                if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { tmp[i] = saved; free(tmp); return -1; }
#endif
            }
            tmp[i] = saved;
        }
    }
    if (path_is_file(path)) { free(tmp); return -1; }
    if (!path_is_dir(path)) {
#ifdef _WIN32
        if (_mkdir(path) != 0 && errno != EEXIST) { free(tmp); return -1; }
#else
        if (mkdir(path, 0755) != 0 && errno != EEXIST) { free(tmp); return -1; }
#endif
    }
    free(tmp);
    return 0;
}

int rm_rf(const char *path) {
    if (!path_exists(path)) return 0;
    if (!path_is_dir(path)) {
#ifdef _WIN32
        return _unlink(path) == 0 ? 0 : -1;
#else
        return remove(path) == 0 ? 0 : -1;
#endif
    }
    DirEntry *entries = NULL;
    size_t count = 0;
    if (list_dir(path, &entries, &count) != 0) return -1;
    int result = 0;
    for (size_t i = 0; i < count; i++) {
        char *child = path_join(path, entries[i].name);
        if (rm_rf(child) != 0) result = -1;
        free(child);
    }
    free_dir_entries(entries, count);
#ifdef _WIN32
    if (_rmdir(path) != 0) result = -1;
#else
    if (rmdir(path) != 0) result = -1;
#endif
    return result;
}

void free_dir_entries(DirEntry *entries, size_t count) {
    if (!entries) return;
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
}

int list_dir(const char *path, DirEntry **out, size_t *count) {
    *out = NULL;
    *count = 0;
    if (!path_is_dir(path)) return -1;
#ifdef _WIN32
    char *pattern = path_join(path, "*");
    WIN32_FIND_DATAA data;
    HANDLE h = FindFirstFileA(pattern, &data);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return -1;
    size_t cap = 0;
    DirEntry *entries = NULL;
    size_t n = 0;
    do {
        if (strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0) continue;
        if (n == cap) { cap = cap ? cap * 2 : 16; entries = xrealloc(entries, cap * sizeof(DirEntry)); }
        entries[n].name = xstrdup(data.cFileName);
        entries[n].is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        n++;
    } while (FindNextFileA(h, &data));
    FindClose(h);
    *out = entries;
    *count = n;
    return 0;
#else
    DIR *d = opendir(path);
    if (!d) return -1;
    size_t cap = 0, n = 0;
    DirEntry *entries = NULL;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (n == cap) { cap = cap ? cap * 2 : 16; entries = xrealloc(entries, cap * sizeof(DirEntry)); }
        entries[n].name = xstrdup(ent->d_name);
        char *full = path_join(path, ent->d_name);
        entries[n].is_dir = path_is_dir(full);
        free(full);
        n++;
    }
    closedir(d);
    *out = entries;
    *count = n;
    return 0;
#endif
}

char *get_cwd(void) {
    char buf[4096];
#ifdef _WIN32
    if (_getcwd(buf, sizeof(buf))) return xstrdup(buf);
#else
    if (getcwd(buf, sizeof(buf))) return xstrdup(buf);
#endif
    return xstrdup(".");
}

char *env_get(const char *name) {
    const char *v = getenv(name);
    return v ? xstrdup(v) : NULL;
}

int env_flag(const char *name) {
    const char *v = getenv(name);
    if (!v) return 0;
    if (strcasecmp(v, "1") == 0 || strcasecmp(v, "true") == 0 ||
        strcasecmp(v, "yes") == 0 || strcasecmp(v, "on") == 0) return 1;
    return 0;
}

/* ---------- program lookup & running ---------- */

char *path_of_program(const char *name) {
    const char *path = getenv("PATH");
    if (!path) return NULL;
#ifdef _WIN32
    char *candidate = xstrdup(name);
    /* try name, name.exe */
#endif
    const char *p = path;
    while (*p) {
        const char *sep = strchr(p, ';');
#ifdef _WIN32
        if (!sep) sep = strchr(p, '\0');
#else
        sep = strchr(p, ':');
        if (!sep) sep = strchr(p, '\0');
#endif
        size_t len = (size_t)(sep - p);
        if (len > 0) {
            char *dir = xstrndup(p, len);
            char *full = path_join(dir, name);
            free(dir);
#ifdef _WIN32
            char *full_exe = xmalloc(strlen(full) + 5);
            sprintf(full_exe, "%s.exe", full);
            if (path_is_file(full_exe)) { free(full); return full_exe; }
            free(full_exe);
#endif
            if (path_is_file(full)) return full;
            free(full);
        }
        p = *sep ? sep + 1 : sep;
    }
#ifdef _WIN32
    /* Windows 10+ ships curl in System32 */
    char *sys = path_join(getenv("SystemRoot") ? getenv("SystemRoot") : "C:\\Windows", "System32");
    char *exe = xmalloc(strlen(sys) + strlen(name) + 6);
    sprintf(exe, "%s\\%s.exe", sys, name);
    if (path_is_file(exe)) { free(sys); return exe; }
    free(exe);
    free(sys);
#else
    {
        char *cand = xmalloc(strlen(name) + 8);
        sprintf(cand, "/usr/bin/%s", name);
        if (path_is_file(cand)) return cand;
        free(cand);
        cand = xmalloc(strlen(name) + 8);
        sprintf(cand, "/bin/%s", name);
        if (path_is_file(cand)) return cand;
        free(cand);
    }
#endif
    return NULL;
}

int curl_available(void) {
    char *p = path_of_program("curl");
    if (!p) return 0;
    free(p);
    return 1;
}

int curl_download(const char *url, const char *out_path, char **err) {
    if (err) *err = NULL;
    char *curl = path_of_program("curl");
    if (!curl) {
        if (err) *err = xstrdup("cosp needs curl on PATH");
        return -1;
    }
#ifdef _WIN32
    const char *argv[] = { curl, "--fail", "--silent", "--show-error", "--location",
        "--proto", "=https", "--proto-redir", "=https", "--max-time", "30",
        "--retry", "2", "--output", out_path, url, NULL };
    intptr_t rc = _spawnv(_P_WAIT, curl, argv);
    free(curl);
    if (rc != 0) {
        if (err) {
            char buf[128];
            snprintf(buf, sizeof(buf), "curl failed with exit code %d", (int)rc);
            *err = xstrdup(buf);
        }
        return -1;
    }
#else
    pid_t pid = fork();
    if (pid < 0) { free(curl); if (err) *err = xstrdup("cannot fork curl"); return -1; }
    if (pid == 0) {
        execlp(curl, curl, "--fail", "--silent", "--show-error", "--location",
               "--proto", "=https", "--proto-redir", "=https", "--max-time", "30",
               "--retry", "2", "--output", out_path, url, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    free(curl);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (err) *err = xstrdup("curl failed");
        return -1;
    }
#endif
    if (!path_is_file(out_path)) {
        if (err) *err = xstrdup("curl did not produce a file");
        return -1;
    }
    return 0;
}
