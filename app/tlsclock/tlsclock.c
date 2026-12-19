#include <menios/tls_client.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--boot")) {
        return menios_tls_set_boot_time() < 0;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: tlsclock VERIFIED_UTC_UNIX_SECONDS | --boot\n");
        return 2;
    }
    char *end;
    errno = 0;
    long long utc = strtoll(argv[1], &end, 10);
    if (errno || end == argv[1] || *end || menios_tls_set_time(utc) < 0) {
        fprintf(stderr, "tlsclock: invalid UTC or guest clock outside tolerance\n");
        return 1;
    }
    return 0;
}
