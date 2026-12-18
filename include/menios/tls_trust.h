#ifndef MENIOS_TLS_TRUST_H
#define MENIOS_TLS_TRUST_H
#include <mbedtls/x509_crt.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Load a provisioned PEM file, up to 256 KiB, into an initialized empty chain.
 * On failure discard the chain and use errno for the file or parsing error. */
int menios_tls_load_ca_file(mbedtls_x509_crt *roots, const char *path);
#ifdef __cplusplus
}
#endif
#endif
