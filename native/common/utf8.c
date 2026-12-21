#include "cb.h"

size_t utf8_length(const char *s) {
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) != 0x80) count++;
    }
    return count;
}

static uint32_t utf8_next(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp;
    if (!*p) return 0;
    uint32_t cp;
    int extra;
    if (*p < 0x80) { cp = *p; extra = 0; }
    else if ((*p & 0xE0) == 0xC0) { cp = *p & 0x1F; extra = 1; }
    else if ((*p & 0xF0) == 0xE0) { cp = *p & 0x0F; extra = 2; }
    else if ((*p & 0xF8) == 0xF0) { cp = *p & 0x07; extra = 3; }
    else { cp = *p; extra = 0; }
    p++;
    for (int i = 0; i < extra; i++) {
        if ((*p & 0xC0) != 0x80) break;
        cp = (cp << 6) | (*p & 0x3F);
        p++;
    }
    *pp = (const char *)p;
    return cp;
}

static void utf8_append(StrBuf *sb, uint32_t cp) {
    if (cp < 0x80) { sb_addc(sb, (char)cp); }
    else if (cp < 0x800) {
        sb_addc(sb, (char)(0xC0 | (cp >> 6)));
        sb_addc(sb, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        sb_addc(sb, (char)(0xE0 | (cp >> 12)));
        sb_addc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_addc(sb, (char)(0x80 | (cp & 0x3F)));
    } else {
        sb_addc(sb, (char)(0xF0 | (cp >> 18)));
        sb_addc(sb, (char)(0x80 | ((cp >> 12) & 0x3F)));
        sb_addc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_addc(sb, (char)(0x80 | (cp & 0x3F)));
    }
}

static uint32_t ascii_upper(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    return cp;
}
static uint32_t ascii_lower(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    return cp;
}

char *utf8_upper(const char *s) {
    StrBuf sb; sb_init(&sb);
    const char *p = s;
    while (*p) utf8_append(&sb, ascii_upper(utf8_next(&p)));
    return sb_detach(&sb);
}
char *utf8_lower(const char *s) {
    StrBuf sb; sb_init(&sb);
    const char *p = s;
    while (*p) utf8_append(&sb, ascii_lower(utf8_next(&p)));
    return sb_detach(&sb);
}
char *utf8_slice_bytes(const char *s, long start, long len) {
    long n = (long)strlen(s);
    if (start < 0) start = 0;
    if (start > n) start = n;
    if (len < 0) len = 0;
    if (start + len > n) len = n - start;
    return xstrndup(s + start, (size_t)len);
}
int utf8_is_valid(const char *s, size_t len) {
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        if (c < 0x80) { i++; continue; }
        int extra;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return 0;
        if (i + (size_t)extra >= len) return 0;
        for (int k = 1; k <= extra; k++) {
            if ((p[i + (size_t)k] & 0xC0) != 0x80) return 0;
        }
        i += (size_t)extra + 1;
    }
    return 1;
}
