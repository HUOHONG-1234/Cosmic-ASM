/* CBC1 反汇编器：调试 JIT / x64 后端与文档示例用（cosmic dump file.cbc）。 */
#include "disasm.h"
#include "cb.h"
#include "isa.h"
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
};
_Static_assert(sizeof(OP_NAMES) / sizeof(OP_NAMES[0]) == OP_COUNT, "opcode name table out of sync with isa.h");

static uint32_t operand_bytes(unsigned char op) {
    switch (op) {
        case OP_PUSH_I64: case OP_SLEEP: return 8;
        case OP_PUSH_F64: case OP_PUSH_TEXT: case OP_PUSH_BIGINT:
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
        case OP_DELETE_GLOBAL: case OP_LOAD_UPVAL: case OP_STORE_UPVAL: case OP_LOAD_TAPE:
        case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: case OP_ARRAY: case OP_MATRIX:
        case OP_RECORD_NEW: case OP_FIELD_GET: case OP_SET_FIELD: case OP_START_BLOCK:
        case OP_EXIT: case OP_JUMP: case OP_REQUIRE_OK: case OP_TAPE_CREATE:
        case OP_TAPE_WRITE: case OP_TAPE_READ: case OP_GC_PIN: case OP_GC_UNPIN:
        case OP_CALLDLL: case OP_LOAD_GLOBAL_SOFT: case OP_CONCAT: case OP_MATCH_STATUS:
        case OP_MATCH_LAST_VALUE:
            return 4;
        case OP_CALL: case OP_PRINT: case OP_BASH: case OP_LOCK_BEGIN: case OP_PROTON:
        case OP_NUCLEAR_REACTOR: case OP_NEUTRON: case OP_SET_ENCODING:
        case OP_MATCH_GLOBAL: case OP_TRY_ENTER:
            return 8;
        case OP_DOG: return 12;
        case OP_ASK: return 9;
        case OP_CDLL: return 13;
        case OP_EXTERN: return 16;
        case OP_KILL: case OP_TAPE_MOVE: case OP_NBOMB: return 5;
        case OP_SET_LAST_STATUS: case OP_THE_WORLD: case OP_MATH_MODE: return 1;
        default: return 0;
    }
}

uint32_t cbc_operand_bytes(unsigned char opcode) {
    return opcode < OP_COUNT ? operand_bytes(opcode) : 0;
}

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
    if (len < CBC_HEADER_SIZE || memcmp(data, CBC_MAGIC, 4) != 0) {
        fprintf(out, "not a CBC1 bytecode file\n");
        return -1;
    }
    uint32_t entry = cbc_get_u32(data + 16);
    uint32_t const_count = cbc_get_u32(data + 20);
    uint32_t code_count = cbc_get_u32(data + 24);
    uint32_t func_count = cbc_get_u32(data + 36);
    uint32_t const_off = cbc_get_u32(data + 48);
    uint32_t code_off = cbc_get_u32(data + 52);
    uint32_t func_off = cbc_get_u32(data + 56);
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
    fprintf(out, "CBC1 math_mode=%u precision=%u entry=%u consts=%u code=%u funcs=%u\n",
            data[13], data[14], entry, const_count, code_count, func_count);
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
