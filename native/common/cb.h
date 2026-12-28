#ifndef COSMIC_COMMON_H
#define COSMIC_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- memory ---------- */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* ---------- StrBuf ---------- */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_clear(StrBuf *sb);
void sb_reserve(StrBuf *sb, size_t extra);
void sb_add(StrBuf *sb, const char *s, size_t n);
void sb_adds(StrBuf *sb, const char *s);
void sb_addc(StrBuf *sb, char c);
void sb_addf(StrBuf *sb, const char *fmt, ...);
char *sb_detach(StrBuf *sb);

/* ---------- string helpers ---------- */
char *str_trim(const char *s);
int str_ieq(const char *a, const char *b);
int str_starts_ci(const char *s, const char *prefix);
int str_ends_ci(const char *s, const char *suffix);
int str_istarts(const char *s, const char *prefix);
const char *str_find(const char *haystack, const char *needle);

/* ---------- utf8 ---------- */
size_t utf8_length(const char *s);
char *utf8_upper(const char *s);
char *utf8_lower(const char *s);
char *utf8_slice_bytes(const char *s, long start, long len);
int utf8_is_valid(const char *s, size_t len);

/* ---------- hashing ---------- */
uint32_t crc32_compute(const void *data, size_t len);
/* v23: DEFLATE (zip.c) — raw inflate, gzip/zlib inflate, fixed-Huffman
 * deflate, gzip (RFC 1952) and zlib (RFC 1950) compress.  The inflate/compress
 * functions return 0 on success and allocate *out via malloc/xmalloc. */
int cosmic_inflate_raw(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                       size_t expected, size_t *consumed, size_t max_out);
int cosmic_inflate_alloc(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         size_t max_out);
int cosmic_inflate_deflate(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                           size_t max_out);
int cosmic_deflate_alloc(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         int level);
int cosmic_gzip_compress(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         int level);
int cosmic_zlib_compress(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen);
void sha256_hex(const void *data, size_t len, char out[65]);
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    unsigned char buffer[64];
    size_t buflen;
} Sha256Ctx;
void sha256_begin(Sha256Ctx *ctx);
void sha256_add(Sha256Ctx *ctx, const void *data, size_t len);
void sha256_end_hex(Sha256Ctx *ctx, char out[65]);
void sha256_end(Sha256Ctx *ctx, unsigned char out[32]);

/* ---------- json ---------- */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct JVal JVal;
struct JVal {
    JType type;
    int boolean;
    double num;
    char *str;
    JVal **items;
    char **keys;
    size_t n;
};
JVal *json_parse(const char *text, char **err);
void json_free(JVal *v);
JVal *json_obj_get(const JVal *obj, const char *key);
const char *json_str(const JVal *v);
int json_int(const JVal *v, int fallback);
double json_num(const JVal *v, double fallback);
void json_write_str(StrBuf *sb, const char *s);

/* ---------- filesystem ---------- */
char *read_file_text(const char *path, size_t *len_out);
int write_file_text(const char *path, const char *data, size_t len);
int path_exists(const char *path);
int path_is_dir(const char *path);
int path_is_file(const char *path);
char *path_join(const char *a, const char *b);
char *path_dirname(const char *p);
char *path_basename(const char *p);
char *path_absolute(const char *p);
int mkdir_p(const char *path);
int rm_rf(const char *path);
typedef struct {
    char *name;
    int is_dir;
} DirEntry;
int list_dir(const char *path, DirEntry **out, size_t *count);
void free_dir_entries(DirEntry *entries, size_t count);
char *get_cwd(void);
char *env_get(const char *name);
int env_flag(const char *name);

/* ---------- process / curl ---------- */
int curl_download(const char *url, const char *out_path, char **err);
int curl_available(void);
char *path_of_program(const char *name);

/* ---------- zip ---------- */
int zip_is_archive(const char *path);
int zip_extract(const char *zip_path, const char *dest_dir, char **err);
int zip_member_count(const char *zip_path);

#endif
