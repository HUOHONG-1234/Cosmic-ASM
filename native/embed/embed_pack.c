/* embed_pack.c — single-file host for the v12.1 embedded Cosmic ASM VM.
 *
 * Built by scripts/pack_single_exe.py: the CBC2 bytecode and an optional asset
 * pack are compiled in as C arrays (pack_payload.inc), the VM sources are linked
 * statically, and the result is one self-contained .exe.
 *
 * At start the asset pack is unpacked under %TEMP%\cosmic_pack_<pid>\ using the
 * same relative paths the program expects, the process changes into that
 * directory, and the host argv is handed to `args_count()` / `args_at(i)`.
 * The temp tree is removed on exit.
 *
 * Asset pack layout (little endian):
 *   "CPK1" | u32 entry_count | entry_count * (u32 path_len, path, u32 size, data)
 */
#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#define PACK_MKDIR(p) _mkdir(p)
#define PACK_CHDIR(p) _chdir(p)
#define PACK_GETPID() ((int)_getpid())
#define PACK_SEP '\\'
#else
#include <sys/stat.h>
#include <unistd.h>
#define PACK_MKDIR(p) mkdir(p, 0755)
#define PACK_CHDIR(p) chdir(p)
#define PACK_GETPID() ((int)getpid())
#define PACK_SEP '/'
#endif

#include "cosmic/vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pack_payload.inc"

static void on_write(void *ud, const char *bytes, size_t len) {
    (void)ud;
    if (bytes && len) fwrite(bytes, 1, len, stdout);
}

static void on_warning(void *ud, int line, const char *message) {
    (void)ud;
    fprintf(stderr, "warning: line %d: %s\n", line, message ? message : "");
}

static unsigned int rd_u32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) |
           ((unsigned int)p[3] << 24);
}

typedef struct Created {
    char **files;
    size_t nfiles, files_cap;
    char **dirs;
    size_t ndirs, dirs_cap;
} Created;

static void created_push(char ***list, size_t *n, size_t *cap, const char *item) {
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *list = (char **)realloc(*list, *cap * sizeof(char *));
    }
    (*list)[(*n)++] = strdup(item);
}

static void created_free(Created *c) {
    for (size_t i = 0; i < c->nfiles; i++) free(c->files[i]);
    free(c->files);
    for (size_t i = 0; i < c->ndirs; i++) free(c->dirs[i]);
    free(c->dirs);
    memset(c, 0, sizeof(*c));
}

static int path_component_ok(const char *path, size_t len) {
    if (len == 0) return 0;
    if (path[0] == '/' || path[0] == PACK_SEP) return 0;
    if (len >= 2 && path[1] == ':') return 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || path[i] == '/' || path[i] == '\\') {
            size_t n = i - start;
            if (n == 2 && path[start] == '.' && path[start + 1] == '.') return 0;
            start = i + 1;
        }
    }
    return 1;
}

static int make_dirs(const char *root, const char *rel, Created *created) {
    char buf[1024];
    int written = snprintf(buf, sizeof(buf), "%s%c%s", root, PACK_SEP, rel);
    if (written <= 0 || (size_t)written >= sizeof(buf)) return 0;
    for (size_t i = 0; buf[i]; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            if (i == 0 || buf[i - 1] == ':' || buf[i - 1] == PACK_SEP) continue;
            char saved = buf[i];
            buf[i] = 0;
            if (PACK_MKDIR(buf) == 0) created_push(&created->dirs, &created->ndirs, &created->dirs_cap, buf);
            buf[i] = saved;
        }
    }
    return 1;
}

static int extract_assets(const unsigned char *data, size_t len, char *root, size_t root_cap,
                          Created *created) {
    const char *temp = getenv("TEMP");
    if (!temp || !*temp) temp = getenv("TMP");
    if (!temp || !*temp) temp = ".";
    int n = snprintf(root, root_cap, "%s%ccosmic_pack_%d", temp, PACK_SEP, PACK_GETPID());
    if (n <= 0 || (size_t)n >= root_cap) return 0;
    if (PACK_MKDIR(root) != 0) return 0;

    if (len < 8 || memcmp(data, "CPK1", 4) != 0) return 0;
    unsigned int count = rd_u32(data + 4);
    size_t pos = 8;
    char path[1024];
    for (unsigned int i = 0; i < count; i++) {
        if (pos + 4 > len) return 0;
        unsigned int path_len = rd_u32(data + pos);
        pos += 4;
        if (path_len == 0 || path_len >= sizeof(path) || pos + path_len + 4 > len) return 0;
        if (!path_component_ok((const char *)data + pos, path_len)) return 0;
        memcpy(path, data + pos, path_len);
        path[path_len] = 0;
        pos += path_len;
        unsigned int size = rd_u32(data + pos);
        pos += 4;
        if (pos + size > len) return 0;

        if (!make_dirs(root, path, created)) return 0;
        char full[2048];
        int m = snprintf(full, sizeof(full), "%s%c%s", root, PACK_SEP, path);
        if (m <= 0 || (size_t)m >= sizeof(full)) return 0;
        FILE *f = fopen(full, "wb");
        if (!f) return 0;
        if (size && fwrite(data + pos, 1, size, f) != size) {
            fclose(f);
            return 0;
        }
        fclose(f);
        created_push(&created->files, &created->nfiles, &created->files_cap, full);
        pos += size;
    }
    return 1;
}

static void remove_tree(const Created *created, const char *root) {
    for (size_t i = 0; i < created->nfiles; i++) remove(created->files[i]);
    for (size_t i = created->ndirs; i > 0; i--) rmdir(created->dirs[i - 1]);
    if (root && *root) rmdir(root);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (payload_program_size == 0) {
        fprintf(stderr, "embed_pack: empty program payload\n");
        return 1;
    }

    Created created;
    memset(&created, 0, sizeof(created));
    char root[1024];
    root[0] = 0;
    char cwd[1024];
    int have_cwd = getcwd(cwd, sizeof(cwd)) != NULL;

    if (payload_assets_size > 0) {
        if (!extract_assets(payload_assets, payload_assets_size, root, sizeof(root), &created)) {
            fprintf(stderr, "embed_pack: cannot unpack embedded assets\n");
            remove_tree(&created, root);
            created_free(&created);
            return 1;
        }
        if (PACK_CHDIR(root) != 0) {
            fprintf(stderr, "embed_pack: cannot enter %s\n", root);
            remove_tree(&created, root);
            created_free(&created);
            return 1;
        }
    }

    CosmicVm *vm = cosmic_vm_new();
    CosmicHooks hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.write = on_write;
    hooks.warning = on_warning;
    cosmic_vm_set_hooks(vm, &hooks);
    cosmic_vm_set_args(vm, argc - 1, (const char *const *)(argv + 1));

    int exit_code = 0;
    int rc = cosmic_vm_load(vm, payload_program, payload_program_size);
    if (rc == COSMIC_OK) rc = cosmic_vm_run(vm, &exit_code);
    if (rc != COSMIC_OK) {
        fprintf(stderr, "error: %s\n", cosmic_vm_last_error(vm) ? cosmic_vm_last_error(vm) : cosmic_status_string(rc));
        exit_code = 1;
    }

    cosmic_vm_free(vm);
    fflush(stdout);
    if (have_cwd) PACK_CHDIR(cwd);
    if (payload_assets_size > 0) remove_tree(&created, root);
    created_free(&created);
    return exit_code;
}
