# Authenticated TLS clients

The meniOS SDK provides a static TLS 1.2 client for connected TCP sockets. It uses Mbed TLS 3.6.8 LTS under Apache-2.0. The build checks the SHA-256 of the vendored upstream release and compiles it against the meniOS headers and libc. Upstream support for 3.6 ends on 28 March 2027. Review upstream fixes and migrate to a supported branch before that date. [Mbed TLS release and maintenance notice](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) · [License](../../vendor/mbedtls-dist/LICENSE)

## Provision a client

1. The standard disk installs Amazon Root CA 1 at `/etc/tls-ca.pem`. This trusts services whose certificate chain leads to that root. The build uses the checked-in PEM offline. Its SHA-256 fingerprint over DER is `8ecde6884f3d87b1125ba31ac3fcb13d7016de7f57cc904fe1cb97c6ae98196e`. Check this fingerprint and the upstream repository when reviewing a root update. [Amazon Trust Services repository](https://www.amazontrust.com/repository/)
2. For a different set of roots, use `make build TLS_CA_BUNDLE=config/service-roots.pem`. This replaces the default. To build an image without anchors, use `make build TLS_CA_BUNDLE=`. On macOS the file must be accessible to the build container. Each TLS connection reloads the installed bundle. Supply complete PEM certificate blocks separated by whitespace, up to 256 KiB in total.
3. Run `make run` on a trusted host with a synchronized clock. At launch it supplies host UTC Unix seconds through the QEMU firmware key `opt/org.menios/tls-utc` and provides virtio-rng. Init invokes `/sbin/tlsclock --boot` before starting services or the shell. The kernel exposes the launch value and VM generation through read-only `/proc/tls_clock` (generation followed by UTC, zero when unavailable). The launch sample is usable during the first 60 seconds of guest uptime and the guest wall clock must agree within 60 seconds. [QEMU firmware configuration](https://www.qemu.org/docs/master/specs/fw_cfg.html)

On physical hardware, or with `make run QEMU_TLS_CLOCK=`, confirm the clock manually. Obtain current UTC Unix seconds with `date -u +%s` on a synchronized management host and promptly enter `/sbin/tlsclock VERIFIED_UTC_UNIX_SECONDS` in the guest. Physical hardware also needs a trusted entropy source supported by the kernel. Missing, malformed or stale firmware time leaves the shell available and HTTPS awaits confirmation. [Kernel entropy and VM generation changes](../architecture/random.md)

Both paths store the verified UTC, monotonic time and VM generation in tmpfs. Certificate checks use the verified UTC plus monotonic elapsed time. Confirmation expires after 24 hours, a wall-clock disagreement over 60 seconds, or a detected generation change. For a running VM, supply a fresh manual sample after expiry or a clock correction. A new QEMU launch supplies a new host sample.

The boot image, hypervisor and single-user guest are trusted. Multiuser deployment will need enforced administrative ownership of both the clock and CA store. Close TLS connections before taking a snapshot. Restore or clone with a distinct VM generation ID, discard saved connections, supply fresh entropy and manually reconfirm UTC. QEMU can reuse its generation ID when restoring in the same process, in which case the guest cannot detect the restore. A snapshot also contains userspace keys. Relink older statically linked TLS clients with the current SDK to pick up the generation check.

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
make curl-check-payload
python3 scripts/qemu_iso_validation.py --https seeded --https-clock boot --timeout 180
```

Use `--https-clock stale` or `--https-clock malformed` to check rejection and manual recovery.

The harness generates disposable CAs and certificates with OpenSSL, starts local TLS servers, boots copies of the image at a fixed UTC and checks the guest's status for each case. The trusted servers require SNI and echo a binary payload across record boundaries. Other peers present the wrong name, signer or validity period, stall, or disconnect during the handshake or data transfer. The second boot omits virtio-rng. [Guest client exercise](../../test/user_tls_check.c)
