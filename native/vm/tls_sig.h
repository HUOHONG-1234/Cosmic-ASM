/* Cosmic ASM v22.3 — public-key signature verification used by the TLS 1.3 client.
 * All routines are verify-only (public inputs), return 1 when the signature is
 * valid and 0 otherwise. */
#ifndef COSMIC_TLS_SIG_H
#define COSMIC_TLS_SIG_H

#include <stddef.h>

/* pub_xy is the 64-byte uncompressed P-256 point (X || Y, no 0x04 prefix). */
int cosmic_tls_ecdsa_p256_verify(const unsigned char pub_xy[64],
                                 const unsigned char *msg, size_t msglen,
                                 const unsigned char *der, size_t derlen);

/* RSASSA-PKCS1-v1_5 with SHA-256 (DigestInfo prefix). */
int cosmic_tls_rsa_pkcs1_sha256_verify(const unsigned char *mod_be, size_t modlen,
                                       const unsigned char *exp_be, size_t explen,
                                       const unsigned char *msg, size_t msglen,
                                       const unsigned char *sig, size_t siglen);

/* RSASSA-PSS with SHA-256 / MGF1-SHA-256, any salt length (auto-detected). */
int cosmic_tls_rsa_pss_sha256_verify(const unsigned char *mod_be, size_t modlen,
                                     const unsigned char *exp_be, size_t explen,
                                     const unsigned char *msg, size_t msglen,
                                     const unsigned char *sig, size_t siglen);

#endif
