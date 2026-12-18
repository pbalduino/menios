#include <menios/tls_client.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include "platform.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

struct menios_tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt roots;
    int fd, timeout_ms, error, peer_closed, sent_close;
};

static int fail(int error) {
    errno = error;
    return -1;
}

static int valid_hostname(const char *name) {
    struct in_addr ip;
    if (!name || !*name || strnlen(name, 254) > 253 || inet_pton(AF_INET, name, &ip) == 1)
        return 0;
    unsigned label = 0;
    for (const char *p = name; ; ++p) {
        if (*p == '.' || !*p) {
            if (!label || p[-1] == '-') return 0;
            if (!*p) return 1;
            label = 0;
        } else {
            if (!( (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                   (*p >= '0' && *p <= '9') || (*p == '-' && label))) return 0;
            if (++label > 63) return 0;
        }
    }
}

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

static int load_roots(mbedtls_x509_crt *roots) {
    int fd = open("/etc/tls-ca.pem", O_RDONLY);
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
    return error ? fail(error) : 0;
}

static int random_bytes(void *ctx, unsigned char *buf, size_t len) {
    menios_tls *client = ctx;
    size_t written;
    int rc = mbedtls_hardware_poll(NULL, buf, len, &written);
    if (rc) client->error = errno ? errno : EIO;
    return rc;
}

static int transport_result(menios_tls *c, ssize_t n, int want) {
    if (n > 0) return (int)n;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return want;
    c->error = n < 0 ? errno : EPROTO;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int transmit(void *ctx, const unsigned char *buf, size_t len) {
    menios_tls *c = ctx;
    return transport_result(c, send(c->fd, buf, len, MSG_DONTWAIT | MSG_NOSIGNAL),
                            MBEDTLS_ERR_SSL_WANT_WRITE);
}

static int receive(void *ctx, unsigned char *buf, size_t len) {
    menios_tls *c = ctx;
    return transport_result(c, recv(c->fd, buf, len, MSG_DONTWAIT), MBEDTLS_ERR_SSL_WANT_READ);
}

enum operation { HANDSHAKE, READ, WRITE, SHUTDOWN };

static int exchange(menios_tls *c, enum operation op, void *buf, size_t len) {
    long long start = mbedtls_ms_time();
    if (start < 0) return fail(c->error = EIO);
    long long deadline = start + c->timeout_ms;
    for (;;) {
        int rc;
        switch (op) {
        case READ: rc = mbedtls_ssl_read(&c->ssl, buf, len); break;
        case WRITE: rc = mbedtls_ssl_write(&c->ssl, buf, len); break;
        case SHUTDOWN: rc = mbedtls_ssl_close_notify(&c->ssl); break;
        default: rc = mbedtls_ssl_handshake(&c->ssl); break;
        }
        long long now = mbedtls_ms_time();
        if (now < start) return fail(c->error = EIO);
        if (now >= deadline) return fail(c->error = ETIMEDOUT);
        if (c->error) return fail(c->error);
        if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY && op == READ) {
            c->peer_closed = 1;
            return 0;
        }
        if (rc >= 0 && (op != READ || rc > 0)) return rc;
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE)
            return fail(c->error = rc == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ? EACCES : EPROTO);
        struct pollfd pfd = {c->fd, rc == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT, 0};
        int ready = poll(&pfd, 1, (int)(deadline - now));
        if (ready <= 0) return fail(c->error = ready < 0 ? errno : ETIMEDOUT);
    }
}

void menios_tls_free(menios_tls *c) {
    if (!c) return;
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_x509_crt_free(&c->roots);
    free(c);
}

int menios_tls_open(int fd, const char *hostname, int timeout_ms, menios_tls **out) {
    if (!out) return fail(EINVAL);
    *out = NULL;
    if (fd < 0 || !valid_hostname(hostname) || timeout_ms <= 0) return fail(EINVAL);
    if (menios_tls_time(NULL) < 0) return fail(ENODATA);
    menios_tls *c = calloc(1, sizeof(*c));
    if (!c) return fail(ENOMEM);
    c->fd = fd;
    c->timeout_ms = timeout_ms;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->roots);
    int error = ENOMEM;
    unsigned char probe;
    if (random_bytes(c, &probe, 1)) { error = c->error; goto failed; }
    if (load_roots(&c->roots) < 0) { error = errno; goto failed; }
    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))
        goto failed;
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->roots, NULL);
    mbedtls_ssl_conf_rng(&c->conf, random_bytes, c);
    if (mbedtls_ssl_setup(&c->ssl, &c->conf) || mbedtls_ssl_set_hostname(&c->ssl, hostname))
        goto failed;
    mbedtls_ssl_set_bio(&c->ssl, c, transmit, receive, NULL);
    if (exchange(c, HANDSHAKE, NULL, 0) < 0) { error = errno; goto failed; }
    if (mbedtls_ssl_get_verify_result(&c->ssl)) { error = EACCES; goto failed; }
    if (menios_tls_time(NULL) < 0) { error = ENODATA; goto failed; }
    *out = c;
    return 0;
failed:
    menios_tls_free(c);
    return fail(error);
}

ssize_t menios_tls_read(menios_tls *c, void *buf, size_t len) {
    if (!c || (!buf && len)) return fail(EINVAL);
    if (c->error) return fail(c->error);
    if (!len || c->peer_closed) return 0;
    return exchange(c, READ, buf, len);
}

ssize_t menios_tls_write(menios_tls *c, const void *buf, size_t len) {
    if (!c || (!buf && len)) return fail(EINVAL);
    if (c->error) return fail(c->error);
    if (c->sent_close || c->peer_closed) return fail(EPIPE);
    if (!len) return 0;
    int limit = mbedtls_ssl_get_max_out_record_payload(&c->ssl);
    if (limit <= 0) return fail(c->error = EPROTO);
    return exchange(c, WRITE, (void *)buf, len < (size_t)limit ? len : (size_t)limit);
}

int menios_tls_shutdown(menios_tls *c) {
    if (!c) return fail(EINVAL);
    if (c->error) return fail(c->error);
    if (c->sent_close) return 0;
    if (exchange(c, SHUTDOWN, NULL, 0) < 0) return -1;
    c->sent_close = 1;
    return 0;
}
