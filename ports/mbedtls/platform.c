#include <menios/tls_client.h>
#include <mbedtls/entropy.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/platform_util.h>
#include <psa/crypto.h>
#include "platform.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#define CLOCK_FILE "/tmp/tls-clock"
#define CLOCK_LEASE (24 * 60 * 60)
#define CLOCK_TOLERANCE 60
struct clock_sample {
    time_t utc, monotonic;
    unsigned long long generation;
};

// The kernel reads the launch sample once and withdraws it on VM generation change.
static int read_clock_context(unsigned long long *generation, long long *boot_utc) {
    FILE *file = fopen("/proc/tls_clock", "r");
    if (!file) return -1;
    char line[48];
    int ok = fgets(line, sizeof(line), file) && sscanf(line, "%llu %lld", generation, boot_utc) == 2;
    fclose(file);
    return ok ? 0 : -1;
}

static int plausible(time_t utc) {
    return utc >= 946684800 && utc <= 253402300799LL;
}

static int agrees(time_t rtc, time_t utc) {
    return plausible(rtc) && rtc >= utc - CLOCK_TOLERANCE && rtc <= utc + CLOCK_TOLERANCE;
}

static int clock_on_tmpfs(void) {
    FILE *mounts = fopen("/proc/mounts", "r");
    if (!mounts) return 0;
    char line[512];
    const char prefix[] = "tmpfs /tmp tmpfs ";
    int found = 0;
    while (fgets(line, sizeof(line), mounts)) {
        if (!strncmp(line, prefix, sizeof(prefix) - 1)) { found = 1; break; }
    }
    fclose(mounts);
    return found;
}

static int save_time(time_t utc, unsigned long long generation) {
    struct timespec mono;
    if (!clock_on_tmpfs() || !plausible(utc) || !agrees(time(NULL), utc) ||
        clock_gettime(CLOCK_MONOTONIC, &mono) < 0) {
        errno = ENODATA;
        return -1;
    }
    struct clock_sample sample = {utc, mono.tv_sec, generation};
    int fd = open(CLOCK_FILE, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) return -1;
    ssize_t n = write(fd, &sample, sizeof(sample));
    int saved = n < 0 ? errno : EIO;
    int result = close(fd);
    if (n == sizeof(sample)) return result;
    errno = saved;
    return -1;
}

int menios_tls_set_time(time_t utc) {
    unsigned long long generation;
    long long boot_utc;
    if (read_clock_context(&generation, &boot_utc) < 0) {
        errno = ENODATA;
        return -1;
    }
    return save_time(utc, generation);
}

int menios_tls_set_boot_time(void) {
    unsigned long long generation;
    long long boot_utc;
    struct timespec mono;
    if (clock_gettime(CLOCK_MONOTONIC, &mono) < 0 || mono.tv_sec > CLOCK_TOLERANCE ||
        read_clock_context(&generation, &boot_utc) < 0 || !boot_utc) {
        errno = ENODATA;
        return -1;
    }
    return save_time(boot_utc, generation);
}

time_t menios_tls_time(time_t *out) {
    struct timespec mono;
    struct clock_sample sample;
    time_t utc = -1;
    int fd = clock_on_tmpfs() ? open(CLOCK_FILE, O_RDONLY) : -1;
    if (fd >= 0) {
        ssize_t n = read(fd, &sample, sizeof(sample));
        close(fd);
        unsigned long long generation;
        long long boot_utc;
        if (n == sizeof(sample) && read_clock_context(&generation, &boot_utc) == 0 &&
            sample.generation == generation && plausible(sample.utc) && sample.monotonic >= 0 &&
            clock_gettime(CLOCK_MONOTONIC, &mono) == 0 && mono.tv_sec >= sample.monotonic) {
            time_t age = mono.tv_sec - sample.monotonic;
            if (age < CLOCK_LEASE && agrees(time(NULL), sample.utc + age))
                utc = sample.utc + age;
        }
    }
    if (out) *out = utc;
    return utc;
}

struct tm *mbedtls_platform_gmtime_r(const time_t *utc, struct tm *result) {
    return plausible(*utc) ? gmtime_r(utc, result) : NULL;
}

mbedtls_ms_time_t mbedtls_ms_time(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int mbedtls_hardware_poll(void *ctx, unsigned char *out, size_t len, size_t *written) {
    (void)ctx;
    *written = 0;
    while (*written < len) {
        ssize_t n = getrandom(out + *written, len - *written, GRND_NONBLOCK);
        if (n <= 0) {
            if (n == 0) errno = EIO;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        *written += (size_t)n;
    }
    return 0;
}

psa_status_t mbedtls_psa_external_get_random(mbedtls_psa_external_random_context_t *ctx,
                                             uint8_t *out, size_t len, size_t *written) {
    return mbedtls_hardware_poll(ctx, out, len, written) == 0 ?
           PSA_SUCCESS : PSA_ERROR_INSUFFICIENT_ENTROPY;
}
