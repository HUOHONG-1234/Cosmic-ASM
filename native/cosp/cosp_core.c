/* cosp: Cosmic Package Manager (native C rewrite, v11 Harald).
 *
 * Manifest:  cosp.toml  ([package], [dependencies], optional [plugin])
 * Lockfile:  cosp.lock  (JSON, lock_version = 1)
 * Index:     JSON, index_version = 1 (built-in cosmic registry + user registries)
 * Downloads use the system curl binary. */
#include "cb.h"
#include "cosp.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <process.h>
#define COSP_SEP '\\'
#else
#include <sys/wait.h>
#include <unistd.h>
#define COSP_SEP '/'
#endif

#define COSP_VERSION "6.0.0"
#define DEFAULT_INDEX_URL "https://raw.githubusercontent.com/HUOHONG-1234/Cosmic-ASM/main/index.json"
#define DEFAULT_ARCHIVE_URL "https://github.com/HUOHONG-1234/Cosmic-ASM/archive/refs/heads/main.zip"
#define MAX_INDEX_SIZE (4u * 1024u * 1024u)
#define MAX_ARCHIVE_SIZE (256u * 1024u * 1024u)
#define MANIFEST_NAME "cosp.toml"
#define LOCK_NAME "cosp.lock"

static char g_err[1024];

static int fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof(g_err), fmt, ap);
    va_end(ap);
    return -1;
}

static const char *err_text(void) { return g_err[0] ? g_err : "unknown error"; }

/* ============================================================
 * Validation helpers
 * ============================================================ */
static int valid_name(const char *s) {
    if (!s || !isalpha((unsigned char)s[0])) return 0;
    size_t n = strlen(s);
    if (n == 0 || n > 64) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-')) return 0;
    }
    return 1;
}

static int valid_version(const char *s) {
    if (!s) return 0;
    const char *p = s;
    for (int part = 0; part < 3; part++) {
        if (!isdigit((unsigned char)*p)) return 0;
        while (isdigit((unsigned char)*p)) p++;
        if (part < 2) { if (*p != '.') return 0; p++; }
    }
    if (*p == '-' || *p == '+') {
        p++;
        if (!*p) return 0;
        for (; *p; p++) {
            unsigned char c = (unsigned char)*p;
            if (!(isalnum(c) || c == '.' || c == '-')) return 0;
        }
    }
    return *p == 0;
}

static int valid_subdir(const char *s) {
    if (!s || !*s) return 0;
    if (s[0] == '/' || s[0] == '\\') return 0;
    const char *p = s;
    while (*p) {
        const char *seg = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t n = (size_t)(p - seg);
        if (n == 0) return 0;
        if (n == 2 && seg[0] == '.' && seg[1] == '.') return 0;
        if (*p) p++;
    }
    return 1;
}

static int has_scheme(const char *s) { return s && strstr(s, "://") != NULL; }
static int is_https_url(const char *s) { return str_istarts(s, "https://"); }
static int is_file_url(const char *s) { return str_istarts(s, "file://"); }

static int url_has_credentials(const char *url) {
    const char *p = strstr(url, "://");
    if (!p) return 0;
    p += 3;
    const char *slash = strchr(p, '/');
    const char *at = strchr(p, '@');
    return at && (!slash || at < slash);
}

/* ============================================================
 * Paths
 * ============================================================ */
static char *posix_join(const char *a, const char *b) {
    char *raw = path_join(a, b);
    for (char *p = raw; *p; p++) if (*p == '\\') *p = '/';
    return raw;
}

static char *path_to_posix(const char *p) {
    char *r = xstrdup(p);
    for (char *q = r; *q; q++) if (*q == '\\') *q = '/';
    return r;
}

static char *file_url_to_path(const char *url) {
    const char *p = url + 7; /* after file:// */
    if (str_istarts(p, "localhost/")) p += 9;
    else if (str_istarts(p, "localhost")) p += 9;
    if (*p == '/' && p[1] && p[2] == ':') p++; /* /C:/... -> C:/... */
    char *out = xstrdup(p);
    for (char *q = out; *q; q++) if (*q == '/') *q = COSP_SEP;
    return out;
}

static int local_sources_allowed(void) { return env_flag("COSMIC_COSP_ALLOW_LOCAL"); }

static int check_source_url(const char *url, const char *label) {
    if (is_file_url(url)) {
        if (!local_sources_allowed()) {
            return fail("%s uses file:// but local sources are disabled; "
                        "set COSMIC_COSP_ALLOW_LOCAL=1 to enable a local mirror", label);
        }
        if (url_has_credentials(url)) return fail("%s must not embed credentials", label);
        const char *p = url + 7;
        if (str_istarts(p, "localhost/")) p += 9;
        else if (str_istarts(p, "localhost")) p += 9;
        if (!*p || (p[0] == '/' && p[1] == 0)) return fail("%s file:// URL has no path: %s", label, url);
        return 0;
    }
    if (!is_https_url(url)) {
        return fail("%s must use an HTTPS URL without embedded credentials", label);
    }
    if (url_has_credentials(url)) return fail("%s must not embed credentials", label);
    return 0;
}

/* relative path from directory `base` to `target`, POSIX separators */
static char *relative_posix(const char *base, const char *target) {
    char *b = path_to_posix(base), *t = path_to_posix(target);
    size_t bn = strlen(b), tn = strlen(t);
    int fold = 0;
#ifdef _WIN32
    fold = 1;
#endif
    size_t i = 0, last_sep = 0;
    while (i < bn && i < tn) {
        unsigned char cb = (unsigned char)b[i], ct = (unsigned char)t[i];
        if (fold) { cb = (unsigned char)tolower(cb); ct = (unsigned char)tolower(ct); }
        if (cb != ct) break;
        if (b[i] == '/') last_sep = i;
        i++;
    }
    if (i == bn && i == tn) { free(b); free(t); return xstrdup("."); }
    StrBuf sb;
    sb_init(&sb);
    size_t k = last_sep;
    while (k < bn) {
        if (b[k] == '/') sb_adds(&sb, "../");
        k++;
    }
    const char *tail = (last_sep < tn) ? t + last_sep + 1 : t;
    sb_adds(&sb, tail);
    free(b);
    free(t);
    return sb_detach(&sb);
}

/* ============================================================
 * Registries (multi-registry external JSON index config)
 * ============================================================ */
typedef struct {
    char *name;
    char *url;
} Registry;

typedef struct {
    Registry *items;
    int n, cap;
} RegistryList;

static void reg_push(RegistryList *l, const char *name, const char *url) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = xrealloc(l->items, (size_t)l->cap * sizeof(Registry));
    }
    l->items[l->n].name = xstrdup(name);
    l->items[l->n].url = xstrdup(url);
    l->n++;
}

static void reg_free(RegistryList *l) {
    for (int i = 0; i < l->n; i++) { free(l->items[i].name); free(l->items[i].url); }
    free(l->items);
    l->items = NULL; l->n = l->cap = 0;
}

static char *registries_config_path(void) {
#ifdef _WIN32
    char *appdata = env_get("APPDATA");
    if (!appdata || !*appdata) { free(appdata); appdata = xstrdup("."); }
    char *dir = path_join(appdata, "Cosmic");
    char *sub = path_join(dir, "cosp");
    char *file = path_join(sub, "registries.json");
    free(appdata); free(dir); free(sub);
    return file;
#else
    char *xdg = env_get("XDG_CONFIG_HOME");
    char *dir;
    if (xdg && *xdg) dir = path_join(xdg, "cosmic");
    else {
        char *home = env_get("HOME");
        if (!home) home = xstrdup(".");
        char *h1 = path_join(home, ".config");
        dir = path_join(h1, "cosmic");
        free(home); free(h1);
    }
    free(xdg);
    char *sub = path_join(dir, "cosp");
    char *file = path_join(sub, "registries.json");
    free(dir); free(sub);
    return file;
#endif
}

static const char *reg_lookup(RegistryList *l, const char *name) {
    for (int i = 0; i < l->n; i++) if (str_ieq(l->items[i].name, name)) return l->items[i].url;
    return NULL;
}

static void registries_load(RegistryList *l) {
    l->items = NULL; l->n = l->cap = 0;
    char *path = registries_config_path();
    char *text = read_file_text(path, NULL);
    if (text) {
        char *err = NULL;
        JVal *doc = json_parse(text, &err);
        free(text);
        if (doc && doc->type == J_OBJ) {
            JVal *regs = json_obj_get(doc, "registries");
            if (regs && regs->type == J_ARR) {
                for (size_t i = 0; i < regs->n; i++) {
                    JVal *item = regs->items[i];
                    if (!item || item->type != J_OBJ) continue;
                    const char *rn = json_str(json_obj_get(item, "name"));
                    const char *ru = json_str(json_obj_get(item, "url"));
                    if (rn && ru) reg_push(l, rn, ru);
                }
            }
        }
        if (doc) json_free(doc);
        if (err) free(err);
    }
    if (l->n == 0) reg_push(l, "cosmic", DEFAULT_INDEX_URL);
    free(path);
}

static int registries_save(RegistryList *l) {
    char *path = registries_config_path();
    char *dir = path_dirname(path);
    mkdir_p(dir);
    StrBuf sb;
    sb_init(&sb);
    sb_adds(&sb, "{\n  \"registries\": [\n");
    for (int i = 0; i < l->n; i++) {
        sb_adds(&sb, "    {\n      \"name\": ");
        json_write_str(&sb, l->items[i].name);
        sb_adds(&sb, ",\n      \"url\": ");
        json_write_str(&sb, l->items[i].url);
        sb_adds(&sb, "\n    }");
        sb_adds(&sb, i + 1 < l->n ? ",\n" : "\n");
    }
    sb_adds(&sb, "  ]\n}\n");
    int rc = write_file_text(path, sb.data ? sb.data : "", sb.len);
    sb_free(&sb);
    free(dir);
    free(path);
    if (rc != 0) return fail("cannot write registry configuration");
    return 0;
}

/* ============================================================
 * Downloads
 * ============================================================ */
static char *temp_file_near(const char *dir, const char *suffix) {
    static unsigned counter = 0;
    char name[64];
    snprintf(name, sizeof(name), ".cosp-tmp-%lu-%u%s",
#ifdef _WIN32
             (unsigned long)_getpid(),
#else
             (unsigned long)getpid(),
#endif
             ++counter, suffix ? suffix : "");
    return path_join(dir, name);
}

static int copy_file(const char *src, const char *dst) {
    size_t len = 0;
    char *data = read_file_text(src, &len);
    if (!data) return fail("cannot read '%s'", src);
    int rc = write_file_text(dst, data, len);
    free(data);
    if (rc != 0) return fail("cannot write '%s'", dst);
    return 0;
}

static int fetch_document(const char *url, size_t limit, const char *label, char **out, size_t *outlen) {
    *out = NULL;
    if (outlen) *outlen = 0;
    if (check_source_url(url, label) != 0) return -1;
    if (is_file_url(url)) {
        char *path = file_url_to_path(url);
        size_t len = 0;
        char *data = read_file_text(path, &len);
        if (!data) {
            int rc = fail("%s not found: %s", label, path);
            free(path);
            return rc;
        }
        free(path);
        if (len > limit) { free(data); return fail("%s exceeds the download limit", label); }
        *out = data;
        if (outlen) *outlen = len;
        return 0;
    }
    char *cwd = get_cwd();
    char *tmp = temp_file_near(cwd, ".download");
    free(cwd);
    char *cerr = NULL;
    if (curl_download(url, tmp, &cerr) != 0) {
        int rc = fail("cannot download %s: %s", label, cerr ? cerr : "curl failed");
        free(cerr);
        free(tmp);
        return rc;
    }
    size_t len = 0;
    char *data = read_file_text(tmp, &len);
    remove(tmp);
    free(tmp);
    if (!data) return fail("cannot read downloaded %s", label);
    if (len > limit) { free(data); return fail("%s exceeds the download limit", label); }
    *out = data;
    if (outlen) *outlen = len;
    return 0;
}

static int fetch_archive(const char *url, const char *dest_path, const char *label) {
    if (check_source_url(url, label) != 0) return -1;
    if (is_file_url(url)) {
        char *src = file_url_to_path(url);
        int rc = copy_file(src, dest_path);
        free(src);
        return rc;
    }
    char *cerr = NULL;
    if (curl_download(url, dest_path, &cerr) != 0) {
        int rc = fail("cannot download %s: %s", label, cerr ? cerr : "curl failed");
        free(cerr);
        return rc;
    }
    return 0;
}

/* ============================================================
 * Manifest (cosp.toml subset)
 * ============================================================ */
typedef struct {
    char *name;
    char *source;   /* string value or table url */
    char *subdir;
    char *version;  /* expected version (table only) */
    char *registry; /* source index recorded for tables */
    int is_table;
} Dep;

typedef struct {
    char *type;
    char **features;
    int nfeatures;
    char **requires;
    int nrequires;
    char **expose_keys;
    char **expose_vals;
    int nexposes;
    int present;
} PluginMeta;

typedef struct {
    char *name;
    char *version;
    char *entry;
    Dep *deps;
    int ndeps, deps_cap;
    PluginMeta plugin;
} Manifest;

static void dep_free(Dep *d) {
    free(d->name); free(d->source); free(d->subdir); free(d->version); free(d->registry);
    memset(d, 0, sizeof(*d));
}

static void manifest_free(Manifest *m) {
    free(m->name); free(m->version); free(m->entry);
    for (int i = 0; i < m->ndeps; i++) dep_free(&m->deps[i]);
    free(m->deps);
    free(m->plugin.type);
    for (int i = 0; i < m->plugin.nfeatures; i++) free(m->plugin.features[i]);
    free(m->plugin.features);
    for (int i = 0; i < m->plugin.nrequires; i++) free(m->plugin.requires[i]);
    free(m->plugin.requires);
    for (int i = 0; i < m->plugin.nexposes; i++) { free(m->plugin.expose_keys[i]); free(m->plugin.expose_vals[i]); }
    free(m->plugin.expose_keys);
    free(m->plugin.expose_vals);
    memset(m, 0, sizeof(*m));
}

static Dep *manifest_find_dep(Manifest *m, const char *name) {
    for (int i = 0; i < m->ndeps; i++) if (str_ieq(m->deps[i].name, name)) return &m->deps[i];
    return NULL;
}

static Dep *manifest_add_dep(Manifest *m, const char *name) {
    if (m->ndeps == m->deps_cap) {
        m->deps_cap = m->deps_cap ? m->deps_cap * 2 : 8;
        m->deps = xrealloc(m->deps, (size_t)m->deps_cap * sizeof(Dep));
    }
    Dep *d = &m->deps[m->ndeps++];
    memset(d, 0, sizeof(*d));
    d->name = xstrdup(name);
    return d;
}

static void manifest_remove_dep(Manifest *m, const char *name) {
    for (int i = 0; i < m->ndeps; i++) {
        if (str_ieq(m->deps[i].name, name)) {
            dep_free(&m->deps[i]);
            memmove(&m->deps[i], &m->deps[i + 1], (size_t)(m->ndeps - i - 1) * sizeof(Dep));
            m->ndeps--;
            return;
        }
    }
}

static char *strip_toml_comment(const char *line) {
    int quoted = 0, escaped = 0;
    for (size_t i = 0; line[i]; i++) {
        char ch = line[i];
        if (escaped) escaped = 0;
        else if (ch == '\\' && quoted) escaped = 1;
        else if (ch == '"') quoted = !quoted;
        else if (ch == '#' && !quoted) return xstrndup(line, i);
    }
    return xstrdup(line);
}

static char *parse_toml_string(const char **p) {
    while (**p == ' ' || **p == '\t') (*p)++;
    if (**p != '"') return NULL;
    (*p)++;
    const char *start = *p;
    const char *q = start;
    while (*q) {
        if (*q == '\\' && q[1]) { q += 2; continue; }
        if (*q == '"') break;
        q++;
    }
    if (*q != '"') return NULL;
    char *raw = xstrndup(start, (size_t)(q - start));
    *p = q + 1;
    StrBuf sb;
    sb_init(&sb);
    for (const char *s = raw; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            switch (*s) {
                case 'n': sb_addc(&sb, '\n'); break;
                case 't': sb_addc(&sb, '\t'); break;
                case 'r': sb_addc(&sb, '\r'); break;
                case '"': sb_addc(&sb, '"'); break;
                case '\\': sb_addc(&sb, '\\'); break;
                default: sb_addc(&sb, *s); break;
            }
        } else sb_addc(&sb, *s);
    }
    free(raw);
    return sb_detach(&sb);
}

static int parse_toml_string_array(const char **p, char ***out, int *count) {
    while (**p == ' ' || **p == '\t') (*p)++;
    if (**p != '[') return -1;
    (*p)++;
    char **items = NULL;
    int n = 0, cap = 0;
    for (;;) {
        while (**p == ' ' || **p == '\t' || **p == ',') (*p)++;
        if (**p == ']') { (*p)++; break; }
        if (!**p) { for (int i = 0; i < n; i++) free(items[i]); free(items); return -1; }
        char *s = parse_toml_string(p);
        if (!s) { for (int i = 0; i < n; i++) free(items[i]); free(items); return -1; }
        if (n == cap) { cap = cap ? cap * 2 : 4; items = xrealloc(items, (size_t)cap * sizeof(char *)); }
        items[n++] = s;
    }
    *out = items;
    *count = n;
    return 0;
}

static int parse_manifest_file(const char *path, Manifest *m) {
    memset(m, 0, sizeof(*m));
    m->entry = xstrdup("main.cos");
    size_t len = 0;
    char *text = read_file_text(path, &len);
    if (!text) {
        char *dir = path_dirname(path);
        char *base = path_basename(path);
        int rc = fail("cannot find %s in %s; run 'cosmic new <name>' or 'cosmic init' to create a project here", base, dir);
        free(dir); free(base);
        return rc;
    }
    char *section = xstrdup("");
    char *cursor = text;
    int rc = 0;
    while (*cursor && rc == 0) {
        char *nl = strchr(cursor, '\n');
        size_t line_len = nl ? (size_t)(nl - cursor) : strlen(cursor);
        char *raw = xstrndup(cursor, line_len);
        char *nocomment = strip_toml_comment(raw);
        free(raw);
        char *line = str_trim(nocomment);
        free(nocomment);
        cursor = nl ? nl + 1 : cursor + strlen(cursor);
        if (!*line) { free(line); continue; }
        if (*line == '[') {
            char *end = strchr(line, ']');
            if (end) {
                char *nm = str_trim(xstrndup(line + 1, (size_t)(end - line - 1)));
                free(section);
                section = nm;
            }
            free(line);
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) { free(line); continue; }
        char *key = str_trim(xstrndup(line, (size_t)(eq - line)));
        const char *val = eq + 1;
        while (*val == ' ' || *val == '\t') val++;
        if (strcmp(section, "package") == 0) {
            char *s = parse_toml_string(&val);
            if (s) {
                if (strcmp(key, "name") == 0) { free(m->name); m->name = s; }
                else if (strcmp(key, "version") == 0) { free(m->version); m->version = s; }
                else if (strcmp(key, "entry") == 0) { free(m->entry); m->entry = s; }
                else free(s);
            }
        } else if (strcmp(section, "dependencies") == 0) {
            if (!valid_name(key)) rc = fail("invalid dependency name '%s'", key);
            else if (*val == '"') {
                char *s = parse_toml_string(&val);
                if (!s) rc = fail("invalid dependency '%s'", key);
                else {
                    Dep *d = manifest_find_dep(m, key);
                    if (!d) d = manifest_add_dep(m, key);
                    free(d->source); d->source = s; d->is_table = 0;
                }
            } else if (*val == '{') {
                const char *p = val + 1;
                Dep *d = manifest_find_dep(m, key);
                if (!d) d = manifest_add_dep(m, key);
                d->is_table = 1;
                for (;;) {
                    while (*p == ' ' || *p == '\t' || *p == ',') p++;
                    if (*p == '}') { p++; break; }
                    if (!*p) { rc = fail("invalid dependency table for '%s'", key); break; }
                    const char *ks = p;
                    while (*p && *p != '=' && *p != ' ' && *p != '\t' && *p != '}') p++;
                    char *tk = xstrndup(ks, (size_t)(p - ks));
                    while (*p == ' ' || *p == '\t') p++;
                    if (*p != '=') { free(tk); rc = fail("invalid dependency table for '%s'", key); break; }
                    p++;
                    char *tv = parse_toml_string(&p);
                    if (!tv) { free(tk); rc = fail("invalid dependency table for '%s'", key); break; }
                    if (strcmp(tk, "url") == 0) { free(d->source); d->source = tv; }
                    else if (strcmp(tk, "subdir") == 0) { free(d->subdir); d->subdir = tv; }
                    else if (strcmp(tk, "version") == 0) { free(d->version); d->version = tv; }
                    else if (strcmp(tk, "registry") == 0) { free(d->registry); d->registry = tv; }
                    else { rc = fail("dependency '%s' has unsupported key '%s'; supported keys are url, subdir, version, registry", key, tk); free(tv); free(tk); break; }
                    free(tk);
                }
            } else {
                rc = fail("dependency '%s' must be a string source or a table with url/subdir/version", key);
            }
        } else if (strcmp(section, "plugin") == 0) {
            m->plugin.present = 1;
            if (strcmp(key, "type") == 0) {
                char *s = parse_toml_string(&val);
                if (!s) rc = fail("[plugin] type must be a string");
                else { free(m->plugin.type); m->plugin.type = s; }
            } else if (strcmp(key, "features") == 0) {
                char **items = NULL; int n = 0;
                if (parse_toml_string_array(&val, &items, &n) != 0) rc = fail("plugin.features must be an array of strings");
                else { m->plugin.features = items; m->plugin.nfeatures = n; }
            } else if (strcmp(key, "requires") == 0) {
                char **items = NULL; int n = 0;
                if (parse_toml_string_array(&val, &items, &n) != 0) rc = fail("plugin.requires must be an array of package names");
                else { m->plugin.requires = items; m->plugin.nrequires = n; }
            }
        } else if (strcmp(section, "plugin.exposes") == 0) {
            char *s = parse_toml_string(&val);
            if (s) {
                int n = m->plugin.nexposes;
                m->plugin.expose_keys = xrealloc(m->plugin.expose_keys, (size_t)(n + 1) * sizeof(char *));
                m->plugin.expose_vals = xrealloc(m->plugin.expose_vals, (size_t)(n + 1) * sizeof(char *));
                m->plugin.expose_keys[n] = xstrdup(key);
                m->plugin.expose_vals[n] = s;
                m->plugin.nexposes++;
            }
        }
        free(key);
        free(line);
    }
    free(section);
    free(text);
    if (rc == 0) {
        if (!m->name || !valid_name(m->name)) rc = fail("package.name must start with a letter and contain only letters, digits, '_' or '-'");
        else if (!m->version || !valid_version(m->version)) rc = fail("package.version must be a semantic version such as 0.1.0");
        else if (!m->entry || !*m->entry || strstr(m->entry, "..")) rc = fail("package.entry must be a project-relative path");
    }
    for (int i = 0; i < m->ndeps && rc == 0; i++) {
        Dep *d = &m->deps[i];
        if (!valid_name(d->name)) rc = fail("invalid dependency name '%s'", d->name);
        else if (d->is_table) {
            if (!d->source || !*d->source) rc = fail("dependency '%s' table requires a url", d->name);
            else if (d->subdir && !valid_subdir(d->subdir)) rc = fail("dependency '%s' subdir must be a relative POSIX path without '..': %s", d->name, d->subdir);
            else if (d->version && !valid_version(d->version)) rc = fail("dependency '%s' version must be a semantic version", d->name);
        } else if (!d->source || !*d->source) rc = fail("dependency '%s' requires a source", d->name);
    }
    if (rc != 0) manifest_free(m);
    return rc;
}

static int cmp_dep_name(const void *a, const void *b) {
    return strcmp(((const Dep *)a)->name, ((const Dep *)b)->name);
}

static int write_manifest_file(const char *root, Manifest *m) {
    qsort(m->deps, (size_t)m->ndeps, sizeof(Dep), cmp_dep_name);
    StrBuf sb;
    sb_init(&sb);
    sb_adds(&sb, "[package]\n");
    sb_adds(&sb, "name = "); json_write_str(&sb, m->name); sb_addc(&sb, '\n');
    sb_adds(&sb, "version = "); json_write_str(&sb, m->version); sb_addc(&sb, '\n');
    sb_adds(&sb, "entry = "); json_write_str(&sb, m->entry); sb_addc(&sb, '\n');
    sb_adds(&sb, "\n[dependencies]\n");
    for (int i = 0; i < m->ndeps; i++) {
        Dep *d = &m->deps[i];
        if (d->is_table) {
            sb_adds(&sb, d->name);
            sb_adds(&sb, " = { ");
            int first = 1;
            const char *keys[4] = { "url", "subdir", "version", "registry" };
            const char *vals[4] = { d->source, d->subdir, d->version, d->registry };
            for (int k = 0; k < 4; k++) {
                if (!vals[k]) continue;
                if (!first) sb_adds(&sb, ", ");
                first = 0;
                sb_adds(&sb, keys[k]);
                sb_adds(&sb, " = ");
                json_write_str(&sb, vals[k]);
            }
            sb_adds(&sb, " }\n");
        } else {
            sb_adds(&sb, d->name);
            sb_adds(&sb, " = ");
            json_write_str(&sb, d->source);
            sb_addc(&sb, '\n');
        }
    }
    if (m->plugin.present) {
        sb_adds(&sb, "\n[plugin]\n");
        sb_adds(&sb, "type = ");
        json_write_str(&sb, m->plugin.type ? m->plugin.type : "library");
        sb_addc(&sb, '\n');
        sb_adds(&sb, "features = [");
        for (int i = 0; i < m->plugin.nfeatures; i++) {
            if (i) sb_adds(&sb, ", ");
            json_write_str(&sb, m->plugin.features[i]);
        }
        sb_adds(&sb, "]\n");
        sb_adds(&sb, "requires = [");
        for (int i = 0; i < m->plugin.nrequires; i++) {
            if (i) sb_adds(&sb, ", ");
            json_write_str(&sb, m->plugin.requires[i]);
        }
        sb_adds(&sb, "]\n");
        if (m->plugin.nexposes > 0) {
            sb_adds(&sb, "\n[plugin.exposes]\n");
            for (int i = 0; i < m->plugin.nexposes; i++) {
                sb_adds(&sb, m->plugin.expose_keys[i]);
                sb_adds(&sb, " = ");
                json_write_str(&sb, m->plugin.expose_vals[i]);
                sb_addc(&sb, '\n');
            }
        }
    }
    char *path = path_join(root, MANIFEST_NAME);
    int rc = write_file_text(path, sb.data ? sb.data : "", sb.len);
    sb_free(&sb);
    free(path);
    if (rc != 0) return fail("cannot write %s", MANIFEST_NAME);
    return 0;
}

/* ============================================================
 * Content hash (compatible with the Python implementation)
 * ============================================================ */
typedef struct {
    char *rel; /* posix relative path */
} HashEntry;

static int is_ignored_segment(const char *name) {
    return strcmp(name, ".git") == 0 || strcmp(name, ".cosp") == 0 || strcmp(name, "__pycache__") == 0;
}

static void hash_collect(const char *root, const char *rel, HashEntry **list, int *n, int *cap) {
    char *dir = (rel && *rel) ? path_join(root, rel) : xstrdup(root);
    DirEntry *entries = NULL;
    size_t count = 0;
    if (list_dir(dir, &entries, &count) == 0) {
        for (size_t i = 0; i < count; i++) {
            if (is_ignored_segment(entries[i].name)) continue;
            char *joined = (rel && *rel) ? posix_join(rel, entries[i].name) : xstrdup(entries[i].name);
            if (entries[i].is_dir) {
                hash_collect(root, joined, list, n, cap);
                free(joined);
            } else {
                if (*n == *cap) {
                    *cap = *cap ? *cap * 2 : 64;
                    *list = xrealloc(*list, (size_t)*cap * sizeof(HashEntry));
                }
                (*list)[*n].rel = joined;
                (*n)++;
            }
        }
        free_dir_entries(entries, count);
    }
    free(dir);
}

/* compare posix paths component by component (mirrors pathlib ordering;
 * Windows paths compare case-insensitively) */
static int cmp_posix_parts(const char *a, const char *b) {
    const char *pa = a, *pb = b;
    for (;;) {
        const char *ea = strchr(pa, '/'); if (!ea) ea = pa + strlen(pa);
        const char *eb = strchr(pb, '/'); if (!eb) eb = pb + strlen(pb);
        size_t la = (size_t)(ea - pa), lb = (size_t)(eb - pb);
        size_t m = la < lb ? la : lb;
        for (size_t i = 0; i < m; i++) {
            unsigned char ca = (unsigned char)pa[i], cb = (unsigned char)pb[i];
#ifdef _WIN32
            ca = (unsigned char)tolower(ca);
            cb = (unsigned char)tolower(cb);
#endif
            if (ca != cb) return ca < cb ? -1 : 1;
        }
        if (la != lb) return la < lb ? -1 : 1;
        int enda = (*ea == 0), endb = (*eb == 0);
        if (enda || endb) return enda == endb ? 0 : (enda ? -1 : 1);
        pa = ea + 1;
        pb = eb + 1;
    }
}

static int cmp_hash_entry(const void *x, const void *y) {
    return cmp_posix_parts(((const HashEntry *)x)->rel, ((const HashEntry *)y)->rel);
}

static void content_hash(const char *root, char out[65]) {
    HashEntry *list = NULL;
    int n = 0, cap = 0;
    hash_collect(root, "", &list, &n, &cap);
    qsort(list, (size_t)n, sizeof(HashEntry), cmp_hash_entry);
    Sha256Ctx ctx;
    sha256_begin(&ctx);
    for (int i = 0; i < n; i++) {
        char *full = path_join(root, list[i].rel);
        size_t len = 0;
        char *data = read_file_text(full, &len);
        free(full);
        if (!data) continue;
        unsigned char hdr[4];
        uint32_t plen = (uint32_t)strlen(list[i].rel);
        hdr[0] = (unsigned char)(plen >> 24); hdr[1] = (unsigned char)(plen >> 16);
        hdr[2] = (unsigned char)(plen >> 8); hdr[3] = (unsigned char)plen;
        sha256_add(&ctx, hdr, 4);
        sha256_add(&ctx, list[i].rel, strlen(list[i].rel));
        unsigned char lhdr[8];
        uint64_t clen = (uint64_t)len;
        for (int k = 0; k < 8; k++) lhdr[k] = (unsigned char)(clen >> (8 * (7 - k)));
        sha256_add(&ctx, lhdr, 8);
        sha256_add(&ctx, data, len);
        free(data);
    }
    sha256_end_hex(&ctx, out);
    for (int i = 0; i < n; i++) free(list[i].rel);
    free(list);
}

/* ============================================================
 * Tree copy
 * ============================================================ */
static int copy_tree(const char *src, const char *dst) {
    if (mkdir_p(dst) != 0) return fail("cannot create directory '%s'", dst);
    DirEntry *entries = NULL;
    size_t count = 0;
    if (list_dir(src, &entries, &count) != 0) return fail("cannot read directory '%s'", src);
    int rc = 0;
    for (size_t i = 0; i < count && rc == 0; i++) {
        if (is_ignored_segment(entries[i].name)) continue;
        char *s = path_join(src, entries[i].name);
        char *d = path_join(dst, entries[i].name);
        if (entries[i].is_dir) rc = copy_tree(s, d);
        else if (copy_file(s, d) != 0) rc = -1;
        free(s);
        free(d);
    }
    free_dir_entries(entries, count);
    return rc;
}

/* ============================================================
 * Index JSON
 * ============================================================ */
typedef struct {
    char *name;
    char *url;
    char *subdir;
    char *version;
    char *description;
} IndexEntry;

typedef struct {
    char *url;
    char *archive;
    IndexEntry *items;
    int n, cap;
} Index;

static void index_free(Index *ix) {
    for (int i = 0; i < ix->n; i++) {
        free(ix->items[i].name); free(ix->items[i].url); free(ix->items[i].subdir);
        free(ix->items[i].version); free(ix->items[i].description);
    }
    free(ix->items);
    free(ix->url);
    free(ix->archive);
    memset(ix, 0, sizeof(*ix));
}

static int index_load(const char *url, Index *ix) {
    memset(ix, 0, sizeof(*ix));
    char *text = NULL;
    if (fetch_document(url, MAX_INDEX_SIZE, "package index", &text, NULL) != 0) return -1;
    char *err = NULL;
    JVal *doc = json_parse(text, &err);
    free(text);
    if (!doc) {
        int rc = fail("invalid package index %s: %s", url, err ? err : "invalid JSON");
        free(err);
        return rc;
    }
    if (doc->type != J_OBJ) { json_free(doc); return fail("invalid package index %s: root must be an object", url); }
    JVal *ver = json_obj_get(doc, "index_version");
    if (!ver || ver->type != J_NUM || (int)ver->num != 1) {
        json_free(doc);
        return fail("invalid package index %s: unsupported or missing index_version", url);
    }
    const char *archive = json_str(json_obj_get(doc, "archive"));
    if (!archive || !*archive) archive = DEFAULT_ARCHIVE_URL;
    if (check_source_url(archive, "package index archive") != 0) { json_free(doc); return -1; }
    JVal *packages = json_obj_get(doc, "packages");
    if (!packages || packages->type != J_OBJ) {
        json_free(doc);
        return fail("invalid package index %s: packages must be an object", url);
    }
    ix->url = xstrdup(url);
    ix->archive = xstrdup(archive);
    for (size_t i = 0; i < packages->n; i++) {
        const char *name = packages->keys[i];
        JVal *entry = packages->items[i];
        if (!valid_name(name)) { index_free(ix); json_free(doc); return fail("invalid package index %s: invalid package name '%s'", url, name); }
        if (!entry || entry->type != J_OBJ) { index_free(ix); json_free(doc); return fail("invalid package index %s: package '%s' must be an object", url, name); }
        const char *eurl = json_str(json_obj_get(entry, "url"));
        if (!eurl || !*eurl) eurl = archive;
        if (check_source_url(eurl, "package index entry url") != 0) { index_free(ix); json_free(doc); return -1; }
        const char *subdir = json_str(json_obj_get(entry, "subdir"));
        if (subdir && !valid_subdir(subdir)) { index_free(ix); json_free(doc); return fail("invalid package index %s: package '%s' subdir must be a string", url, name); }
        const char *version = json_str(json_obj_get(entry, "version"));
        if (version && !valid_version(version)) { index_free(ix); json_free(doc); return fail("invalid package index %s: package '%s' version must be a semantic version", url, name); }
        const char *desc = json_str(json_obj_get(entry, "description"));
        if (ix->n == ix->cap) {
            ix->cap = ix->cap ? ix->cap * 2 : 16;
            ix->items = xrealloc(ix->items, (size_t)ix->cap * sizeof(IndexEntry));
        }
        IndexEntry *ie = &ix->items[ix->n++];
        ie->name = xstrdup(name);
        ie->url = xstrdup(eurl);
        ie->subdir = subdir ? xstrdup(subdir) : NULL;
        ie->version = version ? xstrdup(version) : NULL;
        ie->description = desc ? xstrdup(desc) : NULL;
    }
    json_free(doc);
    return 0;
}

static IndexEntry *index_find(Index *ix, const char *name) {
    for (int i = 0; i < ix->n; i++) if (strcmp(ix->items[i].name, name) == 0) return &ix->items[i];
    return NULL;
}

static int cmp_index_entry(const void *a, const void *b) {
    return strcmp(((const IndexEntry *)a)->name, ((const IndexEntry *)b)->name);
}

/* resolve the index URL: --index > --registry > COSMIC_COSP_INDEX > registry "cosmic" > builtin */
static char *resolve_index_url(const char *index_opt, const char *registry_opt) {
    if (index_opt && *index_opt) return xstrdup(index_opt);
    RegistryList regs;
    registries_load(&regs);
    char *url = NULL;
    if (registry_opt && *registry_opt) {
        const char *u = reg_lookup(&regs, registry_opt);
        if (u) url = xstrdup(u);
    } else {
        char *env = env_get("COSMIC_COSP_INDEX");
        if (env && *env) url = env;
        else { free(env); env = NULL; }
        if (!url) {
            const char *u = reg_lookup(&regs, "cosmic");
            url = xstrdup(u ? u : DEFAULT_INDEX_URL);
        }
    }
    reg_free(&regs);
    if (!url) fail("unknown registry '%s'; use 'cosp registry list'", registry_opt);
    return url;
}

/* ============================================================
 * Lockfile
 * ============================================================ */
typedef struct {
    char *name;
    char *source;
    char *version;
    char *sha256;
    char *subdir;
} LockEntry;

typedef struct {
    LockEntry *items;
    int n, cap;
} Lock;

static void lock_free(Lock *l) {
    for (int i = 0; i < l->n; i++) {
        free(l->items[i].name); free(l->items[i].source); free(l->items[i].version);
        free(l->items[i].sha256); free(l->items[i].subdir);
    }
    free(l->items);
    l->items = NULL; l->n = l->cap = 0;
}

static LockEntry *lock_find(Lock *l, const char *name) {
    for (int i = 0; i < l->n; i++) if (strcmp(l->items[i].name, name) == 0) return &l->items[i];
    return NULL;
}

static int lock_read(const char *path, Lock *l) {
    memset(l, 0, sizeof(*l));
    char *text = read_file_text(path, NULL);
    if (!text) return fail("cannot read %s", LOCK_NAME);
    char *err = NULL;
    JVal *doc = json_parse(text, &err);
    free(text);
    if (!doc) {
        int rc = fail("cannot read %s: %s", LOCK_NAME, err ? err : "invalid JSON");
        free(err);
        return rc;
    }
    JVal *ver = json_obj_get(doc, "lock_version");
    if (doc->type != J_OBJ || !ver || ver->type != J_NUM || (int)ver->num != 1) {
        json_free(doc);
        return fail("invalid %s: unsupported or missing lock_version", LOCK_NAME);
    }
    JVal *packages = json_obj_get(doc, "packages");
    if (!packages || packages->type != J_OBJ) {
        json_free(doc);
        return fail("invalid %s: packages must be an object", LOCK_NAME);
    }
    for (size_t i = 0; i < packages->n; i++) {
        const char *name = packages->keys[i];
        JVal *meta = packages->items[i];
        if (!valid_name(name)) { lock_free(l); json_free(doc); return fail("invalid %s: invalid package name '%s'", LOCK_NAME, name); }
        if (!meta || meta->type != J_OBJ) { lock_free(l); json_free(doc); return fail("invalid %s: package '%s' must be an object", LOCK_NAME, name); }
        const char *source = json_str(json_obj_get(meta, "source"));
        const char *version = json_str(json_obj_get(meta, "version"));
        const char *digest = json_str(json_obj_get(meta, "sha256"));
        if (!source || !*source) { lock_free(l); json_free(doc); return fail("invalid %s: package '%s' has an invalid source", LOCK_NAME, name); }
        if (!version || !valid_version(version)) { lock_free(l); json_free(doc); return fail("invalid %s: package '%s' has an invalid version", LOCK_NAME, name); }
        int hex_ok = digest && strlen(digest) == 64;
        for (const char *h = digest; hex_ok && *h; h++) {
            if (!((*h >= '0' && *h <= '9') || (*h >= 'a' && *h <= 'f'))) hex_ok = 0;
        }
        if (!hex_ok) { lock_free(l); json_free(doc); return fail("invalid %s: package '%s' has an invalid SHA-256", LOCK_NAME, name); }
        const char *subdir = json_str(json_obj_get(meta, "subdir"));
        if (subdir && !valid_subdir(subdir)) { lock_free(l); json_free(doc); return fail("invalid %s: package '%s' subdir must be a string", LOCK_NAME, name); }
        if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->items = xrealloc(l->items, (size_t)l->cap * sizeof(LockEntry)); }
        LockEntry *e = &l->items[l->n++];
        memset(e, 0, sizeof(*e));
        e->name = xstrdup(name);
        e->source = xstrdup(source);
        e->version = xstrdup(version);
        e->sha256 = xstrdup(digest);
        e->subdir = subdir ? xstrdup(subdir) : NULL;
    }
    json_free(doc);
    return 0;
}

static int cmp_lock_entry(const void *a, const void *b) {
    return strcmp(((const LockEntry *)a)->name, ((const LockEntry *)b)->name);
}

static int lock_write(const char *path, Lock *l) {
    qsort(l->items, (size_t)l->n, sizeof(LockEntry), cmp_lock_entry);
    StrBuf sb;
    sb_init(&sb);
    sb_adds(&sb, "{\n  \"lock_version\": 1,\n  \"packages\": ");
    if (l->n == 0) {
        sb_adds(&sb, "{}\n}\n");
    } else {
        sb_adds(&sb, "{\n");
        for (int i = 0; i < l->n; i++) {
            LockEntry *e = &l->items[i];
            sb_adds(&sb, "    ");
            json_write_str(&sb, e->name);
            sb_adds(&sb, ": {\n");
            sb_adds(&sb, "      \"sha256\": ");
            json_write_str(&sb, e->sha256);
            sb_adds(&sb, ",\n      \"source\": ");
            json_write_str(&sb, e->source);
            if (e->subdir) {
                sb_adds(&sb, ",\n      \"subdir\": ");
                json_write_str(&sb, e->subdir);
            }
            sb_adds(&sb, ",\n      \"version\": ");
            json_write_str(&sb, e->version);
            sb_adds(&sb, "\n    }");
            sb_adds(&sb, i + 1 < l->n ? ",\n" : "\n");
        }
        sb_adds(&sb, "  }\n}\n");
    }
    int rc = write_file_text(path, sb.data ? sb.data : "", sb.len);
    sb_free(&sb);
    if (rc != 0) return fail("cannot write %s", LOCK_NAME);
    return 0;
}

/* ============================================================
 * Install
 * ============================================================ */
static int same_lock_entry(const LockEntry *a, const LockEntry *b) {
    if (strcmp(a->source, b->source) != 0) return 0;
    if (strcmp(a->version, b->version) != 0) return 0;
    if (strcmp(a->sha256, b->sha256) != 0) return 0;
    if ((a->subdir == NULL) != (b->subdir == NULL)) return 0;
    if (a->subdir && strcmp(a->subdir, b->subdir) != 0) return 0;
    return 1;
}

static int install_dependencies(const char *root, Manifest *m, int refresh) {
    char *cosp_root = path_join(root, ".cosp");
    mkdir_p(cosp_root);
    char *packages_dir = path_join(cosp_root, "packages");
    char *lock_path = path_join(root, LOCK_NAME);

    Lock previous;
    memset(&previous, 0, sizeof(previous));
    int have_lock = path_is_file(lock_path);
    if (have_lock) {
        if (lock_read(lock_path, &previous) != 0) {
            free(cosp_root); free(packages_dir); free(lock_path);
            return -1;
        }
        if (!refresh) {
            int mismatch = previous.n != m->ndeps;
            for (int i = 0; i < m->ndeps && !mismatch; i++) {
                if (!lock_find(&previous, m->deps[i].name)) mismatch = 1;
            }
            if (mismatch) {
                lock_free(&previous);
                int rc = fail("dependencies in %s do not match %s; use cosp add/remove to update the lock",
                              LOCK_NAME, MANIFEST_NAME);
                free(cosp_root); free(packages_dir); free(lock_path);
                return rc;
            }
        }
    }

    char *stage = temp_file_near(cosp_root, "-stage");
    mkdir_p(stage);
    char *staged_packages = path_join(stage, "packages");
    mkdir_p(staged_packages);
    Lock locked;
    memset(&locked, 0, sizeof(locked));

    int rc = 0;
    for (int i = 0; i < m->ndeps && rc == 0; i++) {
        Dep *d = &m->deps[i];
        const char *value = d->source;
        int is_dir = 0;
        char *source_path = NULL;

        if (has_scheme(value)) {
            char *label = xmalloc(strlen(d->name) + 32);
            sprintf(label, "dependency '%s'", d->name);
            char *archive_path = temp_file_near(stage, ".zip");
            if (fetch_archive(value, archive_path, label) != 0) {
                free(archive_path); free(label); rc = -1; break;
            }
            free(label);
            source_path = archive_path;
            is_dir = 0;
        } else {
            if (d->subdir) { rc = fail("dependency '%s' subdir is only supported for remote archives", d->name); break; }
            char *candidate = (path_is_file(value) || path_is_dir(value)) ? xstrdup(value) : path_join(root, value);
            if (!path_exists(candidate)) {
                rc = fail("dependency source does not exist: %s", value);
                free(candidate);
                break;
            }
            if (path_is_dir(candidate)) { source_path = candidate; is_dir = 1; }
            else if (zip_is_archive(candidate)) { source_path = candidate; is_dir = 0; }
            else { rc = fail("dependency must be a local directory or ZIP archive: %s", value); free(candidate); break; }
        }

        char *target = path_join(staged_packages, d->name);
        mkdir_p(target);
        if (is_dir) {
            rc = copy_tree(source_path, target);
        } else {
            char *extract = temp_file_near(stage, ".extract");
            mkdir_p(extract);
            char *zerr = NULL;
            if (zip_extract(source_path, extract, &zerr) != 0) {
                rc = fail("cannot extract archive for '%s': %s", d->name, zerr ? zerr : "invalid archive");
                free(zerr);
            } else {
                DirEntry *entries = NULL;
                size_t count = 0;
                char *pkg_source = xstrdup(extract);
                if (list_dir(extract, &entries, &count) == 0) {
                    if (count == 1 && entries[0].is_dir) {
                        free(pkg_source);
                        pkg_source = path_join(extract, entries[0].name);
                    }
                    free_dir_entries(entries, count);
                }
                if (d->subdir) {
                    char *sub = path_join(pkg_source, d->subdir);
                    free(pkg_source);
                    pkg_source = sub;
                    if (!path_is_dir(pkg_source)) {
                        rc = fail("dependency '%s' subdir '%s' is missing from the archive", d->name, d->subdir);
                    }
                }
                if (rc == 0) rc = copy_tree(pkg_source, target);
                free(pkg_source);
            }
            rm_rf(extract);
            free(extract);
        }
        free(source_path);
        if (rc != 0) { free(target); break; }

        char version[64];
        snprintf(version, sizeof(version), "0.0.0");
        char *pkg_manifest_path = path_join(target, MANIFEST_NAME);
        if (path_is_file(pkg_manifest_path)) {
            Manifest pm;
            if (parse_manifest_file(pkg_manifest_path, &pm) != 0) {
                rc = fail("invalid package manifest for '%s': %s", d->name, err_text());
                free(pkg_manifest_path);
                free(target);
                break;
            }
            if (!pm.name || strcmp(pm.name, d->name) != 0) {
                rc = fail("dependency '%s' declares package name '%s'", d->name, pm.name ? pm.name : "");
                manifest_free(&pm);
                free(pkg_manifest_path);
                free(target);
                break;
            }
            snprintf(version, sizeof(version), "%s", pm.version ? pm.version : "0.0.0");
            manifest_free(&pm);
        }
        free(pkg_manifest_path);
        if (d->version && strcmp(version, d->version) != 0) {
            rc = fail("dependency '%s' resolved version '%s' does not match the requested version '%s'",
                      d->name, version, d->version);
            free(target);
            break;
        }
        char digest[65];
        content_hash(target, digest);
        free(target);

        if (locked.n == locked.cap) {
            locked.cap = locked.cap ? locked.cap * 2 : 8;
            locked.items = xrealloc(locked.items, (size_t)locked.cap * sizeof(LockEntry));
        }
        LockEntry *le = &locked.items[locked.n++];
        memset(le, 0, sizeof(*le));
        le->name = xstrdup(d->name);
        le->source = xstrdup(value);
        le->version = xstrdup(version);
        le->sha256 = xstrdup(digest);
        le->subdir = d->subdir ? xstrdup(d->subdir) : NULL;
        if (!refresh && have_lock) {
            LockEntry *old = lock_find(&previous, d->name);
            if (old && !same_lock_entry(old, le)) {
                rc = fail("dependency '%s' differs from %s; use cosp add to refresh its lock", d->name, LOCK_NAME);
            }
        }
    }

    if (rc == 0) {
        char *staged_lock = path_join(stage, LOCK_NAME);
        if (lock_write(staged_lock, &locked) != 0) rc = -1;
        if (rc == 0) {
            char *backup = temp_file_near(cosp_root, "-backup");
            int moved_old = 0;
            if (path_is_dir(packages_dir)) {
                if (rename(packages_dir, backup) == 0) moved_old = 1;
                else rc = fail("cannot replace installed packages");
            }
            if (rc == 0) {
                if (rename(staged_packages, packages_dir) != 0) {
                    rc = fail("cannot install packages");
                    if (moved_old) rename(backup, packages_dir);
                } else {
                    size_t llen = 0;
                    char *ltext = read_file_text(staged_lock, &llen);
                    if (!ltext || write_file_text(lock_path, ltext, llen) != 0) rc = fail("cannot write %s", LOCK_NAME);
                    free(ltext);
                    if (rc == 0 && moved_old) rm_rf(backup);
                }
            }
            free(backup);
        }
        free(staged_lock);
    }

    rm_rf(stage);
    free(stage);
    free(staged_packages);
    lock_free(&locked);
    lock_free(&previous);
    free(cosp_root);
    free(packages_dir);
    free(lock_path);
    return rc;
}

/* ============================================================
 * Templates / scaffolds
 * ============================================================ */
static int write_template_file(const char *target, const char *relative, const char *content, const char *project) {
    StrBuf pb;
    sb_init(&pb);
    sb_adds(&pb, target);
    sb_addc(&pb, COSP_SEP);
    sb_adds(&pb, relative);
    for (char *q = pb.data + strlen(target); *q; q++) if (*q == '/') *q = COSP_SEP;
    char *full = xstrdup(pb.data);
    sb_free(&pb);
    char *dir = path_dirname(full);
    mkdir_p(dir);
    free(dir);
    StrBuf rendered;
    sb_init(&rendered);
    const char *p = content;
    while (*p) {
        if (strncmp(p, "${project_name}", 15) == 0) { sb_adds(&rendered, project); p += 15; }
        else sb_addc(&rendered, *p++);
    }
    int rc = write_file_text(full, rendered.data ? rendered.data : "", rendered.len);
    sb_free(&rendered);
    free(full);
    if (rc != 0) return fail("cannot write template file '%s'", relative);
    return 0;
}

static int render_template(const char *project_name, const char *target, const char *template) {
    if (!template || strcmp(template, "app") == 0 || strcmp(template, "library") == 0) {
        const char *kind = template ? template : "app";
        if (strcmp(kind, "app") == 0) {
            if (write_template_file(target, "main.cos",
                    "var greeting = {\"Hello from Cosmic ASM\"}\nprint (<{greeting}>)\n", project_name) != 0) return -1;
            if (write_template_file(target, "README.md", "# ${project_name}\n\nA Cosmic ASM project.\n", project_name) != 0) return -1;
        } else {
            if (write_template_file(target, "lib.cos", "# ${project_name}\n", project_name) != 0) return -1;
            if (write_template_file(target, "README.md", "# ${project_name}\n\nA reusable Cosmic ASM package.\n", project_name) != 0) return -1;
        }
        char *manifest = path_join(target, MANIFEST_NAME);
        if (path_exists(manifest)) {
            int rc = fail("template would overwrite an existing file: %s", manifest);
            free(manifest);
            return rc;
        }
        StrBuf sb;
        sb_init(&sb);
        sb_adds(&sb, "[package]\nname = ");
        json_write_str(&sb, project_name);
        sb_adds(&sb, "\nversion = \"0.1.0\"\nentry = ");
        json_write_str(&sb, strcmp(kind, "app") == 0 ? "main.cos" : "lib.cos");
        sb_adds(&sb, "\n\n[dependencies]\n");
        int rc = write_file_text(manifest, sb.data, sb.len);
        sb_free(&sb);
        free(manifest);
        if (rc != 0) return fail("cannot write %s", MANIFEST_NAME);
        return 0;
    }
    char *config_path = path_join(template, "template.json");
    char *text = read_file_text(config_path, NULL);
    free(config_path);
    if (!text) return fail("invalid custom template '%s': cannot read template.json", template);
    char *err = NULL;
    JVal *doc = json_parse(text, &err);
    free(text);
    if (!doc) {
        int rc = fail("invalid custom template '%s': %s", template, err ? err : "invalid JSON");
        free(err);
        return rc;
    }
    JVal *files = json_obj_get(doc, "files");
    if (!files || files->type != J_ARR) { json_free(doc); return fail("custom template files must be a list of relative file paths"); }
    char *files_dir = path_join(template, "files");
    int rc = 0;
    int has_manifest = 0, has_main = 0, has_lib = 0;
    for (size_t i = 0; i < files->n && rc == 0; i++) {
        const char *rel = json_str(files->items[i]);
        if (!rel) { rc = fail("custom template files must be a list of relative file paths"); break; }
        if (strstr(rel, "..") || rel[0] == '/' || rel[0] == '\\') { rc = fail("unsafe template file path: %s", rel); break; }
        char *src = path_join(files_dir, rel);
        char *content = read_file_text(src, NULL);
        free(src);
        if (!content) { rc = fail("template file is missing or unsafe: %s", rel); break; }
        char *out = path_join(target, rel);
        if (path_exists(out)) {
            rc = fail("template would overwrite an existing file: %s", out);
            free(out);
            free(content);
            break;
        }
        free(out);
        if (strcmp(rel, MANIFEST_NAME) == 0) has_manifest = 1;
        if (strcmp(rel, "main.cos") == 0) has_main = 1;
        if (strcmp(rel, "lib.cos") == 0) has_lib = 1;
        rc = write_template_file(target, rel, content, project_name);
        free(content);
    }
    free(files_dir);
    json_free(doc);
    if (rc == 0 && !has_manifest) {
        char *manifest = path_join(target, MANIFEST_NAME);
        if (path_exists(manifest)) rc = fail("template would overwrite an existing file: %s", manifest);
        else {
            StrBuf sb;
            sb_init(&sb);
            sb_adds(&sb, "[package]\nname = ");
            json_write_str(&sb, project_name);
            sb_adds(&sb, "\nversion = \"0.1.0\"\nentry = ");
            json_write_str(&sb, (has_main || !has_lib) ? "main.cos" : "lib.cos");
            sb_adds(&sb, "\n\n[dependencies]\n");
            if (write_file_text(manifest, sb.data, sb.len) != 0) rc = fail("cannot write %s", MANIFEST_NAME);
            sb_free(&sb);
        }
        free(manifest);
    }
    return rc;
}

/* ============================================================
 * Subprocess helpers (cosmic / python)
 * ============================================================ */
#ifdef _WIN32
static void append_quoted_arg(StrBuf *sb, const char *arg) {
    if (sb->len) sb_addc(sb, ' ');
    if (!*arg) { sb_adds(sb, "\"\""); return; }
    if (!strpbrk(arg, " \t\"")) { sb_adds(sb, arg); return; }
    sb_addc(sb, '"');
    for (const char *p = arg; *p; p++) {
        if (*p == '"') sb_adds(sb, "\\\"");
        else sb_addc(sb, *p);
    }
    sb_addc(sb, '"');
}
#endif

static int run_argv(char *const argv[]) {
#ifdef _WIN32
    /* _spawnvp does not quote arguments that contain spaces, so build the
     * command line ourselves and launch through CreateProcessA. */
    StrBuf cmd;
    sb_init(&cmd);
    for (int i = 0; argv[i]; i++) append_quoted_arg(&cmd, argv[i]);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(NULL, cmd.data, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        sb_free(&cmd);
        return -1;
    }
    sb_free(&cmd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) { execvp(argv[0], argv); _exit(127); }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
#endif
}

/* directory of the running cosp executable */
static char *own_dir(void) {
#ifdef _WIN32
    char buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return NULL;
    return path_dirname(buf);
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return NULL;
    buf[n] = 0;
    return path_dirname(buf);
#endif
}

/* prefer the cosmic next to cosp.exe, then PATH */
static char *find_cosmic(void) {
    char *dir = own_dir();
    if (dir) {
        char *cand = path_join(dir, "cosmic");
#ifdef _WIN32
        char *exe = xmalloc(strlen(cand) + 5);
        sprintf(exe, "%s.exe", cand);
        int ok = path_is_file(exe);
        if (ok) { free(cand); free(dir); return exe; }
        free(exe);
#endif
        if (path_is_file(cand)) { free(dir); return cand; }
        free(cand);
        free(dir);
    }
    char *on_path = path_of_program("cosmic");
    return on_path ? on_path : xstrdup("cosmic");
}

static char *find_python(void) {
    char *p = path_of_program("python");
    if (!p) p = path_of_program("python3");
    return p ? p : xstrdup("python");
}

/* ============================================================
 * Commands
 * ============================================================ */
static int cmd_new(const char *root, const char *name, const char *template) {
    if (!valid_name(name)) return fail("project name must start with a letter and contain only letters, digits, '_' or '-'");
    char *target = path_join(root, name);
    if (path_exists(target)) {
        int rc = fail("target already exists: %s", target);
        free(target);
        return rc;
    }
    mkdir_p(target);
    if (render_template(name, target, template) != 0) { free(target); return -1; }
    printf("Created Cosmic project: %s\n", target);
    free(target);
    return 0;
}

static int cmd_init(const char *root, const char *name) {
    char *manifest = path_join(root, MANIFEST_NAME);
    if (path_exists(manifest)) {
        int rc = fail("%s already exists", MANIFEST_NAME);
        free(manifest);
        return rc;
    }
    free(manifest);
    if (!valid_name(name)) return fail("invalid project name");
    if (render_template(name, root, "app") != 0) return -1;
    printf("Initialized Cosmic project: %s\n", root);
    return 0;
}

static int cmd_index(const char *index_opt, const char *registry_opt, int json_output) {
    char *url = resolve_index_url(index_opt, registry_opt);
    if (!url) return -1;
    Index ix;
    if (index_load(url, &ix) != 0) { free(url); return -1; }
    qsort(ix.items, (size_t)ix.n, sizeof(IndexEntry), cmp_index_entry);
    if (json_output) {
        StrBuf sb;
        sb_init(&sb);
        sb_adds(&sb, "{\"index_version\":1,\"registry\":");
        json_write_str(&sb, url);
        sb_adds(&sb, ",\"packages\":[");
        for (int i = 0; i < ix.n; i++) {
            IndexEntry *e = &ix.items[i];
            if (i) sb_addc(&sb, ',');
            sb_adds(&sb, "{\"name\":");
            json_write_str(&sb, e->name);
            sb_adds(&sb, ",\"version\":");
            json_write_str(&sb, e->version ? e->version : "0.0.0");
            sb_adds(&sb, ",\"location\":");
            json_write_str(&sb, e->subdir ? e->subdir : e->url);
            if (e->description) { sb_adds(&sb, ",\"description\":"); json_write_str(&sb, e->description); }
            sb_addc(&sb, '}');
        }
        sb_adds(&sb, "]}\n");
        fputs(sb.data, stdout);
        sb_free(&sb);
    } else {
        printf("Index: %s\n", url);
        if (ix.n == 0) printf("No packages published.\n");
        for (int i = 0; i < ix.n; i++) {
            IndexEntry *e = &ix.items[i];
            printf("%s %s (%s)\n", e->name, e->version ? e->version : "0.0.0", e->subdir ? e->subdir : e->url);
        }
    }
    index_free(&ix);
    free(url);
    return 0;
}

static int cmd_registry(RegistryList *regs, int argc, char **argv) {
    if (argc == 0 || strcmp(argv[0], "list") == 0) {
        registries_load(regs);
        for (int i = 0; i < regs->n; i++) printf("%s %s\n", regs->items[i].name, regs->items[i].url);
        char *cfg = registries_config_path();
        printf("config: %s\n", cfg);
        free(cfg);
        reg_free(regs);
        return 0;
    }
    if (strcmp(argv[0], "add") == 0) {
        if (argc < 3) return fail("usage: cosp registry add <name> <index-url>");
        const char *name = argv[1], *url = argv[2];
        if (!valid_name(name)) return fail("invalid registry name '%s'", name);
        if (check_source_url(url, "registry url") != 0) return -1;
        registries_load(regs);
        int replaced = 0;
        for (int i = 0; i < regs->n; i++) {
            if (str_ieq(regs->items[i].name, name)) { free(regs->items[i].url); regs->items[i].url = xstrdup(url); replaced = 1; break; }
        }
        if (!replaced) reg_push(regs, name, url);
        int rc = registries_save(regs);
        reg_free(regs);
        if (rc == 0) printf("Registry %s -> %s\n", name, url);
        return rc;
    }
    if (strcmp(argv[0], "remove") == 0) {
        if (argc < 2) return fail("usage: cosp registry remove <name>");
        registries_load(regs);
        int found = 0;
        for (int i = 0; i < regs->n; i++) {
            if (str_ieq(regs->items[i].name, argv[1])) {
                free(regs->items[i].name);
                free(regs->items[i].url);
                memmove(&regs->items[i], &regs->items[i + 1], (size_t)(regs->n - i - 1) * sizeof(Registry));
                regs->n--;
                found = 1;
                break;
            }
        }
        if (!found) { reg_free(regs); return fail("unknown registry '%s'", argv[1]); }
        int rc = registries_save(regs);
        reg_free(regs);
        return rc;
    }
    return fail("unknown registry command '%s' (use add, remove, or list)", argv[0]);
}

static int cmd_add(const char *root, Manifest *m, const char *name, const char *path,
                   const char *index_opt, const char *registry_opt) {
    if (!valid_name(name)) return fail("invalid dependency name");
    if (!path) {
        char *url = resolve_index_url(index_opt, registry_opt);
        if (!url) return -1;
        Index ix;
        if (index_load(url, &ix) != 0) { free(url); return -1; }
        IndexEntry *e = index_find(&ix, name);
        if (!e) {
            StrBuf sb;
            sb_init(&sb);
            for (int i = 0; i < ix.n; i++) { if (i) sb_adds(&sb, ", "); sb_adds(&sb, ix.items[i].name); }
            int rc = fail("package '%s' is not listed in %s; available: %s", name, url, ix.n ? sb.data : "(empty index)");
            sb_free(&sb);
            index_free(&ix);
            free(url);
            return rc;
        }
        Dep *d = manifest_find_dep(m, name);
        if (!d) d = manifest_add_dep(m, name);
        free(d->source); d->source = xstrdup(e->url);
        free(d->subdir); d->subdir = e->subdir ? xstrdup(e->subdir) : NULL;
        free(d->version); d->version = e->version ? xstrdup(e->version) : NULL;
        free(d->registry); d->registry = xstrdup(url);
        d->is_table = 1;
        char *version = xstrdup(e->version ? e->version : "0.0.0");
        char *location = xstrdup(e->subdir ? e->subdir : e->url);
        index_free(&ix);
        if (install_dependencies(root, m, 1) != 0) { free(version); free(location); free(url); return -1; }
        if (write_manifest_file(root, m) != 0) { free(version); free(location); free(url); return -1; }
        printf("Added %s %s from %s\n", name, version, location);
        free(version); free(location); free(url);
        return 0;
    }
    if (has_scheme(path)) {
        if (check_source_url(path, "dependency") != 0) return -1;
        Dep *d = manifest_find_dep(m, name);
        if (!d) d = manifest_add_dep(m, name);
        free(d->source); d->source = xstrdup(path);
        free(d->subdir); d->subdir = NULL;
        free(d->version); d->version = NULL;
        free(d->registry); d->registry = NULL;
        d->is_table = 1;
    } else {
        char *abs = path_absolute(path);
        if (!path_exists(abs) || !(path_is_dir(abs) || zip_is_archive(abs))) {
            int rc = fail("dependency must be an existing local directory or ZIP archive");
            free(abs);
            return rc;
        }
        char *rel = relative_posix(root, abs);
        free(abs);
        Dep *d = manifest_find_dep(m, name);
        if (!d) d = manifest_add_dep(m, name);
        free(d->source); d->source = rel;
        free(d->subdir); d->subdir = NULL;
        free(d->version); d->version = NULL;
        free(d->registry); d->registry = NULL;
        d->is_table = 0;
    }
    if (install_dependencies(root, m, 1) != 0) return -1;
    if (write_manifest_file(root, m) != 0) return -1;
    return 0;
}

static int cmd_remove(const char *root, Manifest *m, const char *name) {
    if (!manifest_find_dep(m, name)) return fail("dependency '%s' is not declared", name);
    manifest_remove_dep(m, name);
    if (install_dependencies(root, m, 1) != 0) return -1;
    if (write_manifest_file(root, m) != 0) return -1;
    char *cosp_root = path_join(root, ".cosp");
    char *packages = path_join(cosp_root, "packages");
    char *target = path_join(packages, name);
    rm_rf(target);
    free(target); free(packages); free(cosp_root);
    return 0;
}

static int cmd_build(const char *root, Manifest *m, const char *output) {
    char *entry = path_join(root, m->entry);
    char *cosmic = find_cosmic();
    char *argv[8];
    int n = 0;
    argv[n++] = cosmic;
    argv[n++] = "build";
    argv[n++] = entry;
    if (output) { argv[n++] = "-o"; argv[n++] = (char *)output; }
    argv[n] = NULL;
    int rc = run_argv(argv);
    free(entry);
    free(cosmic);
    if (rc == -1) return fail("cannot launch cosmic build");
    return rc;
}

static int cmd_run(const char *root, Manifest *m, int argc, char **argv_extra) {
    char *entry = path_join(root, m->entry);
    char *cosmic = find_cosmic();
    char **argv = xcalloc((size_t)argc + 6, sizeof(char *));
    int n = 0;
    argv[n++] = cosmic;
    argv[n++] = "run";
    argv[n++] = entry;
    for (int i = 0; i < argc; i++) argv[n++] = argv_extra[i];
    argv[n] = NULL;
    int rc = run_argv(argv);
    free(argv);
    free(entry);
    free(cosmic);
    if (rc == -1) return fail("cannot launch cosmic run");
    return rc;
}

static int cmd_test(const char *root, int argc, char **extra) {
    char *tests_dir = path_join(root, "tests");
    int has_tests = path_is_dir(tests_dir);
    free(tests_dir);
    if (!has_tests) return fail("no 'tests' directory in this project");
    char *python = find_python();
    char **argv = xcalloc((size_t)argc + 8, sizeof(char *));
    int n = 0;
    argv[n++] = python;
    argv[n++] = "-m";
    argv[n++] = "unittest";
    argv[n++] = "discover";
    argv[n++] = "-s";
    argv[n++] = "tests";
    for (int i = 0; i < argc; i++) argv[n++] = extra[i];
    argv[n] = NULL;
    int rc = run_argv(argv);
    free(argv);
    free(python);
    if (rc == -1) return fail("cannot launch python unittest");
    return rc;
}

/* ============================================================
 * CLI
 * ============================================================ */
static void print_usage(void) {
    printf("cosp %s - Cosmic package manager\n"
           "\n"
           "usage: cosp <command> [options]\n"
           "\n"
           "  new <name> [--template app|library|DIR]   create a project from a scaffold\n"
           "  init [--name NAME]                       initialize a project in the current directory\n"
           "  add <name> [path] [--index URL|--registry NAME]\n"
           "                                           add a dependency (index, local path, or HTTPS zip)\n"
           "  remove <name>                            remove a dependency\n"
           "  install [names...] [--index URL|--registry NAME]\n"
           "                                           install dependencies (resolving names from the index)\n"
           "  index [--index URL|--registry NAME] [--json]\n"
           "                                           list packages published in an index\n"
           "  registry <list|add NAME URL|remove NAME> manage external index registries\n"
           "  build [-o FILE]                          compile the project entry to bytecode\n"
           "  run [args...]                            run the project entry\n"
           "  test [args...]                           run the project's unittest suite\n"
           "  version                                  print the cosp version\n",
           COSP_VERSION);
}

int cosp_main(int argc, char **argv, const char *prog) {
    g_err[0] = 0;
    const char *who = prog ? prog : "cosp";
    if (argc < 1) { print_usage(); return 1; }
    const char *cmd = argv[0];
    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "help") == 0) { print_usage(); return 0; }
    if (strcmp(cmd, "-V") == 0 || strcmp(cmd, "--version") == 0 || strcmp(cmd, "version") == 0) {
        printf("cosp %s (Sleipnir)\n", COSP_VERSION);
        return 0;
    }

    const char *index_opt = NULL, *registry_opt = NULL, *output = NULL;
    const char *template = "app", *init_name = NULL;
    int json_output = 0;
    char **pos = xcalloc((size_t)argc, sizeof(char *));
    int npos = 0;
    char **extra = xcalloc((size_t)argc, sizeof(char *));
    int nextra = 0;
    int collect_extra = 0;
    int is_passthrough = (strcmp(cmd, "run") == 0 || strcmp(cmd, "test") == 0);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (collect_extra) { extra[nextra++] = argv[i]; continue; }
        if (is_passthrough) {
            if ((strcmp(cmd, "run") == 0 && strcmp(a, "--") == 0)) { collect_extra = 1; continue; }
            collect_extra = 1;
            extra[nextra++] = argv[i];
            continue;
        }
        if (strcmp(a, "--index") == 0 && i + 1 < argc) { index_opt = argv[++i]; continue; }
        if (str_istarts(a, "--index=")) { index_opt = a + 8; continue; }
        if (strcmp(a, "--registry") == 0 && i + 1 < argc) { registry_opt = argv[++i]; continue; }
        if (str_istarts(a, "--registry=")) { registry_opt = a + 11; continue; }
        if ((strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) && i + 1 < argc) { output = argv[++i]; continue; }
        if (strcmp(a, "--template") == 0 && i + 1 < argc) { template = argv[++i]; continue; }
        if (strcmp(a, "--name") == 0 && i + 1 < argc) { init_name = argv[++i]; continue; }
        if (strcmp(a, "--json") == 0) { json_output = 1; continue; }
        if (a[0] == '-' && a[1] != 0) {
            fprintf(stderr, "%s: error: unknown option '%s'\n", who, a);
            free(pos); free(extra);
            return 1;
        }
        pos[npos++] = argv[i];
    }

    char *root = get_cwd();
    int rc = 0;

    if (strcmp(cmd, "new") == 0) {
        if (npos < 1) { fprintf(stderr, "%s: error: new requires a project name\n", who); rc = 1; }
        else rc = cmd_new(root, pos[0], template) == 0 ? 0 : 1;
    } else if (strcmp(cmd, "init") == 0) {
        char *base = path_basename(root);
        const char *name = init_name ? init_name : base;
        rc = cmd_init(root, name) == 0 ? 0 : 1;
        free(base);
    } else if (strcmp(cmd, "index") == 0) {
        rc = cmd_index(index_opt, registry_opt, json_output) == 0 ? 0 : 1;
    } else if (strcmp(cmd, "registry") == 0) {
        RegistryList regs;
        rc = cmd_registry(&regs, npos, pos) == 0 ? 0 : 1;
    } else {
        char *manifest_path = path_join(root, MANIFEST_NAME);
        Manifest m;
        if (parse_manifest_file(manifest_path, &m) != 0) {
            fprintf(stderr, "%s: error: %s\n", who, err_text());
            free(manifest_path); free(root); free(pos); free(extra);
            return 1;
        }
        free(manifest_path);
        if (strcmp(cmd, "add") == 0) {
            if (npos < 1) { rc = fail("add requires a package name") == 0 ? 0 : 1; }
            else rc = cmd_add(root, &m, pos[0], npos >= 2 ? pos[1] : NULL, index_opt, registry_opt) == 0 ? 0 : 1;
        } else if (strcmp(cmd, "remove") == 0) {
            if (npos < 1) { rc = fail("remove requires a package name") == 0 ? 0 : 1; }
            else rc = cmd_remove(root, &m, pos[0]) == 0 ? 0 : 1;
        } else if (strcmp(cmd, "install") == 0) {
            if (npos > 0) {
                for (int i = 0; i < npos && rc == 0; i++) {
                    if (cmd_add(root, &m, pos[i], NULL, index_opt, registry_opt) != 0) rc = 1;
                }
            } else {
                if (install_dependencies(root, &m, 0) != 0) rc = 1;
                else printf("Installed %d package(s)\n", m.ndeps);
            }
        } else if (strcmp(cmd, "build") == 0) {
            rc = cmd_build(root, &m, output);
        } else if (strcmp(cmd, "run") == 0) {
            rc = cmd_run(root, &m, nextra, extra);
        } else if (strcmp(cmd, "test") == 0) {
            rc = cmd_test(root, nextra, extra);
        } else {
            fprintf(stderr, "%s: error: unknown command '%s'\n", who, cmd);
            rc = 1;
        }
        manifest_free(&m);
    }
    if (rc != 0 && g_err[0]) fprintf(stderr, "%s: error: %s\n", who, err_text());
    free(root);
    free(pos);
    free(extra);
    return rc;
}
