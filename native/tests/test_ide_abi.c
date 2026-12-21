/* v15/IDE: tests for the full-chain libcosmic_core IDE C ABI.
 *
 * Covers compile options, structured diagnostics, #%include + HOP line maps,
 * preprocessing views and (on Windows) in-process AOT executable output. */
#include "cosmic/ide.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static char g_lib[260], g_main[260], g_badlib[260], g_badmain[260], g_off[260];

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); failures++; return; }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static char *dir_of(const char *path, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", path);
    char *slash = strrchr(buf, '/');
    char *bslash = strrchr(buf, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) *slash = 0;
    else buf[0] = 0;
    return buf;
}

static void make_paths(void) {
    unsigned seed = (unsigned)time(NULL) ^ (unsigned)(size_t)&failures;
    char dir[200] = ".";
#ifdef _WIN32
    const char *tmp = getenv("TEMP");
    if (tmp && *tmp) snprintf(dir, sizeof(dir), "%s", tmp);
#else
    const char *tmp = getenv("TMPDIR");
    if (tmp && *tmp) snprintf(dir, sizeof(dir), "%s", tmp);
    else snprintf(dir, sizeof(dir), "/tmp");
#endif
    char sep = '/';
#ifdef _WIN32
    sep = '\\';
#endif
    snprintf(g_lib, sizeof(g_lib), "%s%ctest_ide_lib_%u.cos", dir, sep, seed);
    snprintf(g_main, sizeof(g_main), "%s%ctest_ide_main_%u.cos", dir, sep, seed);
    snprintf(g_badlib, sizeof(g_badlib), "%s%ctest_ide_badlib_%u.cos", dir, sep, seed);
    snprintf(g_badmain, sizeof(g_badmain), "%s%ctest_ide_badmain_%u.cos", dir, sep, seed);
    snprintf(g_off, sizeof(g_off), "%s%ctest_ide_off_%u.cos", dir, sep, seed);
}

static void write_sources(void) {
    write_file(g_lib, "function triple(x) = x * 3\n");
    char src[1200];
    snprintf(src, sizeof(src),
             "#%%include = \"%s\"\n#%%strict = on\nprint(triple(2))\nopen_file \"x.txt\" to contents\n",
             strrchr(g_lib, '\\') ? strrchr(g_lib, '\\') + 1 : strrchr(g_lib, '/') + 1);
    write_file(g_main, src);
    write_file(g_badlib, "\n\nprint(1 + \"a\")\n");
    snprintf(src, sizeof(src), "#%%include = \"%s\"\n#%%strict = on\n",
             strrchr(g_badlib, '\\') ? strrchr(g_badlib, '\\') + 1 : strrchr(g_badlib, '/') + 1);
    write_file(g_badmain, src);
    write_file(g_off, "#%strict = off\nprint(1 + \"a\")\n");
}

static void cleanup_sources(void) {
    remove(g_lib); remove(g_main); remove(g_badlib); remove(g_badmain); remove(g_off);
}

static void test_compile_and_maps(void) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    char *map = NULL, *diag = NULL;
    int rc = cosmic_ide_compile_file(g_main, 2, 0, 0, &bytes, &len, &map, &diag);
    CHECK(rc == 0);
    CHECK(bytes && len > 8);
    if (bytes && len > 8) CHECK((bytes[6] & 1) == 1); /* #%strict = on header flag */
    CHECK(diag && strcmp(diag, "{\"diagnostics\":[]}") == 0);
    CHECK(map && strstr(map, "test_ide_lib_"));
    CHECK(map && strstr(map, "test_ide_main_"));
    CHECK(map && strstr(map, "\"gen\":3"));
    cosmic_ide_free(bytes);
    cosmic_ide_free(map);
    cosmic_ide_free(diag);

    /* #%strict = off is overridden by the CLI strict flag */
    bytes = NULL; len = 0; map = NULL; diag = NULL;
    rc = cosmic_ide_compile_file(g_off, 0, 0, 0, &bytes, &len, &map, &diag);
    CHECK(rc == 0);
    cosmic_ide_free(bytes); cosmic_ide_free(map); cosmic_ide_free(diag);
    bytes = NULL; len = 0; map = NULL; diag = NULL;
    rc = cosmic_ide_compile_file(g_off, 0, 1, 0, &bytes, &len, &map, &diag);
    CHECK(rc == 1);
    CHECK(diag && strstr(diag, "strict: text literal"));
    cosmic_ide_free(bytes); cosmic_ide_free(map); cosmic_ide_free(diag);
}

static void test_error_mapping_and_check(void) {
    unsigned char *bytes = NULL;
    size_t len = 0;
    char *map = NULL, *diag = NULL;
    int rc = cosmic_ide_compile_file(g_badmain, 2, 0, 0, &bytes, &len, &map, &diag);
    CHECK(rc == 1);
    CHECK(diag && strstr(diag, "test_ide_badlib_"));
    CHECK(diag && strstr(diag, "\"line\":3"));
    CHECK(diag && strstr(diag, "strict: text literal"));
    cosmic_ide_free(bytes); cosmic_ide_free(map); cosmic_ide_free(diag);

    diag = NULL;
    rc = cosmic_ide_check_file(g_badmain, 2, 0, &diag);
    CHECK(rc == 1);
    CHECK(diag && strstr(diag, "\"line\":3"));
    cosmic_ide_free(diag);
    diag = NULL;
    rc = cosmic_ide_check_file(g_main, 2, 0, &diag);
    CHECK(rc == 0);
    CHECK(diag && strcmp(diag, "{\"diagnostics\":[]}") == 0);
    cosmic_ide_free(diag);
}

static void test_preprocess(void) {
    char *text = NULL, *map = NULL, *diag = NULL;
    int rc = cosmic_ide_preprocess_file(g_main, &text, &map, &diag);
    CHECK(rc == 0);
    CHECK(text && strstr(text, "math_run read_text"));
    CHECK(text && strstr(text, "if up = (ok) goto"));
    CHECK(text && strstr(text, "#%strict = on"));
    CHECK(map && strstr(map, "test_ide_lib_"));
    CHECK(diag && strcmp(diag, "{\"diagnostics\":[]}") == 0);
    cosmic_ide_free(text); cosmic_ide_free(map); cosmic_ide_free(diag);

    text = NULL; map = NULL; diag = NULL;
    rc = cosmic_ide_preprocess_file(g_badmain, &text, &map, &diag);
    CHECK(rc == 0); /* preprocessing itself succeeds; strict fails at compile */
    CHECK(text != NULL);
    cosmic_ide_free(text); cosmic_ide_free(map); cosmic_ide_free(diag);
}

static void test_build_exe(void) {
#ifdef _WIN32
    char exe[300];
    char dir[260];
    dir_of(g_main, dir, sizeof(dir));
    snprintf(exe, sizeof(exe), "%s\\test_ide_%u.exe", dir, (unsigned)time(NULL));
    char *diag = NULL;
    int rc = cosmic_ide_build_exe_file(g_main, 2, 0, exe, &diag);
    if (rc != 0) {
        fprintf(stderr, "AOT build diagnostic: %s\n", diag ? diag : "(null)");
    }
    CHECK(rc == 0);
    CHECK(diag && strcmp(diag, "{\"diagnostics\":[]}") == 0);
    FILE *f = fopen(exe, "rb");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fclose(f);
        CHECK(n > 4096);
    }
    remove(exe);
    cosmic_ide_free(diag);
#endif
}

int main(void) {
    make_paths();
    write_sources();
    CHECK(cosmic_ide_abi_version() == COSMIC_IDE_ABI_VERSION);
    test_compile_and_maps();
    test_error_mapping_and_check();
    test_preprocess();
    test_build_exe();
    cleanup_sources();
    if (failures == 0) printf("test_ide_abi: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
