#ifndef COSMIC_DISASM_H
#define COSMIC_DISASM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Print a human readable CBC2 disassembly (or CBC1 ESU legacy) to `out`. Returns 0 on success. */
int bc_disasm(const unsigned char *data, size_t len, FILE *out);

/* v22: print a compact summary of the CBC2 TYPES (TYP1) section. */
int bc_types_summary(const unsigned char *data, size_t len, FILE *out);

/* Number of operand bytes that follow `opcode`. */
uint32_t cbc_operand_bytes(unsigned char opcode);

/* Mnemonic of an opcode (never NULL for opcode < OP_COUNT). */
const char *cbc_opcode_name(unsigned char opcode);

#endif
