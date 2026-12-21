/* embed_session_demo.c — host declares tables only; CosmicSession owns everything.
 *
 * Build (Windows/MinGW, after building native/build):
 *   gcc embed_session_demo.c -I../include -L../build -lcosmic_core -o embed_session_demo.exe
 *   embed_session_demo.exe program.cos
 */
#include "cosmic/runtime.h"

#include <stdio.h>
#include <string.h>

static void on_write(void *ud, const char *bytes, size_t len) {
    FILE *out = (FILE *)ud;
    if (out && bytes && len) fwrite(bytes, 1, len, out);
}

static int host_add(void *ud, const CosmicValueSpec *args, size_t argc,
                    CosmicValueSpec *result) {
    (void)ud;
    if (!result || argc != 2 || args[0].kind != COSMIC_VK_INT ||
        args[1].kind != COSMIC_VK_INT) return 1;
    result->kind = COSMIC_VK_INT;
    result->i = args[0].i + args[1].i;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <program.cos>\n", argv[0]);
        return 2;
    }

    CosmicHostFnDecl fns[] = {
        { "host_add", host_add, NULL }
    };
    CosmicHostTable host;
    memset(&host, 0, sizeof(host));
    host.struct_size = sizeof(host);
    host.abi_version = COSMIC_RUNTIME_ABI_VERSION;
    host.userdata = stdout;
    host.write = on_write;
    host.functions = fns;
    host.function_count = (uint32_t)(sizeof(fns) / sizeof(fns[0]));

    CosmicRunOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.struct_size = sizeof(opts);
    opts.abi_version = COSMIC_RUNTIME_ABI_VERSION;
    opts.opt_level = 2;
    opts.strict = -1;
    opts.no_input = 1;

    CosmicSession session = cosmic_session_new(&opts, &host);
    if (!session) {
        fprintf(stderr, "cannot create session (out of memory?)\n");
        return 1;
    }

    int rc = cosmic_session_compile_and_run(session, argv[1]);
    if (rc != COSMIC_RUN_OK) {
        const CosmicRunResult *r = cosmic_session_result(session);
        if (rc == COSMIC_RUN_COMPILE_ERROR) {
            size_t n = cosmic_session_diagnostic_count(session);
            for (size_t i = 0; i < n; i++) {
                const CosmicDiagnostic *d = cosmic_session_diagnostic(session, i);
                fprintf(stderr, "%s:%d: %s\n", cosmic_diagnostic_file(d),
                        cosmic_diagnostic_line(d), cosmic_diagnostic_message(d));
            }
        } else if (r) {
            fprintf(stderr, "%s:%d: %s\n", cosmic_result_error_file(r),
                    cosmic_result_error_line(r), cosmic_result_error_message(r));
        }
        cosmic_session_free(session);
        return 1;
    }

    cosmic_session_free(session);
    return 0;
}
