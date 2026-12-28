/* Cosmic ASM v13 (Lynx) — cryptography self-tests (standard vectors). */
#include "crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void test_ct(void) {
    unsigned char a[5] = {1, 2, 3, 4, 5}, b[5] = {1, 2, 3, 4, 5};
    CHECK(cosmic_ct_equal(a, b, 5) == 1);
    CHECK(cosmic_ct_equal(a, b, 0) == 1);
    b[0] ^= 1;
    CHECK(cosmic_ct_equal(a, b, 5) == 0);
    b[0] ^= 1;
    b[4] ^= 0x80;
    CHECK(cosmic_ct_equal(a, b, 5) == 0);
    CHECK(cosmic_ct_equal_bytes(a, 5, b, 5) == 0);
    CHECK(cosmic_ct_equal_bytes(a, 5, a, 5) == 1);
    CHECK(cosmic_ct_equal_bytes(a, 5, a, 4) == 0);

    CHECK(cosmic_ct_compare(a, a, 5) == 0);
    CHECK(cosmic_ct_compare(a, b, 5) < 0);
    CHECK(cosmic_ct_compare(b, a, 5) > 0);
    unsigned char c[3] = {'a', 'b', 'c'}, d[3] = {'a', 'b', 'd'};
    CHECK(cosmic_ct_compare(c, d, 3) == -1);
    CHECK(cosmic_ct_compare(d, c, 3) == 1);
    CHECK(cosmic_ct_compare(c, c, 3) == 0);

    CHECK(cosmic_ct_select(0, 10, 20) == 20);
    CHECK(cosmic_ct_select(1, 10, 20) == 10);
    CHECK(cosmic_ct_select(7, 10, 20) == 10);
    CHECK(cosmic_ct_select(-5, -1, -2) == -1);
    CHECK(cosmic_ct_select(0, -1, -2) == -2);
    CHECK(cosmic_ct_select(1234567890123LL, 111, 222) == 111);

    unsigned char z[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    cosmic_secure_zero(z, 8);
    int all_zero = 1;
    for (int i = 0; i < 8; i++) if (z[i] != 0) all_zero = 0;
    CHECK(all_zero);
}

static void test_rng(void) {
    unsigned char r1[32], r2[32];
    CHECK(cosmic_random_bytes(r1, 32) == 0);
    CHECK(cosmic_random_bytes(r2, 32) == 0);
    CHECK(memcmp(r1, r2, 32) != 0);
    int all_zero = 1;
    for (int i = 0; i < 32; i++) if (r1[i] != 0) all_zero = 0;
    CHECK(!all_zero);
    CHECK(cosmic_random_bytes(r1, 0) == 0);

    for (int i = 0; i < 2000; i++) {
        uint64_t v = 99;
        CHECK(cosmic_random_uniform(7, &v) == 0 && v < 7);
    }
    for (int i = 0; i < 100; i++) {
        uint64_t v = 99;
        CHECK(cosmic_random_uniform(1, &v) == 0 && v == 0);
    }
    uint64_t big = 0;
    CHECK(cosmic_random_uniform(UINT64_MAX, &big) == 0);
    CHECK(cosmic_random_uniform(0, &big) == -1);
}

static size_t unhex(const char *hex, unsigned char *out) {
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned int v = 0;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return 0;
        out[i] = (unsigned char)v;
    }
    return n;
}

static void expect_hex(const char *name, const unsigned char *got, size_t len, const char *expected) {
    static const char hx[] = "0123456789abcdef";
    char buf[1024];
    if (len * 2 + 1 > sizeof buf) { fprintf(stderr, "FAIL %s: oversized output\n", name); failures++; return; }
    for (size_t i = 0; i < len; i++) {
        buf[2 * i] = hx[got[i] >> 4];
        buf[2 * i + 1] = hx[got[i] & 15];
    }
    buf[2 * len] = 0;
    if (strcmp(buf, expected) != 0) {
        fprintf(stderr, "FAIL %s:\n  got      %s\n  expected %s\n", name, buf, expected);
        failures++;
    }
}

static void test_hashes(void) {
    unsigned char h32[32], h64[64];
    cosmic_sha256("abc", 3, h32);
    expect_hex("sha256(abc)", h32, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    cosmic_sha256("", 0, h32);
    expect_hex("sha256(empty)", h32, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    unsigned char *big = (unsigned char *)malloc(1000000);
    CHECK(big != NULL);
    if (big) {
        memset(big, 'a', 1000000);
        cosmic_sha256(big, 1000000, h32);
        expect_hex("sha256(1M a)", h32, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        free(big);
    }

    cosmic_sha512("", 0, h64);
    expect_hex("sha512(empty)", h64, 64,
        "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    cosmic_sha512("abc", 3, h64);
    expect_hex("sha512(abc)", h64, 64,
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    const char *s112 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    cosmic_sha512(s112, 112, h64);
    expect_hex("sha512(112 bytes)", h64, 64,
        "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");

    cosmic_sha3_256("", 0, h32);
    expect_hex("sha3_256(empty)", h32, 32, "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a");
    cosmic_sha3_256("abc", 3, h32);
    expect_hex("sha3_256(abc)", h32, 32, "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
    cosmic_sha3_256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h32);
    expect_hex("sha3_256(56 bytes)", h32, 32, "41c0dba2a9d6240849100376a8235e2c82e1b9998a999e21db32dd97496d3376");
    unsigned char *million = (unsigned char *)malloc(1000000);
    CHECK(million != NULL);
    if (million) {
        memset(million, 'a', 1000000);
        cosmic_sha3_256(million, 1000000, h32);
        expect_hex("sha3_256(1M a)", h32, 32, "5c8875ae474a3634ba4fd55ec85bffd661f32aca75c6d699d0cdcb6c115891c1");
        free(million);
    }
}

static void test_mac_kdf(void) {
    unsigned char key[131], data[80], out[64];
    for (int i = 0; i < 131; i++) key[i] = 0xaa;
    for (int i = 0; i < 80; i++) data[i] = 0xdd;

    unsigned char k0b[20];
    memset(k0b, 0x0b, sizeof k0b);
    cosmic_hmac_sha256(k0b, 20, (const unsigned char *)"Hi There", 8, out);
    expect_hex("hmac rfc4231-1", out, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    cosmic_hmac_sha256((const unsigned char *)"Jefe", 4, (const unsigned char *)"what do ya want for nothing?", 28, out);
    expect_hex("hmac rfc4231-2", out, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    cosmic_hmac_sha256(key, 20, data, 50, out);
    expect_hex("hmac rfc4231-3", out, 32, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    cosmic_hmac_sha256(key, 131, (const unsigned char *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, out);
    expect_hex("hmac rfc4231-6", out, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    unsigned char ikm[22], salt[13], info[10];
    memset(ikm, 0x0b, sizeof ikm);
    for (int i = 0; i < 13; i++) salt[i] = (unsigned char)i;
    for (int i = 0; i < 10; i++) info[i] = (unsigned char)(0xf0 + i);
    CHECK(cosmic_hkdf_sha256(ikm, 22, salt, 13, info, 10, out, 42) == 0);
    expect_hex("hkdf rfc5869-1", out, 42,
        "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    CHECK(cosmic_hkdf_sha256(ikm, 22, NULL, 0, NULL, 0, out, 42) == 0);
    expect_hex("hkdf rfc5869-3", out, 42,
        "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
    CHECK(cosmic_hkdf_sha256(ikm, 22, NULL, 0, NULL, 0, out, 255 * 32 + 1) == -1);

    cosmic_pbkdf2_sha256((const unsigned char *)"password", 8, (const unsigned char *)"salt", 4, 1, out, 32);
    expect_hex("pbkdf2 c=1", out, 32, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    cosmic_pbkdf2_sha256((const unsigned char *)"password", 8, (const unsigned char *)"salt", 4, 2, out, 32);
    expect_hex("pbkdf2 c=2", out, 32, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    cosmic_pbkdf2_sha256((const unsigned char *)"password", 8, (const unsigned char *)"salt", 4, 4096, out, 32);
    expect_hex("pbkdf2 c=4096", out, 32, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    cosmic_pbkdf2_sha256((const unsigned char *)"passwd", 6, (const unsigned char *)"salt", 4, 1, out, 64);
    expect_hex("pbkdf2 rfc7914", out, 64,
        "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");

    unsigned char tag[32];
    cosmic_hmac_sha256(k0b, 20, (const unsigned char *)"Hi There", 8, tag);
    unsigned char wrong[32];
    memcpy(wrong, tag, 32);
    wrong[31] ^= 1;
    CHECK(cosmic_ct_equal(tag, tag, 32) == 1);
    CHECK(cosmic_ct_equal(tag, wrong, 32) == 0);
}

static void test_aead(void) {
    unsigned char key[32], nonce[24], aad[20], ct[256], out[256], expect[256];

    /* ---- ChaCha20-Poly1305 (RFC 8439 §2.8.2) ---- */
    unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key);
    unhex("070000004041424344454647", nonce);
    unhex("50515253c0c1c2c3c4c5c6c7", aad);
    const char *msg = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    size_t mlen = strlen(msg);
    const char *cc_expected =
        "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b6116"
        "1ae10b594f09e26a7e902ecbd0600691";
    CHECK(cosmic_chacha20_poly1305_encrypt(key, nonce, aad, 12, (const unsigned char *)msg, mlen, ct) == 0);
    expect_hex("chacha20-poly1305 ct||tag", ct, mlen + 16, cc_expected);
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen + 16, out) == 0);
    CHECK(memcmp(out, msg, mlen) == 0);
    ct[0] ^= 1;
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen + 16, out) == -1);
    ct[0] ^= 1;
    ct[mlen + 15] ^= 0x80;
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen + 16, out) == -1);
    ct[mlen + 15] ^= 0x80;
    aad[0] ^= 1;
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen + 16, out) == -1);
    aad[0] ^= 1;
    key[31] ^= 1;
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen + 16, out) == -1);
    key[31] ^= 1;
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, 15, out) == -1);

    /* empty plaintext + empty AAD (vector from a reference implementation) */
    unsigned char empty_ct[16];
    CHECK(cosmic_chacha20_poly1305_encrypt(key, nonce, NULL, 0, NULL, 0, empty_ct) == 0);
    expect_hex("chacha20-poly1305 empty", empty_ct, 16, "a0784d7a4716f3feb4f64e7f4b39bf04");
    CHECK(cosmic_chacha20_poly1305_decrypt(key, nonce, NULL, 0, empty_ct, 16, out) == 0);

    /* ---- XChaCha20-Poly1305 ---- */
    unhex("404142434445464748494a4b4c4d4e4f5051525354555657", nonce);
    const char *xmsg = "XChaCha20-Poly1305 test message!";
    size_t xlen = strlen(xmsg);
    CHECK(cosmic_xchacha20_poly1305_encrypt(key, nonce, aad, 12, (const unsigned char *)xmsg, xlen, ct) == 0);
    expect_hex("xchacha20-poly1305 ct||tag", ct, xlen + 16,
        "a94f1b9518989568cb3f27bc9ad7ac660272521a6037e8cca7df867f233268e9"
        "7107ae3e179a2f066a4d63575e3fc1d1");
    CHECK(cosmic_xchacha20_poly1305_decrypt(key, nonce, aad, 12, ct, xlen + 16, out) == 0);
    CHECK(memcmp(out, xmsg, xlen) == 0);
    ct[xlen + 16 - 1] ^= 1;
    CHECK(cosmic_xchacha20_poly1305_decrypt(key, nonce, aad, 12, ct, xlen + 16, out) == -1);

    /* ---- AES-128-GCM (NIST GCM test case 4) ---- */
    unhex("feffe9928665731c6d6a8f9467308308", key);
    unhex("cafebabefacedbaddecaf888", nonce);
    unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad);
    unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", out);
    size_t p60 = 60;
    CHECK(cosmic_aes128_gcm_encrypt(key, nonce, aad, 20, out, p60, ct) == 0);
    expect_hex("aes128-gcm ct||tag", ct, p60 + 16,
        "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
        "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091"
        "5bc94fbc3221a5db94fae95ae7121a47");
    CHECK(cosmic_aes128_gcm_decrypt(key, nonce, aad, 20, ct, p60 + 16, expect) == 0);
    CHECK(memcmp(expect, out, p60) == 0);
    expect[3] ^= 4;
    CHECK(cosmic_aes128_gcm_decrypt(key, nonce, aad, 20, expect, p60 + 16, out) == -1);
    expect[3] ^= 4;
    ct[p60 + 8] ^= 1;
    CHECK(cosmic_aes128_gcm_decrypt(key, nonce, aad, 20, ct, p60 + 16, out) == -1);
    ct[p60 + 8] ^= 1;

    /* empty plaintext / empty AAD */
    CHECK(cosmic_aes128_gcm_encrypt(key, nonce, NULL, 0, NULL, 0, ct) == 0);
    expect_hex("aes128-gcm empty", ct, 16, "3247184b3c4f69a44dbcd22887bbb418");
    CHECK(cosmic_aes128_gcm_decrypt(key, nonce, NULL, 0, ct, 16, out) == 0);

    /* ---- AES-256-GCM (NIST GCM test case 15) ---- */
    unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", key);
    unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", out);
    CHECK(cosmic_aes256_gcm_encrypt(key, nonce, aad, 20, out, p60, ct) == 0);
    expect_hex("aes256-gcm ct||tag", ct, p60 + 16,
        "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1a"
        "a8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662"
        "76fc6ece0f4e1768cddf8853bb2d551b");
    CHECK(cosmic_aes256_gcm_decrypt(key, nonce, aad, 20, ct, p60 + 16, expect) == 0);
    CHECK(memcmp(expect, out, p60) == 0);
    ct[0] ^= 0x20;
    CHECK(cosmic_aes256_gcm_decrypt(key, nonce, aad, 20, ct, p60 + 16, out) == -1);
    ct[0] ^= 0x20;
    CHECK(cosmic_aes256_gcm_decrypt(key, nonce, aad, 20, ct, p60 - 1, out) == -1);
}

static void test_curve(void) {
    unsigned char scalar[32], point[32], out[32], expect[32];

    /* RFC 7748 §6.1 X25519 vectors */
    unhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", scalar);
    unhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", point);
    CHECK(cosmic_x25519(scalar, point, out) == 0);
    expect_hex("x25519 rfc7748-1", out, 32,
        "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");

    unhex("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d", scalar);
    unhex("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493", point);
    CHECK(cosmic_x25519(scalar, point, out) == 0);
    expect_hex("x25519 rfc7748-2", out, 32,
        "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957");

    memset(scalar, 0, 32);
    scalar[0] = 9;
    cosmic_x25519_base(scalar, out);
    expect_hex("x25519 base iter-1", out, 32,
        "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079");

    /* Diffie-Hellman (RFC 7748 §6.1) */
    unsigned char alice_priv[32], alice_pub[32], bob_priv[32], bob_pub[32], s1[32], s2[32];
    unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", alice_priv);
    unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bob_priv);
    cosmic_x25519_base(alice_priv, alice_pub);
    cosmic_x25519_base(bob_priv, bob_pub);
    expect_hex("x25519 alice pub", alice_pub, 32, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    expect_hex("x25519 bob pub", bob_pub, 32, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    cosmic_x25519(alice_priv, bob_pub, s1);
    cosmic_x25519(bob_priv, alice_pub, s2);
    expect_hex("x25519 shared", s1, 32, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    CHECK(memcmp(s1, s2, 32) == 0);

    /* RFC 8032 §7.1 Ed25519 TEST 1 (empty message) */
    unsigned char seed[32], pub[32], sig[64];
    unhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed);
    cosmic_ed25519_public(seed, pub);
    expect_hex("ed25519 pub 1", pub, 32, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    cosmic_ed25519_sign(seed, NULL, 0, sig);
    expect_hex("ed25519 sig 1", sig, 64,
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    CHECK(cosmic_ed25519_verify(pub, NULL, 0, sig) == 1);

    /* TEST 2 (0x72) */
    unhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed);
    cosmic_ed25519_public(seed, pub);
    expect_hex("ed25519 pub 2", pub, 32, "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
    unsigned char msg2[1] = {0x72};
    cosmic_ed25519_sign(seed, msg2, 1, sig);
    expect_hex("ed25519 sig 2", sig, 64,
        "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
        "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
    CHECK(cosmic_ed25519_verify(pub, msg2, 1, sig) == 1);
    msg2[0] ^= 1;
    CHECK(cosmic_ed25519_verify(pub, msg2, 1, sig) == 0);
    msg2[0] ^= 1;
    sig[0] ^= 1;
    CHECK(cosmic_ed25519_verify(pub, msg2, 1, sig) == 0);
    sig[0] ^= 1;
    pub[0] ^= 1;
    CHECK(cosmic_ed25519_verify(pub, msg2, 1, sig) == 0);
    pub[0] ^= 1;
    /* non-canonical S (S = all 0xff) must be rejected */
    memset(sig + 32, 0xff, 32);
    CHECK(cosmic_ed25519_verify(pub, msg2, 1, sig) == 0);

    /* TEST 3 (0xaf 0x82) */
    unhex("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", seed);
    cosmic_ed25519_public(seed, pub);
    expect_hex("ed25519 pub 3", pub, 32, "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025");
    unsigned char msg3[2] = {0xaf, 0x82};
    cosmic_ed25519_sign(seed, msg3, 2, sig);
    expect_hex("ed25519 sig 3", sig, 64,
        "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
        "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a");
    CHECK(cosmic_ed25519_verify(pub, msg3, 2, sig) == 1);
}

static void test_scrypt(void) {
    unsigned char out[64];
    CHECK(cosmic_scrypt((const unsigned char *)"", 0, (const unsigned char *)"", 0, 16, 1, 1, out, 64) == 0);
    expect_hex("scrypt rfc7914-1", out, 64,
        "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442"
        "fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906");
    CHECK(cosmic_scrypt((const unsigned char *)"password", 8, (const unsigned char *)"NaCl", 4, 1024, 8, 16, out, 64) == 0);
    expect_hex("scrypt rfc7914-2", out, 64,
        "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b373162"
        "2eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640");
    CHECK(cosmic_scrypt((const unsigned char *)"pleaseletmein", 13, (const unsigned char *)"SodiumChloride", 14, 16384, 8, 1, out, 64) == 0);
    expect_hex("scrypt rfc7914-3", out, 64,
        "7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2"
        "d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887");
    /* invalid parameters */
    CHECK(cosmic_scrypt((const unsigned char *)"x", 1, (const unsigned char *)"y", 1, 3, 1, 1, out, 64) == -1);
    CHECK(cosmic_scrypt((const unsigned char *)"x", 1, (const unsigned char *)"y", 1, 1, 1, 1, out, 64) == -1);
    CHECK(cosmic_scrypt((const unsigned char *)"x", 1, (const unsigned char *)"y", 1, 16, 0, 1, out, 64) == -1);
}

static void test_encoding(void) {
    static const char *vec[7] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    static const char *b64[7] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    static const char *b32[7] = {"", "MY======", "MZXQ====", "MZXW6===", "MZXW6YQ=", "MZXW6YTB", "MZXW6YTBOI======"};
    static const char *hx[7] = {"", "66", "666f", "666f6f", "666f6f62", "666f6f6261", "666f6f626172"};
    char enc[128];
    unsigned char dec[64];
    size_t n = 0;
    for (int i = 0; i < 7; i++) {
        size_t len = strlen(vec[i]);
        CHECK(cosmic_base64_encode((const unsigned char *)vec[i], len, 0, 1, enc) == strlen(b64[i]));
        CHECK(strcmp(enc, b64[i]) == 0);
        CHECK(cosmic_base64_decode(enc, strlen(enc), 0, 1, dec, &n) == 0 && n == len && memcmp(dec, vec[i], len) == 0);
        CHECK(cosmic_base32_encode((const unsigned char *)vec[i], len, enc) == strlen(b32[i]));
        CHECK(strcmp(enc, b32[i]) == 0);
        CHECK(cosmic_base32_decode(enc, strlen(enc), dec, &n) == 0 && n == len && memcmp(dec, vec[i], len) == 0);
        CHECK(cosmic_hex_encode((const unsigned char *)vec[i], len, enc) == strlen(hx[i]));
        CHECK(strcmp(enc, hx[i]) == 0);
        CHECK(cosmic_hex_decode(enc, strlen(enc), dec, &n) == 0 && n == len && memcmp(dec, vec[i], len) == 0);
    }
    /* url-safe (no padding) */
    unsigned char raw[3] = {0xfb, 0xff, 0xbf};
    CHECK(cosmic_base64_encode(raw, 3, 1, 0, enc) == 4 && strcmp(enc, "-_-_") == 0);
    CHECK(cosmic_base64_decode("-_-_", 4, 1, 0, dec, &n) == 0 && n == 3 && memcmp(dec, raw, 3) == 0);
    CHECK(cosmic_base64_encode(raw, 3, 0, 1, enc) == 4 && strcmp(enc, "+/+/") == 0);
    /* url-safe unpadded decode of 2-char group */
    CHECK(cosmic_base64_decode("Zg", 2, 1, 0, dec, &n) == 0 && n == 1 && dec[0] == 'f');
    /* invalid inputs */
    CHECK(cosmic_base64_decode("Zg", 2, 0, 1, dec, &n) == -1);      /* standard requires padding */
    CHECK(cosmic_base64_decode("Zg=", 3, 0, 1, dec, &n) == -1);
    CHECK(cosmic_base64_decode("Zh==", 4, 0, 1, dec, &n) == -1);    /* non-canonical tail bits */
    CHECK(cosmic_base64_decode("ZQ=A", 4, 0, 1, dec, &n) == -1);
    CHECK(cosmic_base64_decode("Zm9v!", 5, 0, 1, dec, &n) == -1);
    CHECK(cosmic_base32_decode("MZXW6==A", 8, dec, &n) == -1);
    CHECK(cosmic_base32_decode("MZXW6=", 6, dec, &n) == -1);
    CHECK(cosmic_base32_decode("M=======", 8, dec, &n) == -1);
    CHECK(cosmic_base32_decode("mzxw6ytb", 8, dec, &n) == -1);
    CHECK(cosmic_hex_decode("6", 1, dec, &n) == -1);
    CHECK(cosmic_hex_decode("zz", 2, dec, &n) == -1);
}

/* ---- v23: fast-path parity (AVX2 ChaCha20, AVX2 ct_equal, AES-NI GCM) ---- */
#define V23_QR(a, b, c, d) do { \
    a += b; d ^= a; d = (d << 16) | (d >> 16); \
    c += d; b ^= c; b = (b << 12) | (b >> 20); \
    a += b; d ^= a; d = (d << 8) | (d >> 24); \
    c += d; b ^= c; b = (b << 7) | (b >> 25); \
} while (0)

static uint32_t v23_load32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void test_v23_crypto(void) {
    unsigned char key[32], nonce[12];
    for (int i = 0; i < 32; i++) key[i] = (unsigned char)(i * 7 + 1);
    for (int i = 0; i < 12; i++) nonce[i] = (unsigned char)(i + 3);
    static const size_t lens[] = {0, 1, 63, 64, 65, 114, 255, 256, 511, 512, 513, 700, 1023, 1024, 1025, 1100};
    unsigned char *buf = (unsigned char *)malloc(1200), *ref = (unsigned char *)malloc(1200);
    unsigned char *got = (unsigned char *)malloc(1200);
    for (size_t li = 0; li < sizeof lens / sizeof lens[0]; li++) {
        size_t n = lens[li];
        for (size_t i = 0; i < n; i++) { buf[i] = (unsigned char)(i * 13 + 5); ref[i] = buf[i]; }
        for (size_t off = 0; off < n; off += 64) {
            uint32_t st[16], x[16];
            st[0] = 0x61707865u; st[1] = 0x3320646eu; st[2] = 0x79622d32u; st[3] = 0x6b206574u;
            for (int i = 0; i < 8; i++) st[4 + i] = v23_load32(key + 4 * i);
            st[12] = 1u + (uint32_t)(off / 64);
            for (int i = 0; i < 3; i++) st[13 + i] = v23_load32(nonce + 4 * i);
            memcpy(x, st, sizeof x);
            for (int r = 0; r < 10; r++) {
                V23_QR(x[0], x[4], x[8], x[12]); V23_QR(x[1], x[5], x[9], x[13]);
                V23_QR(x[2], x[6], x[10], x[14]); V23_QR(x[3], x[7], x[11], x[15]);
                V23_QR(x[0], x[5], x[10], x[15]); V23_QR(x[1], x[6], x[11], x[12]);
                V23_QR(x[2], x[7], x[8], x[13]); V23_QR(x[3], x[4], x[9], x[14]);
            }
            for (int i = 0; i < 16; i++) {
                uint32_t w = x[i] + st[i];
                for (int b = 0; b < 4; b++) {
                    size_t p = off + (size_t)i * 4 + (size_t)b;
                    if (p < n) ref[p] ^= (unsigned char)(w >> (8 * b));
                }
            }
        }
        cosmic_chacha20_xor(key, nonce, 1u, buf, got, n);
        CHECK(memcmp(ref, got, n) == 0);
    }
    free(buf); free(ref); free(got);

    unsigned char a[160], b[160];
    for (size_t i = 0; i < 160; i++) a[i] = b[i] = (unsigned char)(i * 29 + 3);
    for (size_t n = 0; n <= 129; n++) {
        CHECK(cosmic_ct_equal(a, b, n) == 1);
        if (n == 0) continue;
        size_t step = n > 40 ? 13 : 1;
        for (size_t k = 0; k < n; k += step) {
            b[k] ^= 0x40;
            CHECK(cosmic_ct_equal(a, b, n) == 0);
            b[k] ^= 0x40;
        }
    }

    unsigned char gkey[32], gnonce[12], aad[20];
    for (int i = 0; i < 32; i++) gkey[i] = (unsigned char)(i * 11 + 7);
    for (int i = 0; i < 12; i++) gnonce[i] = (unsigned char)(i + 9);
    for (int i = 0; i < 20; i++) aad[i] = (unsigned char)(i * 3 + 1);
    static const size_t glens[] = {0, 1, 15, 16, 17, 63, 64, 65, 127, 128, 129, 255, 256, 567, 1000, 4096};
    unsigned char *pt = (unsigned char *)malloc(4112), *c1 = (unsigned char *)malloc(4112);
    unsigned char *c2 = (unsigned char *)malloc(4112), *dec = (unsigned char *)malloc(4112);
    for (size_t li = 0; li < sizeof glens / sizeof glens[0]; li++) {
        size_t n = glens[li];
        size_t aadlen = (li % 3 == 0) ? 0 : (li % 3 == 1) ? 20 : 7;
        for (size_t i = 0; i < n; i++) pt[i] = (unsigned char)(i * 17 + 9);
        for (int kl = 16; kl <= 32; kl += 16) {
            int r1, r2, rd;
#ifdef _WIN32
            _putenv_s("COSMIC_NO_AESNI", "");
            r1 = (kl == 16) ? cosmic_aes128_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c1)
                            : cosmic_aes256_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c1);
            _putenv_s("COSMIC_NO_AESNI", "1");
            r2 = (kl == 16) ? cosmic_aes128_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c2)
                            : cosmic_aes256_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c2);
            _putenv_s("COSMIC_NO_AESNI", "");
            rd = (kl == 16) ? cosmic_aes128_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec)
                            : cosmic_aes256_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec);
#else
            setenv("COSMIC_NO_AESNI", "", 1);
            r1 = (kl == 16) ? cosmic_aes128_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c1)
                            : cosmic_aes256_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c1);
            setenv("COSMIC_NO_AESNI", "1", 1);
            r2 = (kl == 16) ? cosmic_aes128_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c2)
                            : cosmic_aes256_gcm_encrypt(gkey, gnonce, aad, aadlen, pt, n, c2);
            unsetenv("COSMIC_NO_AESNI");
            rd = (kl == 16) ? cosmic_aes128_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec)
                            : cosmic_aes256_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec);
#endif
            CHECK(r1 == 0 && r2 == 0);
            CHECK(memcmp(c1, c2, n + 16) == 0);
            CHECK(rd == 0 && (n == 0 || memcmp(dec, pt, n) == 0));
            if (n > 0) {
                c1[n + 15] ^= 1;
                rd = (kl == 16) ? cosmic_aes128_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec)
                                : cosmic_aes256_gcm_decrypt(gkey, gnonce, aad, aadlen, c1, n + 16, dec);
                CHECK(rd == -1);
                c1[n + 15] ^= 1;
            }
        }
    }
    free(pt); free(c1); free(c2); free(dec);
}

int main(void) {
    test_ct();
    test_rng();
    test_hashes();
    test_mac_kdf();
    test_aead();
    test_curve();
    test_scrypt();
    test_encoding();
    test_v23_crypto();
    if (failures) {
        fprintf(stderr, "test_crypto: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_crypto: ok\n");
    return 0;
}
