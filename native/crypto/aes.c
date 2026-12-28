/* Constant-time AES-128/256 + GCM (NIST SP 800-38D).
 *
 * Side-channel design:
 *  - No lookup tables at all. The S-box is evaluated with the Boyar-Peralta
 *    (2009) bitsliced circuit over 16 bytes in parallel using 8 bit-planes.
 *  - Key expansion, ShiftRows, MixColumns and GHASH use fixed-iteration
 *    loops and mask-based selects only; there are no secret-dependent
 *    branches or secret-indexed memory accesses.
 */
#include "crypto.h"
#include <string.h>

/* ---------- bitsliced S-box (Boyar-Peralta 2009), q[b] = bit plane b ---------- */
static void aes_sbox_planes(uint32_t q[8]) {
    uint32_t x0, x1, x2, x3, x4, x5, x6, x7;
    uint32_t y1, y2, y3, y4, y5, y6, y7, y8, y9;
    uint32_t y10, y11, y12, y13, y14, y15, y16, y17, y18, y19;
    uint32_t y20, y21;
    uint32_t z0, z1, z2, z3, z4, z5, z6, z7, z8, z9;
    uint32_t z10, z11, z12, z13, z14, z15, z16, z17;
    uint32_t t0, t1, t2, t3, t4, t5, t6, t7, t8, t9;
    uint32_t t10, t11, t12, t13, t14, t15, t16, t17, t18, t19;
    uint32_t t20, t21, t22, t23, t24, t25, t26, t27, t28, t29;
    uint32_t t30, t31, t32, t33, t34, t35, t36, t37, t38, t39;
    uint32_t t40, t41, t42, t43, t44, t45, t46, t47, t48, t49;
    uint32_t t50, t51, t52, t53, t54, t55, t56, t57, t58, t59;
    uint32_t t60, t61, t62, t63, t64, t65, t66, t67;
    uint32_t s0, s1, s2, s3, s4, s5, s6, s7;

    x0 = q[7]; x1 = q[6]; x2 = q[5]; x3 = q[4];
    x4 = q[3]; x5 = q[2]; x6 = q[1]; x7 = q[0];

    /* top linear transformation */
    y14 = x3 ^ x5;
    y13 = x0 ^ x6;
    y9 = x0 ^ x3;
    y8 = x0 ^ x5;
    t0 = x1 ^ x2;
    y1 = t0 ^ x7;
    y4 = y1 ^ x3;
    y12 = y13 ^ y14;
    y2 = y1 ^ x0;
    y5 = y1 ^ x6;
    y3 = y5 ^ y8;
    t1 = x4 ^ y12;
    y15 = t1 ^ x5;
    y20 = t1 ^ x1;
    y6 = y15 ^ x7;
    y10 = y15 ^ t0;
    y11 = y20 ^ y9;
    y7 = x7 ^ y11;
    y17 = y10 ^ y11;
    y19 = y10 ^ y8;
    y16 = t0 ^ y11;
    y21 = y13 ^ y16;
    y18 = x0 ^ y16;

    /* non-linear section */
    t2 = y12 & y15;
    t3 = y3 & y6;
    t4 = t3 ^ t2;
    t5 = y4 & x7;
    t6 = t5 ^ t2;
    t7 = y13 & y16;
    t8 = y5 & y1;
    t9 = t8 ^ t7;
    t10 = y2 & y7;
    t11 = t10 ^ t7;
    t12 = y9 & y11;
    t13 = y14 & y17;
    t14 = t13 ^ t12;
    t15 = y8 & y10;
    t16 = t15 ^ t12;
    t17 = t4 ^ t14;
    t18 = t6 ^ t16;
    t19 = t9 ^ t14;
    t20 = t11 ^ t16;
    t21 = t17 ^ y20;
    t22 = t18 ^ y19;
    t23 = t19 ^ y21;
    t24 = t20 ^ y18;

    t25 = t21 ^ t22;
    t26 = t21 & t23;
    t27 = t24 ^ t26;
    t28 = t25 & t27;
    t29 = t28 ^ t22;
    t30 = t23 ^ t24;
    t31 = t22 ^ t26;
    t32 = t31 & t30;
    t33 = t32 ^ t24;
    t34 = t23 ^ t33;
    t35 = t27 ^ t33;
    t36 = t24 & t35;
    t37 = t36 ^ t34;
    t38 = t27 ^ t36;
    t39 = t29 & t38;
    t40 = t25 ^ t39;

    t41 = t40 ^ t37;
    t42 = t29 ^ t33;
    t43 = t29 ^ t40;
    t44 = t33 ^ t37;
    t45 = t42 ^ t41;
    z0 = t44 & y15;
    z1 = t37 & y6;
    z2 = t33 & x7;
    z3 = t43 & y16;
    z4 = t40 & y1;
    z5 = t29 & y7;
    z6 = t42 & y11;
    z7 = t45 & y17;
    z8 = t41 & y10;
    z9 = t44 & y12;
    z10 = t37 & y3;
    z11 = t33 & y4;
    z12 = t43 & y13;
    z13 = t40 & y5;
    z14 = t29 & y2;
    z15 = t42 & y9;
    z16 = t45 & y14;
    z17 = t41 & y8;

    /* bottom linear transformation */
    t46 = z15 ^ z16;
    t47 = z10 ^ z11;
    t48 = z5 ^ z13;
    t49 = z9 ^ z10;
    t50 = z2 ^ z12;
    t51 = z2 ^ z5;
    t52 = z7 ^ z8;
    t53 = z0 ^ z3;
    t54 = z6 ^ z7;
    t55 = z16 ^ z17;
    t56 = z12 ^ t48;
    t57 = t50 ^ t53;
    t58 = z4 ^ t46;
    t59 = z3 ^ t54;
    t60 = t46 ^ t57;
    t61 = z14 ^ t57;
    t62 = t52 ^ t58;
    t63 = t49 ^ t58;
    t64 = z4 ^ t59;
    t65 = t61 ^ t62;
    t66 = z1 ^ t63;
    s0 = t59 ^ t63;
    s6 = t56 ^ ~t62;
    s7 = t48 ^ ~t60;
    t67 = t64 ^ t65;
    s3 = t53 ^ t66;
    s4 = t51 ^ t66;
    s5 = t47 ^ t65;
    s1 = t64 ^ ~s3;
    s2 = t55 ^ ~t67;

    q[7] = s0; q[6] = s1; q[5] = s2; q[4] = s3;
    q[3] = s4; q[2] = s5; q[1] = s6; q[0] = s7;
}

/* ---------- AES core ---------- */
typedef struct {
    unsigned char rk[240];
    int rounds;
} AesKey;

static unsigned char xtime(unsigned char x) {
    return (unsigned char)((x << 1) ^ ((x >> 7) * 0x1bu));
}

static void aes_sub_bytes(unsigned char s[16]) {
    uint32_t q[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 16; i++)
        for (int b = 0; b < 8; b++)
            q[b] |= (uint32_t)((s[i] >> b) & 1u) << i;
    aes_sbox_planes(q);
    for (int i = 0; i < 16; i++) {
        unsigned char v = 0;
        for (int b = 0; b < 8; b++) v |= (unsigned char)(((q[b] >> i) & 1u) << b);
        s[i] = v;
    }
}

static void aes_sub_word(unsigned char t[4]) {
    unsigned char blk[16];
    memset(blk, 0, sizeof blk);
    memcpy(blk, t, 4);
    aes_sub_bytes(blk);
    memcpy(t, blk, 4);
    cosmic_secure_zero(blk, sizeof blk);
}

static void aes_shift_rows(unsigned char s[16]) {
    unsigned char t[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            t[4 * c + r] = s[4 * ((c + r) & 3) + r];
    memcpy(s, t, 16);
}

static void aes_mix_columns(unsigned char s[16]) {
    for (int c = 0; c < 4; c++) {
        unsigned char a0 = s[4 * c], a1 = s[4 * c + 1], a2 = s[4 * c + 2], a3 = s[4 * c + 3];
        unsigned char t = (unsigned char)(a0 ^ a1 ^ a2 ^ a3);
        s[4 * c + 0] = (unsigned char)(a0 ^ t ^ xtime((unsigned char)(a0 ^ a1)));
        s[4 * c + 1] = (unsigned char)(a1 ^ t ^ xtime((unsigned char)(a1 ^ a2)));
        s[4 * c + 2] = (unsigned char)(a2 ^ t ^ xtime((unsigned char)(a2 ^ a3)));
        s[4 * c + 3] = (unsigned char)(a3 ^ t ^ xtime((unsigned char)(a3 ^ a0)));
    }
}

static void aes_key_expand(const unsigned char *key, int keylen, AesKey *ak) {
    int nk = keylen / 4;
    int nr = nk + 6;
    ak->rounds = nr;
    memcpy(ak->rk, key, (size_t)keylen);
    static const unsigned char rcon[11] = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
    };
    int total = 4 * (nr + 1);
    for (int i = nk; i < total; i++) {
        unsigned char t[4];
        memcpy(t, ak->rk + 4 * (i - 1), 4);
        if (i % nk == 0) {
            unsigned char tmp = t[0];
            t[0] = t[1]; t[1] = t[2]; t[2] = t[3]; t[3] = tmp;
            aes_sub_word(t);
            t[0] ^= rcon[i / nk];
        } else if (nk > 6 && i % nk == 4) {
            aes_sub_word(t);
        }
        for (int k = 0; k < 4; k++) ak->rk[4 * i + k] = (unsigned char)(ak->rk[4 * (i - nk) + k] ^ t[k]);
        cosmic_secure_zero(t, sizeof t);
    }
}

static void aes_encrypt_block(const AesKey *ak, const unsigned char in[16], unsigned char out[16]) {
    unsigned char s[16];
    memcpy(s, in, 16);
    for (int i = 0; i < 16; i++) s[i] ^= ak->rk[i];
    for (int r = 1; r < ak->rounds; r++) {
        aes_sub_bytes(s);
        aes_shift_rows(s);
        aes_mix_columns(s);
        for (int i = 0; i < 16; i++) s[i] ^= ak->rk[16 * r + i];
    }
    aes_sub_bytes(s);
    aes_shift_rows(s);
    for (int i = 0; i < 16; i++) out[i] = (unsigned char)(s[i] ^ ak->rk[16 * ak->rounds + i]);
    cosmic_secure_zero(s, sizeof s);
}

/* ---------- GHASH (bit-reflected GF(2^128), SP 800-38D) ---------- */
static void ghash_mul(unsigned char x[16], const unsigned char h[16]) {
    unsigned char z[16], v[16];
    memset(z, 0, 16);
    memcpy(v, h, 16);
    for (int i = 0; i < 128; i++) {
        unsigned int bit = (x[i >> 3] >> (7 - (i & 7))) & 1u;
        unsigned char m = (unsigned char)(0u - bit);
        for (int j = 0; j < 16; j++) z[j] ^= (unsigned char)(v[j] & m);
        unsigned int lsb = v[15] & 1u;
        for (int j = 15; j > 0; j--) v[j] = (unsigned char)((v[j] >> 1) | (v[j - 1] << 7));
        v[0] >>= 1;
        unsigned char rm = (unsigned char)(0u - lsb);
        v[0] ^= (unsigned char)(0xe1 & rm);
    }
    memcpy(x, z, 16);
    cosmic_secure_zero(z, sizeof z);
    cosmic_secure_zero(v, sizeof v);
}

static void ghash_update(unsigned char s[16], const unsigned char h[16],
                         const unsigned char *data, size_t len) {
    unsigned char blk[16];
    while (len > 0) {
        size_t take = len < 16 ? len : 16;
        memset(blk, 0, 16);
        memcpy(blk, data, take);
        for (int i = 0; i < 16; i++) s[i] ^= blk[i];
        ghash_mul(s, h);
        data += take;
        len -= take;
    }
    cosmic_secure_zero(blk, sizeof blk);
}

static void ghash_lengths(unsigned char s[16], const unsigned char h[16],
                          uint64_t aad_bits, uint64_t ct_bits) {
    unsigned char blk[16];
    for (int i = 0; i < 8; i++) {
        blk[i] = (unsigned char)(aad_bits >> (56 - 8 * i));
        blk[8 + i] = (unsigned char)(ct_bits >> (56 - 8 * i));
    }
    for (int i = 0; i < 16; i++) s[i] ^= blk[i];
    ghash_mul(s, h);
    cosmic_secure_zero(blk, sizeof blk);
}

static void gcm_ctr_xor(const AesKey *ak, const unsigned char j0[16],
                        const unsigned char *in, unsigned char *out, size_t len) {
    unsigned char ctr[16], ks[16];
    memcpy(ctr, j0, 16);
    while (len > 0) {
        /* GCM inc32 is a big-endian increment of the trailing 32 bits. */
        uint32_t c = ((uint32_t)ctr[12] << 24) | ((uint32_t)ctr[13] << 16) |
                     ((uint32_t)ctr[14] << 8) | (uint32_t)ctr[15];
        c++;
        ctr[12] = (unsigned char)(c >> 24);
        ctr[13] = (unsigned char)(c >> 16);
        ctr[14] = (unsigned char)(c >> 8);
        ctr[15] = (unsigned char)c;
        aes_encrypt_block(ak, ctr, ks);
        size_t take = len < 16 ? len : 16;
        for (size_t i = 0; i < take; i++) out[i] = (unsigned char)(in[i] ^ ks[i]);
        in += take;
        out += take;
        len -= take;
    }
    cosmic_secure_zero(ctr, sizeof ctr);
    cosmic_secure_zero(ks, sizeof ks);
}

static int gcm_encrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                       const unsigned char *aad, size_t aadlen,
                       const unsigned char *pt, size_t ptlen, unsigned char *out) {
    if (cosmic_aesni_available())
        return cosmic_aesni_gcm_encrypt(key, keylen, nonce, aad, aadlen, pt, ptlen, out);
    AesKey ak;
    aes_key_expand(key, keylen, &ak);
    unsigned char h[16], j0[16], ej0[16], s[16];
    memset(h, 0, 16);
    aes_encrypt_block(&ak, h, h);
    memcpy(j0, nonce, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    gcm_ctr_xor(&ak, j0, pt, out, ptlen);
    memset(s, 0, 16);
    ghash_update(s, h, aad, aadlen);
    ghash_update(s, h, out, ptlen);
    ghash_lengths(s, h, (uint64_t)aadlen * 8u, (uint64_t)ptlen * 8u);
    aes_encrypt_block(&ak, j0, ej0);
    for (int i = 0; i < 16; i++) out[ptlen + i] = (unsigned char)(s[i] ^ ej0[i]);
    cosmic_secure_zero(&ak, sizeof ak);
    cosmic_secure_zero(h, sizeof h);
    cosmic_secure_zero(j0, sizeof j0);
    cosmic_secure_zero(ej0, sizeof ej0);
    cosmic_secure_zero(s, sizeof s);
    return 0;
}

static int gcm_decrypt(const unsigned char *key, int keylen, const unsigned char nonce[12],
                       const unsigned char *aad, size_t aadlen,
                       const unsigned char *ct, size_t ctlen, unsigned char *out) {
    if (ctlen < 16) return -1;
    if (cosmic_aesni_available())
        return cosmic_aesni_gcm_decrypt(key, keylen, nonce, aad, aadlen, ct, ctlen, out);
    size_t ptlen = ctlen - 16;
    AesKey ak;
    aes_key_expand(key, keylen, &ak);
    unsigned char h[16], j0[16], ej0[16], s[16], tag[16];
    memset(h, 0, 16);
    aes_encrypt_block(&ak, h, h);
    memcpy(j0, nonce, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    memset(s, 0, 16);
    ghash_update(s, h, aad, aadlen);
    ghash_update(s, h, ct, ptlen);
    ghash_lengths(s, h, (uint64_t)aadlen * 8u, (uint64_t)ptlen * 8u);
    aes_encrypt_block(&ak, j0, ej0);
    for (int i = 0; i < 16; i++) tag[i] = (unsigned char)(s[i] ^ ej0[i]);
    int ok = cosmic_ct_equal(tag, ct + ptlen, 16);
    if (ok) gcm_ctr_xor(&ak, j0, ct, out, ptlen);
    cosmic_secure_zero(&ak, sizeof ak);
    cosmic_secure_zero(h, sizeof h);
    cosmic_secure_zero(j0, sizeof j0);
    cosmic_secure_zero(ej0, sizeof ej0);
    cosmic_secure_zero(s, sizeof s);
    cosmic_secure_zero(tag, sizeof tag);
    return ok ? 0 : -1;
}

int cosmic_aes128_gcm_encrypt(const unsigned char key[16], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *pt, size_t ptlen, unsigned char *out) {
    return gcm_encrypt(key, 16, nonce, aad, aadlen, pt, ptlen, out);
}

int cosmic_aes128_gcm_decrypt(const unsigned char key[16], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *ct, size_t ctlen, unsigned char *out) {
    return gcm_decrypt(key, 16, nonce, aad, aadlen, ct, ctlen, out);
}

int cosmic_aes256_gcm_encrypt(const unsigned char key[32], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *pt, size_t ptlen, unsigned char *out) {
    return gcm_encrypt(key, 32, nonce, aad, aadlen, pt, ptlen, out);
}

int cosmic_aes256_gcm_decrypt(const unsigned char key[32], const unsigned char nonce[12],
                              const unsigned char *aad, size_t aadlen,
                              const unsigned char *ct, size_t ctlen, unsigned char *out) {
    return gcm_decrypt(key, 32, nonce, aad, aadlen, ct, ctlen, out);
}
