/* cosmic/ide.h — C ABI for the Cosmic IDE (P/Invoke).
 *
 * This is the full-chain library (`libcosmic_core.dll` / `libcosmic_core.so`):
 * front-end preprocessing (#%include, HOP verbs, Chinese identifier mangling),
 * parsing, strict checks, CBC1 serialization, optimisation and (on Windows x64)
 * the AOT executable writer.
 *
 * New hosts should prefer the forgiving full-stack CosmicSession ABI in
 * `cosmic/runtime.h` (host tables/options only; native owns compile + VM +
 * diagnostics + lifecycle). This header remains for compatibility: execution
 * is separate (compile here, then load CBC1 with `cosmic/vm.h`).
 *
 * Ownership:
 *   - Every output buffer/string returned by this header is owned by the caller
 *     and must be released with `cosmic_ide_free()`.
 *   - The old `cosmic_check_file` / `cosmic_compile_file` / `cosmic_vm_run_file`
 *     exports in libcosmic.c are kept for compatibility.
 */
#ifndef COSMIC_IDE_H
#define COSMIC_IDE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(COSMIC_IDE_BUILD)
#  define COSMIC_IDE_API __declspec(dllexport)
#elif defined(__GNUC__) && defined(COSMIC_IDE_BUILD)
#  define COSMIC_IDE_API __attribute__((visibility("default")))
#else
#  define COSMIC_IDE_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define COSMIC_IDE_ABI_VERSION 1
#define COSMIC_IDE_ERR_INVALID_ARG (-1)

COSMIC_IDE_API int cosmic_ide_abi_version(void);
/* Frees any buffer returned by the cosmic_ide_* functions. */
COSMIC_IDE_API void cosmic_ide_free(void *ptr);

/* Compile a `.cos` file in-process.
 *
 * path          source file (may be relative; `#%include` resolves relative to it)
 * opt_level     0 = -O0, 1 = -O1, 2 = -O2
 * strict        0 = follow source / #%strict, 1 = force strict (overrides = off)
 * host_target   0 = portable bytecode header, 1 = stamp host platform
 * out_bytes     receives malloc'd CBC1 bytes on success (release with cosmic_ide_free)
 * out_len       receives the byte length
 * out_line_map_json  optional JSON array [{"gen":1,"file":"...","line":1}, ...]
 *                    mapping expanded source lines to original file/line
 * out_diag_json optional JSON {"diagnostics":[{"file","line","column","severity","message"}]}
 *
 * Returns 0 on success, 1 on compile diagnostics, negative on invalid arguments.
 */
COSMIC_IDE_API int cosmic_ide_compile_file(
    const char *path, int opt_level, int strict, int host_target,
    unsigned char **out_bytes, size_t *out_len,
    char **out_line_map_json, char **out_diag_json);

/* Check without producing bytecode. Returns 0 when there are no diagnostics,
 * 1 when a diagnostic is reported, negative on invalid arguments. */
COSMIC_IDE_API int cosmic_ide_check_file(
    const char *path, int opt_level, int strict, char **out_diag_json);

/* Expand #%include and HOP verbs and return the preprocessed source plus its
 * expanded-line -> original-line map. Returns 0 on success, 1 on diagnostics. */
COSMIC_IDE_API int cosmic_ide_preprocess_file(
    const char *path, char **out_text, char **out_line_map_json, char **out_diag_json);

/* Compile and write a standalone win-x64 executable (AOT). Returns 0 on success,
 * 1 on compile/AOT diagnostics. out_diag_json follows the same shape as above. */
COSMIC_IDE_API int cosmic_ide_build_exe_file(
    const char *path, int opt_level, int strict, const char *out_path,
    char **out_diag_json);

#ifdef __cplusplus
}
#endif

#endif /* COSMIC_IDE_H */
