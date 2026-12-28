/* Cosmic ASM v22.3 — TLS 1.3 client (RFC 8446) used by the https_request builtin.
 * X25519 key exchange, AES-128-GCM-SHA256 / ChaCha20-Poly1305-SHA256, full
 * certificate chain + hostname verification against the OS trust store.
 * The record layer keeps its nonce sequence numbers strictly increasing and
 * authenticates every record; secret material is wiped before returning. */
#include "tls13.h"
#include "tls_net.h"
#include "tls_x509.h"
#include "crypto.h"
#include "cb.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SUITE_AES128_GCM 0x1301
#define SUITE_CHACHA20 0x1303

typedef struct { unsigned char *p; size_t len, cap; } Buf;

static int buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return 1;
    size_t nc = b->cap ? b->cap * 2 : 1024;
    while (nc < b->len + extra) nc *= 2;
    unsigned char *np = (unsigned char *)realloc(b->p, nc);
    if (!np) return 0;
    b->p = np;
    b->cap = nc;
    return 1;
}
static int buf_add(Buf *b, const void *d, size_t n) {
    if (!buf_reserve(b, n)) return 0;
    memcpy(b->p + b->len, d, n);
    b->len += n;
    return 1;
}
static int buf_u8(Buf *b, unsigned v) { unsigned char c = (unsigned char)v; return buf_add(b, &c, 1); }
static int buf_u16(Buf *b, unsigned v) {
    unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v };
    return buf_add(b, c, 2);
}
static int buf_u24(Buf *b, unsigned v) {
    unsigned char c[3] = { (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v };
    return buf_add(b, c, 3);
}
static void buf_free(Buf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }

static unsigned rd16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static unsigned rd24(const unsigned char *p) { return ((unsigned)p[0] << 16) | ((unsigned)p[1] << 8) | p[2]; }

/* ---------- key schedule (SHA-256 only suites) ---------- */
static void hkdf_extract(unsigned char out[32], const unsigned char *salt, size_t saltlen,
                         const unsigned char *ikm, size_t ikmlen) {
    unsigned char zero[32] = { 0 };
    if (!salt || saltlen == 0) { salt = zero; saltlen = 32; }
    cosmic_hmac_sha256(salt, saltlen, ikm, ikmlen, out);
}

static void hkdf_expand(unsigned char *out, size_t outlen, const unsigned char prk[32],
                        const unsigned char *info, size_t infolen) {
    unsigned char t[32];
    unsigned char msg[512];
    size_t tlen = 0, done = 0;
    unsigned counter = 1;
    while (done < outlen) {
        if (tlen + infolen + 1 <= sizeof(msg)) {
            if (tlen) memcpy(msg, t, tlen);
            memcpy(msg + tlen, info, infolen);
            msg[tlen + infolen] = (unsigned char)counter++;
            cosmic_hmac_sha256(prk, 32, msg, tlen + infolen + 1, t);
        } else {
            /* long info: HMAC is computed streamingly via a fresh context */
            Sha256Ctx inner, outer;
            unsigned char ipad[64], opad[64];
            for (int i = 0; i < 32; i++) { ipad[i] = (unsigned char)(prk[i] ^ 0x36); opad[i] = (unsigned char)(prk[i] ^ 0x5c); }
            memset(ipad + 32, 0x36, 32);
            memset(opad + 32, 0x5c, 32);
            sha256_begin(&inner);
            sha256_add(&inner, ipad, 64);
            if (tlen) sha256_add(&inner, t, tlen);
            sha256_add(&inner, info, infolen);
            unsigned char cb = (unsigned char)counter++;
            sha256_add(&inner, &cb, 1);
            unsigned char ih[32];
            sha256_end(&inner, ih);
            sha256_begin(&outer);
            sha256_add(&outer, opad, 64);
            sha256_add(&outer, ih, 32);
            sha256_end(&outer, t);
        }
        tlen = 32;
        size_t take = outlen - done;
        if (take > 32) take = 32;
        memcpy(out + done, t, take);
        done += take;
    }
    cosmic_secure_zero(t, sizeof(t));
    cosmic_secure_zero(msg, sizeof(msg));
}

static void hkdf_expand_label(unsigned char *out, size_t outlen, const unsigned char secret[32],
                              const char *label, const unsigned char *ctx, size_t ctxlen) {
    unsigned char info[300];
    size_t o = 0;
    size_t ll = strlen(label);
    info[o++] = (unsigned char)(outlen >> 8);
    info[o++] = (unsigned char)outlen;
    info[o++] = (unsigned char)(ll + 6);
    memcpy(info + o, "tls13 ", 6);
    o += 6;
    memcpy(info + o, label, ll);
    o += ll;
    info[o++] = (unsigned char)ctxlen;
    if (ctxlen) { memcpy(info + o, ctx, ctxlen); o += ctxlen; }
    hkdf_expand(out, outlen, secret, info, o);
}

/* ---------- connection state ---------- */
typedef struct {
    int fd;
    unsigned suite;
    int keylen;
    int write_enc, read_enc;
    unsigned char wkey[32], wiv[12], rkey[32], riv[12];
    uint64_t wseq, rseq;
    Sha256Ctx transcript;
    unsigned char c_hs[32], s_hs[32], c_ap[32], s_ap[32];
    int closed;
} TlsConn;

static void transcript_hash(TlsConn *c, unsigned char out[32]) {
    Sha256Ctx copy = c->transcript;
    sha256_end(&copy, out);
}

static void make_nonce(unsigned char nonce[12], const unsigned char iv[12], uint64_t seq) {
    memcpy(nonce, iv, 12);
    for (int i = 0; i < 8; i++) nonce[4 + i] ^= (unsigned char)(seq >> (56 - 8 * i));
}

static int aead_enc(unsigned suite, const unsigned char *key, const unsigned char nonce[12],
                    const unsigned char *aad, size_t aadlen,
                    const unsigned char *pt, size_t ptlen, unsigned char *out) {
    if (suite == SUITE_AES128_GCM)
        return cosmic_aes128_gcm_encrypt(key, nonce, aad, aadlen, pt, ptlen, out);
    return cosmic_chacha20_poly1305_encrypt(key, nonce, aad, aadlen, pt, ptlen, out);
}

static int aead_dec(unsigned suite, const unsigned char *key, const unsigned char nonce[12],
                    const unsigned char *aad, size_t aadlen,
                    const unsigned char *ct, size_t ctlen, unsigned char *out) {
    if (suite == SUITE_AES128_GCM)
        return cosmic_aes128_gcm_decrypt(key, nonce, aad, aadlen, ct, ctlen, out);
    return cosmic_chacha20_poly1305_decrypt(key, nonce, aad, aadlen, ct, ctlen, out);
}

static int rec_write(TlsConn *c, int type, const unsigned char *data, size_t len, int timeout) {
    Buf r;
    memset(&r, 0, sizeof(r));
    int ok = 0;
    if (!c->write_enc) {
        buf_u8(&r, (unsigned)type);
        buf_u16(&r, 0x0301);
        buf_u16(&r, (unsigned)len);
        buf_add(&r, data, len);
        ok = r.len == len + 5;
    } else {
        size_t inner_len = len + 1;
        size_t ctlen = inner_len + 16;
        unsigned char hdr[5] = { 0x17, 0x03, 0x03, (unsigned char)(ctlen >> 8), (unsigned char)ctlen };
        unsigned char *inner = (unsigned char *)malloc(inner_len);
        unsigned char *ct = (unsigned char *)malloc(ctlen);
        if (inner && ct) {
            memcpy(inner, data, len);
            inner[len] = (unsigned char)type;
            unsigned char nonce[12];
            make_nonce(nonce, c->wiv, c->wseq);
            if (aead_enc(c->suite, c->wkey, nonce, hdr, 5, inner, inner_len, ct) == 0) {
                c->wseq++;
                if (buf_add(&r, hdr, 5) && buf_add(&r, ct, ctlen))
                    ok = cosmic_net_write(c->fd, r.p, r.len, timeout);
            }
        }
        free(inner);
        free(ct);
    }
    if (ok && !c->write_enc) ok = cosmic_net_write(c->fd, r.p, r.len, timeout);
    buf_free(&r);
    return ok;
}

/* Reads one record; returns its inner content type and a malloc'd payload. */
static int rec_read(TlsConn *c, int *type, unsigned char **payload, size_t *plen,
                    int timeout, char *err, size_t errlen) {
    for (;;) {
        unsigned char hdr[5];
        size_t got = 0;
        while (got < 5) {
            int n = cosmic_net_read(c->fd, hdr + got, 5 - got, timeout);
            if (n == -2) { snprintf(err, errlen, "read timed out"); return 0; }
            if (n <= 0) { snprintf(err, errlen, "connection closed by peer"); return 0; }
            got += (size_t)n;
        }
        size_t rlen = rd16(hdr + 3);
        if (rlen > 16384 + 512) { snprintf(err, errlen, "TLS record too large"); return 0; }
        unsigned char *rec = (unsigned char *)malloc(rlen ? rlen : 1);
        if (!rec) { snprintf(err, errlen, "out of memory"); return 0; }
        size_t off = 0;
        while (off < rlen) {
            int n = cosmic_net_read(c->fd, rec + off, rlen - off, timeout);
            if (n == -2) { free(rec); snprintf(err, errlen, "read timed out"); return 0; }
            if (n <= 0) { free(rec); snprintf(err, errlen, "connection closed mid-record"); return 0; }
            off += (size_t)n;
        }
        if (hdr[0] == 20) { free(rec); continue; } /* middlebox compatibility CCS */
        if (!c->read_enc) {
            *type = hdr[0];
            *payload = rec;
            *plen = rlen;
            return 1;
        }
        if (rlen < 17) { free(rec); snprintf(err, errlen, "short encrypted record"); return 0; }
        unsigned char nonce[12];
        make_nonce(nonce, c->riv, c->rseq);
        unsigned char *pt = (unsigned char *)malloc(rlen);
        if (!pt) { free(rec); snprintf(err, errlen, "out of memory"); return 0; }
        if (aead_dec(c->suite, c->rkey, nonce, hdr, 5, rec, rlen, pt) != 0) {
            free(rec);
            free(pt);
            snprintf(err, errlen, "TLS record authentication failed");
            return 0;
        }
        c->rseq++;
        free(rec);
        size_t inner = rlen - 16;
        while (inner > 0 && pt[inner - 1] == 0) inner--;
        if (inner == 0) { free(pt); snprintf(err, errlen, "empty TLS record"); return 0; }
        *type = pt[inner - 1];
        *plen = inner - 1;
        *payload = pt;
        return 1;
    }
}

static void set_keys(TlsConn *c, const unsigned char csecret[32], const unsigned char ssecret[32]) {
    hkdf_expand_label(c->wkey, (size_t)c->keylen, csecret, "key", NULL, 0);
    hkdf_expand_label(c->wiv, 12, csecret, "iv", NULL, 0);
    hkdf_expand_label(c->rkey, (size_t)c->keylen, ssecret, "key", NULL, 0);
    hkdf_expand_label(c->riv, 12, ssecret, "iv", NULL, 0);
    c->wseq = 0;
    c->rseq = 0;
    c->write_enc = 1;
    c->read_enc = 1;
}

static int alert_text(int desc, char *out, size_t outlen) {
    static const char *names[] = {
        "close_notify", "unexpected_message", "bad_record_mac", "decryption_failed",
        "record_overflow", "decompression_failure", "handshake_failure", "no_certificate",
        "bad_certificate", "unsupported_certificate", "certificate_revoked",
        "certificate_expired", "certificate_unknown", "illegal_parameter", "unknown_ca",
        "access_denied", "decode_error", "decrypt_error", "export_restriction",
        "protocol_version", "insufficient_security", "internal_error", "inappropriate_fallback",
        "user_canceled", "no_renegotiation", "missing_extension", "unsupported_extension",
        "unrecognized_name", "certificate_required", "no_application_protocol"
    };
    if (desc >= 0 && desc < (int)(sizeof(names) / sizeof(names[0])))
        snprintf(out, outlen, "server alert: %s", names[desc]);
    else
        snprintf(out, outlen, "server alert %d", desc);
    return 0;
}

static int parse_server_hello(TlsConn *c, const unsigned char *body, size_t len,
                              unsigned char server_pub[32], int *have_pub,
                              char *err, size_t errlen) {
    *have_pub = 0;
    if (len < 34) { snprintf(err, errlen, "malformed ServerHello"); return 0; }
    size_t p = 2 + 32; /* legacy_version + random */
    size_t sidlen = body[p++];
    if (p + sidlen + 3 > len) { snprintf(err, errlen, "malformed ServerHello"); return 0; }
    p += sidlen;
    unsigned suite = rd16(body + p);
    p += 2;
    p += 1; /* legacy_compression_method */
    if (p + 2 > len) { snprintf(err, errlen, "malformed ServerHello"); return 0; }
    size_t extlen = rd16(body + p);
    p += 2;
    if (p + extlen > len) { snprintf(err, errlen, "malformed ServerHello extensions"); return 0; }
    if (suite != SUITE_AES128_GCM && suite != SUITE_CHACHA20) {
        snprintf(err, errlen, "server selected an unsupported cipher suite (0x%04x)", suite);
        return 0;
    }
    c->suite = suite;
    c->keylen = (suite == SUITE_AES128_GCM) ? 16 : 32;
    int version_ok = 0;
    size_t end = p + extlen;
    while (p + 4 <= end) {
        unsigned etype = rd16(body + p);
        size_t elen = rd16(body + p + 2);
        p += 4;
        if (p + elen > end) { snprintf(err, errlen, "malformed ServerHello extension"); return 0; }
        if (etype == 0x002b) {
            if (elen >= 2 && rd16(body + p) == 0x0304) version_ok = 1;
        } else if (etype == 0x0033) {
            if (elen < 4) { snprintf(err, errlen, "malformed key_share"); return 0; }
            unsigned group = rd16(body + p);
            size_t klen = rd16(body + p + 2);
            if (group == 0x001d && klen == 32 && 4 + klen <= elen) {
                memcpy(server_pub, body + p + 4, 32);
                *have_pub = 1;
            } else {
                snprintf(err, errlen, "server chose an unsupported key exchange group");
                return 0;
            }
        }
        p += elen;
    }
    if (!version_ok) { snprintf(err, errlen, "server does not speak TLS 1.3"); return 0; }
    if (!*have_pub) { snprintf(err, errlen, "server did not send a key share"); return 0; }
    return 1;
}

typedef struct {
    Buf store;          /* stable copy of the certificate_list entries */
    size_t off[8];
    size_t len[8];
    int count;
} CertList;

static void certlist_free(CertList *cl) { buf_free(&cl->store); }

static int tls_handshake(TlsConn *c, const char *host, int timeout, char *err, size_t errlen) {
    unsigned char cpriv[32], cpub[32], sid[32], cr[32];
    if (cosmic_random_bytes(cpriv, 32) != 0 || cosmic_random_bytes(sid, 32) != 0 ||
        cosmic_random_bytes(cr, 32) != 0) {
        snprintf(err, errlen, "no entropy source for the TLS handshake");
        return 0;
    }
    cosmic_x25519_base(cpriv, cpub);

    /* ---- ClientHello ---- */
    Buf ext;
    memset(&ext, 0, sizeof(ext));
    size_t hl = strlen(host);
    if (hl == 0 || hl > 253) { snprintf(err, errlen, "invalid host name"); return 0; }
    buf_u16(&ext, 0x0000);                 /* server_name */
    buf_u16(&ext, (unsigned)(hl + 5));
    buf_u16(&ext, (unsigned)(hl + 3));
    buf_u8(&ext, 0);
    buf_u16(&ext, (unsigned)hl);
    buf_add(&ext, host, hl);
    buf_u16(&ext, 0x000a);                 /* supported_groups */
    buf_u16(&ext, 4);
    buf_u16(&ext, 2);
    buf_u16(&ext, 0x001d);                 /* x25519 */
    buf_u16(&ext, 0x000d);                 /* signature_algorithms */
    buf_u16(&ext, 8);
    buf_u16(&ext, 6);
    buf_u16(&ext, 0x0403);                 /* ecdsa_secp256r1_sha256 */
    buf_u16(&ext, 0x0804);                 /* rsa_pss_rsae_sha256 */
    buf_u16(&ext, 0x0807);                 /* ed25519 */
    buf_u16(&ext, 0x002b);                 /* supported_versions */
    buf_u16(&ext, 3);
    buf_u8(&ext, 2);
    buf_u16(&ext, 0x0304);
    buf_u16(&ext, 0x0033);                 /* key_share */
    buf_u16(&ext, 38);
    buf_u16(&ext, 36);
    buf_u16(&ext, 0x001d);
    buf_u16(&ext, 32);
    buf_add(&ext, cpub, 32);

    Buf ch;
    memset(&ch, 0, sizeof(ch));
    buf_u8(&ch, 0x01);
    buf_u24(&ch, 0);
    buf_u16(&ch, 0x0303);
    buf_add(&ch, cr, 32);
    buf_u8(&ch, 32);
    buf_add(&ch, sid, 32);
    buf_u16(&ch, 4);
    buf_u16(&ch, SUITE_AES128_GCM);
    buf_u16(&ch, SUITE_CHACHA20);
    buf_u8(&ch, 1);
    buf_u8(&ch, 0);
    buf_u16(&ch, (unsigned)ext.len);
    buf_add(&ch, ext.p, ext.len);
    buf_free(&ext);
    size_t chlen = ch.len - 4;
    ch.p[1] = (unsigned char)(chlen >> 16);
    ch.p[2] = (unsigned char)(chlen >> 8);
    ch.p[3] = (unsigned char)chlen;

    sha256_begin(&c->transcript);
    sha256_add(&c->transcript, ch.p, ch.len);
    int ok = rec_write(c, 22, ch.p, ch.len, timeout);
    buf_free(&ch);
    if (!ok) { snprintf(err, errlen, "failed to send ClientHello"); return 0; }

    /* ---- handshake message loop ---- */
    Buf hb;
    memset(&hb, 0, sizeof(hb));
    CertList certs;
    memset(&certs, 0, sizeof(certs));
    unsigned char hs_secret[32], master[32];
    int have_hs_secret = 0, have_master = 0;
    unsigned char fin_s[32], fin_c[32];
    int have_fin = 0;
    int done = 0;
    int dbg = getenv("COSMIC_TLS_DEBUG") != NULL;
    while (!done) {
        int type = 0;
        unsigned char *payload = NULL;
        size_t plen = 0;
        if (!rec_read(c, &type, &payload, &plen, timeout, err, errlen)) {
            if (dbg) fprintf(stderr, "[tls] rec_read failed: %s\n", err);
            buf_free(&hb); return 0;
        }
        if (dbg) fprintf(stderr, "[tls] record type=%d len=%zu\n", type, plen);
        if (type == 21) {
            int desc = plen >= 2 ? payload[1] : -1;
            free(payload);
            alert_text(desc, err, errlen);
            buf_free(&hb);
            return 0;
        }
        if (type != 22) { free(payload); continue; }
        if (!buf_add(&hb, payload, plen)) { free(payload); buf_free(&hb); snprintf(err, errlen, "out of memory"); return 0; }
        free(payload);
        if (dbg) fprintf(stderr, "[tls] hb.len=%zu first=%02x %02x %02x %02x\n", hb.len,
                         hb.len > 0 ? hb.p[0] : 0, hb.len > 1 ? hb.p[1] : 0, hb.len > 2 ? hb.p[2] : 0, hb.len > 3 ? hb.p[3] : 0);

        size_t pos = 0;
        while (hb.len - pos >= 4) {
            unsigned mtype = hb.p[pos];
            size_t mlen = rd24(hb.p + pos + 1);
            if (hb.len - pos - 4 < mlen) break;
            if (dbg) fprintf(stderr, "[tls] handshake msg type=%u len=%zu\n", mtype, mlen);
            const unsigned char *msg = hb.p + pos;
            const unsigned char *body = msg + 4;

            if (mtype == 2) { /* ServerHello */
                unsigned char spub[32];
                int have_pub = 0;
                if (!parse_server_hello(c, body, mlen, spub, &have_pub, err, errlen)) { buf_free(&hb); return 0; }
                sha256_add(&c->transcript, msg, 4 + mlen);
                unsigned char shared[32];
                cosmic_x25519(cpriv, spub, shared);
                unsigned char early[32], derived[32], empty_hash[32], th[32];
                unsigned char zeros[32] = { 0 };
                /* early_secret = HKDF-Extract(0, 0) with both operands Hash.length zeros (RFC 8446 7.1) */
                hkdf_extract(early, NULL, 0, zeros, 32);
                cosmic_sha256("", 0, empty_hash);
                hkdf_expand_label(derived, 32, early, "derived", empty_hash, 32);
                hkdf_extract(hs_secret, derived, 32, shared, 32);
                cosmic_secure_zero(shared, sizeof(shared));
                have_hs_secret = 1;
                transcript_hash(c, th);
                hkdf_expand_label(c->c_hs, 32, hs_secret, "c hs traffic", th, 32);
                hkdf_expand_label(c->s_hs, 32, hs_secret, "s hs traffic", th, 32);
                set_keys(c, c->c_hs, c->s_hs);
                /* Finished MAC keys */
                hkdf_expand_label(fin_c, 32, c->c_hs, "finished", NULL, 0);
                hkdf_expand_label(fin_s, 32, c->s_hs, "finished", NULL, 0);
                have_fin = 1;
            } else if (mtype == 8) { /* EncryptedExtensions */
                sha256_add(&c->transcript, msg, 4 + mlen);
            } else if (mtype == 11) { /* Certificate */
                sha256_add(&c->transcript, msg, 4 + mlen);
                if (mlen < 4) { buf_free(&hb); snprintf(err, errlen, "malformed Certificate message"); return 0; }
                size_t p = 1;
                size_t total = rd24(body + p);
                p += 3;
                size_t end = p + total;
                if (end > mlen) { buf_free(&hb); snprintf(err, errlen, "malformed Certificate message"); return 0; }
                /* hb is reassembled across records, so keep a private copy of the
                 * certificate entries: pointers into it stay valid until the end. */
                size_t base = certs.store.len;
                if (!buf_add(&certs.store, body + 4, total)) {
                    buf_free(&hb);
                    snprintf(err, errlen, "out of memory");
                    return 0;
                }
                while (p + 3 <= end && certs.count < 8) {
                    size_t clen = rd24(body + p);
                    p += 3;
                    if (p + clen > end) { buf_free(&hb); snprintf(err, errlen, "malformed Certificate entry"); return 0; }
                    certs.off[certs.count] = base + (p - 4);
                    certs.len[certs.count] = clen;
                    certs.count++;
                    p += clen;
                    if (p + 2 <= end) {
                        size_t ce = rd16(body + p);
                        p += 2 + ce;
                    }
                }
                if (certs.count == 0) { buf_free(&hb); snprintf(err, errlen, "server sent no certificate"); return 0; }
            } else if (mtype == 15) { /* CertificateVerify */
                if (!have_fin || certs.count == 0) { buf_free(&hb); snprintf(err, errlen, "unexpected CertificateVerify"); return 0; }
                if (mlen < 4) { buf_free(&hb); snprintf(err, errlen, "malformed CertificateVerify"); return 0; }
                unsigned scheme = rd16(body);
                size_t siglen = rd16(body + 2);
                if (4 + siglen > mlen) { buf_free(&hb); snprintf(err, errlen, "malformed CertificateVerify"); return 0; }
                unsigned char th[32];
                transcript_hash(c, th);
                static const char ctx_str[] = "TLS 1.3, server CertificateVerify";
                unsigned char content[64 + sizeof(ctx_str) - 1 + 1 + 32];
                memset(content, 0x20, 64);
                size_t off = 64;
                memcpy(content + off, ctx_str, sizeof(ctx_str) - 1);
                off += sizeof(ctx_str) - 1;
                content[off++] = 0x00;
                memcpy(content + off, th, 32);
                off += 32;

                TrustStore ts;
                if (cosmic_tls_trust_load(&ts) != 0) { buf_free(&hb); snprintf(err, errlen, "no trusted CA store available"); return 0; }
                unsigned char leafkey[1024];
                size_t leafkeylen = sizeof(leafkey);
                unsigned want = cosmic_tls_cert_key(certs.store.p + certs.off[0], certs.len[0], leafkey, &leafkeylen);
                int verified = (want == scheme) &&
                               cosmic_tls_verify_signature(scheme, leafkey, leafkeylen, content, off, body + 4, siglen);
                if (!verified) {
                    cosmic_tls_trust_free(&ts);
                    buf_free(&hb);
                    snprintf(err, errlen, "server CertificateVerify signature is invalid");
                    return 0;
                }
                const unsigned char *ders[8];
                for (int i = 0; i < certs.count; i++) ders[i] = certs.store.p + certs.off[i];
                if (cosmic_tls_verify_chain(ders, certs.len, certs.count, &ts, host, (long long)time(NULL), err, errlen) != 1) {
                    cosmic_tls_trust_free(&ts);
                    buf_free(&hb);
                    return 0;
                }
                cosmic_tls_trust_free(&ts);
                sha256_add(&c->transcript, msg, 4 + mlen);
            } else if (mtype == 20) { /* Finished */
                if (mlen != 32) { buf_free(&hb); snprintf(err, errlen, "malformed Finished"); return 0; }
                unsigned char th[32], expect[32];
                transcript_hash(c, th);
                cosmic_hmac_sha256(fin_s, 32, th, 32, expect);
                if (cosmic_ct_equal(expect, body, 32) != 1) {
                    buf_free(&hb);
                    snprintf(err, errlen, "server Finished verification failed");
                    return 0;
                }
                sha256_add(&c->transcript, msg, 4 + mlen);
                done = 1;
            } else if (mtype == 4) { /* NewSessionTicket (post-handshake) */
                /* ignore */
            } else {
                snprintf(err, errlen, "unexpected handshake message %u", mtype);
                buf_free(&hb);
                return 0;
            }
            pos += 4 + mlen;
            if (done) break;
        }
        if (!done) {
            memmove(hb.p, hb.p + pos, hb.len - pos);
            hb.len -= pos;
        }
    }
    buf_free(&hb);
    certlist_free(&certs);

    /* ---- application traffic secrets ---- */
    unsigned char derived[32], th[32];
    {
        unsigned char empty_hash[32], zeros[32] = { 0 };
        cosmic_sha256("", 0, empty_hash);
        hkdf_expand_label(derived, 32, hs_secret, "derived", empty_hash, 32);
        hkdf_extract(master, derived, 32, zeros, 32);
    }
    have_master = 1;
    transcript_hash(c, th);
    hkdf_expand_label(c->c_ap, 32, master, "c ap traffic", th, 32);
    hkdf_expand_label(c->s_ap, 32, master, "s ap traffic", th, 32);

    /* ---- client Finished (still under the handshake keys) ---- */
    unsigned char cfin[32];
    cosmic_hmac_sha256(fin_c, 32, th, 32, cfin);
    unsigned char finmsg[36];
    finmsg[0] = 20;
    finmsg[1] = 0; finmsg[2] = 0; finmsg[3] = 32;
    memcpy(finmsg + 4, cfin, 32);
    if (!rec_write(c, 22, finmsg, 36, timeout)) { snprintf(err, errlen, "failed to send client Finished"); return 0; }

    /* ---- switch to application keys ---- */
    set_keys(c, c->c_ap, c->s_ap);

    cosmic_secure_zero(cpriv, sizeof(cpriv));
    cosmic_secure_zero(hs_secret, sizeof(hs_secret));
    cosmic_secure_zero(master, sizeof(master));
    (void)have_hs_secret;
    (void)have_master;
    return 1;
}

/* ---------- public API ---------- */
typedef struct {
    TlsConn c;
    Buf rx;   /* leftover application data */
} TlsHandle;

int cosmic_tls13_open(const char *host, const char *port, int timeout_ms, void **handle,
                      char *err, size_t errlen) {
    TlsHandle *h = (TlsHandle *)calloc(1, sizeof(TlsHandle));
    if (!h) { snprintf(err, errlen, "out of memory"); return 0; }
    h->c.fd = cosmic_net_connect(host, port, timeout_ms, err, errlen);
    if (h->c.fd < 0) { free(h); return 0; }
    if (!tls_handshake(&h->c, host, timeout_ms, err, errlen)) {
        cosmic_net_close(h->c.fd);
        free(h);
        return 0;
    }
    *handle = h;
    return 1;
}

int cosmic_tls13_write(void *handle, const void *data, size_t len, int timeout_ms) {
    TlsHandle *h = (TlsHandle *)handle;
    size_t off = 0;
    const unsigned char *p = (const unsigned char *)data;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 16384) chunk = 16384;
        if (!rec_write(&h->c, 23, p + off, chunk, timeout_ms)) return 0;
        off += chunk;
    }
    return 1;
}

int cosmic_tls13_read(void *handle, void *buf, size_t len, int timeout_ms, char *err, size_t errlen) {
    TlsHandle *h = (TlsHandle *)handle;
    if (h->rx.len > 0) {
        size_t take = h->rx.len < len ? h->rx.len : len;
        memcpy(buf, h->rx.p, take);
        memmove(h->rx.p, h->rx.p + take, h->rx.len - take);
        h->rx.len -= take;
        return (int)take;
    }
    for (;;) {
        int type = 0;
        unsigned char *payload = NULL;
        size_t plen = 0;
        if (!rec_read(&h->c, &type, &payload, &plen, timeout_ms, err, errlen)) return -1;
        if (type == 23) {
            size_t take = plen < len ? plen : len;
            memcpy(buf, payload, take);
            if (plen > take) {
                buf_add(&h->rx, payload + take, plen - take);
            }
            free(payload);
            return (int)take;
        }
        if (type == 21) {
            int desc = plen >= 2 ? payload[1] : 0;
            free(payload);
            if (desc == 0) return 0; /* close_notify */
            alert_text(desc, err, errlen);
            return -1;
        }
        free(payload);
        /* ignore post-handshake handshake messages (NewSessionTicket) */
    }
}

void cosmic_tls13_close(void *handle) {
    TlsHandle *h = (TlsHandle *)handle;
    if (!h) return;
    if (h->c.fd >= 0) {
        rec_write(&h->c, 21, (const unsigned char *)"\x01\x00", 2, 500); /* close_notify */
        cosmic_net_close(h->c.fd);
    }
    cosmic_secure_zero(&h->c, sizeof(h->c));
    buf_free(&h->rx);
    free(h);
}

/* ---------- HTTP on top of TLS ---------- */
void cosmic_https_response_free(HttpsResponse *r) {
    if (!r) return;
    free(r->headers);
    free(r->body);
    r->headers = NULL;
    r->body = NULL;
    r->headers_len = r->body_len = 0;
}

static int starts_with_ci(const char *s, size_t len, const char *prefix) {
    size_t n = strlen(prefix);
    if (len < n) return 0;
    for (size_t i = 0; i < n; i++) {
        char a = s[i], b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static int str_contains_ci(const char *s, const char *needle) {
    size_t n = strlen(s), m = strlen(needle);
    for (size_t i = 0; i + m <= n; i++) if (starts_with_ci(s + i, n - i, needle)) return 1;
    return 0;
}

static int header_contains(const char *hdrs, size_t hlen, const char *name, const char *needle) {
    size_t nlen = strlen(name);
    for (size_t i = 0; i + nlen < hlen; i++) {
        if (i > 0 && hdrs[i - 1] != '\n') continue;
        if (!starts_with_ci(hdrs + i, hlen - i, name)) continue;
        size_t j = i + nlen;
        while (j < hlen && (hdrs[j] == ' ' || hdrs[j] == '\t')) j++;
        if (j >= hlen || hdrs[j] != ':') continue;
        j++;
        while (j < hlen && hdrs[j] == ' ') j++;
        size_t end = j;
        while (end < hlen && hdrs[end] != '\r' && hdrs[end] != '\n') end++;
        size_t nl = strlen(needle);
        for (size_t k = j; k + nl <= end; k++) {
            if (starts_with_ci(hdrs + k, end - k, needle)) return 1;
        }
    }
    return 0;
}

static int header_value(const char *hdrs, size_t hlen, const char *name, char *out, size_t outlen) {
    size_t nlen = strlen(name);
    for (size_t i = 0; i + nlen < hlen; i++) {
        if (i > 0 && hdrs[i - 1] != '\n') continue;
        if (!starts_with_ci(hdrs + i, hlen - i, name)) continue;
        size_t j = i + nlen;
        while (j < hlen && (hdrs[j] == ' ' || hdrs[j] == '\t')) j++;
        if (j >= hlen || hdrs[j] != ':') continue;
        j++;
        while (j < hlen && (hdrs[j] == ' ' || hdrs[j] == '\t')) j++;
        size_t o = 0;
        while (j < hlen && hdrs[j] != '\r' && hdrs[j] != '\n' && o + 1 < outlen) out[o++] = hdrs[j++];
        out[o] = 0;
        return 1;
    }
    return 0;
}

static int chunked_complete(const unsigned char *b, size_t len) {
    size_t i = 0;
    for (;;) {
        size_t cs = 0, digits = 0;
        while (i < len && b[i] != '\r' && b[i] != '\n' && b[i] != ';') {
            unsigned char ch = b[i++];
            int v = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10
                  : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
            if (v < 0) return 0;
            cs = cs * 16 + (size_t)v;
            digits++;
        }
        if (i >= len) return 0;
        while (i < len && b[i] != '\n') i++;
        if (i >= len) return 0;
        i++;
        if (digits == 0) return 0;
        if (cs == 0) {
            /* trailers end with an empty line */
            return i + 2 <= len;
        }
        if (i + cs + 2 > len) return 0;
        i += cs;
        if (b[i] == '\r' && b[i + 1] == '\n') i += 2;
        else if (b[i] == '\n') i += 1;
        else return 0;
    }
}

/* Decodes a chunked body in place; returns the decoded length. */
static size_t dechunk(unsigned char *b, size_t len) {
    size_t in = 0, out = 0;
    while (in < len) {
        size_t cs = 0, digits = 0;
        while (in < len && b[in] != '\r' && b[in] != '\n' && b[in] != ';') {
            unsigned char ch = b[in++];
            int v = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10
                  : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
            if (v < 0) return out;
            cs = cs * 16 + (size_t)v;
            digits++;
        }
        while (in < len && b[in] != '\n') in++;
        if (in < len) in++;
        if (digits == 0 || cs == 0) break;
        if (in + cs > len) cs = len - in;
        memmove(b + out, b + in, cs);
        out += cs;
        in += cs;
        while (in < len && (b[in] == '\r' || b[in] == '\n')) in++;
    }
    return out;
}

/* v23: parsed https URL + session table for keep-alive (no nonce reuse: the
 * same TLS handle continues its sequence numbers across requests). */
typedef struct {
    char host[256];
    char port[16];
    char path[1024];
} HttpsUrl;

typedef struct {
    int in_use;
    void *h;
    char host[256];
    char port[16];
} TlsSession;

static TlsSession g_sessions[16];

static int https_parse_url(const char *url, HttpsUrl *u) {
    if (!url || strncmp(url, "https://", 8) != 0) return 0;
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    const char *q = strchr(p, '?');
    if (!slash || (q && q < slash)) slash = q;
    size_t hostlen = slash ? (size_t)(slash - p) : strlen(p);
    if (hostlen == 0 || hostlen >= sizeof(u->host)) return 0;
    memcpy(u->host, p, hostlen);
    u->host[hostlen] = 0;
    snprintf(u->port, sizeof(u->port), "443");
    char *colon = strrchr(u->host, ':');
    if (colon) {
        *colon = 0;
        snprintf(u->port, sizeof(u->port), "%s", colon + 1);
    }
    if (slash) {
        if (*slash == '?') snprintf(u->path, sizeof(u->path), "/%s", slash);
        else snprintf(u->path, sizeof(u->path), "%s", slash);
    } else {
        snprintf(u->path, sizeof(u->path), "/");
    }
    return 1;
}

static int https_resolve_url(const char *base, const char *loc, char *out, size_t outcap) {
    if (!loc || !*loc) return 0;
    if (strncmp(loc, "https://", 8) == 0) {
        if (strlen(loc) >= outcap) return 0;
        snprintf(out, outcap, "%s", loc);
        return 1;
    }
    if (strncmp(loc, "http://", 7) == 0) return 0;
    if (loc[0] == '/' && loc[1] == '/') {
        if (strlen(loc) + 6 >= outcap) return 0;
        snprintf(out, outcap, "https:%s", loc);
        return 1;
    }
    const char *p = base + 8;
    const char *slash = strchr(p, '/');
    size_t alen = slash ? (size_t)(slash - base) : strlen(base);
    if (alen + 2 >= outcap) return 0;
    memcpy(out, base, alen);
    out[alen] = 0;
    if (loc[0] == '/') {
        if (alen + strlen(loc) >= outcap) return 0;
        strcat(out, loc);
        return 1;
    }
    const char *basepath = slash ? slash : "/";
    const char *last = strrchr(basepath, '/');
    size_t dlen = last ? (size_t)(last - basepath + 1) : 1;
    if (alen + dlen + strlen(loc) >= outcap) return 0;
    strncat(out, basepath, dlen);
    strcat(out, loc);
    return 1;
}

/* One HTTP exchange over a TLS handle.  When s != NULL the handle is cached in
 * the session (keep-alive); otherwise it is opened and closed per call. */
static int https_exchange(TlsSession *s, const HttpsUrl *u, const char *method, const char *extra_headers,
                          const unsigned char *body, size_t body_len, int timeout_ms, HttpsResponse *out) {
    memset(out, 0, sizeof(*out));
    TlsSession local;
    memset(&local, 0, sizeof local);
    int keep_alive = s != NULL;
    if (!s) s = &local;
    if (s->h && (strcmp(s->host, u->host) != 0 || strcmp(s->port, u->port) != 0)) {
        cosmic_tls13_close(s->h);
        s->h = NULL;
    }
    if (!s->h) {
        char err[256];
        if (!cosmic_tls13_open(u->host, u->port, timeout_ms, &s->h, err, sizeof(err))) {
            s->h = NULL;
            snprintf(out->error, sizeof(out->error), "%s", err);
            return 0;
        }
        snprintf(s->host, sizeof(s->host), "%s", u->host);
        snprintf(s->port, sizeof(s->port), "%s", u->port);
    }

    Buf req;
    memset(&req, 0, sizeof(req));
    char line[700];
    const char *m = (method && *method) ? method : (body && body_len ? "POST" : "GET");
    snprintf(line, sizeof(line), "%s %s HTTP/1.1\r\nHost: %s%s%s\r\nUser-Agent: CosmicASM/6.8\r\nAccept: */*\r\nConnection: %s\r\n",
             m, u->path, u->host, strcmp(u->port, "443") == 0 ? "" : ":", strcmp(u->port, "443") == 0 ? "" : u->port,
             keep_alive ? "keep-alive" : "close");
    buf_add(&req, line, strlen(line));
    if (body && body_len) {
        snprintf(line, sizeof(line), "Content-Length: %zu\r\n", body_len);
        buf_add(&req, line, strlen(line));
    }
    if (extra_headers && *extra_headers) {
        buf_add(&req, extra_headers, strlen(extra_headers));
        if (extra_headers[strlen(extra_headers) - 1] != '\n') buf_add(&req, "\r\n", 2);
    }
    buf_add(&req, "\r\n", 2);
    if (body && body_len) buf_add(&req, body, body_len);
    int ok = cosmic_tls13_write(s->h, req.p, req.len, timeout_ms);
    buf_free(&req);
    if (!ok) {
        cosmic_tls13_close(s->h);
        s->h = NULL;
        snprintf(out->error, sizeof(out->error), "failed to send the HTTP request");
        return 0;
    }

    Buf resp;
    memset(&resp, 0, sizeof(resp));
    char err[256];
    size_t hdr_end = 0;
    int have_hdr = 0;
    int body_mode = 0; /* 0 = until close, 1 = Content-Length, 2 = chunked */
    size_t body_want = 0;
    unsigned char tmp[8192];
    for (;;) {
        int n = cosmic_tls13_read(s->h, tmp, sizeof(tmp), timeout_ms, err, sizeof(err));
        if (n < 0) {
            if (!have_hdr) {
                cosmic_tls13_close(s->h);
                s->h = NULL;
                buf_free(&resp);
                snprintf(out->error, sizeof(out->error), "%s", err);
                return 0;
            }
            break;
        }
        if (n == 0) break;
        buf_add(&resp, tmp, (size_t)n);
        if (!have_hdr) {
            for (size_t i = 0; i + 3 < resp.len; i++) {
                if (resp.p[i] == '\r' && resp.p[i + 1] == '\n' && resp.p[i + 2] == '\r' && resp.p[i + 3] == '\n') {
                    hdr_end = i + 4;
                    have_hdr = 1;
                    break;
                }
                if (resp.p[i] == '\n' && resp.p[i + 1] == '\n') {
                    hdr_end = i + 2;
                    have_hdr = 1;
                    break;
                }
            }
            if (have_hdr) {
                /* decide how much body to expect so we do not depend on the peer
                 * closing the connection */
                if (header_contains((const char *)resp.p, hdr_end, "Transfer-Encoding", "chunked")) {
                    body_mode = 2;
                } else {
                    char clen[32];
                    if (header_value((const char *)resp.p, hdr_end, "Content-Length", clen, sizeof(clen))) {
                        body_mode = 1;
                        body_want = (size_t)strtoull(clen, NULL, 10);
                    }
                }
            }
        }
        if (have_hdr && body_mode == 1 && resp.len - hdr_end >= body_want) break;
        if (have_hdr && body_mode == 2 && chunked_complete(resp.p + hdr_end, resp.len - hdr_end)) break;
        if (resp.len > 64 * 1024 * 1024) break;
    }
    if (!have_hdr || resp.len < 12) {
        cosmic_tls13_close(s->h);
        s->h = NULL;
        buf_free(&resp);
        snprintf(out->error, sizeof(out->error), "malformed HTTP response");
        return 0;
    }
    /* status line */
    size_t sp = 0;
    while (sp + 4 < resp.len && resp.p[sp] != ' ') sp++;
    sp++;
    int status = 0;
    for (int i = 0; i < 3 && sp < resp.len && resp.p[sp] >= '0' && resp.p[sp] <= '9'; i++) {
        status = status * 10 + (resp.p[sp] - '0');
        sp++;
    }
    if (status < 100 || status > 999) {
        cosmic_tls13_close(s->h);
        s->h = NULL;
        buf_free(&resp);
        snprintf(out->error, sizeof(out->error), "malformed HTTP status line");
        return 0;
    }
    out->status = status;
    const char *hdrs = (const char *)resp.p;
    size_t body_off = hdr_end;
    unsigned char *bd = resp.p + body_off;
    size_t blen = resp.len - body_off;
    if (header_contains(hdrs, hdr_end, "Transfer-Encoding", "chunked")) {
        blen = dechunk(bd, blen);
    } else {
        char clen[32];
        if (header_value(hdrs, hdr_end, "Content-Length", clen, sizeof(clen))) {
            size_t want = (size_t)strtoull(clen, NULL, 10);
            if (want < blen) blen = want;
        }
    }
    out->headers = (char *)malloc(hdr_end + 1);
    if (out->headers) {
        memcpy(out->headers, resp.p, hdr_end);
        out->headers[hdr_end] = 0;
        out->headers_len = hdr_end;
    }
    out->body = (unsigned char *)malloc(blen + 1);
    if (out->body) {
        memcpy(out->body, bd, blen);
        out->body[blen] = 0;
        out->body_len = blen;
    }
    int is_http10 = starts_with_ci((const char *)resp.p, 8, "HTTP/1.0");
    int want_close = header_contains(hdrs, hdr_end, "Connection", "close");
    int want_ka = header_contains(hdrs, hdr_end, "Connection", "keep-alive");
    out->connection_close = body_mode == 0 || want_close || (is_http10 && !want_ka);
    header_value(hdrs, hdr_end, "Location", out->location, sizeof(out->location));
    buf_free(&resp);
    if (s == &local || out->connection_close) {
        cosmic_tls13_close(s->h);
        s->h = NULL;
    }
    out->ok = 1;
    return 1;
}

/* Decodes Content-Encoding: gzip | deflate in place (headers keep the original
 * encoding).  A decode failure leaves the raw body untouched. */
static void https_decode_body(HttpsResponse *out) {
    if (!out->ok || !out->body || !out->headers) return;
    char ce[64];
    if (!header_value(out->headers, out->headers_len, "Content-Encoding", ce, sizeof(ce))) return;
    unsigned char *dec = NULL;
    size_t dlen = 0;
    int done = 0;
    const size_t max_out = 64u * 1024u * 1024u;
    if (str_contains_ci(ce, "gzip")) {
        done = cosmic_inflate_alloc(out->body, out->body_len, &dec, &dlen, max_out) == 0;
    } else if (str_contains_ci(ce, "deflate")) {
        done = cosmic_inflate_alloc(out->body, out->body_len, &dec, &dlen, max_out) == 0;
        if (!done) done = cosmic_inflate_deflate(out->body, out->body_len, &dec, &dlen, max_out) == 0;
    }
    if (done) {
        unsigned char *nb = (unsigned char *)malloc(dlen + 1);
        if (nb) {
            memcpy(nb, dec, dlen);
            nb[dlen] = 0;
            free(out->body);
            out->body = nb;
            out->body_len = dlen;
        }
        free(dec);
    }
}

/* v23: full request with optional keep-alive session (0 = one-shot),
 * Location following (max 5 hops, loop detected) and Content-Encoding
 * decoding.  */
int cosmic_https_request_full(int sid, const char *url, const char *method, const char *extra_headers,
                              const unsigned char *body, size_t body_len, int timeout_ms,
                              int follow_redirects, HttpsResponse *out) {
    memset(out, 0, sizeof(*out));
    if (timeout_ms <= 0) timeout_ms = 15000;
    if (!url || strncmp(url, "https://", 8) != 0) {
        snprintf(out->error, sizeof(out->error), "https_request: url must start with 'https://'");
        return 0;
    }
    TlsSession *sess = NULL;
    if (sid > 0) {
        if (sid > 16 || !g_sessions[sid - 1].in_use) {
            snprintf(out->error, sizeof(out->error), "https_session: invalid session handle");
            return 0;
        }
        sess = &g_sessions[sid - 1];
    }
    char cur[2048], next[2048];
    if (strlen(url) >= sizeof(cur)) {
        snprintf(out->error, sizeof(out->error), "https_request: url too long");
        return 0;
    }
    strcpy(cur, url);
    char seen[6][2048];
    int nseen = 0;
    const char *m = (method && *method) ? method : NULL;
    const unsigned char *b = body;
    size_t blen = body_len;
    for (int hop = 0; ; hop++) {
        for (int i = 0; i < nseen; i++) {
            if (strcmp(seen[i], cur) == 0) {
                snprintf(out->error, sizeof(out->error), "https_request: redirect loop");
                if (sess && sess->h) { cosmic_tls13_close(sess->h); sess->h = NULL; }
                return 0;
            }
        }
        if (nseen < 6) strcpy(seen[nseen++], cur);
        HttpsUrl u;
        if (!https_parse_url(cur, &u)) {
            snprintf(out->error, sizeof(out->error), "https_request: invalid host in url");
            return 0;
        }
        if (!https_exchange(sess, &u, m, extra_headers, b, blen, timeout_ms, out)) return 0;
        https_decode_body(out);
        int st = out->status;
        int redir = (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) &&
                    out->location[0] != 0 && follow_redirects;
        if (!redir) return 1;
        if (hop >= 5) {
            cosmic_https_response_free(out);
            memset(out, 0, sizeof(*out));
            snprintf(out->error, sizeof(out->error), "https_request: too many redirects");
            return 0;
        }
        if (!https_resolve_url(cur, out->location, next, sizeof(next))) {
            cosmic_https_response_free(out);
            memset(out, 0, sizeof(*out));
            snprintf(out->error, sizeof(out->error), "https_request: invalid redirect location");
            return 0;
        }
        if (st == 303 || ((st == 301 || st == 302) && m && strcmp(m, "POST") == 0)) {
            m = "GET";
            b = NULL;
            blen = 0;
        }
        strcpy(cur, next);
        cosmic_https_response_free(out);
        memset(out, 0, sizeof(*out));
    }
}

int cosmic_https_request(const char *url, const char *method, const char *extra_headers,
                         const unsigned char *body, size_t body_len, int timeout_ms,
                         HttpsResponse *out) {
    return cosmic_https_request_full(0, url, method, extra_headers, body, body_len, timeout_ms, 1, out);
}

int cosmic_https_session_new(void) {
    for (int i = 0; i < 16; i++) {
        if (!g_sessions[i].in_use) {
            memset(&g_sessions[i], 0, sizeof g_sessions[i]);
            g_sessions[i].in_use = 1;
            return i + 1;
        }
    }
    return 0;
}

int cosmic_https_session_request(int sid, const char *url, const char *method, const char *extra_headers,
                                 const unsigned char *body, size_t body_len, int timeout_ms,
                                 HttpsResponse *out) {
    return cosmic_https_request_full(sid, url, method, extra_headers, body, body_len, timeout_ms, 1, out);
}

void cosmic_https_session_free(int sid) {
    if (sid < 1 || sid > 16) return;
    if (g_sessions[sid - 1].h) cosmic_tls13_close(g_sessions[sid - 1].h);
    memset(&g_sessions[sid - 1], 0, sizeof g_sessions[sid - 1]);
}

/* v23: GET a URL into a file (writes path.part, then renames). */
int cosmic_https_download(const char *url, const char *path, int timeout_ms, int *status_out,
                          size_t *bytes_out, char *err, size_t errlen) {
    HttpsResponse r;
    if (!cosmic_https_request_full(0, url, "GET", NULL, NULL, 0, timeout_ms, 1, &r)) {
        if (err) snprintf(err, errlen, "%s", r.error);
        return 0;
    }
    if (r.status < 200 || r.status >= 300) {
        if (err) snprintf(err, errlen, "HTTP status %d", r.status);
        if (status_out) *status_out = r.status;
        cosmic_https_response_free(&r);
        return 0;
    }
    size_t plen = strlen(path) + 8;
    char *part = (char *)malloc(plen);
    if (!part) { cosmic_https_response_free(&r); if (err) snprintf(err, errlen, "out of memory"); return 0; }
    snprintf(part, plen, "%s.part", path);
    FILE *f = fopen(part, "wb");
    if (!f) {
        if (err) snprintf(err, errlen, "cannot write '%s'", part);
        free(part);
        cosmic_https_response_free(&r);
        return 0;
    }
    size_t wrote = 0;
    if (r.body && r.body_len) wrote = fwrite(r.body, 1, r.body_len, f);
    int bad = (wrote != r.body_len) || (fclose(f) != 0);
    if (bad) {
        remove(part);
        if (err) snprintf(err, errlen, "write failed");
        free(part);
        cosmic_https_response_free(&r);
        return 0;
    }
    remove(path);
    if (rename(part, path) != 0) {
        remove(part);
        if (err) snprintf(err, errlen, "cannot rename '%s'", part);
        free(part);
        cosmic_https_response_free(&r);
        return 0;
    }
    free(part);
    if (status_out) *status_out = r.status;
    if (bytes_out) *bytes_out = r.body_len;
    cosmic_https_response_free(&r);
    return 1;
}
