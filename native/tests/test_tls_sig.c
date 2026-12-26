/* v22.3: signature verification unit tests for the built-in TLS 1.3 client.
 * Vectors were produced with Python `cryptography` over the message
 * "cosmic-tls-test-message". */
#include "tls_sig.h"
#include <stdio.h>
#include <string.h>

static int unhex(const char *hex, unsigned char *out, size_t max) {
    size_t n = strlen(hex), o = 0;
    for (size_t i = 0; i + 1 < n && o < max; i += 2) {
        int hi = hex[i], lo = hex[i + 1];
        hi = hi >= 'a' ? hi - 'a' + 10 : hi >= 'A' ? hi - 'A' + 10 : hi - '0';
        lo = lo >= 'a' ? lo - 'a' + 10 : lo >= 'A' ? lo - 'A' + 10 : lo - '0';
        out[o++] = (unsigned char)((hi << 4) | lo);
    }
    return (int)o;
}

static const char *MSG = "cosmic-tls-test-message";

static const char *EC_X = "5bd1e9b141f23fc6f5db65c29458fe9530e1f498335b83f17c0a60778063e216";
static const char *EC_Y = "fc5fbf94aaa7ef05b10ed6ada80702ef4424255fd6e732aa808692de9655cfdc";
static const char *EC_SIG = "3046022100cdb8a9dea586f4b37b4417b291544d1498228242d029e4f4fdf6df3d4c068223022100ac4f9916193efe08674db48db47d05a6e3aff3c35095ac62d7be408a44ccb3e6";

static const char *RSA_N =
    "c3cfb035317a745306f59f2885e212a0c02047bfe525197e4a60d14022857535a2ca6e83d40154e4965119038a5800f28ab89d094e37b6917e87f521ceed902"
    "53c3dd05fb19636cb12c5e1c2388760ce0538b9d2c601c15e22e99de979ade4c9d83d2093ca86debd9c320aa3555d6049d381ecaab56a8a412c799901ffff35"
    "d2a9c8e9d6b6bb612d224bedd47d45aac223b22938c0d5a2274ee45965bfc13aeabc5b25d33a090dc5de0d1ba5803610ba62f6246f838b2ce5da9e2e39ae01c2"
    "82bc1d0c948d13ecb661380264061ef1f397abb7c045ae6d54df80baeb7925654f60b3881631d3143dddcb2c2dd2e6baa3925cfd8903e545e62cb5139a94d59605";
static const char *RSA_E = "010001";
static const char *RSA_PKCS1 =
    "be19c6e0439579c4445913af7a4e880e151a2515c4469a0ea7548b344e91e013d7a840286962e01923ef87622f2e0cabb675b587b8eb4aa3a3ff7e7661d2d53a"
    "a194caf8d06cf52c948f3792b2415a13220ad5822f2d0e018cb10ceade2ea41f1eaaabaeadec6f41dc11bbda068bdcedee9aa3338eec5619f1aea5413ee20d5e8"
    "7bb05039284319c1a520e5def1355c71ab07a0573f9583150fc91dbc6a4b65f7cad2de4f7d26382521b8ca3bc45a34c8c8f3ffa2f962d60f9cd2c66f5d6480c9"
    "11466217444625b2417f18e547ed3636dc71eb3067b93d9b4ba71d6a844d9e54863996523635a25f72619563165ca6102a98785904fa0e14611676fab3bf48b";
static const char *RSA_PSS =
    "41dd931f8bb1cf1f60efd259f7dda468a4e8c33db422ba9043a8cd9c8df8b870238f41229c62c8a03b1ac111bc756736032d61db0fad39f99fec245aaf689be4"
    "83882cce05d14d2b25392910fa5bbcac6962e41589f48d0ac2a3daa1f41bccd2ee4f0d8366132b6ded22289a3d7c956468803baa94d0f61d3baec5b2b9be7617"
    "580af74d4a4b2fab96bb4f9838575e269b96393d48159b3253f398960b6a9b844774b746470677aa600210a5859e3109aaa83d8215cb9bb4d20a3c9999165d1af"
    "56ed69ee6fe52d7a12f2b8c7dc65caaefde8708e41dc192efc0184ede120c212883d81aafb81b4c8e6783b0ffa4a77862451fc019f16875536b3b4430a05b93";

static int fails = 0;

static void check(const char *name, int got, int want) {
    if (got != want) {
        printf("FAIL %s: got %d want %d\n", name, got, want);
        fails++;
    }
}

int main(void) {
    unsigned char x[32], y[32], sig[512], n[256], e[8];
    unhex(EC_X, x, sizeof(x));
    unhex(EC_Y, y, sizeof(y));
    unsigned char pub[64];
    memcpy(pub, x, 32);
    memcpy(pub, x, 32);
    memcpy(pub + 32, y, 32);
    size_t siglen = (size_t)unhex(EC_SIG, sig, sizeof(sig));
    check("ecdsa p256 accept", cosmic_tls_ecdsa_p256_verify(pub, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 1);
    /* flip one signature byte and one message byte: must reject */
    sig[10] ^= 0x01;
    check("ecdsa p256 rejects flipped sig", cosmic_tls_ecdsa_p256_verify(pub, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 0);
    sig[10] ^= 0x01;
    check("ecdsa p256 rejects other message", cosmic_tls_ecdsa_p256_verify(pub, (const unsigned char *)"nope", 4, sig, siglen), 0);
    pub[0] ^= 0x40;
    check("ecdsa p256 rejects other key", cosmic_tls_ecdsa_p256_verify(pub, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 0);

    size_t nlen = (size_t)unhex(RSA_N, n, sizeof(n));
    size_t elen = (size_t)unhex(RSA_E, e, sizeof(e));
    siglen = (size_t)unhex(RSA_PKCS1, sig, sizeof(sig));
    check("rsa pkcs1 accept", cosmic_tls_rsa_pkcs1_sha256_verify(n, nlen, e, elen, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 1);
    sig[5] ^= 0x02;
    check("rsa pkcs1 rejects flipped sig", cosmic_tls_rsa_pkcs1_sha256_verify(n, nlen, e, elen, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 0);
    sig[5] ^= 0x02;
    check("rsa pkcs1 rejects other message", cosmic_tls_rsa_pkcs1_sha256_verify(n, nlen, e, elen, (const unsigned char *)"other", 5, sig, siglen), 0);

    siglen = (size_t)unhex(RSA_PSS, sig, sizeof(sig));
    check("rsa pss accept", cosmic_tls_rsa_pss_sha256_verify(n, nlen, e, elen, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 1);
    sig[9] ^= 0x80;
    check("rsa pss rejects flipped sig", cosmic_tls_rsa_pss_sha256_verify(n, nlen, e, elen, (const unsigned char *)MSG, strlen(MSG), sig, siglen), 0);
    sig[9] ^= 0x80;
    check("rsa pss rejects other message", cosmic_tls_rsa_pss_sha256_verify(n, nlen, e, elen, (const unsigned char *)"other", 5, sig, siglen), 0);

    if (!fails) printf("tls_sig tests passed\n");
    return fails ? 1 : 0;
}
