# Authenticated TLS clients

The meniOS SDK provides a static TLS 1.2 client for connected TCP sockets. It uses Mbed TLS 3.6.8 LTS under Apache-2.0. The build checks the SHA-256 of the vendored upstream release and compiles it against the meniOS headers and libc. Upstream support for 3.6 ends on 28 March 2027. Review upstream fixes and migrate to a supported branch before that date. [Mbed TLS release and maintenance notice](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) · [License](../../vendor/mbedtls-dist/LICENSE)

## Provision a client

1. Obtain the intended service's trust anchors through an authenticated channel. Build the image with `make build TLS_CA_BUNDLE=config/service-roots.pem`, substituting the path to your PEM file. On macOS, place it inside the repository so the build container can read it. The builder installs it as `/etc/tls-ca.pem`. An operator can also install or rotate that file offline. Supply one or more complete PEM certificate blocks separated by whitespace, up to 256 KiB total. The default image has no trust anchors. Each new connection loads the current file.
2. Boot with a trusted entropy source. QEMU's standard `make run` configuration includes virtio-rng. Handshake randomness comes directly from the seeded kernel generator via nonblocking `getrandom`. Physical hardware needs a trusted source supported by the kernel. [Kernel entropy and VM generation changes](../architecture/random.md)
3. Obtain **current UTC Unix seconds from an independent trusted clock**, for example `date -u +%s` on a synchronized management host. Promptly enter those digits in the guest as `/sbin/tlsclock VERIFIED_UTC_UNIX_SECONDS`. The guest wall clock must agree within 60 seconds. The command saves the supplied UTC and monotonic time in tmpfs. X.509 date checks use that UTC plus monotonic elapsed time and check continued agreement with the guest wall clock. Repeat after boot, a clock correction or 24 hours. Reading the guest's own time as input defeats the independent check.

These steps assume a trusted single-user guest, boot image and hypervisor. The operator controls the CA store and the clock confirmation. Multiuser deployment will need enforced administrative ownership for both. Close all TLS connections before snapshotting. After a restore or clone, discard saved connections, supply a fresh VM generation ID and entropy, and reconfirm UTC before connecting. A snapshot contains userspace keys as well as the kernel state.

## Use the SDK

Include `<menios/tls_client.h>`. Resolve the endpoint, connect its TCP socket and supply the original DNS hostname for SNI and certificate verification. The client requires a verified chain, valid certificate dates and a matching hostname. Application data becomes available after a successful handshake.

```sh
make sdk
build/sdk/bin/menios-gcc example.c -Lbuild/sdk/lib \
  -lmeniostls -lmbedtls -lmbedx509 -lmbedcrypto -o example.elf
```

| Call | Contract |
| --- | --- |
| `menios_tls_open(fd, hostname, timeout_ms, &client)` | Returns 0 on success. On failure returns −1, sets errno, and clears the output pointer. The caller retains ownership of the socket and gives the session exclusive access. |
| `menios_tls_write(client, data, length)` | Returns bytes accepted, up to one TLS record. Advance by that count and repeat to send the remainder. |
| `menios_tls_read(client, data, length)` | Returns available plaintext. For a nonempty read, zero means the peer sent an authenticated close notification. An abrupt TCP EOF is an error. |
| `menios_tls_shutdown(client)` | Sends close_notify. Applications that require a complete response should read through the peer's close notification. |
| `menios_tls_free(client)` | Releases session, configuration and trust chain. Close the borrowed TCP descriptor separately. |

Each handshake, read, write and shutdown uses nonblocking socket operations and a monotonic timeout in milliseconds for the whole operation. An interrupted or failed exchange makes the session unusable. Free it and close its socket. Track an additional application deadline when making multiple calls. The SDK uses 16 KiB plaintext records and Mbed TLS's eight-intermediate limit for chain verification.

| Error | Meaning |
| --- | --- |
| `ENODATA` | Missing, expired or inconsistent trusted time sample at connection setup |
| `EAGAIN` | Kernel entropy unavailable |
| `ENOENT`, `EINVAL` | CA file missing or invalid, or invalid API arguments |
| `EACCES` | Certificate verification failed, including trust, name or date |
| `ETIMEDOUT`, `EINTR` | Deadline elapsed or a system call was interrupted |
| `EPROTO` or socket errno | TLS protocol failure, truncated stream or transport error |

The TLS 1.2 profile supports ECDHE with RSA or ECDSA authentication. Both certificate types can negotiate ChaCha20-Poly1305 or AES-128-GCM with SHA-256. Supported curves are P-256 and P-384. [AES-GCM cipher suites](https://www.rfc-editor.org/rfc/rfc5289.html#section-3.2)

Certificates use the Mbed TLS default verification profile within that build. The interface supports DNS names and server authentication. TLS 1.3, server mode, mutual TLS, online revocation checking and session resumption are outside this port. The native curl and SDK libcurl provide HTTPS with this TLS profile and the same time, entropy and CA-file adapters. [curl and libcurl setup](native_tools.md#curl-and-libcurl)

## Reproduce the guest checks

```sh
make build tls-check-payload
python3 scripts/qemu_iso_validation.py --tls seeded --timeout 180
python3 scripts/qemu_iso_validation.py --tls unseeded --timeout 180
```

The harness generates disposable CAs and certificates with OpenSSL, starts local TLS servers, boots copies of the image at a fixed UTC and checks the guest's status for each case. The trusted servers require SNI and echo a binary payload across record boundaries. Other peers present the wrong name, signer or validity period, stall, or disconnect during the handshake or data transfer. The second boot omits virtio-rng. [Guest client exercise](../../test/user_tls_check.c)
