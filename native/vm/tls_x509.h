/* Cosmic ASM v22.3 — X.509 certificate parsing + chain validation for the
 * built-in TLS 1.3 client. Verification is done against the operating system
 * trust store, or a PEM bundle named by COSMIC_TLS_CAFILE. */
#ifndef COSMIC_TLS_X509_H
#define COSMIC_TLS_X509_H

#include <stddef.h>

typedef struct {
    unsigned char **der;
    size_t *len;
    int count;
} TrustStore;

/* Load the trust anchors. Returns 0 on success. */
int cosmic_tls_trust_load(TrustStore *ts);
void cosmic_tls_trust_free(TrustStore *ts);

/* Verify a certificate chain: ders[0] is the server leaf, the rest are the
 * intermediates sent by the server. Returns 0 on success; on failure writes a
 * short reason into err. */
int cosmic_tls_verify_chain(const unsigned char *const *ders, const size_t *lens, int count,
                            const TrustStore *ts, const char *host, long long now,
                            char *err, size_t errlen);

/* Single signature check with a raw public key (used for TLS 1.3
 * CertificateVerify). scheme is a TLS SignatureScheme code. */
int cosmic_tls_verify_signature(unsigned int scheme,
                                const unsigned char *pubkey, size_t pubkeylen,
                                const unsigned char *msg, size_t msglen,
                                const unsigned char *sig, size_t siglen);

/* Extracts the public key of a certificate for CertificateVerify: returns the
 * TLS SignatureScheme (0x0403 / 0x0804 / 0x0807, 0 when unsupported) and copies
 * the key blob expected by cosmic_tls_verify_signature into out. */
unsigned int cosmic_tls_cert_key(const unsigned char *der, size_t len,
                                 unsigned char *out, size_t *outlen);

#endif
