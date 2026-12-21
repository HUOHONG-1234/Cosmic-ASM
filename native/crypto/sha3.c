/* SHA3-256/512 and SHAKE128/256 (FIPS 202) — Keccak-f[1600] sponge. */
#include "crypto.h"
#include <string.h>

#define ROTL64(x, n) (((x) << (n)) | ((x) >> (64 - (n))))

static const uint64_t KECCAK_RC[24] = {
    0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
    0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
    0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
    0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
    0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
    0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL
};
static const int KECCAK_PILN[24] = {
    10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4,
    15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1
};
static const int KECCAK_ROTC[24] = {
    1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14,
    27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44
};

static void keccak_f1600(uint64_t st[25]) {
    for (int round = 0; round < 24; round++) {
        uint64_t bc[5], t;
        for (int i = 0; i < 5; i++)
            bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
        for (int i = 0; i < 5; i++) {
            t = bc[(i + 4) % 5] ^ ROTL64(bc[(i + 1) % 5], 1);
            for (int j = 0; j < 25; j += 5) st[j + i] ^= t;
        }
        t = st[1];
        for (int i = 0; i < 24; i++) {
            int j = KECCAK_PILN[i];
            bc[0] = st[j];
            st[j] = ROTL64(t, KECCAK_ROTC[i]);
            t = bc[0];
        }
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; i++) bc[i] = st[j + i];
            for (int i = 0; i < 5; i++) st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
        }
        st[0] ^= KECCAK_RC[round];
    }
}

static void keccak_absorb(uint64_t st[25], const unsigned char *data, size_t len, size_t rate, unsigned char domain) {
    size_t lanes = rate / 8;
    while (len >= rate) {
        for (size_t i = 0; i < lanes; i++) {
            uint64_t lane = 0;
            for (int k = 0; k < 8; k++) lane |= (uint64_t)data[8 * i + (size_t)k] << (8 * k);
            st[i] ^= lane;
        }
        keccak_f1600(st);
        data += rate;
        len -= rate;
    }
    unsigned char blk[200];
    memset(blk, 0, rate);
    if (len) memcpy(blk, data, len);
    blk[len] ^= domain;
    blk[rate - 1] ^= 0x80;
    for (size_t i = 0; i < lanes; i++) {
        uint64_t lane = 0;
        for (int k = 0; k < 8; k++) lane |= (uint64_t)blk[8 * i + (size_t)k] << (8 * k);
        st[i] ^= lane;
    }
    keccak_f1600(st);
}

static void keccak_squeeze(uint64_t st[25], unsigned char *out, size_t outlen, size_t rate) {
    size_t lanes = rate / 8;
    size_t done = 0;
    while (done < outlen) {
        unsigned char blk[200];
        for (size_t i = 0; i < lanes; i++)
            for (int k = 0; k < 8; k++) blk[8 * i + (size_t)k] = (unsigned char)(st[i] >> (8 * k));
        size_t chunk = outlen - done < rate ? outlen - done : rate;
        memcpy(out + done, blk, chunk);
        done += chunk;
        if (done < outlen) keccak_f1600(st);
    }
}

void cosmic_sha3_256(const void *data, size_t len, unsigned char out[32]) {
    uint64_t st[25];
    memset(st, 0, sizeof st);
    keccak_absorb(st, (const unsigned char *)data, len, 136, 0x06);
    keccak_squeeze(st, out, 32, 136);
}

void cosmic_sha3_512(const void *data, size_t len, unsigned char out[64]) {
    uint64_t st[25];
    memset(st, 0, sizeof st);
    keccak_absorb(st, (const unsigned char *)data, len, 72, 0x06);
    keccak_squeeze(st, out, 64, 72);
}

void cosmic_shake128(const void *data, size_t len, unsigned char *out, size_t outlen) {
    uint64_t st[25];
    memset(st, 0, sizeof st);
    keccak_absorb(st, (const unsigned char *)data, len, 168, 0x1F);
    if (outlen) keccak_squeeze(st, out, outlen, 168);
}

void cosmic_shake256(const void *data, size_t len, unsigned char *out, size_t outlen) {
    uint64_t st[25];
    memset(st, 0, sizeof st);
    keccak_absorb(st, (const unsigned char *)data, len, 136, 0x1F);
    if (outlen) keccak_squeeze(st, out, outlen, 136);
}
