#ifndef COSMIC_TYPEINFO_H
#define COSMIC_TYPEINFO_H

/* v22: CBC2 TYPES (TYP1) static type/flag section and shared analyzer.
 *
 * The TYPES blob is appended after the CODE section and referenced from the
 * CBC2 header (types_off at 80, types_size at 84, required_features bit 2).
 * The analyzer is deterministic: records are emitted in func_index / local
 * slot / pc / name_const order with zeroed reserved fields. */

#include <stddef.h>
#include <stdint.h>
#include "isa.h"
#include "cbc.h"

#define TYP1_MAGIC 0x31505954u /* "TYP1" little-endian */
#define TYP1_VERSION 1u
#define TYP1_HEADER_SIZE 20u
#define TYP1_FUNC_HEADER_SIZE 32u
#define TYP1_LOCAL_SIZE 4u
#define TYP1_SITE_SIZE 12u
#define TYP1_GLOBAL_SIZE 12u

/* Value type lattice (bytes in TYP1). */
enum {
    BT_UNKNOWN = 0,
    BT_NONE = 1,
    BT_INT = 2,
    BT_BIGINT = 3,
    BT_FLOAT32 = 4,
    BT_FLOAT64 = 5,
    BT_NUM = 6,
    BT_COMPLEX = 7,
    BT_TEXT = 8,
    BT_BYTES = 9,
    BT_ARRAY = 10,
    BT_RECORD = 11,
    BT_ANY = 12,
    BT_COUNT = 13
};

/* Flags (shared bit namespace; each record kind allows a subset). */
#define TF_STABLE        0x01u
#define TF_READONLY      0x02u
#define TF_PARAM         0x04u
#define TF_PURE_LEAF     0x08u
#define TF_NUMERIC_LEAF  0x10u
#define TF_INLINABLE     0x20u
#define TF_SINGLE_WRITER 0x40u

#define TF_LOCAL_MASK  (TF_STABLE | TF_READONLY | TF_PARAM)
#define TF_FUNC_MASK   (TF_PURE_LEAF | TF_NUMERIC_LEAF | TF_INLINABLE)
#define TF_SITE_MASK   (TF_STABLE | TF_READONLY | TF_PARAM | TF_SINGLE_WRITER)
#define TF_GLOBAL_MASK (TF_SINGLE_WRITER)

/* Site kinds. */
enum {
    TSITE_LOAD_LOCAL = 0,
    TSITE_STORE_LOCAL = 1,
    TSITE_BINARY = 2,
    TSITE_COMPARE = 3,
    TSITE_LOAD_INDEX = 4,
    TSITE_STORE_INDEX = 5,
    TSITE_CALL = 6,
    TSITE_GLOBAL_LOAD = 7,
    TSITE_GLOBAL_STORE = 8,
    TSITE_RETURN = 9,
    TSITE_OTHER = 10,
    TSITE_KIND_COUNT = 11
};

#define TYP1_INLINE_MAX_BYTES 256u
#define TYP1_INLINE_MAX_INSNS 128u

typedef struct TypeLocal {
    uint8_t type;
    uint8_t flags;
} TypeLocal;

typedef struct TypeSite {
    uint32_t pc;
    uint8_t kind;
    uint8_t in_type;
    uint8_t out_type;
    uint8_t flags;
    uint32_t aux; /* local slot / callee func index / name const / opcode hint */
} TypeSite;

typedef struct TypeFuncInfo {
    uint32_t func_index;
    uint32_t entry_pc;
    uint32_t nlocals;
    uint32_t func_flags;
    uint8_t return_type;
    uint32_t nsite;
    TypeLocal *locals;
    TypeSite *sites;
} TypeFuncInfo;

typedef struct TypeGlobalInfo {
    uint32_t name_const;
    uint32_t flags;
} TypeGlobalInfo;

typedef struct TypeInfo {
    uint32_t nfuncs;
    uint32_t nglobals;
    TypeFuncInfo *funcs;
    TypeGlobalInfo *globals;
} TypeInfo;

void typeinfo_init(TypeInfo *ti);
void typeinfo_free(TypeInfo *ti);

const char *typeinfo_type_name(uint8_t type);
int typeinfo_join(int a, int b);

/* Analyze a verified CBC2 image.  out is initialized by this call on success
 * (and left initialized/empty on failure). */
int typeinfo_analyze_image(const CbcImage *img, TypeInfo *out, char **err);
int typeinfo_analyze_cbc2(const unsigned char *data, size_t len, TypeInfo *out, char **err);

/* Analyze a CBC2 file without TYPES and return a malloc'd copy with the
 * canonical TYP1 blob appended and header fields/CRC updated.  An input that
 * already has TYPES is copied unchanged. */
int typeinfo_attach_cbc2(const unsigned char *data, size_t len,
                         unsigned char **out, size_t *out_len, char **err);

/* Serialize a TypeInfo to a canonical TYP1 blob (malloc'd). */
int typeinfo_serialize(const TypeInfo *ti, unsigned char **out, size_t *out_len, char **err);

/* Parse/validate a TYP1 blob against its enclosing CBC2 image.  If out is
 * NULL only validation is performed.  Errors are prefixed with
 * "corrupt CBC2 types:". */
int typeinfo_parse_blob(const unsigned char *blob, size_t blob_len, const CbcImage *img,
                        TypeInfo *out, char **err);
int typeinfo_validate_blob(const unsigned char *blob, size_t blob_len, const CbcImage *img, char **err);

/* Queries (return NULL when not found). */
const TypeFuncInfo *typeinfo_find_func(const TypeInfo *ti, uint32_t func_index);
const TypeSite *typeinfo_find_site(const TypeFuncInfo *fi, uint32_t pc);
const TypeGlobalInfo *typeinfo_find_global(const TypeInfo *ti, uint32_t name_const);

#endif
