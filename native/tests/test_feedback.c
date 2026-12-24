/* v22: runtime type feedback unit + VM integration checks. */
#include "feedback.h"
#include "vm.h"
#include "jit.h"
#include "front.h"
#include "cbc.h"
#include "cb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

int main(void) {
    /* Direct API checks. */
    VmFeedback *fb = feedback_new();
    CHECK(fb != NULL);
    VmFeedbackRegion *r = feedback_region(fb, 10, 26, 2);
    CHECK(r != NULL);
    CHECK(r->span == 16 && r->nlocals == 2);
    r->recording = 1;
    feedback_record_local(r, 12, 0, V_INT, 1);
    feedback_record_local(r, 14, 0, V_INT, 0);
    CHECK(r->local_tags[0] == (uint8_t)(V_INT + 1));
    CHECK(r->local_poly[0] == 0);
    feedback_record_local(r, 16, 0, V_FLOAT, 1);
    CHECK(r->local_poly[0] == 1);
    feedback_record_local(r, 16, 5, V_INT, 1); /* out-of-range slot ignored */
    feedback_record_site(r, 13, V_INT, V_FLOAT);
    feedback_record_site(r, 13, V_INT, V_FLOAT);
    CHECK(r->site_in[3] == (uint8_t)(V_INT + 1));
    CHECK(r->site_out[3] == (uint8_t)(V_FLOAT + 1));
    feedback_record_site(r, 13, V_INT, V_TEXT);
    CHECK(r->site_poly[3] & 2);
    feedback_record_branch(r, 20, 1);
    feedback_record_branch(r, 20, 1);
    feedback_record_branch(r, 20, 0);
    CHECK(r->branch_true[10] == 2 && r->branch_false[10] == 1);
    feedback_record_call(r, 15, 1, 3, 2);
    CHECK(r->call_kind[5] == 1 && r->call_target[5] == 3 && r->call_argc[5] == 2);
    feedback_record_call(r, 15, 1, 4, 2);
    CHECK(r->call_poly[5] == 1);
    feedback_note_exec(r, 0);
    feedback_note_exec(r, 0);
    CHECK(r->exec_count == 2 && r->stable_count == 2);
    feedback_record_deopt(r, FB_DEOPT_TYPE, V_TEXT);
    CHECK(r->deopt_count == 1 && r->last_deopt_reason == FB_DEOPT_TYPE && r->stable_count == 0);
    CHECK(feedback_find(fb, 10) == r);
    CHECK(feedback_find(fb, 11) == NULL);
    FILE *tf = tmpfile();
    CHECK(tf != NULL);
    if (tf) {
        feedback_report(fb, tf);
        long n = ftell(tf);
        CHECK(n > 0);
        fclose(tf);
    }
    feedback_free(fb);

    /* VM integration: a hot interpreted loop activates a feedback region. */
    const char *src =
        "#%math = float64\n"
        "function spin(n)\n"
        "{\n"
        "    let s = 0.0\n"
        "    let i = 0\n"
        "    while (i < n)\n"
        "    {\n"
        "        set s = s + i * 0.5\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return s\n"
        "}\n"
        "var total = spin(200)\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    int rc = cosmic_compile_source(src, "<feedback-test>", &bytes, &len, &diag);
    CHECK(rc == 0);
    if (rc != 0) {
        front_diag_free(&diag);
        return failures ? 1 : 0;
    }
    front_diag_free(&diag);
    char *err = NULL;
    Vm *vm = vm_load(bytes, len, &err);
    CHECK(vm != NULL);
    if (vm) {
        vm_jit_configure(vm, 1, 20, 1);
        int exit_code = 0;
        int run_rc = vm_run(vm, &exit_code, &err);
        CHECK(run_rc == 0);
        CHECK(vm->feedback != NULL);
        if (vm->feedback) {
            VmFeedback *vfb = (VmFeedback *)vm->feedback;
            int found = 0;
            for (size_t i = 0; vfb->regions && i < vfb->region_slots; i++) {
                VmFeedbackRegion *vr = vfb->regions[i];
                if (!vr) continue;
                found = 1;
                CHECK(vr->recording == 1);
                int any_local = 0;
                for (uint32_t s = 0; s < vr->nlocals; s++)
                    if (vr->local_tags[s]) any_local = 1;
                uint32_t branches = 0;
                for (uint32_t k = 0; k < vr->span; k++) branches += vr->branch_true[k] + vr->branch_false[k];
                CHECK(any_local || branches > 0 || vr->exec_count > 0);
            }
            CHECK(found);
        }
        vm_free(vm);
    }
    free(err); err = NULL;
    free(bytes);
    if (failures == 0) printf("test_feedback: ok\n");
    return failures ? 1 : 0;
}
