#include <menios/tls_trust.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The upstream parser accepts arbitrary text around PEM objects. For the
 * provisioned store, require a complete sequence of certificate blocks. */
static int parse_roots(mbedtls_x509_crt *roots, unsigned char *pem) {
    const char begin[] = "-----BEGIN CERTIFICATE-----";
    const char end[] = "-----END CERTIFICATE-----";
    char *p = (char *)pem;
    for (;;) {
        p += strspn(p, " \t\r\n");
        if (!*p) return roots->raw.p ? 0 : -1;
        if (strncmp(p, begin, sizeof(begin) - 1)) return -1;
        char *next = strstr(p + sizeof(begin) - 1, end);
        if (!next) return -1;
        next += sizeof(end) - 1;
        char saved = *next;
        *next = 0;
        int rc = mbedtls_x509_crt_parse(roots, (unsigned char *)p, (size_t)(next - p) + 1);
        *next = saved;
        if (rc) return -1;
        p = next;
    }
}

int menios_tls_load_ca_file(mbedtls_x509_crt *roots, const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    unsigned char *pem = NULL;
    int error = EINVAL;
    if (fstat(fd, &st) < 0) { error = errno; goto done; }
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 256 * 1024) goto done;
    size_t size = (size_t)st.st_size;
    pem = malloc(size + 1);
    if (!pem) { error = ENOMEM; goto done; }
    for (size_t pos = 0; pos < size; ) {
        ssize_t n = read(fd, pem + pos, size - pos);
        if (n <= 0) { error = n < 0 ? errno : EIO; goto done; }
        pos += (size_t)n;
    }
    pem[size] = 0;
    if (!memchr(pem, 0, size) && parse_roots(roots, pem) == 0)
        error = 0;
done:
    free(pem);
    close(fd);
    if (error) { errno = error; return -1; }
    return 0;
}
