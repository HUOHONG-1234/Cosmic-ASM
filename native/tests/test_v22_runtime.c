/* v22: runtime TYPES loading / fallback derivation checks. */
#include "front.h"
#include "vm.h"
#include "cbc.h"
#include "typeinfo.h"
#include "cb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

int main(void) {
    const char *src =
        "#%math = float64\n"
        "function leaf(x, y)\n"
        "{\n"
        "    return x * 2.0 + y\n"
        "}\n"
        "var alpha = 1.0\n"
        "print(leaf(alpha, 2.0))\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    int rc = cosmic_compile_source(src, "<v22-runtime>", &bytes, &len, &diag);
    CHECK(rc == 0);
    if (rc != 0) {
        front_diag_free(&diag);
        return 1;
    }
    front_diag_free(&diag);

    CbcImage img;
    char *err = NULL;
    CHECK(cbc_open(bytes, len, &img, &err) == 1);
    CHECK(img.has_types == 1);
    if (err) { free(err); err = NULL; }

    Vm *vm = vm_load(bytes, len, &err);
    CHECK(vm != NULL);
    if (vm) {
        TypeInfo *ti = vm_get_typeinfo(vm);
        CHECK(ti != NULL);
        CHECK(vm->typeinfo_state == 1);
        CHECK(ti && ti->nfuncs == img.func_count);
        if (ti && ti->nfuncs > 0) {
            const TypeFuncInfo *f0 = vm_typeinfo_func(vm, 0);
            CHECK(f0 != NULL);
            CHECK(f0 && (f0->func_flags & TF_PURE_LEAF));
            CHECK(f0 && (f0->func_flags & TF_NUMERIC_LEAF));
            if (f0 && f0->nsite > 0) {
                uint32_t pc = f0->sites[0].pc;
                const TypeSite *site = vm_typeinfo_site(vm, 0, pc);
                CHECK(site != NULL && site->pc == pc);
            }
        }
        if (ti && ti->nglobals > 0) {
            uint32_t nc = ti->globals[0].name_const;
            const TypeGlobalInfo *g = vm_typeinfo_global(vm, nc);
            CHECK(g != NULL && g->name_const == nc);
        }
        vm_free(vm);
    }
    free(err); err = NULL;

    /* Build a v21-style CBC2 without TYPES and ensure runtime derivation works. */
    size_t const_size = (size_t)img.func_off - img.const_off;
    size_t func_size = (size_t)img.line_table_off - img.func_off;
    size_t line_size = (size_t)img.code_off - img.line_table_off;
    Cbc2HeaderFields hf;
    memset(&hf, 0, sizeof(hf));
    hf.flags = img.flags;
    hf.caps = img.caps;
    hf.target = img.target;
    hf.math_mode = img.math_mode;
    hf.precision = img.precision;
    hf.cpu_tier = img.cpu_tier;
    hf.entry_pc = img.entry_pc;
    hf.const_count = img.const_count;
    hf.code_count = img.code_count;
    hf.local_max = img.local_max;
    hf.stack_max = img.stack_max;
    hf.func_count = img.func_count;
    hf.line_count = img.line_count;
    unsigned char *plain = NULL;
    size_t plain_len = 0;
    CHECK(cbc2_write(&hf, bytes + img.const_off, const_size,
                     bytes + img.func_off, func_size,
                     bytes + img.line_table_off, line_size,
                     bytes + img.code_off, img.code_count,
                     &plain, &plain_len, &err) == 0);
    CHECK(plain != NULL);
    if (plain) {
        CbcImage pimg;
        CHECK(cbc_open(plain, plain_len, &pimg, &err) == 1 && pimg.has_types == 0);
        Vm *pvm = vm_load(plain, plain_len, &err);
        CHECK(pvm != NULL);
        if (pvm) {
            TypeInfo *pti = vm_get_typeinfo(pvm);
            CHECK(pti != NULL);
            CHECK(pvm->typeinfo_state == 2);
            CHECK(pti && pti->nfuncs == img.func_count);
            if (pti && pti->nfuncs > 0)
                CHECK(pti->funcs[0].func_flags & TF_PURE_LEAF);
            vm_free(pvm);
        }
        free(plain);
    }
    free(err);
    free(bytes);
    if (failures == 0) printf("test_v22_runtime: ok\n");
    return failures ? 1 : 0;
}
