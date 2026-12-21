#include "cb.h"

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void test_strings(void) {
    char *t = str_trim("  hello \t ");
    CHECK(strcmp(t, "hello") == 0);
    free(t);
    CHECK(str_ieq("Cosmic", "cosmic"));
    CHECK(str_starts_ci("Math_Run", "math"));
    CHECK(str_ends_ci("demo.cos", ".COS"));
}

static void test_strbuf(void) {
    StrBuf sb;
    sb_init(&sb);
    sb_adds(&sb, "a");
    sb_add(&sb, "bc", 2);
    sb_addf(&sb, "%d", 42);
    CHECK(sb.len == 5);
    CHECK(strcmp(sb.data, "abc42") == 0);
    char *d = sb_detach(&sb);
    CHECK(strcmp(d, "abc42") == 0);
    free(d);
}

static void test_sha256(void) {
    char hex[65];
    sha256_hex("abc", 3, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    Sha256Ctx ctx;
    sha256_begin(&ctx);
    sha256_add(&ctx, "ab", 2);
    sha256_add(&ctx, "c", 1);
    sha256_end_hex(&ctx, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    sha256_hex("", 0, hex);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
}

static void test_crc32(void) {
    CHECK(crc32_compute("123456789", 9) == 0xCBF43926u);
}

static void test_json(void) {
    char *err = NULL;
    JVal *doc = json_parse("{\"name\":\"cosmic\",\"version\":1,\"list\":[\"a\",\"b\"]}", &err);
    CHECK(doc != NULL);
    if (!doc) return;
    CHECK(strcmp(json_str(json_obj_get(doc, "name")), "cosmic") == 0);
    CHECK(json_int(json_obj_get(doc, "version"), -1) == 1);
    JVal *list = json_obj_get(doc, "list");
    CHECK(list && list->type == J_ARR && list->n == 2);
    json_free(doc);

    JVal *bad = json_parse("{broken", &err);
    CHECK(bad == NULL);
    free(err);
}

static void test_utf8(void) {
    CHECK(utf8_length("cosmic") == 6);
    CHECK(utf8_length("\xE4\xBD\xA0\xE5\xA5\xBD") == 2);
    char *up = utf8_upper("abc");
    CHECK(strcmp(up, "ABC") == 0);
    free(up);
}

int main(void) {
    test_strings();
    test_strbuf();
    test_sha256();
    test_crc32();
    test_json();
    test_utf8();
    if (failures == 0) printf("test_common: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
