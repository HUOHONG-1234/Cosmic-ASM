#include "cb.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>

typedef struct {
    const char *p;
    char *err;
} JParser;

static void jp_error(JParser *jp, const char *msg) {
    if (!jp->err) {
        size_t n = strlen(msg) + 64;
        jp->err = xmalloc(n);
        snprintf(jp->err, n, "%s", msg);
    }
}

static void jp_skip(JParser *jp) {
    while (*jp->p && (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' || *jp->p == '\r')) jp->p++;
}

static JVal *jp_value(JParser *jp);

static char *jp_string(JParser *jp) {
    if (*jp->p != '"') { jp_error(jp, "expected string"); return NULL; }
    jp->p++;
    StrBuf sb; sb_init(&sb);
    while (*jp->p && *jp->p != '"') {
        unsigned char c = (unsigned char)*jp->p;
        if (c == '\\') {
            jp->p++;
            char e = *jp->p;
            switch (e) {
                case '"': sb_addc(&sb, '"'); jp->p++; break;
                case '\\': sb_addc(&sb, '\\'); jp->p++; break;
                case '/': sb_addc(&sb, '/'); jp->p++; break;
                case 'b': sb_addc(&sb, '\b'); jp->p++; break;
                case 'f': sb_addc(&sb, '\f'); jp->p++; break;
                case 'n': sb_addc(&sb, '\n'); jp->p++; break;
                case 'r': sb_addc(&sb, '\r'); jp->p++; break;
                case 't': sb_addc(&sb, '\t'); jp->p++; break;
                case 'u': {
                    jp->p++;
                    unsigned cp = 0;
                    for (int i = 0; i < 4; i++) {
                        char h = jp->p[i];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                        else { jp_error(jp, "invalid \\u escape"); sb_free(&sb); return NULL; }
                    }
                    jp->p += 4;
                    if (cp < 0x80) sb_addc(&sb, (char)cp);
                    else if (cp < 0x800) {
                        sb_addc(&sb, (char)(0xC0 | (cp >> 6)));
                        sb_addc(&sb, (char)(0x80 | (cp & 0x3F)));
                    } else {
                        sb_addc(&sb, (char)(0xE0 | (cp >> 12)));
                        sb_addc(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                        sb_addc(&sb, (char)(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: jp_error(jp, "invalid escape"); sb_free(&sb); return NULL;
            }
        } else {
            sb_addc(&sb, (char)c);
            jp->p++;
        }
    }
    if (*jp->p != '"') { jp_error(jp, "unterminated string"); sb_free(&sb); return NULL; }
    jp->p++;
    return sb_detach(&sb);
}

static JVal *jp_array(JParser *jp) {
    jp->p++;
    JVal *v = xcalloc(1, sizeof(JVal));
    v->type = J_ARR;
    size_t cap = 0;
    jp_skip(jp);
    if (*jp->p == ']') { jp->p++; return v; }
    for (;;) {
        jp_skip(jp);
        JVal *item = jp_value(jp);
        if (!item) { json_free(v); return NULL; }
        if (v->n == cap) { cap = cap ? cap * 2 : 8; v->items = xrealloc(v->items, cap * sizeof(JVal *)); }
        v->items[v->n++] = item;
        jp_skip(jp);
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == ']') { jp->p++; return v; }
        jp_error(jp, "expected ',' or ']'");
        json_free(v);
        return NULL;
    }
}

static JVal *jp_object(JParser *jp) {
    jp->p++;
    JVal *v = xcalloc(1, sizeof(JVal));
    v->type = J_OBJ;
    size_t cap = 0;
    jp_skip(jp);
    if (*jp->p == '}') { jp->p++; return v; }
    for (;;) {
        jp_skip(jp);
        char *key = jp_string(jp);
        if (!key) { json_free(v); return NULL; }
        jp_skip(jp);
        if (*jp->p != ':') { free(key); jp_error(jp, "expected ':'"); json_free(v); return NULL; }
        jp->p++;
        jp_skip(jp);
        JVal *item = jp_value(jp);
        if (!item) { free(key); json_free(v); return NULL; }
        if (v->n == cap) {
            cap = cap ? cap * 2 : 8;
            v->items = xrealloc(v->items, cap * sizeof(JVal *));
            v->keys = xrealloc(v->keys, cap * sizeof(char *));
        }
        v->keys[v->n] = key;
        v->items[v->n++] = item;
        jp_skip(jp);
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == '}') { jp->p++; return v; }
        jp_error(jp, "expected ',' or '}'");
        json_free(v);
        return NULL;
    }
}

static JVal *jp_value(JParser *jp) {
    jp_skip(jp);
    char c = *jp->p;
    if (c == '{') return jp_object(jp);
    if (c == '[') return jp_array(jp);
    if (c == '"') {
        char *s = jp_string(jp);
        if (!s) return NULL;
        JVal *v = xcalloc(1, sizeof(JVal));
        v->type = J_STR;
        v->str = s;
        return v;
    }
    if (c == 't' && strncmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        JVal *v = xcalloc(1, sizeof(JVal));
        v->type = J_BOOL; v->boolean = 1;
        return v;
    }
    if (c == 'f' && strncmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        JVal *v = xcalloc(1, sizeof(JVal));
        v->type = J_BOOL; v->boolean = 0;
        return v;
    }
    if (c == 'n' && strncmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        JVal *v = xcalloc(1, sizeof(JVal));
        v->type = J_NULL;
        return v;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char *end = NULL;
        errno = 0;
        double d = strtod(jp->p, &end);
        if (end == jp->p) { jp_error(jp, "invalid number"); return NULL; }
        jp->p = end;
        JVal *v = xcalloc(1, sizeof(JVal));
        v->type = J_NUM; v->num = d;
        return v;
    }
    jp_error(jp, "unexpected character in JSON");
    return NULL;
}

JVal *json_parse(const char *text, char **err) {
    if (err) *err = NULL;
    JParser jp = { text, NULL };
    JVal *v = jp_value(&jp);
    if (v) {
        jp_skip(&jp);
        if (*jp.p != 0) {
            jp_error(&jp, "trailing data after JSON value");
            json_free(v);
            v = NULL;
        }
    }
    if (!v && err) *err = jp.err ? jp.err : xstrdup("invalid JSON");
    else if (jp.err && v) { free(jp.err); }
    return v;
}

void json_free(JVal *v) {
    if (!v) return;
    if (v->type == J_STR) free(v->str);
    if (v->type == J_ARR || v->type == J_OBJ) {
        for (size_t i = 0; i < v->n; i++) json_free(v->items[i]);
        free(v->items);
        if (v->keys) {
            for (size_t i = 0; i < v->n; i++) free(v->keys[i]);
            free(v->keys);
        }
    }
    free(v);
}

JVal *json_obj_get(const JVal *obj, const char *key) {
    if (!obj || obj->type != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->n; i++) {
        if (strcmp(obj->keys[i], key) == 0) return obj->items[i];
    }
    return NULL;
}
const char *json_str(const JVal *v) { return (v && v->type == J_STR) ? v->str : NULL; }
int json_int(const JVal *v, int fallback) {
    if (v && v->type == J_NUM) return (int)v->num;
    return fallback;
}
double json_num(const JVal *v, double fallback) {
    if (v && v->type == J_NUM) return v->num;
    return fallback;
}
void json_write_str(StrBuf *sb, const char *s) {
    sb_addc(sb, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"': sb_adds(sb, "\\\""); break;
            case '\\': sb_adds(sb, "\\\\"); break;
            case '\n': sb_adds(sb, "\\n"); break;
            case '\r': sb_adds(sb, "\\r"); break;
            case '\t': sb_adds(sb, "\\t"); break;
            case '\b': sb_adds(sb, "\\b"); break;
            case '\f': sb_adds(sb, "\\f"); break;
            default:
                if (*p < 0x20) sb_addf(sb, "\\u%04x", *p);
                else sb_addc(sb, (char)*p);
        }
    }
    sb_addc(sb, '"');
}
