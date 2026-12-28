/* v13 (Lynx) side-channel self-assessment timing harness.
 *
 * Measures per-call cycles for constant-time primitives under two different
 * secret-dependent input classes and reports Welch's t statistic as JSON.
 * The companion script scripts/check_sidechannel.py runs this binary and
 * applies the usual |t| < 4.5 threshold. */
#include "crypto.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__) || defined(__amd64__)
#include <immintrin.h>
/* Serialize the timestamp: a bare RDTSC can execute before the loop's stores
 * retire, which biases short (~20-cycle/call) samples. */
static unsigned long long rdtsc_now(void) {
    _mm_lfence();
    unsigned long long t = __rdtsc();
    _mm_lfence();
    return t;
}
#else
#include <time.h>
static unsigned long long rdtsc_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}
#endif

static volatile int g_sink;

typedef unsigned long long (*MeasureFn)(void);

static int g_failures = 0;
static int g_first_entry = 1;

static void emit_result(const char *name, double t, double mean_a, double mean_b,
                        int samples, const char *unit) {
    int pass = fabs(t) < 4.5;
    if (!pass) g_failures++;
    printf("%s\n    {\"name\": \"%s\", \"t\": %.4f, \"pass\": %s, "
           "\"mean_a\": %.3f, \"mean_b\": %.3f, \"samples\": %d, \"unit\": \"%s\"}",
           g_first_entry ? "" : ",", name, t, pass ? "true" : "false", mean_a, mean_b, samples, unit);
    g_first_entry = 0;
}

/* Interleaved sampling: xorshift decides the order of the two classes per
 * sample so that slow drift affects both classes equally. */
static double welch_t_pair(MeasureFn a, MeasureFn b, int samples, int reps,
                           double *mean_a_out, double *mean_b_out) {
    double *sa = (double *)calloc((size_t)samples, sizeof(double));
    double *sb = (double *)calloc((size_t)samples, sizeof(double));
    if (!sa || !sb) { free(sa); free(sb); return 999.0; }
    unsigned int state = 0x9e3779b9u;
    for (int s = 0; s < samples; s++) {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        int first_b = (int)(state & 1u);
        unsigned long long ta = 0, tb = 0;
        if (!first_b) {
            ta = a();
            tb = b();
        } else {
            tb = b();
            ta = a();
        }
        sa[s] = (double)ta / reps;
        sb[s] = (double)tb / reps;
    }
    double ma = 0, mb = 0;
    for (int s = 0; s < samples; s++) { ma += sa[s]; mb += sb[s]; }
    ma /= samples; mb /= samples;
    double va = 0, vb = 0;
    for (int s = 0; s < samples; s++) {
        double da = sa[s] - ma, db = sb[s] - mb;
        va += da * da;
        vb += db * db;
    }
    va /= (samples - 1);
    vb /= (samples - 1);
    double t = 0.0;
    if (va > 0 || vb > 0) t = (ma - mb) / sqrt(va / samples + vb / samples);
    *mean_a_out = ma;
    *mean_b_out = mb;
    free(sa);
    free(sb);
    return t;
}

/* ---------- ct_equal: equal vs first-byte mismatch vs last-byte mismatch ---------- */
static unsigned char g_eq_a[32], g_eq_b[32], g_eq_first[32], g_eq_last[32];

static unsigned long long measure_ct_eq_ab(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 200; i++) g_sink += cosmic_ct_equal(g_eq_a, g_eq_b, 32);
    return rdtsc_now() - t0;
}
static unsigned long long measure_ct_eq_first(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 200; i++) g_sink += cosmic_ct_equal(g_eq_a, g_eq_first, 32);
    return rdtsc_now() - t0;
}
static unsigned long long measure_ct_eq_last(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 200; i++) g_sink += cosmic_ct_equal(g_eq_a, g_eq_last, 32);
    return rdtsc_now() - t0;
}

/* ---------- ChaCha20-Poly1305 decrypt with tag byte 0 vs byte 15 corrupted ---------- */
static unsigned char g_cc_key[32], g_cc_nonce[12], g_cc_aad[16];
static unsigned char g_cc_ct_first[272], g_cc_ct_last[272], g_cc_out[256];

static unsigned long long measure_cc_first(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 4; i++)
        g_sink += cosmic_chacha20_poly1305_decrypt(g_cc_key, g_cc_nonce, g_cc_aad, 16, g_cc_ct_first, 272, g_cc_out);
    return rdtsc_now() - t0;
}
static unsigned long long measure_cc_last(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 4; i++)
        g_sink += cosmic_chacha20_poly1305_decrypt(g_cc_key, g_cc_nonce, g_cc_aad, 16, g_cc_ct_last, 272, g_cc_out);
    return rdtsc_now() - t0;
}

/* ---------- AES-128-GCM decrypt with tag byte 0 vs byte 15 corrupted ---------- */
static unsigned char g_gcm_key[16], g_gcm_nonce[12], g_gcm_aad[16];
static unsigned char g_gcm_ct_first[80], g_gcm_ct_last[80], g_gcm_out[64];

static unsigned long long measure_gcm_first(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 2; i++)
        g_sink += cosmic_aes128_gcm_decrypt(g_gcm_key, g_gcm_nonce, g_gcm_aad, 16, g_gcm_ct_first, 80, g_gcm_out);
    return rdtsc_now() - t0;
}
static unsigned long long measure_gcm_last(void) {
    unsigned long long t0 = rdtsc_now();
    for (int i = 0; i < 2; i++)
        g_sink += cosmic_aes128_gcm_decrypt(g_gcm_key, g_gcm_nonce, g_gcm_aad, 16, g_gcm_ct_last, 80, g_gcm_out);
    return rdtsc_now() - t0;
}

/* ---------- X25519 scalar multiplication, two different secret scalars ---------- */
static unsigned char g_x_scalar_a[32], g_x_scalar_b[32], g_x_point[32], g_x_out[32];

static unsigned long long measure_x25519_a(void) {
    unsigned long long t0 = rdtsc_now();
    cosmic_x25519(g_x_scalar_a, g_x_point, g_x_out);
    return rdtsc_now() - t0;
}
static unsigned long long measure_x25519_b(void) {
    unsigned long long t0 = rdtsc_now();
    cosmic_x25519(g_x_scalar_b, g_x_point, g_x_out);
    return rdtsc_now() - t0;
}

int main(void) {
    for (int i = 0; i < 32; i++) g_eq_a[i] = (unsigned char)(i * 7 + 3);
    memcpy(g_eq_b, g_eq_a, 32);
    memcpy(g_eq_first, g_eq_a, 32);
    memcpy(g_eq_last, g_eq_a, 32);
    g_eq_first[0] ^= 1;
    g_eq_last[31] ^= 1;

    for (int i = 0; i < 32; i++) g_cc_key[i] = (unsigned char)(i * 11 + 1);
    for (int i = 0; i < 12; i++) g_cc_nonce[i] = (unsigned char)(i + 1);
    for (int i = 0; i < 16; i++) g_cc_aad[i] = (unsigned char)(i * 3);
    unsigned char pt[256];
    for (int i = 0; i < 256; i++) pt[i] = (unsigned char)(i ^ 0x5a);
    unsigned char sealed[272];
    cosmic_chacha20_poly1305_encrypt(g_cc_key, g_cc_nonce, g_cc_aad, 16, pt, 256, sealed);
    memcpy(g_cc_ct_first, sealed, 272);
    memcpy(g_cc_ct_last, sealed, 272);
    g_cc_ct_first[256] ^= 1; /* first tag byte */
    g_cc_ct_last[271] ^= 1;  /* last tag byte */

    for (int i = 0; i < 16; i++) g_gcm_key[i] = (unsigned char)(i * 13 + 5);
    memcpy(g_gcm_nonce, g_cc_nonce, 12);
    memcpy(g_gcm_aad, g_cc_aad, 16);
    unsigned char gpt[64], gsealed[80];
    for (int i = 0; i < 64; i++) gpt[i] = (unsigned char)(i * 2 + 1);
    cosmic_aes128_gcm_encrypt(g_gcm_key, g_gcm_nonce, g_gcm_aad, 16, gpt, 64, gsealed);
    memcpy(g_gcm_ct_first, gsealed, 80);
    memcpy(g_gcm_ct_last, gsealed, 80);
    g_gcm_ct_first[64] ^= 1; /* first tag byte */
    g_gcm_ct_last[79] ^= 1;  /* last tag byte */

    for (int i = 0; i < 32; i++) {
        g_x_scalar_a[i] = (unsigned char)(i * 5 + 9);
        g_x_scalar_b[i] = (unsigned char)(i * 3 + 17);
    }
    memset(g_x_point, 0, 32);
    g_x_point[0] = 9;

    printf("{\n  \"threshold\": 4.5,\n  \"tests\": [");
    g_first_entry = 1;
    double ma = 0, mb = 0, t = 0;

    t = welch_t_pair(measure_ct_eq_ab, measure_ct_eq_first, 3000, 200, &ma, &mb);
    emit_result("ct_equal: equal vs first-byte mismatch", t, ma, mb, 3000, "cycles/call");
    t = welch_t_pair(measure_ct_eq_first, measure_ct_eq_last, 3000, 200, &ma, &mb);
    emit_result("ct_equal: first-byte vs last-byte mismatch", t, ma, mb, 3000, "cycles/call");
    t = welch_t_pair(measure_cc_first, measure_cc_last, 400, 4, &ma, &mb);
    emit_result("chacha20_poly1305 decrypt: tag byte 0 vs byte 15 corrupted", t, ma, mb, 400, "cycles/call");
    t = welch_t_pair(measure_gcm_first, measure_gcm_last, 200, 2, &ma, &mb);
    emit_result("aes128_gcm decrypt: tag byte 0 vs byte 15 corrupted", t, ma, mb, 200, "cycles/call");
    t = welch_t_pair(measure_x25519_a, measure_x25519_b, 100, 1, &ma, &mb);
    emit_result("x25519: scalar A vs scalar B", t, ma, mb, 100, "cycles/call");

    printf("\n  ],\n  \"ok\": %s\n}\n", g_failures == 0 ? "true" : "false");
    return g_failures == 0 ? 0 : 1;
}
