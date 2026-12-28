#include "cb.h"
#include <ctype.h>

/* ------------------------------------------------------------
 * Minimal DEFLATE (RFC 1951) decoder + ZIP reader for cosp.
 * ------------------------------------------------------------ */

typedef struct {
    const unsigned char *in;
    size_t len;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
} BitReader;

static int br_bits(BitReader *br, int n, uint32_t *out) {
    while (br->bitcnt < n) {
        if (br->pos >= br->len) return -1;
        br->bitbuf |= (uint32_t)br->in[br->pos++] << br->bitcnt;
        br->bitcnt += 8;
    }
    *out = br->bitbuf & ((1u << n) - 1u);
    br->bitbuf >>= n;
    br->bitcnt -= n;
    return 0;
}

typedef struct {
    short count[16];
    short symbol[288];
} Huff;

static int huff_build(Huff *h, const short *lengths, int n) {
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) {
        if (lengths[i] < 0 || lengths[i] > 15) return -1;
        h->count[lengths[i]]++;
    }
    if (h->count[0] == n) return 0;
    int left = 1;
    h->count[0] = 0;
    for (int i = 1; i <= 15; i++) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0) return -1;
    }
    short offs[16];
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) {
        if (lengths[i] != 0) h->symbol[offs[lengths[i]]++] = (short)i;
    }
    return 0;
}

static int huff_decode(BitReader *br, const Huff *h, int *out) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        uint32_t bit;
        if (br_bits(br, 1, &bit) != 0) return -1;
        code |= (int)bit;
        int count = h->count[len];
        if (code - count < first) {
            *out = h->symbol[index + (code - first)];
            return 0;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

/* v23: exposed for gzip/zlib decompression and HTTPS Content-Encoding.
 * *consumed (optional) receives the number of input bytes used; max_out == 0
 * means unbounded, otherwise the decode fails once the output would exceed it. */
int cosmic_inflate_raw(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                       size_t expected, size_t *consumed, size_t max_out) {
    static const short len_base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const short len_extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const short dist_base[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const short dist_extra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

    size_t cap = expected ? expected + 64 : 4096;
    unsigned char *buf = xmalloc(cap);
    size_t olen = 0;
    BitReader br = { in, inlen, 0, 0, 0 };

    int last = 0;
    while (!last) {
        uint32_t bfinal, btype;
        if (br_bits(&br, 1, &bfinal) != 0 || br_bits(&br, 2, &btype) != 0) goto fail;
        last = (int)bfinal;
        if (btype == 0) {
            /* stored */
            br.bitbuf = 0;
            br.bitcnt = 0;
            if (br.pos + 4 > br.len) goto fail;
            unsigned len = (unsigned)br.in[br.pos] | ((unsigned)br.in[br.pos + 1] << 8);
            unsigned nlen = (unsigned)br.in[br.pos + 2] | ((unsigned)br.in[br.pos + 3] << 8);
            br.pos += 4;
            if ((len ^ 0xFFFF) != nlen) goto fail;
            if (br.pos + len > br.len) goto fail;
            if (max_out && olen + len > max_out) goto fail;
            while (olen + len + 1 > cap) cap *= 2;
            buf = xrealloc(buf, cap);
            memcpy(buf + olen, br.in + br.pos, len);
            olen += len;
            br.pos += len;
            continue;
        }
        Huff lit, dist;
        if (btype == 1) {
            short lengths[288];
            int i;
            for (i = 0; i <= 143; i++) lengths[i] = 8;
            for (i = 144; i <= 255; i++) lengths[i] = 9;
            for (i = 256; i <= 279; i++) lengths[i] = 7;
            for (i = 280; i <= 287; i++) lengths[i] = 8;
            if (huff_build(&lit, lengths, 288) != 0) goto fail;
            short dl[32];
            for (i = 0; i < 32; i++) dl[i] = 5;
            if (huff_build(&dist, dl, 32) != 0) goto fail;
        } else if (btype == 2) {
            uint32_t hlit, hdist, hclen;
            if (br_bits(&br, 5, &hlit) != 0 || br_bits(&br, 5, &hdist) != 0 || br_bits(&br, 4, &hclen) != 0) goto fail;
            int nlit = (int)hlit + 257, ndist = (int)hdist + 1, nclen = (int)hclen + 4;
            static const int order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
            short clen[19];
            memset(clen, 0, sizeof(clen));
            for (int i = 0; i < nclen; i++) {
                uint32_t v;
                if (br_bits(&br, 3, &v) != 0) goto fail;
                clen[order[i]] = (short)v;
            }
            Huff code_huff;
            if (huff_build(&code_huff, clen, 19) != 0) goto fail;
            short lengths[320];
            int idx = 0;
            while (idx < nlit + ndist) {
                int sym;
                if (huff_decode(&br, &code_huff, &sym) != 0) goto fail;
                if (sym < 16) {
                    lengths[idx++] = (short)sym;
                } else if (sym == 16) {
                    uint32_t v;
                    if (idx == 0 || br_bits(&br, 2, &v) != 0) goto fail;
                    short prev = lengths[idx - 1];
                    for (unsigned k = 0; k < 3 + v && idx < nlit + ndist; k++) lengths[idx++] = prev;
                } else if (sym == 17) {
                    uint32_t v;
                    if (br_bits(&br, 3, &v) != 0) goto fail;
                    for (unsigned k = 0; k < 3 + v && idx < nlit + ndist; k++) lengths[idx++] = 0;
                } else if (sym == 18) {
                    uint32_t v;
                    if (br_bits(&br, 7, &v) != 0) goto fail;
                    for (unsigned k = 0; k < 11 + v && idx < nlit + ndist; k++) lengths[idx++] = 0;
                } else goto fail;
            }
            if (huff_build(&lit, lengths, nlit) != 0) goto fail;
            if (huff_build(&dist, lengths + nlit, ndist) != 0) goto fail;
        } else {
            goto fail;
        }
        for (;;) {
            int sym;
            if (huff_decode(&br, &lit, &sym) != 0) goto fail;
            if (sym < 256) {
                if (max_out && olen + 1 > max_out) goto fail;
                if (olen + 2 > cap) { cap *= 2; buf = xrealloc(buf, cap); }
                buf[olen++] = (unsigned char)sym;
            } else if (sym == 256) {
                break;
            } else {
                int li = sym - 257;
                if (li < 0 || li >= 29) goto fail;
                uint32_t extra;
                if (br_bits(&br, len_extra[li], &extra) != 0) goto fail;
                size_t length = (size_t)(len_base[li] + (short)extra);
                int dsym;
                if (huff_decode(&br, &dist, &dsym) != 0) goto fail;
                if (dsym >= 30) goto fail;
                if (br_bits(&br, dist_extra[dsym], &extra) != 0) goto fail;
                size_t distance = (size_t)(dist_base[dsym] + (short)extra);
                if (distance > olen) goto fail;
                if (max_out && olen + length > max_out) goto fail;
                while (olen + length + 1 > cap) { cap *= 2; buf = xrealloc(buf, cap); }
                for (size_t k = 0; k < length; k++) {
                    buf[olen] = buf[olen - distance];
                    olen++;
                }
            }
        }
    }
    *out = buf;
    *outlen = olen;
    if (consumed) *consumed = br.pos;
    return 0;
fail:
    free(buf);
    return -1;
}

static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int zip_is_archive(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char sig[4];
    int ok = fread(sig, 1, 4, f) == 4 && sig[0] == 'P' && sig[1] == 'K' &&
             ((sig[2] == 3 && sig[3] == 4) || (sig[2] == 5 && sig[3] == 6));
    fclose(f);
    return ok;
}

static size_t find_eocd(const unsigned char *data, size_t len) {
    if (len < 22) return (size_t)-1;
    size_t max = len - 22;
    size_t start = max > 65535 ? max - 65535 : 0;
    for (size_t i = max + 1; i-- > start;) {
        if (data[i] == 0x50 && data[i + 1] == 0x4b && data[i + 2] == 0x05 && data[i + 3] == 0x06) return i;
    }
    return (size_t)-1;
}

static int zip_member_safe(const char *name, char **reason) {
    if (!*name) { *reason = xstrdup("unsafe archive member: empty name"); return 0; }
    if (name[0] == '/' || name[0] == '\\') { *reason = xstrdup("unsafe archive member"); return 0; }
    if (strchr(name, ':')) { *reason = xstrdup("unsafe archive member"); return 0; }
    const char *p = name;
    while (*p) {
        const char *slash = p;
        while (*slash && *slash != '/' && *slash != '\\') slash++;
        size_t n = (size_t)(slash - p);
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            size_t rn = strlen("unsafe archive member: ") + strlen(name) + 1;
            *reason = xmalloc(rn);
            snprintf(*reason, rn, "unsafe archive member: %s", name);
            return 0;
        }
        if (*slash == 0) break;
        p = slash + 1;
    }
    return 1;
}

int zip_member_count(const char *zip_path) {
    size_t len = 0;
    char *data = read_file_text(zip_path, &len);
    if (!data) return -1;
    size_t eocd = find_eocd((unsigned char *)data, len);
    int count = -1;
    if (eocd != (size_t)-1) count = rd16((unsigned char *)data + eocd + 10);
    free(data);
    return count;
}

int zip_extract(const char *zip_path, const char *dest_dir, char **err) {
    if (err) *err = NULL;
    size_t len = 0;
    char *raw = read_file_text(zip_path, &len);
    if (!raw) {
        if (err) *err = xstrdup("cannot read archive");
        return -1;
    }
    const unsigned char *data = (const unsigned char *)raw;
    size_t eocd = find_eocd(data, len);
    if (eocd == (size_t)-1) { free(raw); if (err) *err = xstrdup("not a ZIP archive"); return -1; }
    size_t entries = rd16(data + eocd + 10);
    size_t cd_size = rd32(data + eocd + 12);
    size_t cd_off = rd32(data + eocd + 16);
    if (entries > 10000) { free(raw); if (err) *err = xstrdup("archive exceeds the extraction limits"); return -1; }
    if (cd_off + cd_size > len) { free(raw); if (err) *err = xstrdup("corrupt ZIP central directory"); return -1; }

    size_t total_uncompressed = 0;
    size_t pos = cd_off;
    for (size_t i = 0; i < entries; i++) {
        if (pos + 46 > len || rd32(data + pos) != 0x02014b50) {
            free(raw);
            if (err) *err = xstrdup("corrupt ZIP central directory entry");
            return -1;
        }
        int method = rd16(data + pos + 10);
        uint32_t comp_size = rd32(data + pos + 20);
        uint32_t uncomp_size = rd32(data + pos + 24);
        size_t name_len = rd16(data + pos + 28);
        size_t extra_len = rd16(data + pos + 30);
        size_t comment_len = rd16(data + pos + 32);
        uint32_t local_off = rd32(data + pos + 42);
        if (pos + 46 + name_len > len) { free(raw); if (err) *err = xstrdup("corrupt ZIP entry name"); return -1; }
        char *name = xstrndup((const char *)data + pos + 46, name_len);
        /* normalize backslashes to slashes */
        for (char *q = name; *q; q++) if (*q == '\\') *q = '/';
        char *reason = NULL;
        if (!zip_member_safe(name, &reason)) {
            free(name); free(raw);
            if (err) *err = reason;
            return -1;
        }
        total_uncompressed += uncomp_size;
        if (total_uncompressed > 256u * 1024u * 1024u) {
            free(name); free(raw);
            if (err) *err = xstrdup("archive exceeds the extraction limits");
            return -1;
        }
        /* local header */
        if (local_off + 30 > len || rd32(data + local_off) != 0x04034b50) {
            free(name); free(raw);
            if (err) *err = xstrdup("corrupt ZIP local header");
            return -1;
        }
        size_t lname = rd16(data + local_off + 26);
        size_t lextra = rd16(data + local_off + 28);
        size_t data_off = local_off + 30 + lname + lextra;
        if (data_off + comp_size > len) {
            free(name); free(raw);
            if (err) *err = xstrdup("corrupt ZIP member data");
            return -1;
        }
        char *target = path_join(dest_dir, name);
        size_t nl = strlen(name);
        if (nl > 0 && name[nl - 1] == '/') {
            if (mkdir_p(target) != 0) { free(target); free(name); free(raw); if (err) *err = xstrdup("cannot create directory"); return -1; }
            free(target); free(name);
            pos += 46 + name_len + extra_len + comment_len;
            continue;
        }
        char *parent = path_dirname(target);
        mkdir_p(parent);
        free(parent);
        unsigned char *out = NULL;
        size_t outlen = 0;
        if (method == 0) {
            out = xmalloc(uncomp_size + 1);
            memcpy(out, data + data_off, uncomp_size);
            outlen = uncomp_size;
        } else if (method == 8) {
            if (cosmic_inflate_raw(data + data_off, comp_size, &out, &outlen, uncomp_size, NULL, 0) != 0) {
                free(target); free(name); free(raw);
                if (err) *err = xstrdup("invalid DEFLATE data in ZIP member");
                return -1;
            }
        } else {
            free(target); free(name); free(raw);
            if (err) *err = xstrdup("unsupported ZIP compression method");
            return -1;
        }
        if (write_file_text(target, (const char *)out, outlen) != 0) {
            free(out); free(target); free(name); free(raw);
            if (err) *err = xstrdup("cannot write extracted file");
            return -1;
        }
        free(out);
        free(target);
        free(name);
        pos += 46 + name_len + extra_len + comment_len;
    }
    free(raw);
    return 0;
}

/* ------------------------------------------------------------
 * v23: gzip (RFC 1952) / zlib (RFC 1950) wrappers and a fixed-Huffman
 * LZ77 DEFLATE encoder (cosmic_gzip_compress / gzip_decompress /
 * Content-Encoding: gzip|deflate in the HTTPS client).
 * ------------------------------------------------------------ */

static uint32_t zl_adler32(const unsigned char *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n > 0) {
        size_t chunk = n > 5552 ? 5552 : n;
        n -= chunk;
        while (chunk--) { a += *p++; b += a; }
        a %= 65521u; b %= 65521u;
    }
    return (b << 16) | a;
}

static uint32_t zl_rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Decodes a gzip or zlib stream (detected from its magic/header). */
int cosmic_inflate_alloc(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         size_t max_out) {
    if (!in || inlen < 2) return -1;
    if (in[0] == 0x1f && in[1] == 0x8b) {
        if (inlen < 18 || in[2] != 8) return -1;
        unsigned flg = in[3];
        size_t p = 10;
        if (flg & 4) {
            if (p + 2 > inlen) return -1;
            size_t xl = (size_t)in[p] | ((size_t)in[p + 1] << 8);
            p += 2 + xl;
        }
        if (flg & 8) { while (p < inlen && in[p]) p++; p++; }
        if (flg & 16) { while (p < inlen && in[p]) p++; p++; }
        if (flg & 2) p += 2;
        if (p >= inlen) return -1;
        size_t used = 0;
        if (cosmic_inflate_raw(in + p, inlen - p, out, outlen, 0, &used, max_out) != 0) return -1;
        size_t t = p + used;
        if (t + 8 > inlen) { free(*out); *out = NULL; return -1; }
        uint32_t crc = zl_rd32(in + t), isz = zl_rd32(in + t + 4);
        if ((uint32_t)crc32_compute(*out, *outlen) != crc || (uint32_t)*outlen != isz) {
            free(*out); *out = NULL; return -1;
        }
        return 0;
    }
    if ((in[0] & 0x0f) == 8 && ((((unsigned)in[0] << 8) | in[1]) % 31u) == 0) {
        size_t p = 2 + ((in[1] & 0x20) ? 4 : 0);
        if (p >= inlen) return -1;
        size_t used = 0;
        if (cosmic_inflate_raw(in + p, inlen - p, out, outlen, 0, &used, max_out) != 0) return -1;
        size_t t = p + used;
        if (t + 4 > inlen) { free(*out); *out = NULL; return -1; }
        uint32_t want = ((uint32_t)in[t] << 24) | ((uint32_t)in[t + 1] << 16) |
                        ((uint32_t)in[t + 2] << 8) | in[t + 3];
        if (zl_adler32(*out, *outlen) != want) { free(*out); *out = NULL; return -1; }
        return 0;
    }
    return -1;
}

/* Raw deflate payload for Content-Encoding: deflate fallbacks. */
int cosmic_inflate_deflate(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                           size_t max_out) {
    return cosmic_inflate_raw(in, inlen, out, outlen, 0, NULL, max_out);
}

/* ---------------- fixed-Huffman LZ77 encoder ---------------- */
typedef struct {
    unsigned char *p;
    size_t len, cap;
    uint32_t bb;
    int bc;
} ZlBW;

static void zl_bw_byte(ZlBW *w, unsigned v) {
    if (w->len >= w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 4096;
        w->p = (unsigned char *)xrealloc(w->p, nc);
        w->cap = nc;
    }
    w->p[w->len++] = (unsigned char)v;
}

/* LSB-first raw bits. */
static void zl_bw_bits(ZlBW *w, uint32_t bits, int n) {
    w->bb |= bits << w->bc;
    w->bc += n;
    while (w->bc >= 8) {
        zl_bw_byte(w, w->bb & 0xffu);
        w->bb >>= 8;
        w->bc -= 8;
    }
}

/* Huffman codes are defined MSB-first: reverse before writing LSB-first. */
static void zl_bw_code(ZlBW *w, uint32_t code, int n) {
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((code >> (n - 1 - i)) & 1u) << i;
    zl_bw_bits(w, r, n);
}

static void zl_put_fixed(ZlBW *w, int sym) {
    if (sym <= 143) zl_bw_code(w, (uint32_t)(0x30 + sym), 8);
    else if (sym <= 255) zl_bw_code(w, (uint32_t)(0x190 + sym - 144), 9);
    else if (sym <= 279) zl_bw_code(w, (uint32_t)(sym - 256), 7);
    else zl_bw_code(w, (uint32_t)(0xC0 + sym - 280), 8);
}

int cosmic_deflate_alloc(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         int level) {
    static const short len_base[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const short len_extra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const short dist_base[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const short dist_extra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    ZlBW w;
    memset(&w, 0, sizeof w);
    int depth = level <= 0 ? 0 : (level > 9 ? 9 : level) * 8;
    zl_bw_bits(&w, 1, 1);   /* BFINAL */
    zl_bw_bits(&w, 1, 2);   /* BTYPE = 01 (fixed Huffman) */
    int32_t *head = NULL, *prev = NULL;
    if (inlen >= 3 && depth > 0) {
        head = (int32_t *)malloc((1u << 15) * sizeof(int32_t));
        prev = (int32_t *)malloc(inlen * sizeof(int32_t));
        if (!head || !prev) { free(head); free(prev); head = prev = NULL; }
        else {
            memset(head, 0xFF, (1u << 15) * sizeof(int32_t));
            memset(prev, 0xFF, inlen * sizeof(int32_t));
        }
    }
    size_t pos = 0;
    while (pos < inlen) {
        size_t best_len = 0, best_dist = 0;
        if (head && pos + 3 <= inlen) {
            uint32_t h = (((uint32_t)in[pos] << 10) ^ ((uint32_t)in[pos + 1] << 5) ^ in[pos + 2]) & 0x7fffu;
            int32_t cur = head[h];
            prev[pos] = cur;
            head[h] = (int32_t)pos;
            size_t maxlen = inlen - pos;
            if (maxlen > 258) maxlen = 258;
            int steps = depth;
            while (cur >= 0 && steps-- > 0) {
                size_t d = pos - (size_t)cur;
                if (d > 32768) break;
                if (best_len == 0 || in[(size_t)cur + best_len] == in[pos + best_len]) {
                    size_t l = 0;
                    while (l < maxlen && in[(size_t)cur + l] == in[pos + l]) l++;
                    if (l > best_len) {
                        best_len = l;
                        best_dist = d;
                        if (l == maxlen) break;
                    }
                }
                cur = prev[cur];
            }
        }
        if (best_len >= 3) {
            int li = 28;
            while (li > 0 && (size_t)len_base[li] > best_len) li--;
            zl_put_fixed(&w, 257 + li);
            if (len_extra[li]) zl_bw_bits(&w, (uint32_t)(best_len - (size_t)len_base[li]), len_extra[li]);
            int di = 29;
            while (di > 0 && (size_t)dist_base[di] > best_dist) di--;
            zl_bw_code(&w, (uint32_t)di, 5);
            if (dist_extra[di]) zl_bw_bits(&w, (uint32_t)(best_dist - (size_t)dist_base[di]), dist_extra[di]);
            if (head) {
                for (size_t q = pos + 1; q + 3 <= inlen && q < pos + best_len; q++) {
                    uint32_t h = (((uint32_t)in[q] << 10) ^ ((uint32_t)in[q + 1] << 5) ^ in[q + 2]) & 0x7fffu;
                    prev[q] = head[h];
                    head[h] = (int32_t)q;
                }
            }
            pos += best_len;
        } else {
            zl_put_fixed(&w, in[pos]);
            pos++;
        }
    }
    zl_put_fixed(&w, 256);
    if (w.bc > 0) zl_bw_byte(&w, w.bb & 0xffu);
    free(head);
    free(prev);
    if (!w.p) { w.p = (unsigned char *)xmalloc(1); }
    *out = w.p;
    *outlen = w.len;
    return 0;
}

int cosmic_gzip_compress(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen,
                         int level) {
    unsigned char *body = NULL;
    size_t blen = 0;
    if (cosmic_deflate_alloc(in, inlen, &body, &blen, level) != 0) return -1;
    unsigned char *buf = (unsigned char *)malloc(10 + blen + 8);
    if (!buf) { free(body); return -1; }
    static const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    memcpy(buf, hdr, 10);
    memcpy(buf + 10, body, blen);
    free(body);
    uint32_t crc = crc32_compute(in, inlen);
    uint32_t isz = (uint32_t)inlen;
    unsigned char *t = buf + 10 + blen;
    for (int i = 0; i < 4; i++) t[i] = (unsigned char)(crc >> (8 * i));
    for (int i = 0; i < 4; i++) t[4 + i] = (unsigned char)(isz >> (8 * i));
    *out = buf;
    *outlen = 10 + blen + 8;
    return 0;
}

int cosmic_zlib_compress(const unsigned char *in, size_t inlen, unsigned char **out, size_t *outlen) {
    unsigned char *body = NULL;
    size_t blen = 0;
    if (cosmic_deflate_alloc(in, inlen, &body, &blen, 6) != 0) return -1;
    unsigned char *buf = (unsigned char *)malloc(2 + blen + 4);
    if (!buf) { free(body); return -1; }
    buf[0] = 0x78;
    buf[1] = 0x01;
    memcpy(buf + 2, body, blen);
    free(body);
    uint32_t ad = zl_adler32(in, inlen);
    unsigned char *t = buf + 2 + blen;
    t[0] = (unsigned char)(ad >> 24); t[1] = (unsigned char)(ad >> 16);
    t[2] = (unsigned char)(ad >> 8); t[3] = (unsigned char)ad;
    *out = buf;
    *outlen = 2 + blen + 4;
    return 0;
}

