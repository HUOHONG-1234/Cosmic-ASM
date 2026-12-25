#ifndef COSMIC_FRONT_H
#define COSMIC_FRONT_H

#include "cb.h"
#include "isa.h"

typedef struct {
    int line;
    char *message;
    char *file; /* optional origin file (mapped diagnostics) */
} FrontDiag;

void front_diag_free(FrontDiag *diag);
void front_diag_set(FrontDiag *diag, int line, const char *message);
void front_diag_set_origin(FrontDiag *diag, const char *file, int line, const char *message);

/* v15/IDE: origin of one preprocessed (flattened + HOP-expanded) source line.
 * `file` is malloc'd; `line` is 1-based in that original file. */
typedef struct {
    char *file;
    int line;
} FrontLineOrigin;

typedef struct {
    FrontLineOrigin *v;
    int n, cap;
} FrontLineMap;

void front_line_map_free(FrontLineMap *map);
void front_line_map_copy(FrontLineMap *dst, const FrontLineMap *src);
void front_line_map_resolve(const FrontLineMap *map, int gen_line, const char **file_out, int *line_out);

/* Expand #%include directives relative to file paths; returns NULL on error. */
char *front_load_source(const char *path, FrontDiag *diag);

/* Mapped variant: also returns one origin per flattened output line. */
char *front_load_source_mapped(const char *path, FrontDiag *diag, FrontLineMap *map);

/* Rewrite HOP verb sentences + mangle non-ASCII identifiers. Returns malloc'd text. */
char *front_expand_hop(const char *source, FrontDiag *diag);

/* Mapped variant: propagates origins through HOP expansion (generated lines inherit
 * the origin of their source line). */
char *front_expand_hop_mapped(const char *source, FrontDiag *diag,
                              const FrontLineMap *in_map, FrontLineMap *out_map);

/* Compile .cos source (after load+hop) to .cbc bytes. Returns 0 on success. */
int cosmic_compile_source(const char *source, const char *path,
                          unsigned char **out, size_t *outlen, FrontDiag *diag);

/* Compile a .cos file (loads includes, applies HOP) to .cbc bytes. Returns 0 on success. */
int cosmic_compile_path(const char *path, unsigned char **out, size_t *outlen, FrontDiag *diag);

/* Mapped compile: diagnostics are remapped to original file/line; `out_map` (optional)
 * receives the expanded-line -> original-line table for runtime error mapping. */
int cosmic_compile_path_mapped(const char *path, unsigned char **out, size_t *outlen,
                               FrontDiag *diag, FrontLineMap *out_map);

/* v12.1: bytecode target policy. The default is TARGET_PORTABLE, so one .cbc runs on
 * every platform's VM; pass 1 to stamp the host platform into the header instead. */
void cosmic_compile_set_host_target(int host_target);
int cosmic_compile_host_target(void);

/* v14: optimisation level for cosmic_compile_source/path (0 = -O0 default, 1 = -O1, 2 = -O2). */
void cosmic_compile_set_opt_level(int level);
int cosmic_compile_opt_level(void);

/* v18.1 CosmicCPU tier hint written into header byte 15 (0 = auto, 1..4 = v1..v2a). */
void cosmic_compile_set_cpu_tier(int tier);
int cosmic_compile_cpu_tier(void);

/* v14 strict mode: CLI --strict forces strict mode regardless of #%strict directives. */
void cosmic_compile_set_strict(int on);
void cosmic_compile_set_tolerant(int on);
int cosmic_compile_strict(void);

/* v14 --stats: time spent in the optimiser / serialiser during the last compile (milliseconds). */
double cosmic_compile_last_opt_ms(void);
double cosmic_compile_last_serialize_ms(void);

/* v22.2: `#export <fn> (TYPES) -> TYPE [as SYM]` declarations collected while
 * compiling (used by `cosmic build --dll`; nothing is emitted into CBC2). */
typedef struct {
    char *name;        /* cosmic function name (lowercase) */
    char *params;      /* uppercase comma-separated parameter types */
    char *ret;         /* uppercase return type */
    char *export_name; /* C symbol name (via `as`, else the function name) */
    int line;
} CosmicExport;

typedef struct {
    CosmicExport *v;
    int n, cap;
} FrontExports;

void front_exports_free(FrontExports *ex);
void front_exports_add(FrontExports *ex, const char *name, const char *params,
                       const char *ret, const char *export_name, int line);

/* v22.2 compile entry points that also collect #export declarations. */
int cosmic_compile_source_exports(const char *source, const char *path,
                                  unsigned char **out, size_t *outlen,
                                  FrontDiag *diag, FrontExports *exports);
int cosmic_compile_path_exports(const char *path, unsigned char **out, size_t *outlen,
                                FrontDiag *diag, FrontExports *exports);

#endif
