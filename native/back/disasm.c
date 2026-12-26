/* CBC2 反汇编器（兼容 CBC1 ESU legacy）：调试 JIT / x64 后端与文档示例用（cosmic dump file.cbc）。 */
#include "disasm.h"
#include "cb.h"
#include "isa.h"
#include "cbc.h"
#include "typeinfo.h"
#include <stdio.h>
#include <string.h>

static const char *const OP_NAMES[OP_COUNT] = {
    "nop", "push_i64", "push_f64", "push_text", "push_bigint", "push_none",
    "pop", "dup", "swap", "load_local", "store_local", "load_global",
    "store_global", "delete_global", "load_upval", "store_upval", "load_last",
    "load_tape", "add", "sub", "mul", "div", "idiv", "mod", "pow", "neg",
    "bitand", "bitor", "bitxor", "shl", "shr", "bitnot", "eq", "ne", "lt", "le",
    "gt", "ge", "and", "or", "not", "call", "jmp", "jmp_if_false", "jmp_if_true",
    "ret", "ret_none", "set_last", "set_last_status", "set_last_none", "print",
    "array", "matrix", "record_new", "field_get", "set_field", "start_block",
    "dog", "kill", "sleep", "exit", "bash", "ask", "jump", "require_ok",
    "tape_create", "tape_write", "tape_read", "tape_move", "gc_pin", "gc_unpin",
    "the_world", "lock_begin", "lock_end", "proton", "nuclear_reactor",
    "neutron", "nbomb", "calldll", "cdll", "extern", "block_end",
    "load_global_soft", "concat", "math_mode", "set_encoding", "match_status",
    "match_last_value", "match_global", "try_enter", "try_leave",
    "load_index", "store_index",
};
_Static_assert(sizeof(OP_NAMES) / sizeof(OP_NAMES[0]) == OP_COUNT, "opcode name table out of sync with isa.h");

/* v21: cbc_operand_bytes now lives in isa/cbc.c (shared with the verifier). */
static uint32_t operand_bytes(unsigned char op) { return cbc_operand_bytes(op); }

const char *cbc_opcode_name(unsigned char opcode) {
    return opcode < OP_COUNT ? OP_NAMES[opcode] : "?";
}

static void dump_const(const unsigned char *data, size_t len, const uint32_t *offsets, uint32_t count, uint32_t index, FILE *out) {
    if (index >= count || offsets[index] >= len) { fprintf(out, " ?"); return; }
    uint32_t off = offsets[index];
    unsigned char tag = data[off];
    if (tag == CONST_I64 || tag == CONST_F64) {
        if (off + 9 > len) { fprintf(out, " ?"); return; }
        uint64_t raw = (uint64_t)cbc_get_u32(data + off + 1) | ((uint64_t)cbc_get_u32(data + off + 5) << 32);
        if (tag == CONST_I64) {
            fprintf(out, " (i64 %lld)", (long long)(int64_t)raw);
        } else {
            double value = 0;
            memcpy(&value, &raw, 8);
            fprintf(out, " (f64 %.17g)", value);
        }
    } else if (off + 5 <= len) {
        uint32_t n = cbc_get_u32(data + off + 1);
        if (off + 5 + n <= len) fprintf(out, " (text \"%.*s\")", (int)n, (const char *)(data + off + 5));
    }
}

int bc_disasm(const unsigned char *data, size_t len, FILE *out) {
    CbcImage img;
    char *ierr = NULL;
    if (!cbc_open(data, len, &img, &ierr)) {
        fprintf(out, "%s\n", ierr ? ierr : "not a bytecode file");
        free(ierr);
        return -1;
    }
    uint32_t entry = img.entry_pc;
    uint32_t const_count = img.const_count;
    uint32_t code_count = img.code_count;
    uint32_t func_count = img.func_count;
    uint32_t const_off = img.const_off;
    uint32_t code_off = img.code_off;
    uint32_t func_off = img.func_off;
    uint32_t *offsets = (uint32_t *)xcalloc(const_count ? const_count : 1, sizeof(uint32_t));
    size_t pos = const_off;
    for (uint32_t i = 0; i < const_count && pos < len; ++i) {
        offsets[i] = (uint32_t)pos;
        unsigned char tag = data[pos++];
        if (tag == CONST_I64 || tag == CONST_F64) pos += 8;
        else {
            if (pos + 4 > len) break;
            uint32_t n = cbc_get_u32(data + pos);
            pos += 4 + n;
        }
    }
    if (img.version == 2)
        fprintf(out, "CBC2 version=2 isa=%u math_mode=%u precision=%u flags=0x%04x types=%s entry=%u consts=%u code=%u funcs=%u threads=%u\n",
                img.isa_version, img.math_mode, img.precision, img.flags, img.has_types ? "yes" : "no",
                entry, const_count, code_count, func_count, (unsigned)img.flags2);
    else
        fprintf(out, "CBC1 (ESU legacy) math_mode=%u precision=%u types=no entry=%u consts=%u code=%u funcs=%u\n",
                img.math_mode, img.precision, entry, const_count, code_count, func_count);
    for (uint32_t i = 0; i < func_count; ++i) {
        size_t off = func_off + (size_t)i * 24;
        if (off + 24 > len) break;
        uint32_t name_idx = cbc_get_u32(data + off);
        fprintf(out, "func %u:", i);
        dump_const(data, len, offsets, const_count, name_idx, out);
        fprintf(out, " entry=%u argc=%u locals=%u flags=%u parent=%u\n",
                cbc_get_u32(data + off + 4), cbc_get_u32(data + off + 8),
                cbc_get_u32(data + off + 12), cbc_get_u32(data + off + 16),
                cbc_get_u32(data + off + 20));
    }
    uint32_t pc = 0;
    while (pc < code_count && code_off + pc < len) {
        uint32_t start = pc;
        unsigned char op = data[code_off + pc++];
        if (op >= OP_COUNT) {
            fprintf(out, "  %5u: <bad opcode %u>\n", start, op);
            break;
        }
        fprintf(out, "  %5u: %s", start, OP_NAMES[op]);
        uint32_t bytes = operand_bytes(op);
        for (uint32_t i = 0; i + 4 <= bytes && code_off + pc + 4 <= len; i += 4) {
            uint32_t value = cbc_get_u32(data + code_off + pc);
            fprintf(out, " %u", value);
            if (op == OP_PUSH_F64 || op == OP_PUSH_TEXT || op == OP_LOAD_GLOBAL ||
                op == OP_STORE_GLOBAL || op == OP_DELETE_GLOBAL || op == OP_LOAD_GLOBAL_SOFT) {
                dump_const(data, len, offsets, const_count, value, out);
            }
            pc += 4;
        }
        pc = start + 1 + bytes;
        fprintf(out, "\n");
    }
    free(offsets);
    return 0;
}

static const char *site_kind_name(uint8_t kind) {
    switch (kind) {
        case TSITE_LOAD_LOCAL: return "load_local";
        case TSITE_STORE_LOCAL: return "store_local";
        case TSITE_BINARY: return "binary";
        case TSITE_COMPARE: return "compare";
        case TSITE_LOAD_INDEX: return "load_index";
        case TSITE_STORE_INDEX: return "store_index";
        case TSITE_CALL: return "call";
        case TSITE_GLOBAL_LOAD: return "global_load";
        case TSITE_GLOBAL_STORE: return "global_store";
        case TSITE_RETURN: return "return";
        case TSITE_OTHER: return "other";
        default: return "?";
    }
}

int bc_types_summary(const unsigned char *data, size_t len, FILE *out) {
    CbcImage img;
    char *e = NULL;
    if (!cbc_open(data, len, &img, &e)) {
        fprintf(out, "%s\n", e ? e : "not a bytecode file");
        free(e);
        return -1;
    }
    if (!img.has_types) {
        fprintf(out, "TYPES none\n");
        return 0;
    }
    TypeInfo ti;
    if (!typeinfo_parse_blob(data + img.types_off, img.types_size, &img, &ti, &e)) {
        fprintf(out, "%s\n", e ? e : "corrupt CBC2 types: invalid section");
        free(e);
        return -1;
    }
    fprintf(out, "TYPES version=%u size=%u nfuncs=%u nglobals=%u\n", (unsigned)TYP1_VERSION,
            (unsigned)img.types_size, (unsigned)ti.nfuncs, (unsigned)ti.nglobals);
    for (uint32_t i = 0; i < ti.nfuncs; i++) {
        const TypeFuncInfo *f = &ti.funcs[i];
        fprintf(out, "func %u entry=%u locals=%u sites=%u flags=0x%x return=%s\n",
                (unsigned)f->func_index, (unsigned)f->entry_pc, (unsigned)f->nlocals,
                (unsigned)f->nsite, (unsigned)f->func_flags, typeinfo_type_name(f->return_type));
        for (uint32_t l = 0; l < f->nlocals; l++)
            fprintf(out, "  local %u: %s flags=0x%02x\n", (unsigned)l,
                    typeinfo_type_name(f->locals[l].type), (unsigned)f->locals[l].flags);
        for (uint32_t s = 0; s < f->nsite; s++) {
            const TypeSite *st = &f->sites[s];
            fprintf(out, "  site pc=%u kind=%s in=%s out=%s flags=0x%02x aux=%u\n",
                    (unsigned)st->pc, site_kind_name(st->kind), typeinfo_type_name(st->in_type),
                    typeinfo_type_name(st->out_type), (unsigned)st->flags, (unsigned)st->aux);
        }
    }
    for (uint32_t g = 0; g < ti.nglobals; g++)
        fprintf(out, "global name_const=%u flags=0x%x\n", (unsigned)ti.globals[g].name_const,
                (unsigned)ti.globals[g].flags);
    typeinfo_free(&ti);
    return 0;
}
