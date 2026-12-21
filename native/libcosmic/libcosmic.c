#define COSMIC_IDE_BUILD
#include "front.h"
#include "cosmic/ide.h"
#include "vm.h"
#include "x64_codegen.h"
#include <stdio.h>

/* C ABI for the IDE (P/Invoke) and plugins.
 * All returned strings must be released with cosmic_str_free() / cosmic_ide_free(). */

COSMIC_IDE_API void cosmic_str_free(char *p) { free(p); }

COSMIC_IDE_API const char *cosmic_version_string(void) { return "cosmic 6.0.0 (Nyx)"; }

static char *json_escape_dup(const char *s) {
    StrBuf sb; sb_init(&sb);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"': sb_adds(&sb, "\\\""); break;
            case '\\': sb_adds(&sb, "\\\\"); break;
            case '\n': sb_adds(&sb, "\\n"); break;
            case '\r': sb_adds(&sb, "\\r"); break;
            case '\t': sb_adds(&sb, "\\t"); break;
            default:
                if (*p < 0x20) sb_addf(&sb, "\\u%04x", *p);
                else sb_addc(&sb, (char)*p);
        }
    }
    return sb_detach(&sb);
}

static char *json_diag_doc(const FrontDiag *diag, const char *fallback_file) {
    if (!diag || !diag->message) return xstrdup("{\"diagnostics\":[]}");
    char *msg = json_escape_dup(diag->message);
    char *file = json_escape_dup(diag->file ? diag->file : (fallback_file ? fallback_file : ""));
    StrBuf sb; sb_init(&sb);
    sb_addf(&sb,
            "{\"diagnostics\":[{\"file\":\"%s\",\"line\":%d,\"column\":1,\"severity\":\"error\",\"message\":\"%s\"}]}",
            file, diag->line > 0 ? diag->line : 1, msg);
    free(msg);
    free(file);
    return sb_detach(&sb);
}

static char *json_line_map_doc(const FrontLineMap *map) {
    StrBuf sb; sb_init(&sb);
    sb_addc(&sb, '[');
    if (map) {
        for (int i = 0; i < map->n; i++) {
            if (i) sb_addc(&sb, ',');
            char *file = json_escape_dup(map->v[i].file ? map->v[i].file : "");
            sb_addf(&sb, "{\"gen\":%d,\"file\":\"%s\",\"line\":%d}", i + 1, file, map->v[i].line);
            free(file);
        }
    }
    sb_addc(&sb, ']');
    return sb_detach(&sb);
}

static void ide_save_opts(int *opt, int *strict, int *host) {
    *opt = cosmic_compile_opt_level();
    *strict = cosmic_compile_strict();
    *host = cosmic_compile_host_target();
}
static void ide_restore_opts(int opt, int strict, int host) {
    cosmic_compile_set_opt_level(opt);
    cosmic_compile_set_strict(strict);
    cosmic_compile_set_host_target(host);
}

/* Returns 0 when there are no diagnostics; writes a JSON document to *out (malloc'd). */
COSMIC_IDE_API int cosmic_check_file(const char *path, char **out_json) {
    FrontDiag diag = { 0, NULL, NULL };
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc = cosmic_compile_path(path, &bytes, &len, &diag);
    if (out_json) {
        if (rc != 0) {
            char *msg = json_escape_dup(diag.message ? diag.message : "error");
            StrBuf sb; sb_init(&sb);
            sb_addf(&sb, "{\"diagnostics\":[{\"line\":%d,\"message\":\"%s\",\"severity\":\"error\"}]}",
                    diag.line ? diag.line : 1, msg);
            free(msg);
            *out_json = sb_detach(&sb);
        } else {
            *out_json = xstrdup("{\"diagnostics\":[]}");
        }
    }
    free(bytes);
    front_diag_free(&diag);
    return rc == 0 ? 0 : 1;
}

/* Compile a source file to bytecode bytes. Returns 0 on success. */
COSMIC_IDE_API int cosmic_compile_file(const char *path, unsigned char **out_bytes, size_t *out_len,
                                       int *err_line, char **err_message) {
    FrontDiag diag = { 0, NULL, NULL };
    int rc = cosmic_compile_path(path, out_bytes, out_len, &diag);
    if (rc != 0) {
        if (err_line) *err_line = diag.line;
        if (err_message) *err_message = xstrdup(diag.message ? diag.message : "error");
    }
    front_diag_free(&diag);
    return rc;
}

/* Run a .cos or .cbc file on the VM. Returns 0 on success, writes process exit code. */
COSMIC_IDE_API int cosmic_vm_run_file(const char *path, int *exit_code, char **err_message) {
    size_t len = 0;
    char *data = read_file_text(path, &len);
    if (!data) { if (err_message) *err_message = xstrdup("cannot read file"); return 1; }
    size_t n = strlen(path);
    int is_cbc = n > 4 && str_ieq(path + n - 4, ".cbc");
    unsigned char *compiled = NULL;
    size_t compiled_len = 0;
    const unsigned char *code = (const unsigned char *)data;
    size_t code_len = len;
    if (!is_cbc) {
        FrontDiag diag = { 0, NULL, NULL };
        if (cosmic_compile_path(path, &compiled, &compiled_len, &diag) != 0) {
            if (err_message) *err_message = xstrdup(diag.message ? diag.message : "compile error");
            front_diag_free(&diag);
            free(data);
            return 1;
        }
        front_diag_free(&diag);
        code = compiled;
        code_len = compiled_len;
    }
    char *err = NULL;
    Vm *vm = vm_load(code, code_len, &err);
    if (!vm) {
        if (err_message) *err_message = xstrdup(err ? err : "invalid bytecode");
        free(err); free(data);
        return 1;
    }
    int ec = 0;
    int rc = vm_run(vm, &ec, &err);
    if (rc != 0) {
        if (err_message) *err_message = xstrdup(err ? err : "runtime error");
        free(err);
        free(data);
        return 1;
    }
    if (exit_code) *exit_code = ec;
    free(data);
    return 0;
}

/* ============================================================
 * v15/IDE full-chain C ABI (options + mapped diagnostics + line maps)
 * ============================================================ */

COSMIC_IDE_API int cosmic_ide_abi_version(void) { return COSMIC_IDE_ABI_VERSION; }

COSMIC_IDE_API void cosmic_ide_free(void *ptr) { free(ptr); }

COSMIC_IDE_API int cosmic_ide_compile_file(
    const char *path, int opt_level, int strict, int host_target,
    unsigned char **out_bytes, size_t *out_len,
    char **out_line_map_json, char **out_diag_json) {
    if (out_bytes) *out_bytes = NULL;
    if (out_len) *out_len = 0;
    if (out_line_map_json) *out_line_map_json = NULL;
    if (out_diag_json) *out_diag_json = NULL;
    if (!path || !out_bytes || !out_len) return COSMIC_IDE_ERR_INVALID_ARG;
    if (opt_level < 0 || opt_level > 2 || (strict != 0 && strict != 1) ||
        (host_target != 0 && host_target != 1)) return COSMIC_IDE_ERR_INVALID_ARG;

    int prev_opt, prev_strict, prev_host;
    ide_save_opts(&prev_opt, &prev_strict, &prev_host);
    cosmic_compile_set_opt_level(opt_level);
    cosmic_compile_set_strict(strict);
    cosmic_compile_set_host_target(host_target);

    FrontDiag diag = { 0, NULL, NULL };
    FrontLineMap map = { NULL, 0, 0 };
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc = cosmic_compile_path_mapped(path, &bytes, &len, &diag, &map);
    ide_restore_opts(prev_opt, prev_strict, prev_host);

    if (rc == 0) {
        *out_bytes = bytes;
        *out_len = len;
        if (out_line_map_json) *out_line_map_json = json_line_map_doc(&map);
        if (out_diag_json) *out_diag_json = xstrdup("{\"diagnostics\":[]}");
        front_line_map_free(&map);
        front_diag_free(&diag);
        return 0;
    }
    if (!diag.message) front_diag_set(&diag, 1, "compile error");
    if (out_diag_json) *out_diag_json = json_diag_doc(&diag, path);
    front_line_map_free(&map);
    free(bytes);
    front_diag_free(&diag);
    return 1;
}

COSMIC_IDE_API int cosmic_ide_check_file(
    const char *path, int opt_level, int strict, char **out_diag_json) {
    if (out_diag_json) *out_diag_json = NULL;
    if (!path || !out_diag_json) return COSMIC_IDE_ERR_INVALID_ARG;
    if (opt_level < 0 || opt_level > 2 || (strict != 0 && strict != 1)) return COSMIC_IDE_ERR_INVALID_ARG;

    int prev_opt, prev_strict, prev_host;
    ide_save_opts(&prev_opt, &prev_strict, &prev_host);
    cosmic_compile_set_opt_level(opt_level);
    cosmic_compile_set_strict(strict);

    FrontDiag diag = { 0, NULL, NULL };
    FrontLineMap map = { NULL, 0, 0 };
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc = cosmic_compile_path_mapped(path, &bytes, &len, &diag, &map);
    ide_restore_opts(prev_opt, prev_strict, prev_host);

    if (rc == 0) {
        *out_diag_json = xstrdup("{\"diagnostics\":[]}");
    } else {
        if (!diag.message) front_diag_set(&diag, 1, "compile error");
        *out_diag_json = json_diag_doc(&diag, path);
    }
    front_line_map_free(&map);
    free(bytes);
    front_diag_free(&diag);
    return rc == 0 ? 0 : 1;
}

COSMIC_IDE_API int cosmic_ide_preprocess_file(
    const char *path, char **out_text, char **out_line_map_json, char **out_diag_json) {
    if (out_text) *out_text = NULL;
    if (out_line_map_json) *out_line_map_json = NULL;
    if (out_diag_json) *out_diag_json = NULL;
    if (!path || !out_text || !out_line_map_json || !out_diag_json) return COSMIC_IDE_ERR_INVALID_ARG;

    FrontDiag diag = { 0, NULL, NULL };
    FrontLineMap loaded_map = { NULL, 0, 0 };
    FrontLineMap expanded_map = { NULL, 0, 0 };
    char *loaded = front_load_source_mapped(path, &diag, &loaded_map);
    char *expanded = NULL;
    if (loaded) expanded = front_expand_hop_mapped(loaded, &diag, &loaded_map, &expanded_map);
    free(loaded);
    front_line_map_free(&loaded_map);

    if (!expanded) {
        if (!diag.message) front_diag_set(&diag, 1, "preprocess error");
        *out_diag_json = json_diag_doc(&diag, path);
        front_line_map_free(&expanded_map);
        front_diag_free(&diag);
        return 1;
    }
    *out_text = expanded;
    *out_line_map_json = json_line_map_doc(&expanded_map);
    *out_diag_json = xstrdup("{\"diagnostics\":[]}");
    front_line_map_free(&expanded_map);
    front_diag_free(&diag);
    return 0;
}

COSMIC_IDE_API int cosmic_ide_build_exe_file(
    const char *path, int opt_level, int strict, const char *out_path,
    char **out_diag_json) {
    if (out_diag_json) *out_diag_json = NULL;
    if (!path || !out_path || !out_diag_json) return COSMIC_IDE_ERR_INVALID_ARG;
    if (opt_level < 0 || opt_level > 2 || (strict != 0 && strict != 1)) return COSMIC_IDE_ERR_INVALID_ARG;

    int prev_opt, prev_strict, prev_host;
    ide_save_opts(&prev_opt, &prev_strict, &prev_host);
    cosmic_compile_set_opt_level(opt_level);
    cosmic_compile_set_strict(strict);

    FrontDiag diag = { 0, NULL, NULL };
    FrontLineMap map = { NULL, 0, 0 };
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc = cosmic_compile_path_mapped(path, &bytes, &len, &diag, &map);
    ide_restore_opts(prev_opt, prev_strict, prev_host);
    if (rc != 0) {
        if (!diag.message) front_diag_set(&diag, 1, "compile error");
        *out_diag_json = json_diag_doc(&diag, path);
        front_line_map_free(&map);
        free(bytes);
        front_diag_free(&diag);
        return 1;
    }

    AotError aot = { NULL, 0 };
    int arc = x64_aot_compile(bytes, len, out_path, &aot);
    if (arc != 0) {
        FrontDiag ad = { 0, NULL, NULL };
        const char *of = NULL;
        int ol = aot.line;
        if (aot.line > 0) front_line_map_resolve(&map, aot.line, &of, &ol);
        ad.line = ol > 0 ? ol : 1;
        if (of) ad.file = xstrdup(of);
        ad.message = xstrdup(aot.message ? aot.message : "x64 backend failed");
        *out_diag_json = json_diag_doc(&ad, path);
        front_diag_free(&ad);
        aot_error_free(&aot);
        front_line_map_free(&map);
        free(bytes);
        front_diag_free(&diag);
        return 1;
    }
    aot_error_free(&aot);
    *out_diag_json = xstrdup("{\"diagnostics\":[]}");
    front_line_map_free(&map);
    free(bytes);
    front_diag_free(&diag);
    return 0;
}
