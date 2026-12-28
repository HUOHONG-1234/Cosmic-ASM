/* OS-backed CSPRNG (v13): BCryptGenRandom / RtlGenRandom on Windows,
 * getrandom(2) with /dev/urandom fallback elsewhere.
 * v23: CosmicCPUv2b adds RDSEED/RDRAND: hardware entropy is XOR-mixed into
 * every OS result and is the fallback source if the OS CSPRNG fails. */
#include "crypto.h"
#include "../arch/cpu.h"
#include <errno.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#define COSMIC_RNG_X86_64 1
#include <immintrin.h>
#if defined(__GNUC__) || defined(__clang__)
#define RNG_TARGET(x) __attribute__((target(x)))
#else
#define RNG_TARGET(x)
#endif
RNG_TARGET("rdseed") static int hw_rdseed64(uint64_t *out) {
    unsigned long long v = 0;
#if defined(__GNUC__) || defined(__clang__)
    unsigned char ok = __builtin_ia32_rdseed_di_step(&v);
#else
    unsigned char ok = _rdseed64_step(&v);
#endif
    if (!ok) return 0;
    *out = (uint64_t)v;
    return 1;
}
RNG_TARGET("rdrnd") static int hw_rdrand64(uint64_t *out) {
    unsigned long long v = 0;
#if defined(__GNUC__) || defined(__clang__)
    unsigned char ok = __builtin_ia32_rdrand64_step(&v);
#else
    unsigned char ok = _rdrand64_step(&v);
#endif
    if (!ok) return 0;
    *out = (uint64_t)v;
    return 1;
}
static int hw_random_bytes(unsigned char *buf, size_t n) {
    unsigned caps = cosmic_cpu_detect()->caps;
    int use_seed = (caps & CPU_CAP_RDSEED) != 0;
    int use_rand = (caps & CPU_CAP_RDRAND) != 0;
    if (!use_seed && !use_rand) return -1;
    size_t i = 0;
    while (i < n) {
        uint64_t v = 0;
        int ok = 0;
        for (int tries = 0; tries < 64 && !ok; tries++) {
            if (use_seed && hw_rdseed64(&v)) ok = 1;
            else if (use_rand && hw_rdrand64(&v)) ok = 1;
        }
        if (!ok) return -1;
        size_t take = n - i < sizeof v ? n - i : sizeof v;
        memcpy(buf + i, &v, take);
        i += take;
    }
    return 0;
}
#else
static int hw_random_bytes(unsigned char *buf, size_t n) { (void)buf; (void)n; return -1; }
#endif

#ifdef _WIN32
#include <windows.h>

typedef LONG NTSTATUS;
typedef NTSTATUS(WINAPI *BCryptGenRandomFn)(void *hAlgorithm, unsigned char *pbBuffer,
                                            ULONG cbBuffer, ULONG dwFlags);
typedef unsigned char(WINAPI *RtlGenRandomFn)(void *buffer, ULONG length);
#define COSMIC_BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002u

static int os_random_bytes(unsigned char *buf, size_t n) {
    static int probed = 0;
    static BCryptGenRandomFn bcrypt_fn = NULL;
    static RtlGenRandomFn rtl_fn = NULL;
    if (!probed) {
        probed = 1;
        HMODULE bcrypt = LoadLibraryA("bcrypt.dll");
        if (bcrypt) {
            union { FARPROC p; BCryptGenRandomFn f; } u;
            u.p = GetProcAddress(bcrypt, "BCryptGenRandom");
            bcrypt_fn = u.f;
        }
        if (!bcrypt_fn) {
            HMODULE advapi = LoadLibraryA("advapi32.dll");
            if (advapi) {
                union { FARPROC p; RtlGenRandomFn f; } u;
                u.p = GetProcAddress(advapi, "SystemFunction036");
                rtl_fn = u.f;
            }
        }
    }
    if (!bcrypt_fn && !rtl_fn) return -1;
    while (n > 0) {
        ULONG chunk = n > 0x7FFFFFFFu ? 0x7FFFFFFFu : (ULONG)n;
        if (bcrypt_fn) {
            if (bcrypt_fn(NULL, buf, chunk, COSMIC_BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return -1;
        } else {
            if (!rtl_fn(buf, chunk)) return -1;
        }
        buf += chunk;
        n -= chunk;
    }
    return 0;
}
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif

static int os_random_bytes(unsigned char *buf, size_t n) {
    size_t done = 0;
#if defined(__linux__)
    while (done < n) {
        ssize_t r = getrandom(buf + done, n - done, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        done += (size_t)r;
    }
    if (done == n) return 0;
#endif
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    while (done < n) {
        ssize_t r = read(fd, buf + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) {
            close(fd);
            return -1;
        }
        done += (size_t)r;
    }
    close(fd);
    return 0;
}
#endif

int cosmic_random_bytes(void *buf, size_t n) {
    if (n == 0) return 0;
    unsigned char *p = (unsigned char *)buf;
    if (os_random_bytes(p, n) == 0) {
        unsigned char mix[32];
        if (hw_random_bytes(mix, sizeof mix) == 0) {
            for (size_t i = 0; i < n; i++) p[i] ^= mix[i & 31u];
        }
        return 0;
    }
    return hw_random_bytes(p, n);
}

int cosmic_random_uniform(uint64_t bound, uint64_t *out) {
    if (!out || bound == 0) return -1;
    if (bound == 1) {
        *out = 0;
        return 0;
    }
    uint64_t reject_below = (0u - bound) % bound;
    for (;;) {
        uint64_t r = 0;
        if (cosmic_random_bytes(&r, sizeof r) != 0) return -1;
        if (r >= reject_below) {
            *out = r % bound;
            return 0;
        }
    }
}
