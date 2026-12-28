/* v21: shared CBC1/CBC2 bytecode support (see cbc.h). */
#include "cbc.h"
#include "isa.h"
#include "typeinfo.h"
#include "cb.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static uint16_t rd16(const unsigned char *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}
static void wr32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static int set_err(char **err, const char *fmt, ...) {
    if (err) {
        char buf[256];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        free(*err);
        *err = xstrdup(buf);
    }
    return 0;
}

uint32_t cbc_operand_bytes(unsigned char op) {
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

int cbc_is_bytecode(const unsigned char *data, size_t len) {
    if (!data || len < 4) return 0;
    return memcmp(data, CBC1_MAGIC, 4) == 0 || memcmp(data, CBC2_MAGIC, 4) == 0;
}
int cbc_is_cbc2(const unsigned char *data, size_t len) {
    return data && len >= 4 && memcmp(data, CBC2_MAGIC, 4) == 0;
}

static int valid_bigint_text(const unsigned char *p, uint32_t n) {
    if (n == 0) return 0;
    size_t i = 0;
    if (p[0] == '-' || p[0] == '+') i = 1;
    if (i >= n) return 0;
    for (; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return 0;
    }
    return 1;
}

/* ---------- CBC2 verifier ---------- */

static int verify_cbc2(const unsigned char *data, size_t len, CbcImage *out, char **err) {
    if (!data || len < CBC2_HEADER_SIZE) return set_err(err, "corrupt CBC2: truncated header");
    if (memcmp(data, CBC2_MAGIC, 4) != 0) return set_err(err, "not a CBC2 bytecode file");
    uint16_t version = rd16(data + 4);
    if (version != CBC2_VERSION) return set_err(err, "unsupported CBC2 version %u", (unsigned)version);
    uint16_t flags = rd16(data + 6);
    if (flags & (uint16_t)~CBC_FLAG_KNOWN)
        return set_err(err, "corrupt CBC2: reserved flag bits set (0x%04x)", (unsigned)flags);
    if ((flags & CBC_FLAG_STRICT) && (flags & CBC_FLAG_TOLERANT))
        return set_err(err, "strict and tolerant are mutually exclusive");
    uint32_t caps = rd32(data + 8);
    uint8_t target = data[12];
    if (target > TARGET_LINUX64)
        return set_err(err, "corrupt CBC2: invalid target %u (this bytecode was compiled for a different platform target)",
                       (unsigned)target);
    uint8_t math_mode = data[13];
    if (math_mode > MATH_MODE_MAX) return set_err(err, "corrupt CBC2: invalid math_mode %u", (unsigned)math_mode);
    uint8_t precision = data[14];
    if (precision > 17) return set_err(err, "corrupt CBC2: invalid precision %u", (unsigned)precision);
    uint8_t cpu_tier = data[15];
    if (cpu_tier > CPU_HDR_V2B) return set_err(err, "corrupt CBC2: invalid cpu_tier %u", (unsigned)cpu_tier);

    uint32_t entry_pc = rd32(data + 16);
    uint32_t const_count = rd32(data + 20);
    uint32_t code_count = rd32(data + 24);
    uint32_t local_max = rd32(data + 28);
    uint32_t stack_max = rd32(data + 32);
    uint32_t func_count = rd32(data + 36);
    uint32_t line_off = rd32(data + 40);
    uint32_t line_count = rd32(data + 44);
    uint32_t const_off = rd32(data + 48);
    uint32_t code_off = rd32(data + 52);
    uint32_t func_off = rd32(data + 56);
    uint32_t crc_stored = rd32(data + 60);

    uint32_t sec_table_off = rd32(data + 64);
    uint16_t sec_count = rd16(data + 68);
    uint16_t header_size = rd16(data + 70);
    uint16_t isa_version = rd16(data + 72);
    uint16_t flags2 = rd16(data + 74);
    uint32_t required_features = rd32(data + 76);
    uint32_t types_off = rd32(data + 80);
    uint32_t types_size = rd32(data + 84);
    int has_types = (required_features & CBC2_FEAT_TYPES) != 0;

    if (header_size != CBC2_HEADER_SIZE) return set_err(err, "corrupt CBC2: header_size %u", (unsigned)header_size);
    if (isa_version != CBC2_ISA_VERSION) return set_err(err, "unsupported CBC2 isa_version %u", (unsigned)isa_version);
    if (flags2 > 64) return set_err(err, "corrupt CBC2: invalid threads hint (flags2 > 64)");
    if (rd32(data + 88) != 0 || rd32(data + 92) != 0)
        return set_err(err, "corrupt CBC2: reserved header fields non-zero");
    if (required_features & ~(CBC2_FEAT_PYINT | CBC2_FEAT_TOLERANT | CBC2_FEAT_TYPES))
        return set_err(err, "unsupported CBC2 feature bits 0x%x", (unsigned)required_features);
    uint32_t want_feat = (math_mode == MATH_PYINT ? CBC2_FEAT_PYINT : 0u) |
                         ((flags & CBC_FLAG_TOLERANT) ? CBC2_FEAT_TOLERANT : 0u);
    if ((required_features & ~CBC2_FEAT_TYPES) != want_feat)
        return set_err(err, "corrupt CBC2: required_features 0x%x does not match header flags/math_mode", (unsigned)required_features);

    if (code_count == 0) return set_err(err, "corrupt CBC2: empty code section");
    if (entry_pc >= code_count) return set_err(err, "corrupt CBC2: entry_pc out of range");
    if (code_off > len || code_count > len - code_off) return set_err(err, "corrupt CBC2: code section out of range");
    if (has_types) {
        if (types_size < 16 || types_off > len || types_size > len - types_off ||
            (size_t)types_off + types_size != len)
            return set_err(err, "corrupt CBC2: types section out of range");
        if ((size_t)types_off < (size_t)code_off + code_count)
            return set_err(err, "corrupt CBC2: types section overlaps code");
    } else if (types_off != 0 || types_size != 0) {
        return set_err(err, "corrupt CBC2: types header fields non-zero without TYPES feature");
    }
    if (const_off > len) return set_err(err, "corrupt CBC2: const section out of range");
    if (func_off > len || func_count > (len - func_off) / 24) return set_err(err, "corrupt CBC2: function table out of range");
    if (line_off > len || line_count > (len - line_off) / 8) return set_err(err, "corrupt CBC2: line table out of range");
    if (local_max > (1u << 20)) return set_err(err, "corrupt CBC2: local_max too large");
    if (func_count > (1u << 20) || line_count > (1u << 22)) return set_err(err, "corrupt CBC2: table too large");

    if (sec_count < 4 || sec_count > CBC2_MAX_SECTIONS)
        return set_err(err, "corrupt CBC2: bad section count %u", (unsigned)sec_count);
    if (sec_table_off < CBC2_HEADER_SIZE || sec_table_off > len ||
        (size_t)sec_count * CBC2_SECTION_ENTRY_SIZE > len - sec_table_off)
        return set_err(err, "corrupt CBC2: section table out of range");
    size_t table_end = (size_t)sec_table_off + (size_t)sec_count * CBC2_SECTION_ENTRY_SIZE;

    CbcSection secs[CBC2_MAX_SECTIONS];
    memset(secs, 0, sizeof(secs));
    int seen[5] = { 0, 0, 0, 0, 0 };
    for (int i = 0; i < (int)sec_count; i++) {
        const unsigned char *p = data + sec_table_off + (size_t)i * CBC2_SECTION_ENTRY_SIZE;
        CbcSection s;
        s.id = rd32(p);
        s.offset = rd32(p + 4);
        s.size = rd32(p + 8);
        s.flags = rd32(p + 12);
        if (s.flags & ~CBC2_SECTION_FLAG_CRITICAL)
            return set_err(err, "corrupt CBC2: unknown section flags 0x%x", (unsigned)s.flags);
        if (s.offset > len || s.size > len - s.offset)
            return set_err(err, "corrupt CBC2: section %u out of range", (unsigned)s.id);
        if (s.size && s.offset < table_end)
            return set_err(err, "corrupt CBC2: section %u overlaps header/table", (unsigned)s.id);
        if (s.id >= 1 && s.id <= 4) {
            if (seen[s.id]) return set_err(err, "corrupt CBC2: duplicate section %u", (unsigned)s.id);
            seen[s.id] = 1;
            secs[s.id].id = s.id;
            secs[s.id].offset = s.offset;
            secs[s.id].size = s.size;
        } else if (s.flags & CBC2_SECTION_FLAG_CRITICAL) {
            return set_err(err, "unsupported CBC2 critical section %u", (unsigned)s.id);
        }
    }
    for (int id = 1; id <= 4; id++) {
        if (!seen[id]) return set_err(err, "corrupt CBC2: missing section %d", id);
    }
    if (secs[CBC2_SECTION_CONST].offset != const_off)
        return set_err(err, "corrupt CBC2: const section offset mismatch");
    if (secs[CBC2_SECTION_FUNC].offset != func_off || secs[CBC2_SECTION_FUNC].size != func_count * 24u)
        return set_err(err, "corrupt CBC2: func section mismatch");
    if (secs[CBC2_SECTION_LINE].offset != line_off || secs[CBC2_SECTION_LINE].size != line_count * 8u)
        return set_err(err, "corrupt CBC2: line section mismatch");
    if (secs[CBC2_SECTION_CODE].offset != code_off || secs[CBC2_SECTION_CODE].size != code_count)
        return set_err(err, "corrupt CBC2: code section mismatch");

    /* section overlap check */
    for (int i = 0; i < (int)sec_count; i++) {
        const unsigned char *pi = data + sec_table_off + (size_t)i * CBC2_SECTION_ENTRY_SIZE;
        uint32_t oi = rd32(pi + 4), si = rd32(pi + 8);
        if (!si) continue;
        if (has_types && (size_t)oi + si > types_off)
            return set_err(err, "corrupt CBC2: section %u overlaps types section", (unsigned)rd32(pi));
        for (int j = i + 1; j < (int)sec_count; j++) {
            const unsigned char *pj = data + sec_table_off + (size_t)j * CBC2_SECTION_ENTRY_SIZE;
            uint32_t oj = rd32(pj + 4), sj = rd32(pj + 8);
            if (!sj) continue;
            if ((size_t)oi < (size_t)oj + sj && (size_t)oj < (size_t)oi + si)
                return set_err(err, "corrupt CBC2: overlapping sections");
        }
    }

    /* CRC32 over the whole file with the CRC field zeroed */
    {
        unsigned char *copy = (unsigned char *)xmalloc(len);
        memcpy(copy, data, len);
        memset(copy + 60, 0, 4);
        uint32_t crc = crc32_compute(copy, len);
        free(copy);
        if (crc != crc_stored) return set_err(err, "bytecode checksum mismatch");
    }

    unsigned char *tags = NULL;
    unsigned char *boundary = NULL;
    uint8_t *is_func = NULL;
    int *depth = NULL;
    uint32_t *queue = NULL;
    int rc = 0;
    char *local_err = NULL;
    #define VFAIL(...) do { set_err(&local_err, __VA_ARGS__); goto vfail; } while (0)

    /* ---- constant pool ---- */
    size_t cpos = const_off, cend = (size_t)const_off + secs[CBC2_SECTION_CONST].size;
    if (const_count > secs[CBC2_SECTION_CONST].size) VFAIL("corrupt CBC2: const_count exceeds const section size");
    tags = (unsigned char *)xcalloc(const_count ? const_count : 1, 1);
    for (uint32_t i = 0; i < const_count; i++) {
        if (cpos >= cend) VFAIL("corrupt CBC2: constant pool truncated");
        unsigned char tag = data[cpos++];
        if (tag == CONST_I64 || tag == CONST_F64) {
            if (cend - cpos < 8) VFAIL("corrupt CBC2: constant pool truncated");
            cpos += 8;
        } else if (tag == CONST_TEXT || tag == CONST_BIGINT) {
            if (cend - cpos < 4) VFAIL("corrupt CBC2: constant pool truncated");
            uint32_t n = rd32(data + cpos);
            cpos += 4;
            if (n > cend - cpos) VFAIL("corrupt CBC2: constant length out of range");
            if (tag == CONST_BIGINT && !valid_bigint_text(data + cpos, n))
                VFAIL("corrupt CBC2: invalid bigint constant text");
            cpos += n;
        } else {
            VFAIL("corrupt CBC2: invalid constant tag %u", (unsigned)tag);
        }
        tags[i] = tag;
    }
    if (cpos != cend) VFAIL("corrupt CBC2: constant pool size mismatch");

    /* ---- function table ---- */
    is_func = (uint8_t *)xcalloc(code_count + 1, 1);
    uint32_t *func_entries = (uint32_t *)xmalloc((size_t)(func_count ? func_count : 1) * sizeof(uint32_t));
    for (uint32_t i = 0; i < func_count; i++) {
        const unsigned char *p = data + func_off + (size_t)i * 24;
        uint32_t name_idx = rd32(p), entry = rd32(p + 4), argc = rd32(p + 8), locals = rd32(p + 12);
        uint32_t fflags = rd32(p + 16), parent = rd32(p + 20);
        if (name_idx >= const_count || tags[name_idx] != CONST_TEXT)
            { free(func_entries); VFAIL("corrupt CBC2: function %u name is not a text constant", i); }
        if (fflags & ~(uint32_t)(FUNC_FLAG_NESTED | FUNC_FLAG_BLOCK | FUNC_FLAG_LOOP | FUNC_FLAG_INHERIT))
            { free(func_entries); VFAIL("corrupt CBC2: function %u has unknown flags", i); }
        if (argc > locals || locals > (1u << 20))
            { free(func_entries); VFAIL("corrupt CBC2: function %u has invalid argc/locals", i); }
        if (locals > local_max)
            { free(func_entries); VFAIL("corrupt CBC2: function %u locals exceed local_max", i); }
        if (parent != 0xFFFFFFFFu && parent >= func_count)
            { free(func_entries); VFAIL("corrupt CBC2: function %u parent out of range", i); }
        if (entry >= code_count)
            { free(func_entries); VFAIL("corrupt CBC2: function %u entry out of range", i); }
        is_func[entry] = 1;
        func_entries[i] = entry;
    }

    /* ---- code linear decode ---- */
    boundary = (unsigned char *)xcalloc(code_count + 1, 1);
    boundary[0] = 1;
    {
        size_t pos = 0;
        while (pos < code_count) {
            boundary[pos] = 1;
            unsigned char op = data[code_off + pos];
            if (op >= OP_COUNT) { free(func_entries); VFAIL("corrupt CBC2: invalid opcode %u at %u", (unsigned)op, (unsigned)pos); }
            uint32_t ob = cbc_operand_bytes(op);
            if (ob > code_count - pos - 1) { free(func_entries); VFAIL("corrupt CBC2: truncated instruction at %u", (unsigned)pos); }
            pos += 1 + ob;
        }
        boundary[code_count] = 1;
    }
    if (!boundary[entry_pc]) { free(func_entries); VFAIL("corrupt CBC2: entry_pc is not an instruction boundary"); }
    for (uint32_t i = 0; i < func_count; i++) {
        if (!boundary[func_entries[i]]) { free(func_entries); VFAIL("corrupt CBC2: function %u entry is not an instruction boundary", i); }
    }
    free(func_entries);

    /* ---- line table ---- */
    for (uint32_t i = 0; i < line_count; i++) {
        const unsigned char *p = data + line_off + (size_t)i * 8;
        uint32_t pc = rd32(p);
        if (pc > code_count) VFAIL("corrupt CBC2: line table pc out of range");
        if (pc != code_count && !boundary[pc]) VFAIL("corrupt CBC2: line table pc is not an instruction boundary");
        if (i > 0) {
            uint32_t prev = rd32(data + line_off + (size_t)(i - 1) * 8);
            if (pc < prev) VFAIL("corrupt CBC2: line table not sorted");
        }
    }

    /* ---- per-instruction semantic + stack effect checks ---- */
    {
        size_t pos = 0;
        while (pos < code_count) {
            unsigned char op = data[code_off + pos];
            uint32_t ob = cbc_operand_bytes(op);
            const unsigned char *ip = data + code_off + pos + 1;
            #define IS_TEXT(v) ((v) < const_count && tags[(v)] == CONST_TEXT)
            switch (op) {
                case OP_PUSH_F64:
                    if (!(rd32(ip) < const_count && tags[rd32(ip)] == CONST_F64)) VFAIL("corrupt CBC2: PUSH_F64 const mismatch");
                    break;
                case OP_PUSH_TEXT:
                    if (!IS_TEXT(rd32(ip))) VFAIL("corrupt CBC2: PUSH_TEXT const mismatch");
                    break;
                case OP_PUSH_BIGINT:
                    if (!(rd32(ip) < const_count && tags[rd32(ip)] == CONST_BIGINT)) VFAIL("corrupt CBC2: PUSH_BIGINT const mismatch");
                    break;
                case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
                    if (rd32(ip) >= local_max) VFAIL("corrupt CBC2: local slot out of range");
                    break;
                case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
                    if (local_max == 0 || rd32(ip) >= (1u << 20)) VFAIL("corrupt CBC2: upvalue slot out of range");
                    break;
                case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_DELETE_GLOBAL: case OP_LOAD_GLOBAL_SOFT:
                case OP_LOAD_TAPE: case OP_TAPE_CREATE: case OP_TAPE_WRITE: case OP_TAPE_READ:
                case OP_GC_PIN: case OP_GC_UNPIN: case OP_KILL: case OP_CALLDLL:
                    if (!IS_TEXT(rd32(ip))) VFAIL("corrupt CBC2: opcode %u name const mismatch", (unsigned)op);
                    break;
                case OP_TAPE_MOVE:
                    if (!IS_TEXT(rd32(ip)) || ip[4] > 1) VFAIL("corrupt CBC2: TAPE_MOVE operand invalid");
                    break;
                case OP_CALL:
                    if (!IS_TEXT(rd32(ip)) || rd32(ip + 4) > (1u << 20)) VFAIL("corrupt CBC2: CALL operand invalid");
                    break;
                case OP_PRINT: {
                    uint32_t enc = rd32(ip);
                    if (enc != 0xFFFFFFFFu && !IS_TEXT(enc)) VFAIL("corrupt CBC2: PRINT encoding const mismatch");
                    break;
                }
                case OP_BASH:
                    if (!IS_TEXT(rd32(ip)) || !IS_TEXT(rd32(ip + 4))) VFAIL("corrupt CBC2: BASH const mismatch");
                    break;
                case OP_ASK: {
                    uint32_t prompt = rd32(ip + 4);
                    if (!IS_TEXT(rd32(ip)) || (prompt != 0xFFFFFFFFu && !IS_TEXT(prompt)))
                        VFAIL("corrupt CBC2: ASK const mismatch");
                    if (ip[8] > 1) VFAIL("corrupt CBC2: ASK secret flag invalid");
                    break;
                }
                case OP_JUMP:
                    /* target line is resolved dynamically against the line table */
                    break;
                case OP_REQUIRE_OK: case OP_EXIT:
                    break;
                case OP_DOG: {
                    uint32_t map = rd32(ip + 4), cond = rd32(ip + 8);
                    if (!IS_TEXT(rd32(ip)) || (map != 0xFFFFFFFFu && !IS_TEXT(map)) ||
                        (cond != 0xFFFFFFFFu && !IS_TEXT(cond)))
                        VFAIL("corrupt CBC2: DOG const mismatch");
                    break;
                }
                case OP_LOCK_BEGIN:
                    if (!IS_TEXT(rd32(ip))) VFAIL("corrupt CBC2: LOCK_BEGIN const mismatch");
                    break;
                case OP_PROTON: case OP_NUCLEAR_REACTOR: case OP_NEUTRON:
                    if (!IS_TEXT(rd32(ip)) || !IS_TEXT(rd32(ip + 4))) VFAIL("corrupt CBC2: const mismatch");
                    break;
                case OP_NBOMB:
                    if (!IS_TEXT(rd32(ip)) || ip[4] > 1) VFAIL("corrupt CBC2: NBOMB operand invalid");
                    break;
                case OP_CDLL:
                    if (ip[0] > 2 || !IS_TEXT(rd32(ip + 1)) || !IS_TEXT(rd32(ip + 5)) || rd32(ip + 9) > (1u << 20))
                        VFAIL("corrupt CBC2: CDLL operand invalid");
                    break;
                case OP_EXTERN:
                    if (!IS_TEXT(rd32(ip)) || !IS_TEXT(rd32(ip + 4)) || !IS_TEXT(rd32(ip + 8)) || !IS_TEXT(rd32(ip + 12)))
                        VFAIL("corrupt CBC2: EXTERN const mismatch");
                    break;
                case OP_MATH_MODE:
                    if (ip[0] > MATH_MODE_MAX) VFAIL("corrupt CBC2: invalid MATH_MODE value %u", (unsigned)ip[0]);
                    break;
                case OP_SET_LAST_STATUS:
                    if (ip[0] > LAST_STOP) VFAIL("corrupt CBC2: invalid last status %u", (unsigned)ip[0]);
                    break;
                case OP_THE_WORLD:
                    if (ip[0] > 2) VFAIL("corrupt CBC2: invalid THE_WORLD op %u", (unsigned)ip[0]);
                    break;
                case OP_START_BLOCK:
                    if (rd32(ip) >= func_count) VFAIL("corrupt CBC2: block index out of range");
                    break;
                case OP_SET_ENCODING:
                    if (!IS_TEXT(rd32(ip)) || !IS_TEXT(rd32(ip + 4))) VFAIL("corrupt CBC2: SET_ENCODING const mismatch");
                    break;
                case OP_MATCH_STATUS: case OP_MATCH_LAST_VALUE:
                    if (!IS_TEXT(rd32(ip))) VFAIL("corrupt CBC2: MATCH const mismatch");
                    break;
                case OP_MATCH_GLOBAL:
                    if (!IS_TEXT(rd32(ip)) || !IS_TEXT(rd32(ip + 4))) VFAIL("corrupt CBC2: MATCH_GLOBAL const mismatch");
                    break;
                case OP_JMP: case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                    uint32_t t = rd32(ip);
                    if (t > code_count || (t < code_count && !boundary[t]))
                        VFAIL("corrupt CBC2: jump target is not an instruction boundary");
                    break;
                }
                case OP_TRY_ENTER: {
                    uint32_t c = rd32(ip), f = rd32(ip + 4);
                    if (c != 0xFFFFFFFFu && (c > code_count || !boundary[c]))
                        VFAIL("corrupt CBC2: try catch target is not an instruction boundary");
                    if (f != 0xFFFFFFFFu && (f > code_count || !boundary[f]))
                        VFAIL("corrupt CBC2: try finally target is not an instruction boundary");
                    break;
                }
                default:
                    break;
            }
            #undef IS_TEXT
            pos += 1 + ob;
        }
    }

    /* ---- stack depth abstract interpretation ---- */
    depth = (int *)xmalloc((size_t)code_count * sizeof(int));
    for (uint32_t i = 0; i < code_count; i++) depth[i] = -1;
    queue = (uint32_t *)xmalloc(((size_t)code_count + 1) * sizeof(uint32_t));
    size_t qhead = 0, qtail = 0;
    depth[entry_pc] = 0;
    queue[qtail++] = entry_pc;
    for (uint32_t i = 0; i < func_count; i++) {
        const unsigned char *p = data + func_off + (size_t)i * 24;
        uint32_t entry = rd32(p + 4);
        if (depth[entry] == -1) { depth[entry] = 0; queue[qtail++] = entry; }
        else if (depth[entry] != 0) VFAIL("corrupt CBC2: conflicting stack depth at function entry");
    }
    while (qhead < qtail) {
        uint32_t pos = queue[qhead++];
        int d = depth[pos];
        unsigned char op = data[code_off + pos];
        uint32_t ob = cbc_operand_bytes(op);
        const unsigned char *ip = data + code_off + pos + 1;
        uint32_t next = pos + 1 + ob;
        int need = 0;
        int delta = 0;
        switch (op) {
            case OP_PUSH_I64: case OP_PUSH_F64: case OP_PUSH_TEXT: case OP_PUSH_BIGINT: case OP_PUSH_NONE:
            case OP_LOAD_LOCAL: case OP_LOAD_GLOBAL: case OP_LOAD_UPVAL: case OP_LOAD_LAST:
            case OP_LOAD_TAPE: case OP_LOAD_GLOBAL_SOFT: case OP_TAPE_READ:
            case OP_MATCH_STATUS: case OP_MATCH_LAST_VALUE: case OP_MATCH_GLOBAL:
                need = 0; delta = 1; break;
            case OP_POP: need = 1; delta = -1; break;
            case OP_DUP: need = 1; delta = 1; break;
            case OP_SWAP: need = 2; delta = 0; break;
            case OP_STORE_LOCAL: case OP_STORE_GLOBAL: case OP_STORE_UPVAL: case OP_TAPE_WRITE:
            case OP_SET_LAST: case OP_RET:
                need = 1; delta = -1; break;
            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW:
            case OP_BITAND: case OP_BITOR: case OP_BITXOR: case OP_SHL: case OP_SHR:
            case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
            case OP_AND: case OP_OR:
                need = 2; delta = -1; break;
            case OP_NEG: case OP_BITNOT: case OP_NOT:
                need = 1; delta = 0; break;
            case OP_CALL: { uint32_t argc = rd32(ip + 4); need = (int)(argc > 4096 ? 4097 : argc); delta = 1 - need; break; }
            case OP_PRINT: { uint32_t n = rd32(ip + 4); need = (int)(n > 4096 ? 4097 : n); delta = -need; break; }
            case OP_ARRAY: case OP_RECORD_NEW: case OP_CONCAT: { uint32_t n = rd32(ip); need = (int)(n > 4096 ? 4097 : n); delta = 1 - need; break; }
            case OP_MATRIX: { uint32_t n = rd32(ip); need = (int)(n > 4096 ? 4097 : n); delta = 1 - need; break; }
            case OP_FIELD_GET: need = 1; delta = 0; break;
            case OP_SET_FIELD: need = 2; delta = -1; break;
            case OP_CDLL: { uint32_t argc = rd32(ip + 9); need = (int)(argc > 4096 ? 4097 : argc); delta = -need; break; }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: need = 1; delta = -1; break;
            case OP_LOAD_INDEX: need = 2; delta = -1; break;
            case OP_STORE_INDEX: need = 3; delta = -3; break;
            default: need = 0; delta = 0; break;
        }
        if (d < need || need > 4096) VFAIL("corrupt CBC2: stack underflow at pc %u", (unsigned)pos);
        int nd = d + delta;
        if (nd < 0) VFAIL("corrupt CBC2: invalid stack depth at pc %u", (unsigned)pos);
        if (nd > 4096) VFAIL("corrupt CBC2: stack depth limit exceeded at pc %u", (unsigned)pos);
        (void)stack_max;

        #define PUSH_DEPTH(t, val) do { \
            uint32_t _t = (t); \
            int _v = (val); \
            if (depth[_t] == -1) { depth[_t] = _v; if (qtail >= (size_t)code_count + 1) VFAIL("corrupt CBC2: depth worklist overflow"); queue[qtail++] = _t; } \
            else if (depth[_t] != _v) VFAIL("corrupt CBC2: inconsistent stack depth at pc %u", (unsigned)_t); \
        } while (0)

        switch (op) {
            case OP_JMP: {
                uint32_t t = rd32(ip);
                if (t < code_count) PUSH_DEPTH(t, nd);
                break;
            }
            case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
                uint32_t t = rd32(ip);
                if (t < code_count) PUSH_DEPTH(t, nd);
                if (next < code_count) PUSH_DEPTH(next, nd);
                break;
            }
            case OP_RET: case OP_RET_NONE: case OP_BLOCK_END: case OP_EXIT:
                break;
            case OP_TRY_ENTER: {
                uint32_t c = rd32(ip), f = rd32(ip + 4);
                if (c < code_count) PUSH_DEPTH(c, d);
                if (f < code_count) PUSH_DEPTH(f, d);
                if (next < code_count) PUSH_DEPTH(next, nd);
                break;
            }
            default:
                if (next < code_count) PUSH_DEPTH(next, nd);
                break;
        }
        #undef PUSH_DEPTH
    }

    if (has_types) {
        CbcImage view;
        memset(&view, 0, sizeof(view));
        view.version = 2;
        view.data = data;
        view.len = len;
        view.const_off = const_off;
        view.const_count = const_count;
        view.func_off = func_off;
        view.func_count = func_count;
        view.code_off = code_off;
        view.code_count = code_count;
        view.entry_pc = entry_pc;
        view.local_max = local_max;
        char *terr = NULL;
        if (!typeinfo_validate_blob(data + types_off, types_size, &view, &terr)) {
            set_err(&local_err, "%s", terr ? terr : "corrupt CBC2 types: invalid section");
            free(terr);
            goto vfail;
        }
    }

    if (out) {
        memset(out, 0, sizeof(*out));
        out->version = 2;
        out->legacy = 0;
        out->data = data;
        out->len = len;
        out->flags = flags;
        out->caps = caps;
        out->target = target;
        out->math_mode = math_mode;
        out->precision = precision;
        out->cpu_tier = cpu_tier;
        out->entry_pc = entry_pc;
        out->const_count = const_count;
        out->code_count = code_count;
        out->local_max = local_max;
        out->stack_max = stack_max;
        out->func_count = func_count;
        out->line_table_off = line_off;
        out->line_count = line_count;
        out->const_off = const_off;
        out->code_off = code_off;
        out->func_off = func_off;
        out->crc32 = crc_stored;
        out->header_size = header_size;
        out->isa_version = isa_version;
        out->flags2 = flags2;
        out->required_features = required_features;
        out->types_off = types_off;
        out->types_size = types_size;
        out->has_types = has_types;
        out->section_table_off = sec_table_off;
        out->section_count = sec_count;
        for (int i = 0; i < (int)sec_count; i++) {
            const unsigned char *p = data + sec_table_off + (size_t)i * CBC2_SECTION_ENTRY_SIZE;
            out->sections[i].id = rd32(p);
            out->sections[i].offset = rd32(p + 4);
            out->sections[i].size = rd32(p + 8);
            out->sections[i].flags = rd32(p + 12);
        }
    }
    rc = 1;

vfail:
    if (!rc && err && !*err && local_err) *err = local_err;
    else free(local_err);
    free(tags);
    free(boundary);
    free(is_func);
    free(depth);
    free(queue);
    (void)rc;
    return rc;
    #undef VFAIL
}

int cbc_verify2(const unsigned char *data, size_t len, char **err) {
    if (err) *err = NULL;
    return verify_cbc2(data, len, NULL, err);
}

/* ---------- CBC1 legacy parser (frozen ESU path) ---------- */

static int parse_cbc1_legacy(const unsigned char *data, size_t len, CbcImage *out, char **err) {
    if (!data || len < CBC1_HEADER_SIZE || memcmp(data, CBC1_MAGIC, 4) != 0)
        return set_err(err, "not a CBC1 bytecode file");
    if (rd16(data + 4) != CBC1_VERSION)
        return set_err(err, "unsupported CBC1 version %u", (unsigned)rd16(data + 4));
    uint8_t precision = data[14];
    if (precision > 17) return set_err(err, "corrupt CBC1: invalid precision");
    uint8_t math_mode = data[13];
    if (math_mode > MATH_MODE_MAX) return set_err(err, "corrupt CBC1: invalid math_mode");
    CbcImage img;
    memset(&img, 0, sizeof(img));
    img.version = 1;
    img.legacy = 1;
    img.data = data;
    img.len = len;
    img.flags = (uint16_t)(rd16(data + 6) & CBC1_FLAG_KNOWN);
    img.caps = rd32(data + 8);
    img.target = data[12];
    img.math_mode = math_mode;
    img.precision = precision;
    img.cpu_tier = data[15];
    img.entry_pc = rd32(data + 16);
    img.const_count = rd32(data + 20);
    img.code_count = rd32(data + 24);
    img.local_max = rd32(data + 28);
    img.stack_max = rd32(data + 32);
    img.func_count = rd32(data + 36);
    img.line_table_off = rd32(data + 40);
    img.line_count = rd32(data + 44);
    img.const_off = rd32(data + 48);
    img.code_off = rd32(data + 52);
    img.func_off = rd32(data + 56);
    img.crc32 = rd32(data + 60);
    if (img.code_off > len || img.code_count > len - img.code_off)
        return set_err(err, "corrupt bytecode layout");
    if (img.const_off > len || img.func_off > len || img.line_table_off > len)
        return set_err(err, "corrupt bytecode layout");
    if (img.func_count > (len - img.func_off) / 24)
        return set_err(err, "corrupt CBC1: function table out of range");
    if (img.line_count > (len - img.line_table_off) / 8)
        return set_err(err, "corrupt CBC1: line table out of range");
    /* CRC */
    {
        unsigned char *copy = (unsigned char *)xmalloc(len);
        memcpy(copy, data, len);
        memset(copy + 60, 0, 4);
        uint32_t crc = crc32_compute(copy, len);
        free(copy);
        if (crc != img.crc32) return set_err(err, "bytecode checksum mismatch");
    }
    /* constant pool structural scan */
    {
        size_t pos = img.const_off;
        for (uint32_t i = 0; i < img.const_count; i++) {
            if (pos >= len) return set_err(err, "corrupt const pool");
            unsigned char tag = data[pos++];
            if (tag == CONST_I64 || tag == CONST_F64) {
                if (len - pos < 8) return set_err(err, "corrupt const pool");
                pos += 8;
            } else if (tag == CONST_TEXT || tag == CONST_BIGINT) {
                if (len - pos < 4) return set_err(err, "corrupt const pool");
                uint32_t n = rd32(data + pos);
                pos += 4;
                if (n > len - pos) return set_err(err, "corrupt const pool");
                pos += n;
            } else {
                return set_err(err, "corrupt const pool tag");
            }
        }
    }
    if (out) *out = img;
    return 1;
}

int cbc_open(const unsigned char *data, size_t len, CbcImage *out, char **err) {
    if (err) *err = NULL;
    if (!data || len < 4) return set_err(err, "not a CBC bytecode file");
    if (memcmp(data, CBC2_MAGIC, 4) == 0) return verify_cbc2(data, len, out, err);
    if (memcmp(data, CBC1_MAGIC, 4) == 0) return parse_cbc1_legacy(data, len, out, err);
    return set_err(err, "not a CBC bytecode file");
}

/* ---------- CBC2 writer ---------- */

int cbc2_fill_header(unsigned char *buf, size_t len, const Cbc2HeaderFields *f, char **err) {
    if (!buf || !f) return set_err(err, "invalid CBC2 writer arguments") ? 0 : -1;
    if (len < CBC2_HEADER_SIZE + 4 * CBC2_SECTION_ENTRY_SIZE)
        return set_err(err, "corrupt CBC2: output too small") ? 0 : -1;
    size_t code_end = (size_t)f->code_off + f->code_count;
    int has_types = f->types_size != 0;
    if (f->const_off < CBC2_HEADER_SIZE + 4 * CBC2_SECTION_ENTRY_SIZE ||
        f->func_off < f->const_off || f->line_table_off < f->func_off || f->code_off < f->line_table_off ||
        code_end > len)
        return set_err(err, "corrupt CBC2: invalid section offsets") ? 0 : -1;
    if ((f->types_off == 0) != (f->types_size == 0))
        return set_err(err, "corrupt CBC2: invalid types fields") ? 0 : -1;
    if (has_types) {
        if (f->types_off < code_end || f->types_size < 16 ||
            (size_t)f->types_off + f->types_size != len)
            return set_err(err, "corrupt CBC2: invalid types layout") ? 0 : -1;
    } else if (code_end != len) {
        return set_err(err, "corrupt CBC2: invalid section offsets") ? 0 : -1;
    }
    if (f->flags & (uint16_t)~CBC_FLAG_KNOWN) return set_err(err, "corrupt CBC2: invalid flags") ? 0 : -1;
    if (f->math_mode > MATH_MODE_MAX) return set_err(err, "corrupt CBC2: invalid math_mode") ? 0 : -1;
    if (f->precision > 17) return set_err(err, "corrupt CBC2: invalid precision") ? 0 : -1;
    if (f->cpu_tier > CPU_HDR_V2B) return set_err(err, "corrupt CBC2: invalid cpu_tier") ? 0 : -1;
    size_t const_size = (size_t)f->func_off - f->const_off;
    size_t func_size = (size_t)f->line_table_off - f->func_off;
    size_t line_size = (size_t)f->code_off - f->line_table_off;
    if (func_size != (size_t)f->func_count * 24)
        return set_err(err, "corrupt CBC2: function table size mismatch") ? 0 : -1;
    if (line_size != (size_t)f->line_count * 8)
        return set_err(err, "corrupt CBC2: line table size mismatch") ? 0 : -1;
    if (const_size > 0xFFFFFFFFu) return set_err(err, "corrupt CBC2: const section too large") ? 0 : -1;

    memset(buf, 0, CBC2_HEADER_SIZE + 4 * CBC2_SECTION_ENTRY_SIZE);
    memcpy(buf, CBC2_MAGIC, 4);
    wr16(buf + 4, CBC2_VERSION);
    wr16(buf + 6, f->flags);
    wr32(buf + 8, f->caps);
    buf[12] = f->target;
    buf[13] = f->math_mode;
    buf[14] = f->precision;
    buf[15] = f->cpu_tier;
    wr32(buf + 16, f->entry_pc);
    wr32(buf + 20, f->const_count);
    wr32(buf + 24, f->code_count);
    wr32(buf + 28, f->local_max);
    wr32(buf + 32, f->stack_max);
    wr32(buf + 36, f->func_count);
    wr32(buf + 40, f->line_table_off);
    wr32(buf + 44, f->line_count);
    wr32(buf + 48, f->const_off);
    wr32(buf + 52, f->code_off);
    wr32(buf + 56, f->func_off);
    wr32(buf + 60, 0);
    wr32(buf + 64, CBC2_HEADER_SIZE);
    wr16(buf + 68, 4);
    wr16(buf + 70, CBC2_HEADER_SIZE);
    wr16(buf + 72, CBC2_ISA_VERSION);
    wr16(buf + 74, f->threads > 64 ? 64 : f->threads);
    uint32_t features = (f->math_mode == MATH_PYINT ? CBC2_FEAT_PYINT : 0u) |
                        ((f->flags & CBC_FLAG_TOLERANT) ? CBC2_FEAT_TOLERANT : 0u) |
                        (has_types ? CBC2_FEAT_TYPES : 0u);
    wr32(buf + 76, features);
    wr32(buf + 80, has_types ? f->types_off : 0);
    wr32(buf + 84, has_types ? f->types_size : 0);
    wr32(buf + 88, 0);
    wr32(buf + 92, 0);

    unsigned char *st = buf + CBC2_HEADER_SIZE;
    wr32(st + 0, CBC2_SECTION_CONST); wr32(st + 4, f->const_off); wr32(st + 8, (uint32_t)const_size); wr32(st + 12, 0);
    wr32(st + 16, CBC2_SECTION_FUNC); wr32(st + 20, f->func_off); wr32(st + 24, (uint32_t)func_size); wr32(st + 28, 0);
    wr32(st + 32, CBC2_SECTION_LINE); wr32(st + 36, f->line_table_off); wr32(st + 40, (uint32_t)line_size); wr32(st + 44, 0);
    wr32(st + 48, CBC2_SECTION_CODE); wr32(st + 52, f->code_off); wr32(st + 56, f->code_count); wr32(st + 60, 0);

    uint32_t crc = crc32_compute(buf, len);
    wr32(buf + 60, crc);
    return 0;
}

int cbc2_write_ex(const Cbc2HeaderFields *f,
                  const unsigned char *const_data, size_t const_size,
                  const unsigned char *func_data, size_t func_size,
                  const unsigned char *line_data, size_t line_size,
                  const unsigned char *code_data, size_t code_size,
                  const unsigned char *types_data, size_t types_size,
                  unsigned char **out, size_t *out_len, char **err) {
    if (!f || !code_data || code_size == 0 || !out || !out_len)
        return set_err(err, "invalid CBC2 writer arguments") ? 0 : -1;
    if (!types_size != !types_data)
        return set_err(err, "invalid CBC2 types arguments") ? 0 : -1;
    if (const_size > 0xFFFFFFFFu || func_size > 0xFFFFFFFFu || line_size > 0xFFFFFFFFu ||
        code_size > 0xFFFFFFFFu || types_size > 0xFFFFFFFFu)
        return set_err(err, "CBC2 section too large") ? 0 : -1;
    size_t const_off = CBC2_HEADER_SIZE + 4 * CBC2_SECTION_ENTRY_SIZE;
    size_t func_off = const_off + const_size;
    size_t line_off = func_off + func_size;
    size_t code_off = line_off + line_size;
    if (code_off > (size_t)-1 - code_size) return set_err(err, "CBC2 file too large") ? 0 : -1;
    size_t code_end = code_off + code_size;
    if (code_end > (size_t)-1 - types_size) return set_err(err, "CBC2 file too large") ? 0 : -1;
    size_t total = code_end + types_size;
    unsigned char *buf = (unsigned char *)xcalloc(1, total);
    if (const_size) memcpy(buf + const_off, const_data, const_size);
    if (func_size) memcpy(buf + func_off, func_data, func_size);
    if (line_size) memcpy(buf + line_off, line_data, line_size);
    memcpy(buf + code_off, code_data, code_size);
    if (types_size) memcpy(buf + code_end, types_data, types_size);
    Cbc2HeaderFields g = *f;
    g.const_off = (uint32_t)const_off;
    g.func_off = (uint32_t)func_off;
    g.line_table_off = (uint32_t)line_off;
    g.code_off = (uint32_t)code_off;
    g.code_count = (uint32_t)code_size;
    g.types_off = types_size ? (uint32_t)code_end : 0;
    g.types_size = (uint32_t)types_size;
    char *e = NULL;
    if (cbc2_fill_header(buf, total, &g, &e) != 0) {
        free(buf);
        if (err) *err = e; else free(e);
        return -1;
    }
    if (!verify_cbc2(buf, total, NULL, &e)) {
        free(buf);
        if (err) *err = e; else free(e);
        return -1;
    }
    *out = buf;
    *out_len = total;
    return 0;
}

int cbc2_write(const Cbc2HeaderFields *f,
               const unsigned char *const_data, size_t const_size,
               const unsigned char *func_data, size_t func_size,
               const unsigned char *line_data, size_t line_size,
               const unsigned char *code_data, size_t code_size,
               unsigned char **out, size_t *out_len, char **err) {
    return cbc2_write_ex(f, const_data, const_size, func_data, func_size,
                         line_data, line_size, code_data, code_size,
                         NULL, 0, out, out_len, err);
}

int cbc_convert_cbc1_to_cbc2(const unsigned char *data, size_t len,
                             unsigned char **out, size_t *out_len, char **err) {
    if (err) *err = NULL;
    CbcImage img;
    char *e = NULL;
    if (!parse_cbc1_legacy(data, len, &img, &e)) {
        if (err) *err = e; else free(e);
        return -1;
    }
    /* extract CBC1 sections */
    size_t cpos = img.const_off;
    for (uint32_t i = 0; i < img.const_count; i++) {
        unsigned char tag = data[cpos++];
        if (tag == CONST_I64 || tag == CONST_F64) cpos += 8;
        else { uint32_t n = rd32(data + cpos); cpos += 4 + n; }
    }
    if (cpos > len) { if (err) *err = xstrdup("corrupt const pool"); return -1; }
    size_t const_size = cpos - img.const_off;
    size_t func_size = (size_t)img.func_count * 24;
    size_t line_size = (size_t)img.line_count * 8;
    if ((size_t)img.func_off + func_size > len || (size_t)img.line_table_off + line_size > len ||
        (size_t)img.code_off + img.code_count > len) {
        if (err) *err = xstrdup("corrupt bytecode layout");
        return -1;
    }
    Cbc2HeaderFields f;
    memset(&f, 0, sizeof(f));
    f.flags = img.flags;
    f.caps = img.caps;
    f.target = img.target;
    f.math_mode = img.math_mode;
    f.precision = img.precision ? img.precision : 15;
    f.cpu_tier = img.cpu_tier <= CPU_HDR_V2B ? img.cpu_tier : 0;
    f.entry_pc = img.entry_pc;
    f.const_count = img.const_count;
    f.code_count = img.code_count;
    f.local_max = img.local_max;
    f.stack_max = img.stack_max;
    f.func_count = img.func_count;
    f.line_count = img.line_count;
    if (cbc2_write(&f,
                   data + img.const_off, const_size,
                   data + img.func_off, func_size,
                   data + img.line_table_off, line_size,
                   data + img.code_off, img.code_count,
                   out, out_len, &e) != 0) {
        if (err) *err = e; else free(e);
        return -1;
    }
    return 0;
}
