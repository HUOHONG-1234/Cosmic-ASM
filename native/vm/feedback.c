/* v22: runtime type feedback metadata (no semantic side effects). */
#include "feedback.h"
#include "cb.h"
#include <string.h>

VmFeedback *feedback_new(void) {
    VmFeedback *fb = (VmFeedback *)xcalloc(1, sizeof(VmFeedback));
    return fb;
}

void feedback_free(VmFeedback *fb) {
    if (!fb) return;
    if (fb->regions) {
        for (size_t i = 0; i < fb->region_slots; i++) {
            VmFeedbackRegion *r = fb->regions[i];
            if (!r) continue;
            free(r->local_tags);
            free(r->local_poly);
            free(r->site_in);
            free(r->site_out);
            free(r->site_poly);
            free(r->call_kind);
            free(r->call_poly);
            free(r->call_target);
            free(r->call_argc);
            free(r->branch_true);
            free(r->branch_false);
            free(r);
        }
        free(fb->regions);
    }
    free(fb);
}

VmFeedbackRegion *feedback_find(VmFeedback *fb, uint32_t start_pc) {
    if (!fb || !fb->regions || start_pc >= fb->region_slots) return NULL;
    return fb->regions[start_pc];
}

VmFeedbackRegion *feedback_region(VmFeedback *fb, uint32_t start_pc, uint32_t end_pc, uint32_t nlocals) {
    if (!fb || end_pc <= start_pc) return NULL;
    if (start_pc >= fb->region_slots) {
        size_t slots = fb->region_slots ? fb->region_slots : 64;
        while (slots <= start_pc) slots *= 2;
        fb->regions = (VmFeedbackRegion **)xrealloc(fb->regions, slots * sizeof(VmFeedbackRegion *));
        memset(fb->regions + fb->region_slots, 0, (slots - fb->region_slots) * sizeof(VmFeedbackRegion *));
        fb->region_slots = slots;
    }
    if (fb->regions[start_pc]) return fb->regions[start_pc];
    VmFeedbackRegion *r = (VmFeedbackRegion *)xcalloc(1, sizeof(VmFeedbackRegion));
    r->start_pc = start_pc;
    r->end_pc = end_pc;
    r->span = end_pc - start_pc;
    r->nlocals = nlocals;
    r->local_tags = (uint8_t *)xcalloc(nlocals ? nlocals : 1, 1);
    r->local_poly = (uint8_t *)xcalloc(nlocals ? nlocals : 1, 1);
    r->site_in = (uint8_t *)xcalloc(r->span, 1);
    r->site_out = (uint8_t *)xcalloc(r->span, 1);
    r->site_poly = (uint8_t *)xcalloc(r->span, 1);
    r->call_kind = (uint8_t *)xcalloc(r->span, 1);
    r->call_poly = (uint8_t *)xcalloc(r->span, 1);
    r->call_target = (int32_t *)xcalloc(r->span, sizeof(int32_t));
    r->call_argc = (uint32_t *)xcalloc(r->span, sizeof(uint32_t));
    r->branch_true = (uint32_t *)xcalloc(r->span, sizeof(uint32_t));
    r->branch_false = (uint32_t *)xcalloc(r->span, sizeof(uint32_t));
    fb->regions[start_pc] = r;
    return r;
}

static uint32_t fb_off(const VmFeedbackRegion *r, uint32_t pc) {
    if (!r || pc < r->start_pc || pc >= r->end_pc) return 0xFFFFFFFFu;
    return pc - r->start_pc;
}

void feedback_record_local(VmFeedbackRegion *r, uint32_t pc, uint32_t slot, int tag, int store) {
    (void)pc;
    (void)store;
    if (!r || !r->recording || slot >= r->nlocals) return;
    uint8_t t = (uint8_t)(tag + 1);
    if (r->local_tags[slot] == 0) {
        r->local_tags[slot] = t;
    } else if (r->local_tags[slot] != t) {
        r->local_poly[slot] = 1;
    }
}

void feedback_record_site(VmFeedbackRegion *r, uint32_t pc, int in_tag, int out_tag) {
    if (!r || !r->recording) return;
    uint32_t off = fb_off(r, pc);
    if (off == 0xFFFFFFFFu) return;
    uint8_t in = (uint8_t)(in_tag + 1), out = (uint8_t)(out_tag + 1);
    if (r->site_in[off] == 0) r->site_in[off] = in;
    else if (r->site_in[off] != in) { r->site_poly[off] |= 1; }
    if (r->site_out[off] == 0) r->site_out[off] = out;
    else if (r->site_out[off] != out) { r->site_poly[off] |= 2; }
}

void feedback_record_branch(VmFeedbackRegion *r, uint32_t pc, int taken) {
    if (!r || !r->recording) return;
    uint32_t off = fb_off(r, pc);
    if (off == 0xFFFFFFFFu) return;
    if (taken) r->branch_true[off]++;
    else r->branch_false[off]++;
}

void feedback_record_call(VmFeedbackRegion *r, uint32_t pc, int kind, int32_t target, uint32_t argc) {
    if (!r || !r->recording) return;
    uint32_t off = fb_off(r, pc);
    if (off == 0xFFFFFFFFu) return;
    uint8_t k = (uint8_t)(kind & 0xFF);
    if (r->call_kind[off] == 0) {
        r->call_kind[off] = k;
        r->call_target[off] = target;
        r->call_argc[off] = argc;
    } else if (r->call_kind[off] != k || (kind == 1 && r->call_target[off] != target)) {
        r->call_poly[off] = 1;
    }
}

void feedback_record_deopt(VmFeedbackRegion *r, FbDeoptReason reason, int tag) {
    (void)tag;
    if (!r) return;
    r->deopt_count++;
    r->last_deopt_reason = (uint32_t)reason;
    r->stable_count = 0;
}

void feedback_note_exec(VmFeedbackRegion *r, int deopt) {
    if (!r) return;
    r->exec_count++;
    if (deopt) {
        r->deopt_count++;
        r->last_deopt_reason = FB_DEOPT_OTHER;
        r->stable_count = 0;
    } else {
        r->stable_count++;
    }
}

void feedback_report(const VmFeedback *fb, FILE *out) {
    if (!fb || !out) return;
    size_t count = 0;
    for (size_t i = 0; fb->regions && i < fb->region_slots; i++)
        if (fb->regions[i]) count++;
    fprintf(out, "[jit] feedback regions=%zu\n", count);
    if (!fb->regions) return;
    for (size_t i = 0; i < fb->region_slots; i++) {
        const VmFeedbackRegion *r = fb->regions[i];
        if (!r) continue;
        fprintf(out, "  [%u,%u) exec=%llu stable=%llu deopts=%llu reason=%u locals=%u%s\n",
                (unsigned)r->start_pc, (unsigned)r->end_pc,
                (unsigned long long)r->exec_count, (unsigned long long)r->stable_count,
                (unsigned long long)r->deopt_count, (unsigned)r->last_deopt_reason,
                (unsigned)r->nlocals, r->recording ? " recording" : "");
        for (uint32_t s = 0; s < r->nlocals; s++) {
            if (r->local_tags[s])
                fprintf(out, "    local %u tag=%u%s\n", (unsigned)s,
                        (unsigned)(r->local_tags[s] - 1), r->local_poly[s] ? " poly" : "");
        }
    }
}
