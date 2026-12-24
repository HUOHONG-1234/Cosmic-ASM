#ifndef COSMIC_VM_FEEDBACK_H
#define COSMIC_VM_FEEDBACK_H

/* v22: conservative runtime type feedback for optimistic JIT tiers.
 * Cold code never allocates a VmFeedback; hot loops get a region lazily. */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef enum {
    FB_DEOPT_NONE = 0,
    FB_DEOPT_TYPE = 1,
    FB_DEOPT_OVERFLOW = 2,
    FB_DEOPT_DIVZERO = 3,
    FB_DEOPT_BOUNDS = 4,
    FB_DEOPT_GUARD = 5,
    FB_DEOPT_OTHER = 6
} FbDeoptReason;

typedef struct VmFeedbackRegion {
    uint32_t start_pc, end_pc;
    uint32_t nlocals;
    uint32_t span;
    int recording;
    uint64_t exec_count;
    uint64_t stable_count;
    uint64_t deopt_count;
    uint32_t last_deopt_reason;
    /* local slot tags: 0 = unset, else VTag+1; poly marks conflicting writes */
    uint8_t *local_tags;
    uint8_t *local_poly;
    /* per-pc site info indexed by pc - start_pc */
    uint8_t *site_in, *site_out, *site_poly;
    /* call sites: kind 0 unknown, 1 user, 2 builtin, 3 host */
    uint8_t *call_kind, *call_poly;
    int32_t *call_target;
    uint32_t *call_argc;
    /* conditional branch outcomes at jmp pc */
    uint32_t *branch_true, *branch_false;
} VmFeedbackRegion;

typedef struct VmFeedback {
    VmFeedbackRegion **regions;
    size_t region_slots;
    uint64_t total_backedges;
    uint64_t total_sites;
} VmFeedback;

VmFeedback *feedback_new(void);
void feedback_free(VmFeedback *fb);
VmFeedbackRegion *feedback_region(VmFeedback *fb, uint32_t start_pc, uint32_t end_pc, uint32_t nlocals);
VmFeedbackRegion *feedback_find(VmFeedback *fb, uint32_t start_pc);

void feedback_record_local(VmFeedbackRegion *r, uint32_t pc, uint32_t slot, int tag, int store);
void feedback_record_site(VmFeedbackRegion *r, uint32_t pc, int in_tag, int out_tag);
void feedback_record_branch(VmFeedbackRegion *r, uint32_t pc, int taken);
void feedback_record_call(VmFeedbackRegion *r, uint32_t pc, int kind, int32_t target, uint32_t argc);
void feedback_record_deopt(VmFeedbackRegion *r, FbDeoptReason reason, int tag);
void feedback_note_exec(VmFeedbackRegion *r, int deopt);
void feedback_report(const VmFeedback *fb, FILE *out);

#endif
