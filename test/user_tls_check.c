#include <menios/tls_client.h>
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int echo_test(menios_tls *tls) {
    static unsigned char data[17000], echo[sizeof(data)];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = (unsigned char)i;
    for (size_t pos = 0; pos < sizeof(data); ) {
        ssize_t n = menios_tls_write(tls, data + pos, sizeof(data) - pos);
        if (n <= 0) return -1;
        pos += (size_t)n;
    }
    for (size_t pos = 0; pos < sizeof(echo); ) {
        ssize_t n = menios_tls_read(tls, echo + pos, sizeof(echo) - pos);
        if (n <= 0) return -1;
        pos += (size_t)n;
    }
    if (memcmp(data, echo, sizeof(data)) || menios_tls_read(tls, echo, 1) != 0)
        return -1;
    return menios_tls_shutdown(tls);
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const char *mode = argv[1];
    int port = atoi(argv[2]);
    int expected = atoi(argv[3]);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;
    if (port) {
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
        inet_pton(AF_INET, "10.0.2.2", &addr.sin_addr);
        if (connect(fd, (void *)&addr, sizeof(addr)) < 0) {
            printf("TCP connect failed %d\n", errno);
            return 1;
        }
    }
    menios_tls *tls = NULL;
    int rc = menios_tls_open(fd, "service.test", !strcmp(mode, "timeout") ? 300 : 15000, &tls);
    int opened = (rc == 0);
    if (opened && (!strcmp(mode, "good") || !strcmp(mode, "rsa"))) rc = echo_test(tls);
    if (rc == 0 && !strcmp(mode, "truncated")) {
        unsigned char byte;
        rc = (int)menios_tls_read(tls, &byte, 1);
    }
    int actual = rc < 0 ? errno : 0;
    int ok = expected ? (rc < 0 && actual == expected) : (rc == 0);
    if (!strcmp(mode, "truncated") && !opened) ok = 0;
    printf("TLS %s expected=%d actual=%d\n", mode, expected, actual);
    menios_tls_free(tls);
    close(fd);
    return ok ? 0 : 1;
}
