/* v21: CBC2 header/writer/verifier unit checks. */
#include "front.h"
#include "vm.h"
#include "cbc.h"
#include "cb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void fix_crc(unsigned char *p, size_t len) {
    put32(p + 60, 0);
    put32(p + 60, crc32_compute(p, len));
}

int main(void) {
    const char *src =
        "function f(n)\n"
        "{\n"
        "    let s = 0\n"
        "    let i = 0\n"
        "    while (i < n)\n"
        "    {\n"
        "        set s = s + i\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return s\n"
        "}\n"
        "print(f(10))\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    int rc = cosmic_compile_source(src, "<cbc2-test>", &bytes, &len, &diag);
    CHECK(rc == 0);
    if (rc != 0) {
        fprintf(stderr, "compile failed: line %d: %s\n", diag.line, diag.message ? diag.message : "");
        front_diag_free(&diag);
        return 1;
    }
    front_diag_free(&diag);

    CHECK(len > 160);
    CHECK(memcmp(bytes, "CBC2", 4) == 0);
    CHECK(bytes[4] == 2 && bytes[5] == 0);
    CHECK(get32(bytes + 48) == 160); /* const_off directly follows header+section table */

    CbcImage img;
    char *err = NULL;
    CHECK(cbc_is_bytecode(bytes, len) == 1);
    CHECK(cbc_is_cbc2(bytes, len) == 1);
    CHECK(cbc_open(bytes, len, &img, &err) == 1);
    if (err) { free(err); err = NULL; }
    CHECK(img.version == 2 && img.legacy == 0);
    CHECK(img.header_size == CBC2_HEADER_SIZE);
    CHECK(img.isa_version == CBC2_ISA_VERSION);
    CHECK(img.section_table_off == 96 && img.section_count == 4);
    CHECK(img.sections[0].id == CBC2_SECTION_CONST);
    CHECK(img.sections[1].id == CBC2_SECTION_FUNC);
    CHECK(img.sections[2].id == CBC2_SECTION_LINE);
    CHECK(img.sections[3].id == CBC2_SECTION_CODE);
    CHECK(img.code_off == img.sections[3].offset);
    CHECK(img.code_count == img.sections[3].size);
    CHECK(cbc_verify2(bytes, len, NULL) == 1);
    CHECK(cbc_operand_bytes(OP_PUSH_I64) == 8);

    /* A value change without a CRC update must be rejected. */
    unsigned char *bad = (unsigned char *)xmalloc(len);
    memcpy(bad, bytes, len);
    bad[len - 1] ^= 0xFF;
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "checksum") != NULL);
    free(err); err = NULL;

    /* Bad magic. */
    memcpy(bad, bytes, len);
    bad[0] = 'X';
    CHECK(cbc_open(bad, len, &img, &err) == 0);
    free(err); err = NULL;

    /* Unsupported version with a valid CRC. */
    memcpy(bad, bytes, len);
    bad[4] = 9;
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "version") != NULL);
    free(err); err = NULL;

    /* Wrong header_size with a valid CRC. */
    memcpy(bad, bytes, len);
    bad[70] = 64; bad[71] = 0;
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "header_size") != NULL);
    free(err); err = NULL;

    /* Reserved flag bits. */
    memcpy(bad, bytes, len);
    bad[6] = 0x80;
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "reserved flag") != NULL);
    free(err); err = NULL;

    /* strict + tolerant are mutually exclusive. */
    memcpy(bad, bytes, len);
    bad[6] = (unsigned char)(CBC_FLAG_STRICT | CBC_FLAG_TOLERANT);
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "strict and tolerant") != NULL);
    free(err); err = NULL;

    /* required_features must match math_mode/flags. */
    memcpy(bad, bytes, len);
    put32(bad + 76, CBC2_FEAT_PYINT);
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    CHECK(err && strstr(err, "required_features") != NULL);
    free(err); err = NULL;

    /* A header field pointing outside the file must be rejected. */
    memcpy(bad, bytes, len);
    put32(bad + 48, (uint32_t)len + 16);
    fix_crc(bad, len);
    CHECK(cbc_verify2(bad, len, &err) == 0);
    free(err); err = NULL;

    /* Truncated input. */
    CHECK(cbc_open(bad, 40, &img, &err) == 0);
    free(err); err = NULL;

    free(bad);
    free(bytes);

    if (failures == 0) printf("test_cbc2: ok\n");
    return failures ? 1 : 0;
}
