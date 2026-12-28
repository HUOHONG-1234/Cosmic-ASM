/* Cosmic ASM v13 (Lynx) — self-contained C99 cryptography.
 * No external dependencies; every primitive is implemented in this directory.
 * All byte buffers are raw bytes (no NUL terminator required).
 */
#ifndef COSMIC_CRYPTO_H
#define COSMIC_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

/* ---------- v23: CPU-feature fast paths (aesni.c) ----------
 * cosmic_crypto_caps(): cached cosmic_cpu_detect()->caps.
 * cosmic_crypto_v2b(): 1 when the host is CosmicCPUv2b or better.
 * cosmic_aesni_available(): 1 when AES-NI + PCLMULQDQ can be used.
 * cosmic_aesni_gcm_encrypt/decrypt(): raw AES-NI GCM entry (aes.c dispatches
 *   to these automatically when available; exposed for bench/tests). */
unsigned cosmic_crypto_caps(void);
int cosmic_crypto_v2b(void);
int cosmic_aesni_available(void);
int cosmic_aesni_gcm_encrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *pt, size_t ptlen, unsigned char *out);
int cosmic_aesni_gcm_decrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                             const unsigned char *aad, size_t aadlen,
                             const unsigned char *ct, size_t ctlen, unsigned char *out);

/* ---------- side-channel primitives (ct.c) ---------- */
void cosmic_secure_zero(void *p, size_t n);
int cosmic_ct_equal(const unsigned char *a, const unsigned char *b, size_t n);
int cosmic_ct_equal_bytes(const unsigned char *a, size_t alen, const unsigned char *b, size_t blen);
int cosmic_ct_compare(const unsigned char *a, const unsigned char *b, size_t n);
int64_t cosmic_ct_select(int64_t cond, int64_t a, int64_t b);

/* ---------- OS CSPRNG (rng.c) ---------- */
/* Returns 0 on success, -1 if no OS entropy source is available. */
int cosmic_random_bytes(void *buf, size_t n);
/* Uniform value in [0, bound); bound must be >= 1. Rejection sampling. */
int cosmic_random_uniform(uint64_t bound, uint64_t *out);

/* ---------- hashes ---------- */
void cosmic_sha256(const void *data, size_t len, unsigned char out[32]);
void cosmic_sha512(const void *data, size_t len, unsigned char out[64]);
typedef struct {
    uint64_t h[8];
    uint64_t total_lo, total_hi;
    unsigned char buf[128];
    size_t buflen;
} CosmicSha512Ctx;
void cosmic_sha512_begin(CosmicSha512Ctx *ctx);
void cosmic_sha512_add(CosmicSha512Ctx *ctx, const void *data, size_t len);
void cosmic_sha512_end(CosmicSha512Ctx *ctx, unsigned char out[64]);
void cosmic_sha3_256(const void *data, size_t len, unsigned char out[32]);
void cosmic_sha3_512(const void *data, size_t len, unsigned char out[64]);
void cosmic_shake128(const void *data, size_t len, unsigned char *out, size_t outlen);
void cosmic_shake256(const void *data, size_t len, unsigned char *out, size_t outlen);

/* ---------- MAC / KDF (hmac.c) ---------- */
void cosmic_hmac_sha256(const unsigned char *key, size_t keylen,
                        const unsigned char *msg, size_t msglen,
                        unsigned char out[32]);
void cosmic_hmac_sha512(const unsigned char *key, size_t keylen,
                        const unsigned char *msg, size_t msglen,
                        unsigned char out[64]);
int cosmic_hkdf_sha512(const unsigned char *ikm, size_t ikmlen,
                       const unsigned char *salt, size_t saltlen,
                       const unsigned char *info, size_t infolen,
                       unsigned char *out, size_t outlen);
void cosmic_pbkdf2_sha512(const unsigned char *pw, size_t pwlen,
                          const unsigned char *salt, size_t saltlen,
                          uint32_t iterations, unsigned char *out, size_t outlen);
/* RFC 5869 HKDF-SHA256. Returns 0 on success, -1 if outlen > 255*32. */
int cosmic_hkdf_sha256(const unsigned char *ikm, size_t ikmlen,
                       const unsigned char *salt, size_t saltlen,
                       const unsigned char *info, size_t infolen,
                       unsigned char *out, size_t outlen);
/* RFC 8018 PBKDF2-HMAC-SHA256. iterations must be >= 1. */
void cosmic_pbkdf2_sha256(const unsigned char *pw, size_t pwlen,
                          const unsigned char *salt, size_t saltlen,
                          uint32_t iterations, unsigned char *out, size_t outlen);

/* ---------- AEAD (chacha20.c / aes.c) ----------
 * Convention: encryption writes ciphertext followed by a 16-byte tag into
 * `out` (ptlen + 16 bytes). Decryption receives ciphertext||tag in `ct`
 * (ctlen >= 16) and writes ctlen - 16 plaintext bytes into `out`.
 * Decryption returns 0 on success and -1 on authentication failure (nothing
 * is written to `out` in that case). Encryption returns 0 (or -1 on
 * allocation/parameter failure for GCM).
 */
/* RFC 8439 ChaCha20 stream (counter = initial block counter, typically 1). */
void cosmic_chacha20_xor(const unsigned char key[32], const unsigned char nonce[12],
                         uint32_t counter, const unsigned char *in, unsigned char *out, size_t len);
int cosmic_chacha20_poly1305_encrypt(const unsigned char key[32], const unsigned char nonce[12],
                                     const unsigned char *aad, size_t aadlen,
                                     const unsigned char *pt, size_t ptlen,
                                     unsigned char *out);
int cosmic_chacha20_poly1305_decrypt(const unsigned char key[32], const unsigned char nonce[12],
                                     const unsigned char *aad, size_t aadlen,
                                     const unsigned char *ct, size_t ctlen,
                                     unsigned char *out);
int cosmic_xchacha20_poly1305_encrypt(const unsigned char key[32], const unsigned char nonce[24],
                                      const unsigned char *aad, size_t aadlen,
                                      const unsigned char *pt, size_t ptlen,
                                      unsigned char *out);
int cosmic_xchacha20_poly1305_decrypt(const unsigned char key[32], const unsigned char nonce[24],
                                      const unsigned char *aad, size_t aadlen,
                                      const unsigned char *ct, size_t ctlen,
                                      unsigned char *out);
int cosmic_aes128_gcm_encrypt(const unsigned char key[16], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *pt, size_t ptlen,
                              unsigned char *out);
int cosmic_aes128_gcm_decrypt(const unsigned char key[16], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *ct, size_t ctlen,
                              unsigned char *out);
int cosmic_aes256_gcm_encrypt(const unsigned char key[32], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *pt, size_t ptlen,
                              unsigned char *out);
int cosmic_aes256_gcm_decrypt(const unsigned char key[32], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *ct, size_t ctlen,
                              unsigned char *out);

/* ---------- curve25519 (curve25519.c) ---------- */
/* X25519 scalar multiplication (RFC 7748). Returns 0. */
int cosmic_x25519(const unsigned char scalar[32], const unsigned char point[32], unsigned char out[32]);
void cosmic_x25519_base(const unsigned char scalar[32], unsigned char out[32]);
/* Ed25519 (RFC 8032), seed is the 32-byte private key. */
void cosmic_ed25519_public(const unsigned char seed[32], unsigned char out[32]);
void cosmic_ed25519_sign(const unsigned char seed[32], const unsigned char *msg, size_t msglen,
                         unsigned char sig[64]);
/* Returns 1 if valid, 0 otherwise. */
int cosmic_ed25519_verify(const unsigned char pub[32], const unsigned char *msg, size_t msglen,
                          const unsigned char sig[64]);

/* ---------- password hashing (scrypt.c) ----------
 * RFC 7914 scrypt. N must be a power of two >= 2; returns 0 on success,
 * -1 on invalid parameters / allocation failure. */
int cosmic_scrypt(const unsigned char *pw, size_t pwlen,
                  const unsigned char *salt, size_t saltlen,
                  uint64_t N, uint32_t r, uint32_t p,
                  unsigned char *out, size_t outlen);

/* ---------- encodings (b64.c) ---------- */
/* out must have room for 4*((len+2)/3)+1 bytes. Returns strlen(out). */
size_t cosmic_base64_encode(const unsigned char *in, size_t len, int url_safe, int pad, char *out);
/* out must have room for len*3/4+3 bytes. Returns 0 on success, -1 on
 * malformed input (invalid characters, wrong padding, non-canonical tail). */
int cosmic_base64_decode(const char *in, size_t len, int url_safe, int require_pad,
                         unsigned char *out, size_t *outlen);
/* out must have room for 8*((len+4)/5)+1 bytes. Returns strlen(out). */
size_t cosmic_base32_encode(const unsigned char *in, size_t len, char *out);
/* out must have room for len*5/8+5 bytes. Returns 0 on success, -1 on error. */
int cosmic_base32_decode(const char *in, size_t len, unsigned char *out, size_t *outlen);
size_t cosmic_hex_encode(const unsigned char *in, size_t len, char *out);
int cosmic_hex_decode(const char *in, size_t len, unsigned char *out, size_t *outlen);

#endif
