/* OS-backed CSPRNG (v13): BCryptGenRandom / RtlGenRandom on Windows,
 * getrandom(2) with /dev/urandom fallback elsewhere. */
#include "crypto.h"
#include <errno.h>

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
    return os_random_bytes((unsigned char *)buf, n);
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
