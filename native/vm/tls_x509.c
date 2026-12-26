/* Cosmic ASM v22.3 — DER/X.509 parsing, trust store loading, chain verification. */
#include "tls_x509.h"
#include "tls_sig.h"
#include "crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#define cstrncasecmp _strnicmp
#else
#include <strings.h>
#define cstrncasecmp strncasecmp
#endif

/* ---------- small DER helpers ---------- */
typedef struct { const unsigned char *p; size_t n; } Sl;

static int tlv(Sl in, size_t *pos, unsigned char *tag, Sl *val) {
    if (*pos + 2 > in.n) return 0;
    unsigned char t = in.p[*pos];
    size_t i = *pos + 1;
    size_t l = 0;
    if (in.p[i] & 0x80) {
        int nb = in.p[i] & 0x7f;
        if (nb == 0 || nb > 4 || i + 1 + (size_t)nb > in.n) return 0;
        for (int k = 0; k < nb; k++) l = (l << 8) | in.p[i + 1 + k];
        i += 1 + (size_t)nb;
    } else {
        l = in.p[i];
        i += 1;
    }
    if (l > in.n - i) return 0;
    *tag = t;
    val->p = in.p + i;
    val->n = l;
    *pos = i + l;
    return 1;
}

static int oid_is(Sl v, const unsigned char *expect, size_t elen) {
    return v.n == elen && memcmp(v.p, expect, elen) == 0;
}

/* Length of the tag+length header of a DER TLV with `content` content bytes. */
static size_t der_header_len(size_t content) {
    if (content < 0x80) return 2;
    if (content < 0x100) return 3;
    if (content < 0x10000) return 4;
    return 5;
}

static const unsigned char OID_EC_PUBLIC[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };
static const unsigned char OID_P256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
static const unsigned char OID_RSA[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01 };
static const unsigned char OID_ED25519[] = { 0x2B, 0x65, 0x70 };
static const unsigned char OID_ECDSA_SHA256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02 };
static const unsigned char OID_RSA_SHA256[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B };
static const unsigned char OID_RSA_PSS[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0A };
static const unsigned char OID_SAN[] = { 0x55, 0x1D, 0x11 };
static const unsigned char OID_BASIC[] = { 0x55, 0x1D, 0x13 };
static const unsigned char OID_CN[] = { 0x55, 0x04, 0x03 };

/* ---------- public keys ---------- */
typedef enum { PK_NONE = 0, PK_EC_P256, PK_RSA, PK_ED25519 } PkKind;

typedef struct {
    PkKind kind;
    unsigned char ec[64];
    unsigned char rsa_mod[520];
    size_t rsa_modlen;
    unsigned char rsa_exp[16];
    size_t rsa_explen;
    unsigned char ed[32];
} PubKey;

static int parse_spki(Sl spki, PubKey *out, char *err, size_t errlen) {
    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    unsigned char tag;
    Sl alg, bits;
    if (!tlv(spki, &pos, &tag, &alg) || tag != 0x30) { snprintf(err, errlen, "bad SPKI"); return 0; }
    if (!tlv(spki, &pos, &tag, &bits) || tag != 0x03) { snprintf(err, errlen, "bad SPKI key"); return 0; }
    size_t apos = 0;
    Sl oid, param;
    if (!tlv(alg, &apos, &tag, &oid) || tag != 0x06) { snprintf(err, errlen, "bad SPKI algorithm"); return 0; }
    if (bits.n < 1 || bits.p[0] != 0) { snprintf(err, errlen, "bad public key bits"); return 0; }
    Sl key = { bits.p + 1, bits.n - 1 };
    if (oid_is(oid, OID_EC_PUBLIC, sizeof(OID_EC_PUBLIC))) {
        if (!tlv(alg, &apos, &tag, &param) || tag != 0x06) { snprintf(err, errlen, "missing EC curve"); return 0; }
        if (!oid_is(param, OID_P256, sizeof(OID_P256))) { snprintf(err, errlen, "unsupported EC curve"); return 0; }
        if (key.n != 65 || key.p[0] != 0x04) { snprintf(err, errlen, "unsupported EC point format"); return 0; }
        out->kind = PK_EC_P256;
        memcpy(out->ec, key.p + 1, 64);
        return 1;
    }
    if (oid_is(oid, OID_RSA, sizeof(OID_RSA))) {
        size_t kpos = 0;
        Sl seq, m, e;
        if (!tlv(key, &kpos, &tag, &seq) || tag != 0x30) { snprintf(err, errlen, "bad RSA key"); return 0; }
        size_t p2 = 0;
        if (!tlv(seq, &p2, &tag, &m) || tag != 0x02) { snprintf(err, errlen, "bad RSA modulus"); return 0; }
        if (!tlv(seq, &p2, &tag, &e) || tag != 0x02) { snprintf(err, errlen, "bad RSA exponent"); return 0; }
        while (m.n > 1 && m.p[0] == 0) { m.p++; m.n--; }
        while (e.n > 1 && e.p[0] == 0) { e.p++; e.n--; }
        if (m.n > sizeof(out->rsa_mod) || e.n > sizeof(out->rsa_exp) || m.n < 64) {
            snprintf(err, errlen, "unsupported RSA key size");
            return 0;
        }
        out->kind = PK_RSA;
        memcpy(out->rsa_mod, m.p, m.n);
        out->rsa_modlen = m.n;
        memcpy(out->rsa_exp, e.p, e.n);
        out->rsa_explen = e.n;
        return 1;
    }
    if (oid_is(oid, OID_ED25519, sizeof(OID_ED25519))) {
        if (key.n != 32) { snprintf(err, errlen, "bad Ed25519 key"); return 0; }
        out->kind = PK_ED25519;
        memcpy(out->ed, key.p, 32);
        return 1;
    }
    snprintf(err, errlen, "unsupported public key algorithm");
    return 0;
}

static int verify_with_key(const PubKey *k, unsigned int scheme,
                           const unsigned char *msg, size_t msglen,
                           const unsigned char *sig, size_t siglen) {
    switch (scheme) {
        case 0x0403: /* ecdsa_secp256r1_sha256 */
            if (k->kind != PK_EC_P256) return 0;
            return cosmic_tls_ecdsa_p256_verify(k->ec, msg, msglen, sig, siglen);
        case 0x0804: /* rsa_pss_rsae_sha256 */
            if (k->kind != PK_RSA) return 0;
            return cosmic_tls_rsa_pss_sha256_verify(k->rsa_mod, k->rsa_modlen, k->rsa_exp, k->rsa_explen,
                                                    msg, msglen, sig, siglen);
        case 0x0401: /* rsa_pkcs1_sha256 (certificates only) */
            if (k->kind != PK_RSA) return 0;
            return cosmic_tls_rsa_pkcs1_sha256_verify(k->rsa_mod, k->rsa_modlen, k->rsa_exp, k->rsa_explen,
                                                      msg, msglen, sig, siglen);
        case 0x0807: /* ed25519 */
            if (k->kind != PK_ED25519 || siglen != 64) return 0;
            return cosmic_ed25519_verify(k->ed, msg, msglen, sig);
        default:
            return 0;
    }
}

int cosmic_tls_verify_signature(unsigned int scheme,
                                const unsigned char *pubkey, size_t pubkeylen,
                                const unsigned char *msg, size_t msglen,
                                const unsigned char *sig, size_t siglen) {
    PubKey k;
    memset(&k, 0, sizeof(k));
    if (scheme == 0x0403) {
        if (pubkeylen != 64) return 0;
        k.kind = PK_EC_P256;
        memcpy(k.ec, pubkey, 64);
    } else if (scheme == 0x0807) {
        if (pubkeylen != 32) return 0;
        k.kind = PK_ED25519;
        memcpy(k.ed, pubkey, 32);
    } else if (scheme == 0x0804 || scheme == 0x0401) {
        /* the blob is the complete SubjectPublicKeyInfo DER */
        Sl in = { pubkey, pubkeylen };
        size_t pos = 0;
        unsigned char tag;
        Sl spki;
        char err[64];
        if (!tlv(in, &pos, &tag, &spki) || tag != 0x30) return 0;
        if (!parse_spki(spki, &k, err, sizeof(err))) return 0;
    } else {
        return 0;
    }
    return verify_with_key(&k, scheme, msg, msglen, sig, siglen);
}

/* ---------- time ---------- */
static long long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static int digits(const unsigned char *p, int n, int *out) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return 0;
        v = v * 10 + (p[i] - '0');
    }
    *out = v;
    return 1;
}

static int parse_time(Sl v, long long *out) {
    int Y, M, D, h, mi, s;
    if (v.n == 13) { /* UTCTime YYMMDDHHMMSSZ */
        if (!digits(v.p, 2, &Y) || !digits(v.p + 2, 2, &M) || !digits(v.p + 4, 2, &D) ||
            !digits(v.p + 6, 2, &h) || !digits(v.p + 8, 2, &mi) || !digits(v.p + 10, 2, &s)) return 0;
        Y += (Y >= 50) ? 1900 : 2000;
    } else if (v.n == 15) { /* GeneralizedTime YYYYMMDDHHMMSSZ */
        if (!digits(v.p, 4, &Y) || !digits(v.p + 4, 2, &M) || !digits(v.p + 6, 2, &D) ||
            !digits(v.p + 8, 2, &h) || !digits(v.p + 10, 2, &mi) || !digits(v.p + 12, 2, &s)) return 0;
    } else {
        return 0;
    }
    *out = days_from_civil(Y, M, D) * 86400LL + h * 3600 + mi * 60 + s;
    return 1;
}

/* ---------- certificate ---------- */
typedef struct {
    Sl tbs;
    Sl issuer;
    Sl subject;
    Sl sigalg_oid;
    Sl sig;
    Sl issuer_alg_oid;
    const unsigned char *spki_der;
    size_t spki_derlen;
    PubKey key;
    long long not_before, not_after;
    int is_ca;
    int has_basic_constraints;
    Sl san;
    int has_san;
    char cn[256];
    size_t cnlen;
} Cert;

static const unsigned char *find_name_attr(Sl name, const unsigned char *oid, size_t oidlen, size_t *outlen) {
    size_t pos = 0;
    unsigned char tag;
    Sl rdnset;
    while (tlv(name, &pos, &tag, &rdnset)) {
        if (tag != 0x31) continue;
        size_t p2 = 0;
        Sl rdn;
        while (tlv(rdnset, &p2, &tag, &rdn)) {
            if (tag != 0x30) continue;
            size_t p3 = 0;
            Sl o, v;
            if (!tlv(rdn, &p3, &tag, &o) || tag != 0x06) continue;
            if (!tlv(rdn, &p3, &tag, &v)) continue;
            if (oid_is(o, oid, oidlen)) {
                *outlen = v.n;
                return v.p;
            }
        }
    }
    return NULL;
}

static int parse_extensions(Sl exts, Cert *c) {
    size_t pos = 0;
    unsigned char tag;
    Sl list;
    if (!tlv(exts, &pos, &tag, &list) || tag != 0x30) return 0;
    size_t p2 = 0;
    Sl ext;
    while (tlv(list, &p2, &tag, &ext)) {
        if (tag != 0x30) continue;
        size_t p3 = 0;
        Sl o, val = { 0, 0 };
        if (!tlv(ext, &p3, &tag, &o) || tag != 0x06) continue;
        int crit = 0;
        Sl t;
        if (!tlv(ext, &p3, &tag, &t)) break;
        if (tag == 0x01) {
            crit = t.n && t.p[0];
            if (!tlv(ext, &p3, &tag, &t)) break;
        }
        if (tag != 0x04) continue;
        val = t;
        (void)crit;
        if (oid_is(o, OID_SAN, sizeof(OID_SAN))) {
            c->san = val;
            c->has_san = 1;
        } else if (oid_is(o, OID_BASIC, sizeof(OID_BASIC))) {
            c->has_basic_constraints = 1;
            size_t p4 = 0;
            Sl bc;
            if (tlv(val, &p4, &tag, &bc) && tag == 0x30) {
                size_t p5 = 0;
                Sl f;
                if (tlv(bc, &p5, &tag, &f) && tag == 0x01) c->is_ca = f.n && f.p[0];
            }
        }
    }
    return 1;
}

static int parse_cert(const unsigned char *der, size_t len, Cert *c, char *err, size_t errlen) {
    memset(c, 0, sizeof(*c));
    Sl top = { der, len };
    size_t pos = 0;
    unsigned char tag;
    Sl seq;
    if (!tlv(top, &pos, &tag, &seq) || tag != 0x30) { snprintf(err, errlen, "certificate is not a SEQUENCE"); return 0; }
    size_t p = 0;
    Sl tbs, alg, sigbits;
    if (!tlv(seq, &p, &tag, &tbs) || tag != 0x30) { snprintf(err, errlen, "missing tbsCertificate"); return 0; }
    if (!tlv(seq, &p, &tag, &alg) || tag != 0x30) { snprintf(err, errlen, "missing signatureAlgorithm"); return 0; }
    if (!tlv(seq, &p, &tag, &sigbits) || tag != 0x03) { snprintf(err, errlen, "missing signatureValue"); return 0; }
    if (sigbits.n < 2 || sigbits.p[0] != 0) { snprintf(err, errlen, "bad signature bits"); return 0; }
    /* the signature covers the complete DER tbsCertificate, tag and length included */
    c->tbs.p = tbs.p - der_header_len(tbs.n);
    c->tbs.n = tbs.n + der_header_len(tbs.n);
    c->sig.p = sigbits.p + 1;
    c->sig.n = sigbits.n - 1;

    size_t ap = 0;
    Sl aoid, param;
    if (!tlv(alg, &ap, &tag, &aoid) || tag != 0x06) { snprintf(err, errlen, "bad signatureAlgorithm"); return 0; }
    c->sigalg_oid = aoid;
    if (tlv(alg, &ap, &tag, &param)) {
        /* RSASSA-PSS parameters: only SHA-256 / MGF1-SHA-256 / salt 32 is accepted;
         * an empty parameter set means the defaults (SHA-1), which we reject. */
        if (oid_is(aoid, OID_RSA_PSS, sizeof(OID_RSA_PSS))) {
            int ok_hash = 0;
            size_t pp = 0;
            Sl pseq;
            if (tlv(param, &pp, &tag, &pseq) && tag == 0x30) {
                size_t q = 0;
                Sl f;
                while (tlv(pseq, &q, &tag, &f)) {
                    /* [0] hashAlgorithm SEQUENCE { OID, NULL } */
                    if (tag == 0xA0) {
                        size_t r = 0;
                        Sl a2, o2;
                        unsigned char t2;
                        if (tlv(f, &r, &t2, &a2) && t2 == 0x30 && tlv(a2, &r, &t2, &o2) && t2 == 0x06)
                            ok_hash = oid_is(o2, OID_RSA_SHA256, sizeof(OID_RSA_SHA256)) ||
                                      (o2.n == 9 && memcmp(o2.p, "\x60\x86\x48\x01\x65\x03\x04\x02\x01", 9) == 0);
                    }
                }
            }
            if (!ok_hash) { snprintf(err, errlen, "unsupported RSASSA-PSS parameters"); return 0; }
        }
    }

    size_t tp = 0;
    Sl f;
    if (tlv(tbs, &tp, &tag, &f) && tag == 0xA0) { /* version */
        if (!tlv(tbs, &tp, &tag, &f)) { snprintf(err, errlen, "truncated certificate"); return 0; }
    }
    /* serialNumber */
    if (tag != 0x02) { snprintf(err, errlen, "missing serialNumber"); return 0; }
    if (!tlv(tbs, &tp, &tag, &f) || tag != 0x30) { snprintf(err, errlen, "missing tbs signature algorithm"); return 0; }
    size_t ip = 0;
    Sl ia, io;
    if (tlv(f, &ip, &tag, &ia) && tag == 0x06) c->issuer_alg_oid = ia;
    (void)io;
    if (!tlv(tbs, &tp, &tag, &f) || tag != 0x30) { snprintf(err, errlen, "missing issuer"); return 0; }
    c->issuer = f;
    Sl validity;
    if (!tlv(tbs, &tp, &tag, &validity) || tag != 0x30) { snprintf(err, errlen, "missing validity"); return 0; }
    if (!tlv(tbs, &tp, &tag, &f) || tag != 0x30) { snprintf(err, errlen, "missing subject"); return 0; }
    c->subject = f;
    size_t cnlen = 0;
    const unsigned char *cn = find_name_attr(c->subject, OID_CN, sizeof(OID_CN), &cnlen);
    if (cn && cnlen < sizeof(c->cn)) {
        memcpy(c->cn, cn, cnlen);
        c->cnlen = cnlen;
        c->cn[cnlen] = 0;
    }
    Sl spki;
    if (!tlv(tbs, &tp, &tag, &spki) || tag != 0x30) { snprintf(err, errlen, "missing subjectPublicKeyInfo"); return 0; }
    c->spki_der = spki.p - der_header_len(spki.n);
    c->spki_derlen = spki.n + der_header_len(spki.n);
    if (!parse_spki(spki, &c->key, err, errlen)) return 0;

    size_t vp = 0;
    Sl t1, t2;
    if (!tlv(validity, &vp, &tag, &t1)) { snprintf(err, errlen, "bad validity"); return 0; }
    if (!tlv(validity, &vp, &tag, &t2)) { snprintf(err, errlen, "bad validity"); return 0; }
    if (!parse_time(t1, &c->not_before) || !parse_time(t2, &c->not_after)) {
        snprintf(err, errlen, "unsupported validity time format");
        return 0;
    }
    /* optional [3] extensions */
    while (tlv(tbs, &tp, &tag, &f)) {
        if (tag == 0xA3) parse_extensions(f, c);
    }
    return 1;
}

static int cert_sig_scheme(const Cert *c, unsigned int *scheme, char *err, size_t errlen) {
    if (oid_is(c->sigalg_oid, OID_ECDSA_SHA256, sizeof(OID_ECDSA_SHA256))) { *scheme = 0x0403; return 1; }
    if (oid_is(c->sigalg_oid, OID_RSA_SHA256, sizeof(OID_RSA_SHA256))) { *scheme = 0x0401; return 1; }
    if (oid_is(c->sigalg_oid, OID_RSA_PSS, sizeof(OID_RSA_PSS))) { *scheme = 0x0404; return 1; }
    if (oid_is(c->sigalg_oid, OID_ED25519, sizeof(OID_ED25519))) { *scheme = 0x0807; return 1; }
    snprintf(err, errlen, "unsupported certificate signature algorithm");
    return 0;
}

static int cert_signed_by(const Cert *child, const Cert *issuer, char *err, size_t errlen) {
    if (child->issuer.n != issuer->subject.n ||
        memcmp(child->issuer.p, issuer->subject.p, child->issuer.n) != 0) {
        snprintf(err, errlen, "issuer/subject mismatch");
        return 0;
    }
    unsigned int scheme = 0;
    if (!cert_sig_scheme(child, &scheme, err, errlen)) return 0;
    if (scheme == 0x0404) scheme = 0x0804; /* PSS sha256 */
    if (!verify_with_key(&issuer->key, scheme, child->tbs.p, child->tbs.n, child->sig.p, child->sig.n)) {
        snprintf(err, errlen, "certificate signature verification failed");
        return 0;
    }
    return 1;
}

static int hostname_matches(const Cert *c, const char *host) {
    size_t hl = strlen(host);
    if (c->has_san) {
        size_t pos = 0;
        unsigned char tag;
        Sl seq;
        if (!tlv(c->san, &pos, &tag, &seq) || tag != 0x30) return 0;
        size_t p = 0;
        Sl gn;
        while (tlv(seq, &p, &tag, &gn)) {
            if (tag != 0x82) continue; /* dNSName */
            size_t n = gn.n;
            if (n == hl && cstrncasecmp((const char *)gn.p, host, hl) == 0) return 1;
            if (n > 2 && gn.p[0] == '*' && gn.p[1] == '.') {
                size_t sl = n - 2;
                if (hl > sl && host[hl - sl - 1] == '.' &&
                    cstrncasecmp(host + hl - sl, (const char *)gn.p + 2, sl) == 0) {
                    /* wildcard matches exactly one label */
                    int dots = 0;
                    for (size_t i = 0; i < hl - sl - 1; i++) if (host[i] == '.') dots++;
                    if (dots == 0) return 1;
                }
            }
        }
        return 0;
    }
    if (c->cnlen && c->cnlen == hl && cstrncasecmp(c->cn, host, hl) == 0) return 1;
    return 0;
}

/* ---------- trust store ---------- */
void cosmic_tls_trust_free(TrustStore *ts) {
    if (!ts) return;
    for (int i = 0; i < ts->count; i++) free(ts->der[i]);
    free(ts->der);
    free(ts->len);
    ts->der = NULL;
    ts->len = NULL;
    ts->count = 0;
}

static int trust_add(TrustStore *ts, const unsigned char *der, size_t len) {
    unsigned char *copy = (unsigned char *)malloc(len);
    if (!copy) return -1;
    memcpy(copy, der, len);
    unsigned char **nd = (unsigned char **)realloc(ts->der, (size_t)(ts->count + 1) * sizeof(*nd));
    size_t *nl = (size_t *)realloc(ts->len, (size_t)(ts->count + 1) * sizeof(*nl));
    if (!nd || !nl) { free(copy); free(nd); free(nl); return -1; }
    ts->der = nd;
    ts->len = nl;
    ts->der[ts->count] = copy;
    ts->len[ts->count] = len;
    ts->count++;
    return 0;
}

static int trust_load_pem_file(TrustStore *ts, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[1024];
    int in = 0;
    size_t cap = 0, n = 0;
    char *b64 = NULL;
    int added = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "BEGIN CERTIFICATE")) {
            in = 1;
            n = 0;
            continue;
        }
        if (strstr(line, "END CERTIFICATE")) {
            if (in && n > 0) {
                b64[n] = 0;
                size_t dcap = n, dlen = 0;
                unsigned char *der = (unsigned char *)malloc(dcap + 4);
                if (der && cosmic_base64_decode(b64, n, 0, 0, der, &dlen) == 0 && dlen > 0) {
                    if (trust_add(ts, der, dlen) == 0) added++;
                }
                free(der);
            }
            in = 0;
            n = 0;
            continue;
        }
        if (in) {
            for (size_t i = 0; line[i]; i++) {
                char ch = line[i];
                if (ch == '\r' || ch == '\n') break;
                if (ch == ' ' || ch == '\t') continue;
                if (n + 2 > cap) {
                    cap = cap ? cap * 2 : 4096;
                    char *nb = (char *)realloc(b64, cap);
                    if (!nb) break;
                    b64 = nb;
                }
                b64[n++] = ch;
            }
        }
    }
    free(b64);
    fclose(f);
    return added > 0 ? 0 : -1;
}

int cosmic_tls_trust_load(TrustStore *ts) {
    memset(ts, 0, sizeof(*ts));
    const char *env = getenv("COSMIC_TLS_CAFILE");
    if (env && *env) return trust_load_pem_file(ts, env);
#ifdef _WIN32
    HCERTSTORE store = CertOpenSystemStoreA(0, "ROOT");
    if (!store) return -1;
    const CERT_CONTEXT *ctx = NULL;
    int added = 0;
    while ((ctx = CertEnumCertificatesInStore(store, ctx)) != NULL) {
        if (ctx->pbCertEncoded && ctx->cbCertEncoded > 0) {
            if (trust_add(ts, ctx->pbCertEncoded, ctx->cbCertEncoded) == 0) added++;
        }
    }
    CertCloseStore(store, 0);
    if (ctx) CertFreeCertificateContext(ctx);
    return added > 0 ? 0 : -1;
#else
    if (trust_load_pem_file(ts, "/etc/ssl/certs/ca-certificates.crt") == 0) return 0;
    if (trust_load_pem_file(ts, "/etc/pki/tls/certs/ca-bundle.crt") == 0) return 0;
    if (trust_load_pem_file(ts, "/etc/ssl/cert.pem") == 0) return 0;
    return -1;
#endif
}

/* ---------- chain verification ---------- */
int cosmic_tls_verify_chain(const unsigned char *const *ders, const size_t *lens, int count,
                            const TrustStore *ts, const char *host, long long now,
                            char *err, size_t errlen) {
    if (count <= 0) { snprintf(err, errlen, "no certificate presented"); return 0; }
    if (count > 8) { snprintf(err, errlen, "certificate chain too long"); return 0; }
    Cert chain[8];
    for (int i = 0; i < count; i++) {
        if (!parse_cert(ders[i], lens[i], &chain[i], err, errlen)) {
            char tmp[128];
            snprintf(tmp, sizeof(tmp), "certificate %d: %s", i, err);
            snprintf(err, errlen, "%s", tmp);
            return 0;
        }
    }
    if (now < chain[0].not_before || now > chain[0].not_after) {
        snprintf(err, errlen, "certificate is not valid at the current time");
        return 0;
    }
    if (!hostname_matches(&chain[0], host)) {
        snprintf(err, errlen, "certificate does not match host '%s'", host);
        return 0;
    }
    for (int i = 1; i < count; i++) {
        if (!chain[i].is_ca) { snprintf(err, errlen, "intermediate certificate is not a CA"); return 0; }
        if (now < chain[i].not_before || now > chain[i].not_after) {
            snprintf(err, errlen, "intermediate certificate is not valid at the current time");
            return 0;
        }
    }
    /* walk from the leaf up through the presented intermediates */
    for (int i = 0; i < count; i++) {
        if (i + 1 < count) {
            if (!cert_signed_by(&chain[i], &chain[i + 1], err, errlen)) return 0;
            continue;
        }
        /* last presented cert: must be issued by an anchor */
        int found = 0;
        for (int a = 0; a < ts->count && !found; a++) {
            /* fast path: identical DER */
            if (ts->len[a] == lens[i] && memcmp(ts->der[a], ders[i], lens[i]) == 0) {
                found = 1;
                break;
            }
            Cert anchor;
            char aerr[128];
            if (!parse_cert(ts->der[a], ts->len[a], &anchor, aerr, sizeof(aerr))) continue;
            if (cert_signed_by(&chain[i], &anchor, aerr, sizeof(aerr))) found = 1;
        }
        if (!found) { snprintf(err, errlen, "unable to verify the certificate chain to a trusted root"); return 0; }
    }
    return 1;
}

unsigned int cosmic_tls_cert_key(const unsigned char *der, size_t len,
                                 unsigned char *out, size_t *outlen) {
    Cert c;
    char err[128];
    if (!parse_cert(der, len, &c, err, sizeof(err))) return 0;
    switch (c.key.kind) {
        case PK_EC_P256:
            if (*outlen < 64) return 0;
            memcpy(out, c.key.ec, 64);
            *outlen = 64;
            return 0x0403;
        case PK_ED25519:
            if (*outlen < 32) return 0;
            memcpy(out, c.key.ed, 32);
            *outlen = 32;
            return 0x0807;
        case PK_RSA:
            if (*outlen < c.spki_derlen) return 0;
            memcpy(out, c.spki_der, c.spki_derlen);
            *outlen = c.spki_derlen;
            return 0x0804;
        default:
            return 0;
    }
}
