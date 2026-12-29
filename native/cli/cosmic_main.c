#include "front.h"
#include "vm.h"
#include "cpu.h"
#include "cbc.h"
#include "cosp.h"
#include "disasm.h"
#include "x64_codegen.h"
#include "jit.h"
#include "boot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

/* v14 Nyx: native cosmic CLI (no REPL/TUI). Commands are documented in the
 * table below; every command supports `-h/--help` and `cosmic help <cmd>`. */

static int g_jit = 1;
static int g_strict = 0;
static int g_tolerant = 0;
static int g_no_warnings = 0;
static int g_jit_threshold = 200;
static int g_jit_stats = 0;
/* v18.1: CPU tier target (0 = auto -> host tier; 1..4 = v1..v2a). */
static int g_cpu_tier = 0;
static int g_no_cache = 0;
static int g_no_color = 0;
/* v12.2: program arguments (`cosmic run prog.cbc a b` -> args_count()/args_at(i)) */
static int g_prog_argc;
static char **g_prog_argv;

static void configure_jit(Vm *vm) {
    vm_jit_configure(vm, g_jit, g_jit_threshold, g_jit_stats);
    if (g_cpu_tier > 0) vm_set_cpu_tier(vm, g_cpu_tier);
}

static void apply_load_warning_options(void) {
    if (!g_no_warnings) return;
#ifdef _WIN32
    _putenv_s("COSMIC_NO_DEPRECATION", "1");
#else
    setenv("COSMIC_NO_DEPRECATION", "1", 1);
#endif
}

static int apply_runtime_modes(Vm *vm) {
    if ((vm->strict || g_strict) && (vm->tolerant || g_tolerant)) {
        fprintf(stderr, "cosmic: strict and tolerant are mutually exclusive\n");
        return -1;
    }
    if (g_strict) vm_set_strict(vm, 1);
    if (g_tolerant) vm_set_tolerant(vm, 1);
    if (g_no_warnings) vm_set_no_warnings(vm, 1);
    return 0;
}

/* Parse --cpu=<tier> / --cpu <tier>.  Returns 0 ok, -1 unknown, -2 v3 undefined. */
static int parse_cpu_flag(const char *value, int *tier_out) {
    if (strcmp(value, "v3") == 0) return -2;
    int tier = cosmic_cpu_parse(value);
    if (tier < 0) return -1;
    *tier_out = tier;
    return 0;
}

#define COSMIC_VERSION "6.8.9"
#define COSMIC_CODENAME "Flandre"

/* ---------- terminal colours (TTY only, disabled by --no-color or NO_COLOR) ---------- */
static int stream_is_tty(FILE *f) {
#ifdef _WIN32
    return _isatty(_fileno(f));
#else
    return isatty(fileno(f));
#endif
}
static void stream_enable_vt(FILE *f) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    DWORD mode = 0;
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
    (void)f;
#endif
}
static int color_on(FILE *f) {
    if (g_no_color || getenv("NO_COLOR")) return 0;
    if (!stream_is_tty(f)) return 0;
    stream_enable_vt(f);
    return 1;
}
#define C_BOLD "\x1b[1m"
#define C_RED "\x1b[31m"
#define C_RESET "\x1b[0m"

/* ---------- command table / help ---------- */
typedef struct { const char *name; const char *summary; } CmdInfo;
static const CmdInfo COMMANDS[] = {
    { "run",     "compile (if needed) and run a .cos or .cbc program" },
    { "build",   "compile a .cos source to bytecode or a native x64 executable" },
    { "convert", "migrate legacy CBC1 bytecode to CBC2" },
    { "check",   "parse and validate a source file, print diagnostics" },
    { "dump",    "disassemble CBC2 bytecode (or a .cos source)" },
    { "vm",      "run a compiled .cbc file directly (alias of run)" },
    { "version", "print version information (use --json for machine output)" },
    { "cpu",     "detect and print the CosmicCPU tier and instruction-set capabilities" },
    { "help",    "show the command list or help for one command" },
    { "pkg",     "package manager commands (cosp)" },
    { "init",    "package manager: initialize a project in the current directory" },
    { "new",     "package manager: create a new project" },
    { "add",     "package manager: add a dependency" },
    { "remove",  "package manager: remove a dependency" },
    { "install", "package manager: install dependencies" },
    { "index",   "package manager: list packages in an index" },
    { "registry","package manager: manage index registries" },
    { "test",    "package manager: run the project test suite" },
    { NULL, NULL }
};

static int is_known_command(const char *name) {
    for (int i = 0; COMMANDS[i].name; i++)
        if (strcmp(COMMANDS[i].name, name) == 0) return 1;
    return 0;
}

static void print_short_usage(FILE *out) {
    fputs("usage: cosmic <command> [options] [args...]\n"
          "\n"
          "commands:\n", out);
    for (int i = 0; COMMANDS[i].name; i++)
        fprintf(out, "  %-9s %s\n", COMMANDS[i].name, COMMANDS[i].summary);
    fputs("\nRun 'cosmic help' or 'cosmic help <command>' for details.\n", out);
}

static void print_global_help(FILE *out) {
    print_short_usage(out);
    fputs("\n"
          "Global options:\n"
          "  -h, --help     show this help (or help for one command after a command name)\n"
          "  -V, --version  print the version\n"
          "  --no-color     disable ANSI colour (also honoured via the NO_COLOR environment variable)\n"
          "  --boot-trace   print in-process startup timings to stderr\n"
          "\n"
          "Compiler options (run, build, dump):\n"
          "  -O0 | -O1 | -O2 | -O3 | -O | --opt=N   optimisation level (see 'cosmic help build')\n"
          "  --cpu auto|v1|v1b|v2|v2a|v2b               CosmicCPU tier (SSE2 .. AVX2+FMA3+AES-NI; v3 undefined)\n"
          "  --tolerant                              warning + fallback runtime mode\n"
          "  --no-warnings                           suppress runtime warnings\n"
          "\n"
          "Examples:\n"
          "  cosmic run examples/demo.cos\n"
          "  cosmic run examples/demo.cos -- arg1 arg2\n"
          "  cosmic build examples/fibonacci.cos -o fib.cbc\n"
          "  cosmic build examples/fibonacci.cos --x64 -o fib.exe\n"
          "  cosmic check examples/demo.cos\n"
          "  cosmic dump examples/demo.cbc\n"
          "  cosmic version --json\n", out);
}

static void print_cmd_help(const char *name, FILE *out) {
    if (strcmp(name, "run") == 0) {
        fputs("usage: cosmic run <file.cos|file.cbc> [options] [--] [program-args...]\n"
              "\n"
              "Compile a .cos source (default -O2) and run it on the CBC2 VM with the\n"
              "hybrid loop JIT, or run an existing .cbc file directly.\n"
              "\n"
              "Options:\n"
              "  -O0|-O1|-O2|-O3|-O|--opt=N   optimisation level for .cos sources (default -O2)\n"
              "  --cpu auto|v1|v1b|v2|v2a|v2b  JIT codegen target (default auto = host, capped at v2b)\n"
              "  --no-jit                 disable the loop JIT\n"
              "  --jit                    enable the loop JIT (default)\n"
              "  --jit-threshold N        loop back-edges before compiling (default 200)\n"
              "  --jit-stats              print JIT statistics to stderr at exit\n"
              "  --no-cache               ignore the compiled-bytecode cache\n"
              "  --strict                 enable strict mode (rejects unsafe/empty-value syntax)\n"
              "  --tolerant               enable tolerant mode (warnings + fallback values)\n"
              "  --no-warnings            suppress runtime warnings (tolerant warnings stay counted)\n"
              "  --boot-trace             print in-process startup timings to stderr\n"
              "  --no-external-commands   reject bash statements\n"
              "  --no-input               reject ask statements\n"
              "  --max-loop-iterations N  safety limit for loops/blocks\n"
              "  --no-color               disable ANSI colour\n"
              "  -h, --help               show this help\n"
              "\n"
              "Arguments after the file (or after `--`) are visible to the program through\n"
              "args_count() / args_at(i). -O is rejected for .cbc input.\n"
              "\n"
              "Exit status: the program's exit code, 1 on compile/runtime/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "build") == 0) {
        fputs("usage: cosmic build <file.cos|file.cbc> [options]\n"
              "\n"
              "Compile a .cos source to portable CBC2 bytecode (default), or to a native\n"
              "x86-64 executable with --x64. A .cbc input can be re-used with --x64.\n"
              "\n"
              "Options:\n"
              "  -o, --output PATH        output path (default: <source>.cbc or <source>.exe)\n"
              "  -O0|-O1|-O2|-O3|-O|--opt=N   optimisation level (default -O2; -O0 disables)\n"
              "  --x64, --native          emit a native executable (win-x64 PE, or ELF on Linux)\n"
              "  --dll                    emit a win-x64 DLL from #export declarations\n"
              "                           (implies --x64; .cos sources only)\n"
              "  --target portable|host   bytecode target header (default portable)\n"
              "  --cpu auto|v1|v1b|v2|v2a|v2b  CosmicCPU tier hint (AOT emits v1 baseline + tier loop)\n"
              "  --strict                 enable strict mode (rejects unsafe/empty-value syntax)\n"
              "  --tolerant               enable tolerant mode (warnings + fallback values)\n"
              "  -q, --quiet              suppress the success summary (errors still print)\n"
              "  --no-color               disable ANSI colour\n"
              "  -h, --help               show this help\n"
              "\n"
              "Exit status: 0 on success, 1 on compile/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "convert") == 0) {
        fputs("usage: cosmic convert <in.cbc> -o <out.cbc> [options]\n"
              "\n"
              "Migrate a legacy CBC1 bytecode file to CBC2. A CBC2 input is verified and copied.\n"
              "\n"
              "Options:\n"
              "  -o, --output PATH   output .cbc path (required)\n"
              "  -q, --quiet         suppress the success summary\n"
              "  -h, --help          show this help\n"
              "\n"
              "Exit status: 0 on success, 1 on read/convert/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "check") == 0) {
        fputs("usage: cosmic check <file.cos> [--json] [options]\n"
              "\n"
              "Parse and validate a source file. On error the text form prints the message,\n"
              "location, source line and a caret; --json emits {\"diagnostics\":[...]} on stdout.\n"
              "\n"
              "Options:\n"
              "  --json        report diagnostics as JSON on stdout\n"
              "  --strict      enable strict mode (rejects unsafe/empty-value syntax)\n"
              "  --tolerant    enable tolerant mode (warnings + fallback values)\n"
              "  --no-color    disable ANSI colour\n"
              "  -h, --help    show this help\n"
              "\n"
              "Exit status: 0 valid, 1 diagnostics/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "dump") == 0) {
        fputs("usage: cosmic dump <file.cbc|file.cos> [options]\n"
              "\n"
              "Disassemble CBC2 bytecode (CBC1 ESU legacy files are also readable). A .cos\n"
              "input is compiled first (default -O0 so the raw compiler output is shown; pass\n"
              "-O2 to inspect optimised bytecode).\n"
              "\n"
              "Options:\n"
              "  -O0|-O1|-O2|-O3|-O|--opt=N   optimisation level for .cos input (default -O0)\n"
              "  --types                  also print the CBC2 TYPES (TYP1) summary\n"
              "  --no-color               disable ANSI colour\n"
              "  -h, --help               show this help\n"
              "\n"
              "Exit status: 0 on success, 1 on compile/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "vm") == 0) {
        fputs("usage: cosmic vm <file.cbc> [options] [-- program-args...]\n"
              "\n"
              "Run a compiled .cbc file directly; same options and argument rules as `cosmic run`.\n"
              "Exit status: the program's exit code, 1 on runtime/IO failure, 2 on usage errors.\n", out);
    } else if (strcmp(name, "version") == 0) {
        fputs("usage: cosmic version [--json]\n"
              "\n"
              "Print `cosmic <version> (<codename>)` and a capability line; --json prints a\n"
              "JSON object with name/version/codename/backend/features/cpu.\n"
              "\n"
              "Exit status: 0.\n", out);
    } else if (strcmp(name, "cpu") == 0) {
        fputs("usage: cosmic cpu [--json]\n"
              "\n"
              "Detect the host CPU instruction-set capabilities and print the CosmicCPU tier:\n"
              "  v1  SSE2 (x86-64 baseline)     v1b SSE4 (SSE4.1/4.2 + POPCNT)\n"
              "  v2  AVX2                       v2a AVX2 + FMA3\n"
              "  v2b v2a + AES-NI + PCLMULQDQ (crypto/constant-time kernels)\n"
              "  v3  AVX-512: undefined in this build (only detected informationally)\n"
              "\n"
              "--json prints detected tier, capability names and the available tiers.\n"
              "Exit status: 0.\n", out);
    } else if (strcmp(name, "help") == 0) {
        fputs("usage: cosmic help [command]\n"
              "\n"
              "Without a command print the command list; with a command print that command's help.\n"
              "`cosmic help pkg` prints the package manager help.\n"
              "\n"
              "Exit status: 0, or 2 for an unknown command.\n", out);
    } else if (strcmp(name, "pkg") == 0 || strcmp(name, "init") == 0 || strcmp(name, "new") == 0 ||
               strcmp(name, "add") == 0 || strcmp(name, "remove") == 0 || strcmp(name, "install") == 0 ||
               strcmp(name, "index") == 0 || strcmp(name, "registry") == 0 || strcmp(name, "test") == 0) {
        /* package manager commands delegate to cosp's own help */
        char *args[2];
        args[0] = (char *)"--help";
        args[1] = NULL;
        (void)cosp_main(1, args, "cosmic");
    } else {
        fprintf(out, "cosmic: unknown command '%s'\n", name);
    }
}

/* ---------- diagnostics / JSON helpers ---------- */
static void json_write_escaped(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            case '\b': fputs("\\b", out); break;
            case '\f': fputs("\\f", out); break;
            default:
                if (*p < 0x20) fprintf(out, "\\u%04x", *p);
                else fputc(*p, out);
        }
    }
    fputc('"', out);
}

/* Print `error: msg / --> file:line / source line / caret` to stderr. */
static void print_text_diag(FILE *out, const char *file, int line, const char *msg) {
    int clr = color_on(out);
    fprintf(out, "%s%serror:%s %s\n", clr ? C_BOLD : "", clr ? C_RED : "", clr ? C_RESET : "",
            msg ? msg : "error");
    fprintf(out, "  --> %s:%d\n", file, line > 0 ? line : 1);
    FILE *f = fopen(file, "rb");
    if (!f) return;
    char buf[4096];
    int cur = 0;
    int found = 0;
    while (fgets(buf, sizeof(buf), f)) {
        cur++;
        if (cur == (line > 0 ? line : 1)) { found = 1; break; }
    }
    fclose(f);
    if (!found) return;
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    char lnbuf[32];
    int digits = snprintf(lnbuf, sizeof(lnbuf), "%d", line > 0 ? line : 1);
    fprintf(out, "%*s |\n", digits, "");
    fprintf(out, "%s | %s\n", lnbuf, buf);
    size_t col = 0;
    while (buf[col] == ' ' || buf[col] == '\t') col++;
    fprintf(out, "%*s | %*s^\n", digits, "", (int)col, "");
}

static int print_error_result(FILE *out, const char *file, int line, const char *msg) {
    fputs("{\"diagnostics\":[{\"file\":", out);
    json_write_escaped(out, file ? file : "");
    fprintf(out, ",\"line\":%d,\"message\":", line > 0 ? line : 1);
    json_write_escaped(out, msg ? msg : "error");
    fputs(",\"severity\":\"error\"}]}\n", out);
    return 1;
}

static int usage_error(const char *cmd, const char *opt, const char *detail) {
    fprintf(stderr, "cosmic %s: %s '%s'\n", cmd, detail, opt);
    fprintf(stderr, "hint: run 'cosmic %s --help'\n", cmd);
    return 2;
}

/* v14: parse -O / -O0 / -O1 / -O2 / --opt=N. 1 valid, -1 invalid, 0 not an -O option. */
static int parse_opt_flag(const char *a, int *level) {
    if (strcmp(a, "-O") == 0) { *level = 1; return 1; }
    if (strcmp(a, "-O0") == 0) { *level = 0; return 1; }
    if (strcmp(a, "-O1") == 0) { *level = 1; return 1; }
    if (strcmp(a, "-O2") == 0) { *level = 2; return 1; }
    if (strcmp(a, "-O3") == 0) { *level = 3; return 1; }
    if (strncmp(a, "--opt=", 6) == 0) {
        const char *v = a + 6;
        if (strcmp(v, "0") == 0) { *level = 0; return 1; }
        if (strcmp(v, "1") == 0) { *level = 1; return 1; }
        if (strcmp(v, "2") == 0) { *level = 2; return 1; }
        if (strcmp(v, "3") == 0) { *level = 3; return 1; }
        return -1;
    }
    if (strncmp(a, "-O", 2) == 0) return -1;
    return 0;
}

/* ---------- bytecode cache (v12 Tabby Cat) ---------- */
static uint64_t fnv1a64(const void *data, size_t n) {
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

#define CACHE_MIN_SOURCE 4096

/* sources that include other files are never cached */
static int source_has_directive(const char *text, size_t len) {
    for (size_t i = 0; i + 8 < len; ++i) {
        if (text[i] != '#') continue;
        const char *p = text + i + 1;
        if (*p == '%') p++;
        if (strncmp(p, "include", 7) == 0) return 1;
    }
    return 0;
}

static char *cache_dir(void) {
    const char *base = getenv("LOCALAPPDATA");
    if (!base || !*base) base = getenv("XDG_CACHE_HOME");
    if (!base || !*base) base = getenv("HOME");
    if (!base || !*base) base = getenv("TEMP");
    if (!base || !*base) return NULL;
    char *dir = path_join(base, "CosmicASM");
    char *sub = path_join(dir, "cache");
    free(dir);
    return sub;
}

static char *cache_path_for(const char *source, size_t len, int opt_level) {
    char *dir = cache_dir();
    if (!dir) return NULL;
    uint64_t h = fnv1a64(source, len);
    uint64_t v = fnv1a64(COSMIC_VERSION, strlen(COSMIC_VERSION));
    /* v14: optimisation level is part of the key so -O0/-O1/-O2 never alias */
    v ^= (uint64_t)(opt_level & 0xFF) * 1099511628211ULL;
    /* v18.1: CPU tier hint is part of the key so --cpu=v1/v2a never alias */
    v ^= (uint64_t)(g_cpu_tier & 0xFF) * 0x9e3779b97f4a7c15ULL;
    char name[64];
    snprintf(name, sizeof(name), "%016llx%08x.cbc", (unsigned long long)h, (unsigned)(v & 0xFFFFFFFFu));
    char *path = path_join(dir, name);
    free(dir);
    return path;
}

static void cache_store(const char *cache_path, const unsigned char *bytes, size_t len) {
    if (!cache_path) return;
    size_t n = strlen(cache_path);
    char *parent = xstrdup(cache_path);
    char *slash = NULL;
    for (char *q = parent; *q; ++q) if (*q == '/' || *q == '\\') slash = q;
    if (slash) { *slash = 0; mkdir_p(parent); }
    free(parent);
    char *tmp = (char *)xmalloc(n + 5);
    memcpy(tmp, cache_path, n);
    memcpy(tmp + n, ".tmp", 5);
    if (write_file_text(tmp, (const char *)bytes, len) == 0) {
        remove(cache_path);
        rename(tmp, cache_path);
    }
    remove(tmp);
    free(tmp);
}

/* ---------- run ---------- */
static int run_bytecode_file(const char *path, int no_external, int no_input, long max_loop) {
    size_t len = 0;
    char *data = read_file_text(path, &len);
    if (!data) { fprintf(stderr, "cosmic: cannot read %s\n", path); return 1; }
    boot_trace_mark("read");
    apply_load_warning_options();
    char *err = NULL;
    Vm *vm = vm_load((const unsigned char *)data, len, &err);
    if (!vm) {
        fprintf(stderr, "cosmic: %s\n", err ? err : "invalid bytecode");
        free(err); free(data);
        return 1;
    }
    boot_trace_mark("loaded");
    if (apply_runtime_modes(vm) != 0) { vm_free(vm); free(data); return 1; }
    vm->allow_external_commands = !no_external;
    vm->no_input = no_input;
    vm->max_loop_iterations = max_loop;
    vm->prog_argc = g_prog_argc;
    vm->prog_argv = (const char *const *)g_prog_argv;
    configure_jit(vm);
    int exit_code = 0;
    boot_trace_mark("run");
    int rc = vm_run(vm, &exit_code, &err);
    boot_trace_mark("done");
    vm_jit_report(vm);
    if (rc != 0) {
        fprintf(stderr, "runtime error: %s\n", err ? err : "runtime error");
        free(err);
        free(data);
        return 1;
    }
    free(data);
    return exit_code;
}

static int run_bytecode_bytes(const unsigned char *data, size_t len) {
    char *err = NULL;
    apply_load_warning_options();
    Vm *vm = vm_load(data, len, &err);
    if (!vm) {
        fprintf(stderr, "cosmic: %s\n", err ? err : "invalid bytecode");
        free(err);
        return 1;
    }
    if (apply_runtime_modes(vm) != 0) { vm_free(vm); return 1; }
    boot_trace_mark("loaded");
    vm->prog_argc = g_prog_argc;
    vm->prog_argv = (const char *const *)g_prog_argv;
    configure_jit(vm);
    int exit_code = 0;
    boot_trace_mark("run");
    int rc = vm_run(vm, &exit_code, &err);
    boot_trace_mark("done");
    vm_jit_report(vm);
    if (rc != 0) {
        fprintf(stderr, "runtime error: %s\n", err ? err : "runtime error");
        free(err);
        return 1;
    }
    return exit_code;
}

/* ---------- build ---------- */
static int cmd_build(int argc, char **argv) {
    const char *source = NULL, *output = NULL, *target = NULL;
    int native_x64 = 0;
    int dll = 0;
    int quiet = 0;
    int opt = 2; /* v14: cosmic build defaults to -O2 */
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("build", stdout); return 0; }
        if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
        int pf = parse_opt_flag(a, &opt);
        if (pf == 1) continue;
        if (pf < 0) return usage_error("build", a, "unknown optimisation level");
        if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmic build: missing value for %s\nhint: run 'cosmic build --help'\n", a); return 2; }
            output = argv[++i];
        } else if (strncmp(a, "--output=", 9) == 0) {
            output = a + 9;
        } else if (strcmp(a, "--x64") == 0 || strcmp(a, "--native") == 0) {
            native_x64 = 1;
        } else if (strcmp(a, "--dll") == 0) {
            dll = 1;
            native_x64 = 1;
        } else if (strncmp(a, "--target=", 9) == 0) {
            target = a + 9;
        } else if (strcmp(a, "--target") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmic build: missing value for --target\nhint: run 'cosmic build --help'\n"); return 2; }
            target = argv[++i];
        } else if (strcmp(a, "-q") == 0 || strcmp(a, "--quiet") == 0) {
            quiet = 1;
        } else if (strcmp(a, "--strict") == 0) {
            g_strict = 1;
        } else if (strcmp(a, "--tolerant") == 0) {
            g_tolerant = 1;
        } else if (strncmp(a, "--cpu=", 6) == 0) {
            int rc = parse_cpu_flag(a + 6, &g_cpu_tier);
            if (rc == -2) { fprintf(stderr, "cosmic build: CPU tier 'v3' (AVX-512) is undefined in this build\n"); return 2; }
            if (rc < 0) { fprintf(stderr, "cosmic build: unknown CPU tier '%s' (expected auto, v1, v1b, v2, v2a)\n", a + 6); return 2; }
        } else if (strcmp(a, "--cpu") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmic build: missing value for --cpu\n"); return 2; }
            int rc = parse_cpu_flag(argv[++i], &g_cpu_tier);
            if (rc == -2) { fprintf(stderr, "cosmic build: CPU tier 'v3' (AVX-512) is undefined in this build\n"); return 2; }
            if (rc < 0) { fprintf(stderr, "cosmic build: unknown CPU tier '%s' (expected auto, v1, v1b, v2, v2a)\n", argv[i]); return 2; }
        } else if (a[0] == '-' && a[1] != 0) {
            return usage_error("build", a, "unknown option");
        } else if (!source) {
            source = a;
        } else {
            fprintf(stderr, "cosmic build: too many input files\nhint: run 'cosmic build --help'\n");
            return 2;
        }
    }
    if (!source) { fprintf(stderr, "cosmic build: missing source file\nhint: run 'cosmic build --help'\n"); return 2; }
    if (g_cpu_tier > 0 && g_cpu_tier > cosmic_cpu_host_tier()) {
        fprintf(stderr, "cosmic build: CPU tier '%s' is not supported by this host (detected %s)\n",
                cosmic_cpu_tier_name(g_cpu_tier), cosmic_cpu_tier_name(cosmic_cpu_host_tier()));
        return 2;
    }
    if (target) {
        if (strcmp(target, "host") == 0) cosmic_compile_set_host_target(1);
        else if (strcmp(target, "portable") == 0) cosmic_compile_set_host_target(0);
        else {
            fprintf(stderr, "cosmic build: unknown --target '%s' (expected portable or host)\n", target);
            return 2;
        }
    }
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontExports exports = { 0 };
    size_t source_len = strlen(source);
    int input_is_cbc = source_len > 4 && str_ieq(source + source_len - 4, ".cbc");
    if (dll && input_is_cbc) {
        fprintf(stderr, "cosmic build: --dll requires a .cos source (#export declarations are not stored in bytecode)\n");
        return 2;
    }
    if (input_is_cbc) {
        size_t got = 0;
        char *data = read_file_text(source, &got);
        if (!data) {
            fprintf(stderr, "cosmic build: cannot read %s\n", source);
            return 1;
        }
        CbcImage img;
        char *cerr = NULL;
        if (!cbc_open((const unsigned char *)data, got, &img, &cerr)) {
            fprintf(stderr, "cosmic build: %s\n", cerr ? cerr : "invalid bytecode");
            free(cerr);
            free(data);
            return 1;
        }
        if (img.legacy && !native_x64) {
            fprintf(stderr, "cosmic build: CBC1 bytecode is ESU legacy and cannot be emitted; use 'cosmic convert' to migrate to CBC2\n");
            free(data);
            return 1;
        }
        if (img.legacy)
            fprintf(stderr, "warning: CBC1 bytecode is in ESU legacy mode; rebuild as CBC2\n");
        bytes = (unsigned char *)data;
        len = got;
    } else {
        FrontDiag diag = { 0, NULL, NULL };
        cosmic_compile_set_opt_level(opt);
        cosmic_compile_set_strict(g_strict);
        cosmic_compile_set_tolerant(g_tolerant);
        cosmic_compile_set_cpu_tier(g_cpu_tier);
        int crc = dll ? cosmic_compile_path_exports(source, &bytes, &len, &diag, &exports)
                      : cosmic_compile_path(source, &bytes, &len, &diag);
        if (crc != 0) {
            print_text_diag(stderr, source, diag.line ? diag.line : 1, diag.message ? diag.message : "compile error");
            front_diag_free(&diag);
            front_exports_free(&exports);
            return 1;
        }
        front_diag_free(&diag);
    }
    if (dll && exports.n == 0) {
        fprintf(stderr, "cosmic build: --dll found no #export declarations in %s\n", source);
        free(bytes);
        front_exports_free(&exports);
        return 1;
    }
    char *default_out = NULL;
    if (!output) {
        if (input_is_cbc) {
            if (!native_x64) {
                fprintf(stderr, "cosmic build: .cbc input needs -o <output.cbc> or --x64\n");
                free(bytes);
                return 2;
            }
            default_out = xmalloc(source_len + 2);
            memcpy(default_out, source, source_len - 4);
            strcpy(default_out + source_len - 4, ".exe");
        } else if (native_x64 && !dll && source_len > 4 && str_ieq(source + source_len - 4, ".cos")) {
#ifndef _WIN32
            /* Linux: `cosmic build hello.cos --x64` -> `hello` (like cc) */
            default_out = xmalloc(source_len + 4);
            memcpy(default_out, source, source_len - 4);
            default_out[source_len - 4] = 0;
#else
            default_out = xmalloc(source_len + 8);
            snprintf(default_out, source_len + 8, "%s.exe", source);
#endif
        } else {
            default_out = xmalloc(source_len + 8);
            snprintf(default_out, source_len + 8, dll ? "%s.dll" : (native_x64 ? "%s.exe" : "%s.cbc"), source);
        }
        output = default_out;
    }
    if (native_x64) {
        AotError aot_error = { NULL, 0 };
        AotExport *aexp = NULL;
        if (dll) {
            aexp = (AotExport *)xcalloc((size_t)exports.n, sizeof(AotExport));
            for (int i = 0; i < exports.n; i++) {
                aexp[i].name = exports.v[i].name;
                aexp[i].params = exports.v[i].params;
                aexp[i].ret = exports.v[i].ret;
                aexp[i].export_name = exports.v[i].export_name;
                aexp[i].line = exports.v[i].line;
            }
        }
        int nexports = exports.n;
        int rc = dll ? x64_aot_compile_ex(bytes, len, output, aexp, (size_t)nexports, &aot_error)
                     : x64_aot_compile(bytes, len, output, &aot_error);
        free(aexp);
        free(bytes);
        front_exports_free(&exports);
        if (rc != 0) {
            fprintf(stderr, "error: %s", aot_error.message ? aot_error.message : "x64 backend failed");
            if (aot_error.message && aot_error.message[strlen(aot_error.message) - 1] != '\n') fprintf(stderr, "\n");
            else if (aot_error.line > 0) fprintf(stderr, "  --> %s:%d\n", source, aot_error.line);
            aot_error_free(&aot_error);
            free(default_out);
            return 1;
        }
        aot_error_free(&aot_error);
        if (!quiet) {
            if (dll) fprintf(stderr, "Generated DLL: %s (%d export%s)\n", output, nexports, nexports == 1 ? "" : "s");
            else fprintf(stderr, "Generated x64 executable: %s\n", output);
        }
        free(default_out);
        return 0;
    }
    if (write_file_text(output, (const char *)bytes, len) != 0) {
        fprintf(stderr, "cosmic build: cannot write %s\n", output);
        free(bytes); free(default_out);
        return 1;
    }
    if (!input_is_cbc && !quiet)
        fprintf(stderr, "Generated bytecode: %s (%zu bytes, -O%d)\n", output, len, opt);
    free(bytes); free(default_out);
    return 0;
}

/* ---------- convert (CBC1 -> CBC2 migration) ---------- */
static int cmd_convert(int argc, char **argv) {
    const char *input = NULL;
    const char *output = NULL;
    int quiet = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("convert", stdout); return 0; }
        if (strcmp(a, "-q") == 0 || strcmp(a, "--quiet") == 0) { quiet = 1; continue; }
        if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "cosmic convert: missing value for %s\n", a); return 2; }
            output = argv[++i];
            continue;
        }
        if (strncmp(a, "--output=", 9) == 0) { output = a + 9; continue; }
        if (a[0] == '-' && a[1] != 0) return usage_error("convert", a, "unknown option");
        if (!input) input = a;
        else return usage_error("convert", a, "unexpected argument");
    }
    if (!input) { fprintf(stderr, "cosmic convert: missing input .cbc file\nhint: run 'cosmic convert --help'\n"); return 2; }
    if (!output) { fprintf(stderr, "cosmic convert: missing -o <output.cbc>\nhint: run 'cosmic convert --help'\n"); return 2; }
    size_t len = 0;
    char *data = read_file_text(input, &len);
    if (!data) { fprintf(stderr, "cosmic convert: cannot read %s\n", input); return 1; }
    CbcImage img;
    char *cerr = NULL;
    if (!cbc_open((const unsigned char *)data, len, &img, &cerr)) {
        fprintf(stderr, "cosmic convert: %s\n", cerr ? cerr : "invalid bytecode");
        free(cerr); free(data);
        return 1;
    }
    unsigned char *out = NULL;
    size_t outlen = 0;
    if (img.legacy) {
        char *e = NULL;
        if (cbc_convert_cbc1_to_cbc2((const unsigned char *)data, len, &out, &outlen, &e) != 0) {
            fprintf(stderr, "cosmic convert: %s\n", e ? e : "conversion failed");
            free(e); free(data);
            return 1;
        }
    } else {
        out = (unsigned char *)data;
        outlen = len;
    }
    if (write_file_text(output, (const char *)out, outlen) != 0) {
        fprintf(stderr, "cosmic convert: cannot write %s\n", output);
        if (out != (unsigned char *)data) free(out);
        free(data);
        return 1;
    }
    if (!quiet)
        fprintf(stderr, "Converted %s -> %s (%zu bytes, %s)\n", input, output, outlen,
                img.legacy ? "CBC1 -> CBC2" : "CBC2 -> CBC2");
    if (out != (unsigned char *)data) free(out);
    free(data);
    return 0;
}

/* ---------- check ---------- */
static int cmd_check(int argc, char **argv) {
    const char *source = NULL;
    int json = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("check", stdout); return 0; }
        if (strcmp(a, "--json") == 0) { json = 1; continue; }
        if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
        if (strcmp(a, "--strict") == 0) { g_strict = 1; continue; }
        if (strcmp(a, "--tolerant") == 0) { g_tolerant = 1; continue; }
        if (a[0] == '-' && a[1] != 0) return usage_error("check", a, "unknown option");
        if (!source) source = a;
    }
    if (!source) { fprintf(stderr, "cosmic check: missing source file\nhint: run 'cosmic check --help'\n"); return 2; }
    FrontDiag diag = { 0, NULL, NULL };
    unsigned char *bytes = NULL;
    size_t len = 0;
    cosmic_compile_set_strict(g_strict);
    cosmic_compile_set_tolerant(g_tolerant);
    int rc = cosmic_compile_path(source, &bytes, &len, &diag);
    if (rc != 0) {
        if (json) print_error_result(stdout, source, diag.line, diag.message);
        else print_text_diag(stderr, source, diag.line ? diag.line : 1, diag.message ? diag.message : "error");
        front_diag_free(&diag);
        return 1;
    }
    free(bytes);
    front_diag_free(&diag);
    if (json) printf("{\"diagnostics\":[]}\n");
    return 0;
}

/* ---------- dump ---------- */
static int cmd_dump(int argc, char **argv) {
    const char *file = NULL;
    int opt = 0; /* dump shows the raw compiler output by default */
    int show_types = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("dump", stdout); return 0; }
        if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
        if (strcmp(a, "--types") == 0) { show_types = 1; continue; }
        int pf = parse_opt_flag(a, &opt);
        if (pf == 1) continue;
        if (pf < 0) return usage_error("dump", a, "unknown optimisation level");
        if (a[0] == '-' && a[1] != 0) return usage_error("dump", a, "unknown option");
        if (!file) file = a;
    }
    if (!file) { fprintf(stderr, "cosmic dump: missing file\nhint: run 'cosmic dump --help'\n"); return 2; }
    size_t len = 0;
    char *data = read_file_text(file, &len);
    if (!data) { fprintf(stderr, "cosmic dump: cannot read %s\n", file); return 1; }
    unsigned char *bytes = (unsigned char *)data;
    size_t code_len = len;
    int rc = 0;
    size_t name_len = strlen(file);
    if (name_len <= 4 || !str_ieq(file + name_len - 4, ".cbc")) {
        FrontDiag diag = { 0, NULL, NULL };
        unsigned char *compiled = NULL;
        size_t compiled_len = 0;
        cosmic_compile_set_opt_level(opt);
        if (cosmic_compile_path(file, &compiled, &compiled_len, &diag) != 0) {
            print_text_diag(stderr, file, diag.line ? diag.line : 1, diag.message ? diag.message : "compile error");
            front_diag_free(&diag);
            free(data);
            return 1;
        }
        front_diag_free(&diag);
        bytes = compiled;
        code_len = compiled_len;
        rc = bc_disasm(bytes, code_len, stdout);
        if (rc == 0 && show_types) rc = bc_types_summary(bytes, code_len, stdout);
        free(compiled);
        free(data);
        return rc == 0 ? 0 : 1;
    }
    rc = bc_disasm(bytes, code_len, stdout);
    if (rc == 0 && show_types) rc = bc_types_summary(bytes, code_len, stdout);
    free(data);
    return rc == 0 ? 0 : 1;
}

/* ---------- run (strict option parsing) ---------- */
static int cmd_run(int argc, char **argv) {
    const char *file = NULL;
    int no_external = 0, no_input = 0;
    long max_loop = 0;
    int literal = 0;
    int opt = 2; /* v14: cosmic run defaults to -O2 */
    int opt_given = 0;
    g_prog_argc = 0;
    g_prog_argv = NULL;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!literal && strcmp(a, "--") == 0) { literal = 1; continue; }
        if (!literal && a[0] == '-' && a[1] != 0) {
            if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("run", stdout); return 0; }
            if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
            int pf = parse_opt_flag(a, &opt);
            if (pf == 1) { opt_given = 1; continue; }
            if (pf < 0) return usage_error("run", a, "unknown optimisation level");
            if (strcmp(a, "--no-external-commands") == 0) { no_external = 1; continue; }
            if (strcmp(a, "--no-input") == 0) { no_input = 1; continue; }
            if (strcmp(a, "--jit") == 0) { g_jit = 1; continue; }
            if (strcmp(a, "--no-jit") == 0) { g_jit = 0; continue; }
            if (strcmp(a, "--jit-stats") == 0) { g_jit_stats = 1; continue; }
            if (strcmp(a, "--no-cache") == 0) { g_no_cache = 1; continue; }
            if (strcmp(a, "--strict") == 0) { g_strict = 1; continue; }
            if (strcmp(a, "--tolerant") == 0) { g_tolerant = 1; continue; }
            if (strcmp(a, "--no-warnings") == 0) { g_no_warnings = 1; continue; }
            if (strncmp(a, "--cpu=", 6) == 0) {
                int rc = parse_cpu_flag(a + 6, &g_cpu_tier);
                if (rc == -2) { fprintf(stderr, "cosmic run: CPU tier 'v3' (AVX-512) is undefined in this build\n"); return 2; }
                if (rc < 0) { fprintf(stderr, "cosmic run: unknown CPU tier '%s' (expected auto, v1, v1b, v2, v2a)\n", a + 6); return 2; }
                continue;
            }
            if (strcmp(a, "--cpu") == 0) {
                if (i + 1 >= argc) { fprintf(stderr, "cosmic run: missing value for --cpu\n"); return 2; }
                int rc = parse_cpu_flag(argv[++i], &g_cpu_tier);
                if (rc == -2) { fprintf(stderr, "cosmic run: CPU tier 'v3' (AVX-512) is undefined in this build\n"); return 2; }
                if (rc < 0) { fprintf(stderr, "cosmic run: unknown CPU tier '%s' (expected auto, v1, v1b, v2, v2a)\n", argv[i]); return 2; }
                continue;
            }
            if (strcmp(a, "--boot-trace") == 0) { boot_trace_force_enable(); continue; }
            if (strcmp(a, "--jit-threshold") == 0) {
                if (i + 1 >= argc) { fprintf(stderr, "cosmic run: missing value for --jit-threshold\nhint: run 'cosmic run --help'\n"); return 2; }
                g_jit_threshold = atoi(argv[++i]);
                continue;
            }
            if (strcmp(a, "--max-loop-iterations") == 0) {
                if (i + 1 >= argc) { fprintf(stderr, "cosmic run: missing value for --max-loop-iterations\nhint: run 'cosmic run --help'\n"); return 2; }
                max_loop = atol(argv[++i]);
                continue;
            }
            return usage_error("run", a, "unknown option");
        }
        if (!file) { file = a; continue; }
        g_prog_argv = (char **)xrealloc(g_prog_argv, (size_t)(g_prog_argc + 1) * sizeof(*g_prog_argv));
        g_prog_argv[g_prog_argc++] = argv[i];
    }
    if (!file) { fprintf(stderr, "cosmic run: missing source file\nhint: run 'cosmic run --help'\n"); return 2; }
    if (g_cpu_tier > 0 && g_cpu_tier > cosmic_cpu_host_tier()) {
        fprintf(stderr, "cosmic run: CPU tier '%s' is not supported by this host (detected %s)\n",
                cosmic_cpu_tier_name(g_cpu_tier), cosmic_cpu_tier_name(cosmic_cpu_host_tier()));
        return 2;
    }
    size_t n = strlen(file);
    if (n > 4 && str_ieq(file + n - 4, ".cbc")) {
        if (opt_given) { fprintf(stderr, "cosmic run: -O only applies to .cos sources\n"); return 2; }
        int rc = run_bytecode_file(file, no_external, no_input, max_loop);
        boot_trace_dump("cosmic");
        return rc;
    }
    boot_trace_mark("args");

    unsigned char *bytes = NULL;
    size_t len = 0;
    int used_cache = 0;
    char *cache_path = NULL;
    char *src = NULL;
    size_t src_len = 0;
    int src_selfcontained = 0;
    if (!g_no_cache && !g_strict && !g_tolerant) {
        src = read_file_text(file, &src_len);
        if (src) {
            boot_trace_mark("src");
            if (!source_has_directive(src, src_len)) {
                src_selfcontained = 1;
                if (src_len >= CACHE_MIN_SOURCE) {
                    cache_path = cache_path_for(src, src_len, opt);
                    boot_trace_mark("lookup");
                    if (cache_path) {
                        size_t clen = 0;
                        char *cdata = read_file_text(cache_path, &clen);
                        CbcImage cimg;
                        char *cerr = NULL;
                        if (cdata && cbc_open((const unsigned char *)cdata, clen, &cimg, &cerr) && !cimg.legacy) {
                            bytes = (unsigned char *)cdata;
                            len = clen;
                            used_cache = 1;
                            boot_trace_mark("cache_hit");
                        } else {
                            free(cdata);
                        }
                        free(cerr);
                    }
                }
            }
        }
    }
    if (!used_cache) {
        FrontDiag diag = { 0, NULL, NULL };
        cosmic_compile_set_opt_level(opt);
        cosmic_compile_set_strict(g_strict);
        cosmic_compile_set_tolerant(g_tolerant);
        cosmic_compile_set_cpu_tier(g_cpu_tier);
        int compiled_ok = src && src_selfcontained
            ? cosmic_compile_source(src, file, &bytes, &len, &diag)
            : cosmic_compile_path(file, &bytes, &len, &diag);
        if (compiled_ok != 0) {
            print_text_diag(stderr, file, diag.line ? diag.line : 1, diag.message ? diag.message : "compile error");
            front_diag_free(&diag);
            free(cache_path);
            return 1;
        }
        front_diag_free(&diag);
        boot_trace_mark("compiled");
        cache_store(cache_path, bytes, len);
    }
    free(src);
    free(cache_path);
    int rc = run_bytecode_bytes(bytes, len);
    boot_trace_dump("cosmic");
    free(bytes);
    return rc;
}

/* ---------- version ---------- */
static int cmd_version(int argc, char **argv) {
    int json = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("version", stdout); return 0; }
        if (strcmp(a, "--json") == 0) { json = 1; continue; }
        if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
        return usage_error("version", a, "unknown option");
    }
    if (json) {
        const CosmicCpuInfo *info = cosmic_cpu_detect();
        char caps[128];
        cosmic_cpu_caps_text(info->caps, caps, sizeof(caps));
        printf("{\"name\":\"cosmic\",\"version\":\"%s\",\"codename\":\"%s\","
               "\"backend\":\"cbc2-vm+loop-jit+x64-aot\","
               "\"features\":[\"cbc2-vm\",\"cbc1-vm\",\"loop-jit\",\"x64-aot\",\"optimizer-v2\",\"cpu-tiers\",\"pyint\",\"tolerant\"],"
               "\"cpu\":{\"tier\":\"%s\",\"level\":%d,\"caps\":\"%s\",\"avx512\":%s,"
               "\"tiers\":[\"v1\",\"v1b\",\"v2\",\"v2a\",\"v2b\"],\"v3\":\"undefined\"}}\n",
               COSMIC_VERSION, COSMIC_CODENAME,
               cosmic_cpu_tier_name(info->tier), info->tier, caps,
               info->has_avx512 ? "true" : "false");
        return 0;
    }
    printf("cosmic %s (%s)\n", COSMIC_VERSION, COSMIC_CODENAME);
    printf("CBC2 bytecode VM + hybrid loop JIT; x64 AOT backend with built-in PE writer (win-x64)\n");
    printf("CosmicCPU tier: %s (host)\n", cosmic_cpu_tier_name(cosmic_cpu_detect()->tier));
    return 0;
}

/* ---------- cpu ---------- */
static int cmd_cpu(int argc, char **argv) {
    int json = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) { print_cmd_help("cpu", stdout); return 0; }
        if (strcmp(a, "--json") == 0) { json = 1; continue; }
        if (strcmp(a, "--no-color") == 0) { g_no_color = 1; continue; }
        return usage_error("cpu", a, "unknown option");
    }
    const CosmicCpuInfo *info = cosmic_cpu_detect();
    char caps[128];
    cosmic_cpu_caps_text(info->caps, caps, sizeof(caps));
    if (json) {
        printf("{\"detected\":\"%s\",\"level\":%d,\"caps\":\"%s\",\"avx512\":%s,"
               "\"tiers\":[\"v1\",\"v1b\",\"v2\",\"v2a\",\"v2b\"],\"v3\":\"undefined\"}\n",
               cosmic_cpu_tier_name(info->tier), info->tier, caps,
               info->has_avx512 ? "true" : "false");
        return 0;
    }
    printf("CosmicCPU detected: %s\n", cosmic_cpu_tier_name(info->tier));
    printf("capabilities: %s\n", caps);
    printf("tiers: v1 (SSE2), v1b (SSE4), v2 (AVX2), v2a (AVX2+FMA3), v2b (+ AES-NI/PCLMULQDQ); v3 (AVX-512) undefined\n");
    printf("legend: v1=SSE2, v1b=SSE4, v2=AVX2, v2a=AVX2+FMA3, v3=unknown territory\n");
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--boot-trace") == 0) boot_trace_force_enable();
        if (strcmp(argv[i], "--no-color") == 0) g_no_color = 1;
    }
    boot_trace_reset();
    boot_trace_mark("entry");
    if (argc < 2) {
        print_short_usage(stderr);
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) { print_global_help(stdout); return 0; }
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0) {
        int rest_argc = argc - 2;
        char **rest = argv + 2;
        return cmd_version(rest_argc, rest);
    }
    if (strcmp(cmd, "help") == 0) {
        int rest_argc = argc - 2;
        char **rest = argv + 2;
        if (rest_argc >= 1 && rest[0][0] != '-') {
            if (is_known_command(rest[0])) {
                print_cmd_help(rest[0], stdout);
                return 0;
            }
            fprintf(stderr, "cosmic help: unknown command '%s'\nhint: run 'cosmic help'\n", rest[0]);
            return 2;
        }
        print_global_help(stdout);
        return 0;
    }
    int rest_argc = argc - 2;
    char **rest = argv + 2;
    if (strcmp(cmd, "run") == 0) return cmd_run(rest_argc, rest);
    if (strcmp(cmd, "build") == 0) return cmd_build(rest_argc, rest);
    if (strcmp(cmd, "convert") == 0) return cmd_convert(rest_argc, rest);
    if (strcmp(cmd, "check") == 0) return cmd_check(rest_argc, rest);
    if (strcmp(cmd, "dump") == 0) return cmd_dump(rest_argc, rest);
    if (strcmp(cmd, "vm") == 0) {
        if (rest_argc >= 1 && (strcmp(rest[0], "-h") == 0 || strcmp(rest[0], "--help") == 0)) {
            print_cmd_help("vm", stdout);
            return 0;
        }
        if (rest_argc < 1) { fprintf(stderr, "cosmic vm: missing bytecode file\nhint: run 'cosmic vm --help'\n"); return 2; }
        return cmd_run(rest_argc, rest);
    }
    if (strcmp(cmd, "version") == 0) return cmd_version(rest_argc, rest);
    if (strcmp(cmd, "cpu") == 0) return cmd_cpu(rest_argc, rest);
    if (strcmp(cmd, "pkg") == 0) return cosp_main(rest_argc, rest, "cosmic");
    if (strcmp(cmd, "init") == 0 || strcmp(cmd, "new") == 0 || strcmp(cmd, "add") == 0 ||
        strcmp(cmd, "remove") == 0 || strcmp(cmd, "install") == 0 || strcmp(cmd, "index") == 0 ||
        strcmp(cmd, "registry") == 0 || strcmp(cmd, "test") == 0) {
        char **args = xcalloc((size_t)(rest_argc + 2), sizeof(char *));
        args[0] = (char *)cmd;
        for (int i = 0; i < rest_argc; i++) args[i + 1] = rest[i];
        int rc = cosp_main(rest_argc + 1, args, "cosmic");
        free(args);
        return rc;
    }
    fprintf(stderr, "cosmic: unknown command '%s'\nhint: run 'cosmic help' to list commands\n", cmd);
    return 2;
}
