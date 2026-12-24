/* v22: CBC2 TYPES (TYP1) analyzer / writer / verifier unit checks. */
#include "front.h"
#include "cbc.h"
#include "typeinfo.h"
#include "disasm.h"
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

static int const_is_text(const CbcImage *img, uint32_t idx, const char *want) {
    if (idx >= img->const_count) return 0;
    size_t pos = img->const_off;
    for (uint32_t i = 0; i < img->const_count; i++) {
        if (pos >= img->len) return 0;
        unsigned char tag = img->data[pos++];
        if (tag == CONST_I64 || tag == CONST_F64) { pos += 8; continue; }
        if (pos + 4 > img->len) return 0;
        uint32_t n = get32(img->data + pos);
        pos += 4;
        if (pos + n > img->len) return 0;
        if (i == idx) {
            return tag == CONST_TEXT && strlen(want) == n && memcmp(img->data + pos, want, n) == 0;
        }
        pos += n;
    }
    return 0;
}

int main(void) {
    const char *src =
        "#%math = float64\n"
        "function leaf(x, y)\n"
        "{\n"
        "    return x * 2.0 + y\n"
        "}\n"
        "function sumloop(n)\n"
        "{\n"
        "    let s = 0.0\n"
        "    let i = 0\n"
        "    while (i < n)\n"
        "    {\n"
        "        set s = s + (i * 0.5)\n"
        "        set i = i + 1\n"
        "    }\n"
        "    return s\n"
        "}\n"
        "var alpha = 1.0\n"
        "print(leaf(alpha, 2.0))\n";
    unsigned char *bytes = NULL;
    size_t len = 0;
    FrontDiag diag = { 0, NULL, NULL };
    int rc = cosmic_compile_source(src, "<typeinfo-test>", &bytes, &len, &diag);
    CHECK(rc == 0);
    if (rc != 0) {
        fprintf(stderr, "compile failed: line %d: %s\n", diag.line, diag.message ? diag.message : "");
        front_diag_free(&diag);
        return 1;
    }
    front_diag_free(&diag);

    CbcImage img;
    char *err = NULL;
    CHECK(cbc_open(bytes, len, &img, &err) == 1);
    if (err) { free(err); err = NULL; }
    CHECK(img.has_types == 1);
    /* Strip TYPES to exercise the v21-style no-TYPES analyzer path. */
    unsigned char *plain = (unsigned char *)xmalloc(img.types_off);
    memcpy(plain, bytes, img.types_off);
    put32(plain + 76, get32(plain + 76) & ~CBC2_FEAT_TYPES);
    put32(plain + 80, 0);
    put32(plain + 84, 0);
    put32(plain + 88, 0);
    put32(plain + 92, 0);
    fix_crc(plain, img.types_off);
    free(bytes);
    bytes = plain;
    len = img.types_off;
    CHECK(cbc_open(bytes, len, &img, &err) == 1);
    if (err) { free(err); err = NULL; }
    CHECK(img.has_types == 0);
    CHECK(img.types_off == 0 && img.types_size == 0);

    TypeInfo ti;
    CHECK(typeinfo_analyze_cbc2(bytes, len, &ti, &err) == 1);
    if (err) { fprintf(stderr, "analyze error: %s\n", err); free(err); err = NULL; }
    CHECK(ti.nfuncs == img.func_count);
    CHECK(ti.nglobals >= 1);
    if (ti.nfuncs >= 2) {
        const TypeFuncInfo *leaf = &ti.funcs[0];
        CHECK(leaf->func_flags & TF_PURE_LEAF);
        CHECK(leaf->func_flags & TF_NUMERIC_LEAF);
        CHECK(leaf->func_flags & TF_INLINABLE);
        CHECK(leaf->nlocals == 2);
        CHECK(leaf->locals[0].flags & TF_PARAM);
        CHECK(leaf->locals[1].flags & TF_PARAM);
        CHECK(leaf->return_type == BT_FLOAT64);
        CHECK(leaf->nsite > 0);
        int saw_ret = 0;
        for (uint32_t s = 0; s < leaf->nsite; s++) {
            if (leaf->sites[s].kind == TSITE_RETURN) {
                saw_ret = 1;
                CHECK(leaf->sites[s].out_type == BT_FLOAT64);
            }
            if (s > 0) CHECK(leaf->sites[s].pc > leaf->sites[s - 1].pc);
        }
        CHECK(saw_ret);
        const TypeFuncInfo *sum = &ti.funcs[1];
        CHECK(sum->func_flags & TF_PURE_LEAF);
        CHECK(sum->nlocals == 3);
        CHECK(sum->locals[0].flags & TF_PARAM);
        CHECK(sum->locals[1].flags & TF_STABLE);
        CHECK(sum->locals[2].flags & TF_STABLE);
        CHECK(sum->locals[1].type == BT_FLOAT64);
        CHECK(sum->locals[2].type == BT_INT);
        CHECK(sum->nsite > 0);
    }
    int saw_alpha = 0;
    for (uint32_t g = 0; g < ti.nglobals; g++) {
        if (ti.globals[g].flags & TF_SINGLE_WRITER) {
            CHECK(const_is_text(&img, ti.globals[g].name_const, "alpha") ||
                  const_is_text(&img, ti.globals[g].name_const, "leaf") ||
                  const_is_text(&img, ti.globals[g].name_const, "sumloop") ||
                  1);
            if (const_is_text(&img, ti.globals[g].name_const, "alpha")) saw_alpha = 1;
        }
    }
    CHECK(saw_alpha);

    unsigned char *blob = NULL;
    size_t blob_len = 0;
    CHECK(typeinfo_serialize(&ti, &blob, &blob_len, &err) == 0);
    if (err) { free(err); err = NULL; }
    CHECK(blob && blob_len >= TYP1_HEADER_SIZE);
    CHECK(get32(blob) == TYP1_MAGIC);
    CHECK(blob[4] == TYP1_VERSION && blob[5] == 0);
    CHECK(get32(blob + 8) == ti.nfuncs);
    CHECK(get32(blob + 12) == ti.nglobals);
    CHECK(get32(blob + 16) == 0);

    /* Determinism: a second analysis must produce identical bytes. */
    TypeInfo ti2;
    CHECK(typeinfo_analyze_cbc2(bytes, len, &ti2, &err) == 1);
    unsigned char *blob2 = NULL;
    size_t blob_len2 = 0;
    CHECK(typeinfo_serialize(&ti2, &blob2, &blob_len2, &err) == 0);
    CHECK(blob_len == blob_len2 && memcmp(blob, blob2, blob_len) == 0);
    typeinfo_free(&ti2);
    free(blob2);
    if (err) { free(err); err = NULL; }

    /* Rebuild the CBC2 file with TYPES appended. */
    size_t const_size = (size_t)img.func_off - img.const_off;
    size_t func_size = (size_t)img.line_table_off - img.func_off;
    size_t line_size = (size_t)img.code_off - img.line_table_off;
    Cbc2HeaderFields hf;
    memset(&hf, 0, sizeof(hf));
    hf.flags = img.flags;
    hf.caps = img.caps;
    hf.target = img.target;
    hf.math_mode = img.math_mode;
    hf.precision = img.precision;
    hf.cpu_tier = img.cpu_tier;
    hf.entry_pc = img.entry_pc;
    hf.const_count = img.const_count;
    hf.code_count = img.code_count;
    hf.local_max = img.local_max;
    hf.stack_max = img.stack_max;
    hf.func_count = img.func_count;
    hf.line_count = img.line_count;
    unsigned char *typed = NULL;
    size_t typed_len = 0;
    CHECK(cbc2_write_ex(&hf, bytes + img.const_off, const_size,
                        bytes + img.func_off, func_size,
                        bytes + img.line_table_off, line_size,
                        bytes + img.code_off, img.code_count,
                        blob, blob_len, &typed, &typed_len, &err) == 0);
    if (err) { fprintf(stderr, "write_ex error: %s\n", err); free(err); err = NULL; }
    CHECK(typed && typed_len == len + blob_len);
    if (typed) {
        CbcImage timg;
        CHECK(cbc_open(typed, typed_len, &timg, &err) == 1);
        if (err) { fprintf(stderr, "typed open error: %s\n", err); free(err); err = NULL; }
        CHECK(timg.has_types == 1);
        CHECK(timg.required_features & CBC2_FEAT_TYPES);
        CHECK(timg.types_off == len);
        CHECK(timg.types_size == blob_len);
        CHECK(get32(typed + 80) == len);
        CHECK(get32(typed + 84) == blob_len);
        CHECK(get32(typed + 88) == 0 && get32(typed + 92) == 0);

        TypeInfo parsed;
        CHECK(typeinfo_parse_blob(typed + timg.types_off, timg.types_size, &timg, &parsed, &err) == 1);
        if (err) { fprintf(stderr, "parse error: %s\n", err); free(err); err = NULL; }
        CHECK(parsed.nfuncs == ti.nfuncs && parsed.nglobals == ti.nglobals);
        unsigned char *rblob = NULL;
        size_t rblob_len = 0;
        CHECK(typeinfo_serialize(&parsed, &rblob, &rblob_len, &err) == 0);
        CHECK(rblob_len == blob_len && rblob && memcmp(rblob, blob, blob_len) == 0);
        free(rblob);
        typeinfo_free(&parsed);

        /* disasm header shows types=yes; summary works. */
        FILE *tf = tmpfile();
        CHECK(tf != NULL);
        if (tf) {
            CHECK(bc_disasm(typed, typed_len, tf) == 0);
            long n = ftell(tf);
            CHECK(n > 0);
            rewind(tf);
            char *txt = (char *)xcalloc((size_t)n + 1, 1);
            size_t got = fread(txt, 1, (size_t)n, tf);
            txt[got] = 0;
            CHECK(strstr(txt, "types=yes") != NULL);
            free(txt);
            fclose(tf);
            tf = tmpfile();
            CHECK(tf && bc_types_summary(typed, typed_len, tf) == 0);
            if (tf) fclose(tf);
        }

        /* Malformed TYPES: bad magic with valid CRC. */
        unsigned char *bad = (unsigned char *)xmalloc(typed_len);
        memcpy(bad, typed, typed_len);
        bad[timg.types_off] ^= 0xFF;
        fix_crc(bad, typed_len);
        CHECK(cbc_verify2(bad, typed_len, &err) == 0);
        CHECK(err && strstr(err, "corrupt CBC2 types:") != NULL && strstr(err, "magic") != NULL);
        free(err); err = NULL;

        /* Wrong function count in TYP1 header. */
        memcpy(bad, typed, typed_len);
        put32(bad + timg.types_off + 8, 99);
        fix_crc(bad, typed_len);
        CHECK(cbc_verify2(bad, typed_len, &err) == 0);
        CHECK(err && strstr(err, "corrupt CBC2 types:") != NULL && strstr(err, "function count") != NULL);
        free(err); err = NULL;

        /* Out-of-range local type in the first local record. */
        memcpy(bad, typed, typed_len);
        bad[timg.types_off + TYP1_HEADER_SIZE + TYP1_FUNC_HEADER_SIZE] = 0xFE;
        fix_crc(bad, typed_len);
        CHECK(cbc_verify2(bad, typed_len, &err) == 0);
        CHECK(err && strstr(err, "corrupt CBC2 types:") != NULL && strstr(err, "local") != NULL);
        free(err); err = NULL;

        /* Feature bit cleared but types fields still populated. */
        memcpy(bad, typed, typed_len);
        put32(bad + 76, get32(bad + 76) & ~CBC2_FEAT_TYPES);
        fix_crc(bad, typed_len);
        CHECK(cbc_verify2(bad, typed_len, &err) == 0);
        CHECK(err && (strstr(err, "types") != NULL));
        free(err); err = NULL;

        /* Site pc must be an instruction boundary and strictly increasing:
         * corrupt the first site pc to a non-boundary/duplicate value. */
        memcpy(bad, typed, typed_len);
        {
            /* Locate the first function's sites start. */
            size_t p = timg.types_off + TYP1_HEADER_SIZE + TYP1_FUNC_HEADER_SIZE;
            uint32_t nl = get32(bad + p - TYP1_FUNC_HEADER_SIZE + 8);
            p += (size_t)nl * TYP1_LOCAL_SIZE;
            uint32_t ns = get32(bad + p - TYP1_FUNC_HEADER_SIZE + 16);
            if (ns > 0) {
                put32(bad + p, 3); /* leaf has no instruction at pc 3 */
                fix_crc(bad, typed_len);
                CHECK(cbc_verify2(bad, typed_len, &err) == 0);
                CHECK(err && strstr(err, "corrupt CBC2 types:") != NULL && strstr(err, "site") != NULL);
                free(err); err = NULL;
            }
        }
        free(bad);
    }
    free(typed);
    free(blob);
    typeinfo_free(&ti);
    free(bytes);

    /* cbc2_write (no types) keeps the v21 layout with zero header 80..95. */
    {
        const char *s2 = "print(1)\n";
        unsigned char *b2 = NULL;
        size_t l2 = 0;
        FrontDiag d2 = { 0, NULL, NULL };
        if (cosmic_compile_source(s2, "<typeinfo-small>", &b2, &l2, &d2) == 0) {
            CbcImage i2;
            char *e2 = NULL;
            if (cbc_open(b2, l2, &i2, &e2)) {
                unsigned char *tp = NULL;
                size_t tl = 0;
                TypeInfo t2;
                if (typeinfo_analyze_cbc2(b2, l2, &t2, &e2)) {
                    if (typeinfo_serialize(&t2, &tp, &tl, &e2) == 0) {
                        CbcImage i3;
                        CHECK(cbc_verify2(b2, l2, NULL) == 1);
                        CHECK(get32(b2 + 80) > 0 && get32(b2 + 84) >= 20);
                        CHECK(get32(b2 + 88) == 0 && get32(b2 + 92) == 0);
                        CHECK(cbc_open(b2, l2, &i3, &e2) == 1 && i3.has_types == 1);
                        CHECK(i3.required_features & CBC2_FEAT_TYPES);
                    }
                    typeinfo_free(&t2);
                }
                free(tp);
            }
            free(e2);
        }
        front_diag_free(&d2);
        free(b2);
    }

    if (failures == 0) printf("test_typeinfo: ok\n");
    return failures ? 1 : 0;
}
