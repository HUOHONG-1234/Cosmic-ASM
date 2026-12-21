#ifndef COSMIC_ISA_H
#define COSMIC_ISA_H

#include <stdint.h>

/* .cbc (Cosmic ByteCode) format v1: hybrid stack machine + frame slots.
 * Multi-byte header/integer fields are little-endian. */

#define CBC_MAGIC "CBC1"
#define CBC_VERSION 1u
#define CBC_HEADER_SIZE 64u

/* header flags (offset 6, u16) */
#define CBC_FLAG_STRICT 0x0001u

/* capability bitmap (flags field) */
#define CAP_DLL        0x0001u
#define CAP_SUBPROCESS 0x0002u
#define CAP_THREADS    0x0004u
#define CAP_FILESYSTEM 0x0008u
#define CAP_GUI        0x0010u

/* target identifiers (v12.1: 0 = portable, runs on every platform's VM) */
#define TARGET_PORTABLE 0
#define TARGET_WIN64    1
#define TARGET_LINUX64  2

/* math modes */
#define MATH_INT32   0
#define MATH_INT64   1
#define MATH_UINT32  2
#define MATH_FLOAT64 3
#define MATH_COMPLEX 4
#define MATH_BIGINT  5

/* constant pool tags */
#define CONST_I64    0
#define CONST_F64    1
#define CONST_TEXT   2
#define CONST_BIGINT 3

/* function flags */
#define FUNC_FLAG_NESTED 1u
#define FUNC_FLAG_BLOCK  2u
#define FUNC_FLAG_LOOP   4u
#define FUNC_FLAG_INHERIT 8u

/* last-result status codes (also used by script-visible status names) */
#define LAST_OK    0
#define LAST_ERROR 1
#define LAST_STOP  2

/* header layout (64 bytes) */
typedef struct {
    char magic[4];           /* 0..3   "CBC1" */
    uint16_t version;        /* 4..5   = 1 */
    uint16_t flags;          /* 6..7   reserved */
    uint32_t caps;           /* 8..11  capabilities */
    uint8_t target;          /* 12     TARGET_* */
    uint8_t math_mode;       /* 13     MATH_* */
    uint8_t precision;       /* 14     1..17 */
    uint8_t reserved0;       /* 15 */
    uint32_t entry_pc;       /* 16..19 */
    uint32_t const_count;    /* 20..23 */
    uint32_t code_count;     /* 24..27  code size in bytes */
    uint32_t local_max;      /* 28..31 */
    uint32_t stack_max;      /* 32..35 */
    uint32_t func_count;     /* 36..39 */
    uint32_t line_table_off; /* 40..43 */
    uint32_t line_count;     /* 44..47 */
    uint32_t const_off;      /* 48..51 */
    uint32_t code_off;       /* 52..55 */
    uint32_t func_off;       /* 56..59 */
    uint32_t crc32;          /* 60..63  over file with this field zeroed */
} CbcHeader;

typedef enum {
    OP_NOP = 0,
    OP_PUSH_I64,      /* i64 */
    OP_PUSH_F64,      /* u32 const */
    OP_PUSH_TEXT,     /* u32 const */
    OP_PUSH_BIGINT,   /* u32 const (decimal text) */
    OP_PUSH_NONE,
    OP_POP,
    OP_DUP,
    OP_SWAP,
    OP_LOAD_LOCAL,    /* u32 slot */
    OP_STORE_LOCAL,   /* u32 slot */
    OP_LOAD_GLOBAL,   /* u32 name const */
    OP_STORE_GLOBAL,  /* u32 name const */
    OP_DELETE_GLOBAL, /* u32 name const */
    OP_LOAD_UPVAL,    /* u32 slot in parent frame (nested function) */
    OP_STORE_UPVAL,   /* u32 slot in parent frame */
    OP_LOAD_LAST,
    OP_LOAD_TAPE,     /* u32 name const */
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_IDIV,
    OP_MOD,
    OP_POW,
    OP_NEG,
    OP_BITAND,
    OP_BITOR,
    OP_BITXOR,
    OP_SHL,
    OP_SHR,
    OP_BITNOT,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_AND,
    OP_OR,
    OP_NOT,
    OP_CALL,          /* u32 name const, u32 argc */
    OP_JMP,           /* u32 target */
    OP_JMP_IF_FALSE,  /* u32 target */
    OP_JMP_IF_TRUE,   /* u32 target */
    OP_RET,           /* return top of stack */
    OP_RET_NONE,
    OP_SET_LAST,      /* pop value -> last value, last status = ok */
    OP_SET_LAST_STATUS, /* u8 status (LAST_*) */
    OP_SET_LAST_NONE, /* last = ok, none */
    OP_PRINT,         /* u32 enc const (0xFFFFFFFF none), u32 nparts */
    OP_ARRAY,         /* u32 n */
    OP_MATRIX,        /* u32 rows */
    OP_RECORD_NEW,    /* u32 nfields */
    OP_FIELD_GET,     /* u32 idx */
    OP_SET_FIELD,     /* u32 idx  (pop value, then record) */
    OP_START_BLOCK,   /* u32 block index */
    OP_DOG,           /* u32 name const, u32 mappings const or 0xFFFFFFFF, u32 cond const */
    OP_KILL,          /* u32 name const, u8 force */
    OP_SLEEP,         /* f64 seconds */
    OP_EXIT,          /* i32 code */
    OP_BASH,          /* u32 name const, u32 cmd const */
    OP_ASK,           /* u32 name const, u32 prompt const, u8 secret */
    OP_JUMP,          /* u32 target line */
    OP_REQUIRE_OK,    /* u32 step */
    OP_TAPE_CREATE,   /* u32 name const */
    OP_TAPE_WRITE,    /* u32 name const (pop value) */
    OP_TAPE_READ,     /* u32 name const (push symbol) */
    OP_TAPE_MOVE,     /* u32 name const, u8 dir: 0 left, 1 right */
    OP_GC_PIN,        /* u32 name const */
    OP_GC_UNPIN,      /* u32 name const */
    OP_THE_WORLD,     /* u8 op: 0 stop, 1 force, 2 start */
    OP_LOCK_BEGIN,    /* u32 name const, u32 timeout_ms (0xFFFFFFFF = none) */
    OP_LOCK_END,
    OP_PROTON,        /* u32 chain const, u32 blocks const */
    OP_NUCLEAR_REACTOR, /* u32 parent const, u32 chain const */
    OP_NEUTRON,       /* u32 parent const, u32 child const */
    OP_NBOMB,         /* u32 target const, u8 all */
    OP_CALLDLL,       /* u32 lib const */
    OP_CDLL,          /* u8 op (0 status, 1 come, 2 out), u32 lib const, u32 func const, u32 argc */
    OP_EXTERN,        /* u32 name const, u32 params const, u32 rettype const, u32 symbol const */
    OP_BLOCK_END,
    OP_LOAD_GLOBAL_SOFT, /* u32 name const: push none when missing/killed */
    OP_CONCAT,        /* u32 n: concat top n values as text */
    OP_MATH_MODE,     /* u8 mode */
    OP_SET_ENCODING,  /* u32 name const, u32 enc const */
    OP_MATCH_STATUS,  /* u32 expected const: push 1/0 (last status name) */
    OP_MATCH_LAST_VALUE, /* u32 expected const: push 1/0 (last value text) */
    OP_MATCH_GLOBAL,  /* u32 name const, u32 expected const: push 1/0 */
    OP_TRY_ENTER,     /* u32 catch_pc (or 0xFFFFFFFF), u32 finally_pc (or 0xFFFFFFFF) */
    OP_TRY_LEAVE,     /* pop trap */
    OP_COUNT
} Opcode;

/* Dog status ids used in compiled mapping tables */
#define DOG_STATUS_OK      0
#define DOG_STATUS_STOP    1
#define DOG_STATUS_ERROR   2
#define DOG_STATUS_IDLE    3
#define DOG_STATUS_RUNNING 4
#define DOG_STATUS_STOPPED 5
#define DOG_STATUS_PASS    6
#define DOG_STATUS_COUNT   7

static inline void cbc_put_u16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}
static inline void cbc_put_u32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}
static inline uint16_t cbc_get_u16(const unsigned char *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static inline uint32_t cbc_get_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#endif
