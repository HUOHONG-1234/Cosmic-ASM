/* v13 (Lynx) cryptography throughput benchmark.
 * Prints tab-separated lines: name<TAB>value<TAB>unit
 * Consumed by scripts/bench_crypto.py. */
#include "crypto.h"
#include "cb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static double now_seconds(void) {
    LARGE_INTEGER freq, counter;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)freq.QuadPart;
}
#else
static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
#endif

int main(void) {
    size_t big = 1024 * 1024;
    unsigned char *buf = (unsigned char *)calloc(big + 16, 1);
    unsigned char *out = (unsigned char *)calloc(big + 16, 1);
    unsigned char key[32], nonce[24], tag[64], digest[64], shared[32];
    if (!buf || !out) return 2;
    for (size_t i = 0; i < big; i++) buf[i] = (unsigned char)(i * 31 + 7);
    for (int i = 0; i < 32; i++) key[i] = (unsigned char)(i + 1);
    for (int i = 0; i < 24; i++) nonce[i] = (unsigned char)(i + 2);

    double t0, dt;
    const int reps = 3;

    t0 = now_seconds();
    for (int r = 0; r < reps; r++) cosmic_sha256(buf, big, digest);
    dt = now_seconds() - t0;
    printf("sha256\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < reps; r++) cosmic_sha512(buf, big, digest);
    dt = now_seconds() - t0;
    printf("sha512\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < reps; r++) cosmic_sha3_256(buf, big, digest);
    dt = now_seconds() - t0;
    printf("sha3_256\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < reps; r++) cosmic_hmac_sha256(key, 32, buf, big, digest);
    dt = now_seconds() - t0;
    printf("hmac_sha256\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < reps; r++)
        cosmic_chacha20_poly1305_encrypt(key, nonce, NULL, 0, buf, big, out);
    dt = now_seconds() - t0;
    printf("chacha20_poly1305\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < reps; r++)
        cosmic_xchacha20_poly1305_encrypt(key, nonce, NULL, 0, buf, big, out);
    dt = now_seconds() - t0;
    printf("xchacha20_poly1305\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    size_t gcm_len = 64 * 1024;
    int gcm_reps = 5;
    t0 = now_seconds();
    for (int r = 0; r < gcm_reps; r++)
        cosmic_aes128_gcm_encrypt(key, nonce, NULL, 0, buf, gcm_len, out);
    dt = now_seconds() - t0;
    printf("aes128_gcm\t%.2f\tMB/s\n", (double)gcm_len * gcm_reps / dt / (1024.0 * 1024.0));

    t0 = now_seconds();
    for (int r = 0; r < gcm_reps; r++)
        cosmic_aes256_gcm_encrypt(key, nonce, NULL, 0, buf, gcm_len, out);
    dt = now_seconds() - t0;
    printf("aes256_gcm\t%.2f\tMB/s\n", (double)gcm_len * gcm_reps / dt / (1024.0 * 1024.0));

    int x_reps = 20;
    t0 = now_seconds();
    for (int r = 0; r < x_reps; r++) cosmic_x25519_base(key, shared);
    dt = now_seconds() - t0;
    printf("x25519_base\t%.2f\tops/s\n", x_reps / dt);

    /* v23: raw ChaCha20 stream, constant-time compare, CRC32 */
    t0 = now_seconds();
    for (int r = 0; r < reps; r++) cosmic_chacha20_xor(key, nonce, 1, buf, out, big);
    dt = now_seconds() - t0;
    printf("chacha20\t%.2f\tMB/s\n", (double)big * reps / dt / (1024.0 * 1024.0));

    {
        unsigned char cmp[1024];
        memset(cmp, 0, sizeof cmp);
        int iters = 200000;
        volatile int sink = 0;
        t0 = now_seconds();
        for (int r = 0; r < iters; r++) sink += cosmic_ct_equal(buf, cmp, sizeof cmp);
        dt = now_seconds() - t0;
        printf("ct_equal_1k\t%.2f\tMops/s\n", (double)iters / dt / 1e6);
        (void)sink;
    }

    {
        volatile uint32_t crcsink = 0;
        t0 = now_seconds();
        for (int r = 0; r < 5; r++) crcsink ^= crc32_compute(buf, big);
        dt = now_seconds() - t0;
        printf("crc32\t%.2f\tMB/s\n", (double)big * 5 / dt / (1024.0 * 1024.0));
        (void)crcsink;
    }

    unsigned char seed[32], pub[32], sig[64], msg[64];
    for (int i = 0; i < 32; i++) seed[i] = (unsigned char)(i + 3);
    for (int i = 0; i < 64; i++) msg[i] = (unsigned char)i;
    cosmic_ed25519_public(seed, pub);
    int s_reps = 10;
    t0 = now_seconds();
    for (int r = 0; r < s_reps; r++) cosmic_ed25519_sign(seed, msg, 64, sig);
    dt = now_seconds() - t0;
    printf("ed25519_sign\t%.2f\tops/s\n", s_reps / dt);

    int v_reps = 10;
    t0 = now_seconds();
    for (int r = 0; r < v_reps; r++) cosmic_ed25519_verify(pub, msg, 64, sig);
    dt = now_seconds() - t0;
    printf("ed25519_verify\t%.2f\tops/s\n", v_reps / dt);

    t0 = now_seconds();
    cosmic_pbkdf2_sha256((const unsigned char *)"password", 8,
                         (const unsigned char *)"salt", 4, 100000, tag, 32);
    dt = now_seconds() - t0;
    printf("pbkdf2_sha256_100k\t%.2f\tms\n", dt * 1000.0);

    t0 = now_seconds();
    cosmic_scrypt((const unsigned char *)"pleaseletmein", 13,
                  (const unsigned char *)"SodiumChloride", 14, 16384, 8, 1, tag, 32);
    dt = now_seconds() - t0;
    printf("scrypt_N16384_r8_p1\t%.2f\tms\n", dt * 1000.0);

    free(buf);
    free(out);
    return 0;
}
