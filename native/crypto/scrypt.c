/* scrypt (RFC 7914) built on PBKDF2-HMAC-SHA256 and Salsa20/8.
 * Note: Salsa20/8 runs in constant time, but the ROMix random access into V
 * is inherently data-dependent; scrypt's memory-hard access pattern is not
 * hidden by this implementation (documented limitation). */
#include "crypto.h"
#include <stdlib.h>
#include <string.h>

static uint32_t load_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void store_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
#define ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void salsa20_8(uint32_t B[16]) {
    uint32_t x[16];
    for (int i = 0; i < 16; i++) x[i] = B[i];
    for (int i = 0; i < 8; i += 2) {
        x[4] ^= ROTL32(x[0] + x[12], 7);  x[8] ^= ROTL32(x[4] + x[0], 9);
        x[12] ^= ROTL32(x[8] + x[4], 13); x[0] ^= ROTL32(x[12] + x[8], 18);
        x[9] ^= ROTL32(x[5] + x[1], 7);   x[13] ^= ROTL32(x[9] + x[5], 9);
        x[1] ^= ROTL32(x[13] + x[9], 13); x[5] ^= ROTL32(x[1] + x[13], 18);
        x[14] ^= ROTL32(x[10] + x[6], 7); x[2] ^= ROTL32(x[14] + x[10], 9);
        x[6] ^= ROTL32(x[2] + x[14], 13); x[10] ^= ROTL32(x[6] + x[2], 18);
        x[3] ^= ROTL32(x[15] + x[11], 7); x[7] ^= ROTL32(x[3] + x[15], 9);
        x[11] ^= ROTL32(x[7] + x[3], 13); x[15] ^= ROTL32(x[11] + x[7], 18);

        x[1] ^= ROTL32(x[0] + x[3], 7);   x[2] ^= ROTL32(x[1] + x[0], 9);
        x[3] ^= ROTL32(x[2] + x[1], 13);  x[0] ^= ROTL32(x[3] + x[2], 18);
        x[6] ^= ROTL32(x[5] + x[4], 7);   x[7] ^= ROTL32(x[6] + x[5], 9);
        x[4] ^= ROTL32(x[7] + x[6], 13);  x[5] ^= ROTL32(x[4] + x[7], 18);
        x[11] ^= ROTL32(x[10] + x[9], 7); x[8] ^= ROTL32(x[11] + x[10], 9);
        x[9] ^= ROTL32(x[8] + x[11], 13); x[10] ^= ROTL32(x[9] + x[8], 18);
        x[12] ^= ROTL32(x[15] + x[14], 7);  x[13] ^= ROTL32(x[12] + x[15], 9);
        x[14] ^= ROTL32(x[13] + x[12], 13); x[15] ^= ROTL32(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; i++) B[i] += x[i];
    cosmic_secure_zero(x, sizeof x);
}

static void scrypt_blockmix(unsigned char *B, unsigned char *Y, uint32_t r) {
    uint32_t X[16];
    for (int k = 0; k < 16; k++) X[k] = load_le32(B + (size_t)(2 * r - 1) * 64 + 4 * k);
    for (uint32_t i = 0; i < 2 * r; i++) {
        unsigned char *Bi = B + (size_t)i * 64;
        uint32_t w[16];
        for (int k = 0; k < 16; k++) w[k] = load_le32(Bi + 4 * k) ^ X[k];
        salsa20_8(w);
        for (int k = 0; k < 16; k++) X[k] = w[k];
        size_t slot = (i & 1) ? (size_t)r + i / 2 : (size_t)(i / 2);
        for (int k = 0; k < 16; k++) store_le32(Y + slot * 64 + 4 * k, w[k]);
        cosmic_secure_zero(w, sizeof w);
    }
    memcpy(B, Y, (size_t)128 * r);
    cosmic_secure_zero(X, sizeof X);
}

static void scrypt_romix(unsigned char *B, uint32_t N, uint32_t r, unsigned char *V, unsigned char *Y) {
    size_t block = (size_t)128 * r;
    for (uint32_t i = 0; i < N; i++) {
        memcpy(V + (size_t)i * block, B, block);
        scrypt_blockmix(B, Y, r);
    }
    for (uint32_t i = 0; i < N; i++) {
        unsigned char *last = B + (size_t)(2 * r - 1) * 64;
        uint64_t j = (uint64_t)load_le32(last) | ((uint64_t)load_le32(last + 4) << 32);
        j &= (uint64_t)(N - 1u);
        unsigned char *Vj = V + (size_t)j * block;
        for (size_t k = 0; k < block; k++) B[k] ^= Vj[k];
        scrypt_blockmix(B, Y, r);
    }
}

int cosmic_scrypt(const unsigned char *pw, size_t pwlen, const unsigned char *salt, size_t saltlen,
                  uint64_t N, uint32_t r, uint32_t p, unsigned char *out, size_t outlen) {
    if (N < 2 || (N & (N - 1)) != 0) return -1;
    if (N > (1u << 20) || r == 0 || p == 0) return -1;
    if ((uint64_t)r * p >= (1ull << 30)) return -1;
    uint64_t block = (uint64_t)128 * r;
    if (p > ((uint64_t)256 * 1024 * 1024) / block) return -1;
    uint64_t m = block * p;
    uint64_t vbytes = N * block;
    if (vbytes > (uint64_t)256 * 1024 * 1024) return -1;
    unsigned char *B = (unsigned char *)malloc((size_t)m);
    unsigned char *V = (unsigned char *)malloc((size_t)vbytes);
    unsigned char *Y = (unsigned char *)malloc((size_t)block);
    if (!B || !V || !Y) {
        free(B); free(V); free(Y);
        return -1;
    }
    cosmic_pbkdf2_sha256(pw, pwlen, salt, saltlen, 1, B, (size_t)m);
    for (uint32_t i = 0; i < p; i++)
        scrypt_romix(B + (size_t)i * block, (uint32_t)N, r, V, Y);
    cosmic_pbkdf2_sha256(pw, pwlen, B, (size_t)m, 1, out, outlen);
    cosmic_secure_zero(B, (size_t)m);
    cosmic_secure_zero(V, (size_t)vbytes);
    cosmic_secure_zero(Y, (size_t)block);
    free(B); free(V); free(Y);
    return 0;
}
