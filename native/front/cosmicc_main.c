#include "front.h"
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static double wall_ms(void) {
#ifdef _WIN32
    return (double)GetTickCount64();
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}

static void print_usage(FILE *out) {
    fputs(
        "usage: cosmicc <source.cos> [-o output.cbc] [--check] [--json]\n"
        "                [-O0|-O1|-O2|-O3|--opt=N] [--target portable|host] [--strict] [--tolerant]\n"
        "\n"
        "Compile Cosmic ASM source to CBC2 bytecode (hybrid stack + frame slots).\n"
        "  -o, --output PATH   write bytecode to PATH (default: <source>.cbc)\n"
        "  --check             only parse/validate, emit diagnostics\n"
        "  --json              with --check, report diagnostics as JSON\n"
        "  --strict            enable strict mode (rejects unsafe/empty-value syntax)\n"
        "  --tolerant          enable tolerant mode (warnings + fallback values)\n"
        "  --emit-pre          print include-expanded + HOP-expanded source\n"
        "  --stats             print per-phase timings to stderr\n"
        "  -O0|-O1|-O2|-O3|--opt=N optimisation level (default: -O0, byte-identical to stage0)\n"
        "  -O                  same as -O1\n"
        "  --target portable|host  bytecode target (default: portable, runs on every platform)\n"
        "  --cpu auto|v1|v1b|v2|v2a|v2b  CosmicCPU tier hint written to the CBC header\n", out);
}

static void json_escape(const char *s) {
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (*p < 0x20) printf("\\u%04x", *p);
                else putchar(*p);
        }
    }
    putchar('"');
}

int main(int argc, char **argv) {
    const char *source = NULL;
    const char *output = NULL;
    int check = 0;
    int json = 0;
    int emit_pre = 0;
    int show_stats = 0;
    int strict = 0;
    int tolerant = 0;
    const char *target = NULL;
    const char *cpu = NULL;
    int opt = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { print_usage(stdout); return 0; }
        else if (strcmp(argv[i], "--check") == 0) check = 1;
        else if (strcmp(argv[i], "--json") == 0) json = 1;
        else if (strcmp(argv[i], "--strict") == 0) strict = 1;
        else if (strcmp(argv[i], "--tolerant") == 0) tolerant = 1;
        else if (strcmp(argv[i], "--emit-pre") == 0) emit_pre = 1;
        else if (strcmp(argv[i], "--stats") == 0) show_stats = 1;
        else if (strcmp(argv[i], "-O") == 0) opt = 1;
        else if (strcmp(argv[i], "-O0") == 0) opt = 0;
        else if (strcmp(argv[i], "-O1") == 0) opt = 1;
        else if (strcmp(argv[i], "-O2") == 0) opt = 2;
        else if (strcmp(argv[i], "-O3") == 0) opt = 3;
        else if (strncmp(argv[i], "--opt=", 6) == 0) {
            const char *v = argv[i] + 6;
            if (strcmp(v, "0") == 0) opt = 0;
            else if (strcmp(v, "1") == 0) opt = 1;
            else if (strcmp(v, "2") == 0) opt = 2;
            else if (strcmp(v, "3") == 0) opt = 3;
            else { fprintf(stderr, "cosmicc: unknown optimisation level '%s'\n", argv[i]); return 2; }
        }
        else if (strncmp(argv[i], "-O", 2) == 0) {
            fprintf(stderr, "cosmicc: unknown optimisation level '%s'\n", argv[i]);
            return 2;
        }
        else if (strncmp(argv[i], "--target=", 9) == 0) target = argv[i] + 9;
        else if (strncmp(argv[i], "--cpu=", 6) == 0) cpu = argv[i] + 6;
        else if (strcmp(argv[i], "--cpu") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmicc: missing value for --cpu\n"); return 2; }
            cpu = argv[++i];
        }
        else if (strcmp(argv[i], "--target") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmicc: missing value for --target\n"); return 2; }
            target = argv[++i];
        }
        else if (strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--output") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmicc: missing value for %s\n", argv[i]); return 2; }
            output = argv[++i];
        }
        else if (argv[i][0] == '-' && argv[i][1] != 0) {
            fprintf(stderr, "cosmicc: unknown option '%s'\n", argv[i]);
            print_usage(stderr);
            return 2;
        }
        else if (!source) source = argv[i];
        else { fprintf(stderr, "cosmicc: too many input files\n"); return 2; }
    }
    if (!source) { print_usage(stderr); return 2; }
    cosmic_compile_set_opt_level(opt);
    cosmic_compile_set_strict(strict);
    cosmic_compile_set_tolerant(tolerant);
    if (target) {
        if (strcmp(target, "host") == 0) cosmic_compile_set_host_target(1);
        else if (strcmp(target, "portable") == 0) cosmic_compile_set_host_target(0);
        else { fprintf(stderr, "cosmicc: unknown --target '%s' (expected portable or host)\n", target); return 2; }
    }
    if (cpu) {
        int tier = cosmic_cpu_parse(cpu);
        if (tier < 0) {
            if (strcmp(cpu, "v3") == 0)
                fprintf(stderr, "cosmicc: CPU tier 'v3' (AVX-512) is undefined in this build\n");
            else
                fprintf(stderr, "cosmicc: unknown CPU tier '%s' (expected auto, v1, v1b, v2, v2a)\n", cpu);
            return 2;
        }
        cosmic_compile_set_cpu_tier(tier);
    }

    FrontDiag diag = { 0, NULL, NULL };
    if (emit_pre) {
        char *loaded = front_load_source(source, &diag);
        if (!loaded) {
            fprintf(stderr, "error: %s\n  --> %s:%d\n", diag.message ? diag.message : "error", source, diag.line ? diag.line : 1);
            front_diag_free(&diag);
            return 1;
        }
        char *expanded = front_expand_hop(loaded, &diag);
        free(loaded);
        if (!expanded) {
            fprintf(stderr, "error: %s\n  --> %s:%d\n", diag.message ? diag.message : "error", source, diag.line ? diag.line : 1);
            front_diag_free(&diag);
            return 1;
        }
        fputs(expanded, stdout);
        free(expanded);
        front_diag_free(&diag);
        return 0;
    }
    unsigned char *bytes = NULL;
    size_t len = 0;
    int rc;
    double t_start = wall_ms();
    double t_load = 0, t_pre = 0, t_comp = 0, t_write = 0, t_total = 0;
    /* v14: load/expand separately so --stats can report preprocess vs compile */
    char *loaded = front_load_source(source, &diag);
    if (!loaded) {
        if (check && json) {
            fputs("{\"diagnostics\":[{\"line\":", stdout);
            printf("%d,\"message\":", diag.line ? diag.line : 1);
            json_escape(diag.message ? diag.message : "error");
            fputs(",\"severity\":\"error\"}]}\n", stdout);
        } else {
            fprintf(stderr, "error: %s\n  --> %s:%d\n", diag.message ? diag.message : "error", source, diag.line ? diag.line : 1);
        }
        front_diag_free(&diag);
        return 1;
    }
    double t1 = wall_ms(); t_load = t1 - t_start;
    char *expanded = front_expand_hop(loaded, &diag);
    free(loaded);
    if (!expanded) {
        if (check && json) {
            fputs("{\"diagnostics\":[{\"line\":", stdout);
            printf("%d,\"message\":", diag.line ? diag.line : 1);
            json_escape(diag.message ? diag.message : "error");
            fputs(",\"severity\":\"error\"}]}\n", stdout);
        } else {
            fprintf(stderr, "error: %s\n  --> %s:%d\n", diag.message ? diag.message : "error", source, diag.line ? diag.line : 1);
        }
        front_diag_free(&diag);
        return 1;
    }
    double t2 = wall_ms(); t_pre = t2 - t1;
    rc = cosmic_compile_source(expanded, source, &bytes, &len, &diag);
    double t3 = wall_ms(); t_comp = t3 - t2;
    free(expanded);
    if (rc != 0) {
        if (check && json) {
            fputs("{\"diagnostics\":[{\"line\":", stdout);
            printf("%d,\"message\":", diag.line ? diag.line : 1);
            json_escape(diag.message ? diag.message : "error");
            fputs(",\"severity\":\"error\"}]}\n", stdout);
        } else {
            fprintf(stderr, "error: %s\n  --> %s:%d\n", diag.message ? diag.message : "error", source, diag.line ? diag.line : 1);
        }
        front_diag_free(&diag);
        if (show_stats) fprintf(stderr, "[stats] total: %.0f ms\n", wall_ms() - t_start);
        return 1;
    }
    double opt_ms = cosmic_compile_last_opt_ms();
    double ser_ms = cosmic_compile_last_serialize_ms();
    double pure_compile = t_comp - opt_ms - ser_ms;
    if (pure_compile < 0) pure_compile = 0;
    if (check) {
        if (json) fputs("{\"diagnostics\":[]}\n", stdout);
        if (show_stats) {
            fprintf(stderr, "[stats] preprocess: %.0f ms\n[stats] compile: %.0f ms\n[stats] optimize: %.0f ms\n[stats] serialize: %.0f ms\n[stats] write: 0 ms\n[stats] total: %.0f ms\n",
                    t_load + t_pre, pure_compile, opt_ms, ser_ms, wall_ms() - t_start);
        }
        free(bytes);
        return 0;
    }
    char *default_out = NULL;
    if (!output) {
        size_t n = strlen(source);
        default_out = xmalloc(n + 8);
        sprintf(default_out, "%s.cbc", source);
        output = default_out;
    }
    double tw0 = wall_ms();
    if (write_file_text(output, (const char *)bytes, len) != 0) {
        fprintf(stderr, "cosmicc: cannot write %s\n", output);
        free(bytes); free(default_out); front_diag_free(&diag);
        return 1;
    }
    t_write = wall_ms() - tw0;
    t_total = wall_ms() - t_start;
    if (show_stats) {
        fprintf(stderr, "[stats] preprocess: %.0f ms\n[stats] compile: %.0f ms\n[stats] optimize: %.0f ms\n[stats] serialize: %.0f ms\n[stats] write: %.0f ms\n[stats] total: %.0f ms\n",
                t_load + t_pre, pure_compile, opt_ms, ser_ms, t_write, t_total);
    }
    fprintf(stderr, "Generated bytecode: %s (%zu bytes)\n", output, len);
    free(bytes); free(default_out); front_diag_free(&diag);
    return 0;
}
