#include <menios/tls_client.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include "platform.h"
#include <arpa/inet.h>
#include <errno.h>
#include <menios/tls_trust.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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
    if (menios_tls_load_ca_file(&c->roots, "/etc/tls-ca.pem") < 0) { error = errno; goto failed; }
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
