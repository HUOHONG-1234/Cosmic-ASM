#ifndef COSMIC_CBC_H
#define COSMIC_CBC_H

/* v21: shared CBC1/CBC2 bytecode header parser, CBC2 verifier, writer helpers
 * and CBC1->CBC2 converter.  Every consumer (VM, AOT, disassembler, CLI,
 * embedding API) must go through cbc_open()/cbc_is_bytecode() instead of
 * poking at header bytes directly. */

#include <stddef.h>
#include <stdint.h>
#include "isa.h"

typedef struct CbcSection {
    uint32_t id;
    uint32_t offset;
    uint32_t size;
    uint32_t flags;
} CbcSection;

typedef struct CbcImage {
    int version;      /* 1 = CBC1 (ESU legacy), 2 = CBC2 */
    int legacy;       /* 1 when the input is a CBC1 file */
    const unsigned char *data;
    size_t len;
    uint16_t flags;
    uint32_t caps;
    uint8_t target;
    uint8_t math_mode;
    uint8_t precision;
    uint8_t cpu_tier;
    uint32_t entry_pc;
    uint32_t const_count;
    uint32_t code_count;
    uint32_t local_max;
    uint32_t stack_max;
    uint32_t func_count;
    uint32_t line_table_off;
    uint32_t line_count;
    uint32_t const_off;
    uint32_t code_off;
    uint32_t func_off;
    uint32_t crc32;
    /* CBC2-only fields (zero for CBC1) */
    uint16_t header_size;
    uint16_t isa_version;
    uint16_t flags2;
    uint32_t required_features;
    /* v22: TYP1 blob appended after CODE (header offsets 80/84) */
    uint32_t types_off;
    uint32_t types_size;
    int has_types;
    uint32_t section_table_off;
    uint32_t section_count;
    CbcSection sections[CBC2_MAX_SECTIONS];
} CbcImage;

/* CBC2 header fill parameters.  The caller builds the file buffer as
 * [96-byte header][64-byte section table][const][func][line][code] and asks
 * this helper to write the header + section table + CRC32 in place. */
typedef struct Cbc2HeaderFields {
    uint16_t flags;
    uint32_t caps;
    uint8_t target;
    uint8_t math_mode;
    uint8_t precision;
    uint8_t cpu_tier;
    uint32_t entry_pc;
    uint32_t const_count;
    uint32_t code_count;
    uint32_t local_max;
    uint32_t stack_max;
    uint32_t func_count;
    uint32_t line_table_off;
    uint32_t line_count;
    uint32_t const_off;
    uint32_t code_off;
    uint32_t func_off;
    /* v22 optional TYP1 blob appended at types_off; both zero when absent */
    uint32_t types_off;
    uint32_t types_size;
    /* v22.3: #%threads = N hint (0 = auto); stored in header flags2 (byte 74) */
    uint16_t threads;
} Cbc2HeaderFields;

/* True when data starts with a known CBC magic ("CBC1" or "CBC2"). */
int cbc_is_bytecode(const unsigned char *data, size_t len);
int cbc_is_cbc2(const unsigned char *data, size_t len);

/* Parse and validate a CBC2 or legacy CBC1 file.
 * CBC2 runs the full verifier (header/sections/consts/funcs/lines/code/stack
 * depth/CRC).  CBC1 only runs the frozen legacy structural checks + CRC.
 * Returns 1 on success (filling *out), 0 on failure (*err, if non-NULL,
 * receives a malloc'd message). */
int cbc_open(const unsigned char *data, size_t len, CbcImage *out, char **err);

/* Full CBC2 structural/semantic/stack/CRC verification. Returns 1 on success. */
int cbc_verify2(const unsigned char *data, size_t len, char **err);

/* Write CBC2 header + section table + CRC into buf (which already holds the
 * sections at f->const_off / f->func_off / f->line_table_off / f->code_off).
 * Returns 0 on success, -1 on invalid layout. */
int cbc2_fill_header(unsigned char *buf, size_t len, const Cbc2HeaderFields *f, char **err);

/* Convenience builder: concatenate four section buffers into a canonical
 * CBC2 file.  Returns 0 on success, -1 on error. */
int cbc2_write(const Cbc2HeaderFields *f,
               const unsigned char *const_data, size_t const_size,
               const unsigned char *func_data, size_t func_size,
               const unsigned char *line_data, size_t line_size,
               const unsigned char *code_data, size_t code_size,
               unsigned char **out, size_t *out_len, char **err);

/* v22: same as cbc2_write with an optional TYP1 blob appended after CODE.
 * Passing types_data=NULL/types_size=0 produces the exact v21 layout. */
int cbc2_write_ex(const Cbc2HeaderFields *f,
                  const unsigned char *const_data, size_t const_size,
                  const unsigned char *func_data, size_t func_size,
                  const unsigned char *line_data, size_t line_size,
                  const unsigned char *code_data, size_t code_size,
                  const unsigned char *types_data, size_t types_size,
                  unsigned char **out, size_t *out_len, char **err);

/* Convert a legacy CBC1 file to CBC2.  On success *out is malloc'd and
 * *out_len is set; the produced file is verified with cbc_verify2. */
int cbc_convert_cbc1_to_cbc2(const unsigned char *data, size_t len,
                             unsigned char **out, size_t *out_len, char **err);

/* Total encoded operand bytes (excluding the opcode byte) for an opcode. */
uint32_t cbc_operand_bytes(unsigned char opcode);

#endif
