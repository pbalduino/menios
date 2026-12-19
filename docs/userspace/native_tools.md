# Native C compilation, HTTP transfers and JSON processing

## Compile inside meniOS

The disk includes TCC 0.9.27, the x86-64 SDK headers in `/usr/include`, the runtime and the linker script in `/usr/lib`. TCC can preprocess and create relocatable objects on the standard image. To link applications that use the C library, run `make binutils-native` before `make build` on Linux or macOS. On macOS the target runs through Docker. The guest driver invokes `/bin/ld` with the same static memory layout as the cross-compiler. [Tiny C Compiler](https://bellard.org/tcc/)

```sh
tcc -c /home/hello.c -o /tmp/hello.o
tcc /home/hello.c -o /tmp/hello
/tmp/hello
```

The driver accepts one source file, attached `-Ipath` and `-Dname` options, `-lm` for the math library, and `-o`. Use the guest assembler and linker directly for multi-object builds. Use `-nostdlib -static` for freestanding sources that supply their own entry point. The port emits ELF files. In-process execution with `-run` is disabled.

## curl and libcurl

The image installs curl 8.24.0 in `/bin/curl`. The SDK installs the static libcurl archive and public headers. Both use the IPv4 resolver, TCP sockets and HTTP/1.1, with Mbed TLS 3.6.8 for HTTPS. The client checks the certificate chain, dates and original hostname by default. It sends SNI and checks the destination of each HTTPS redirect. [curl certificate verification](https://curl.se/docs/sslcerts.html)

### Run an HTTPS transfer

1. The image includes Amazon Root CA 1 in `/etc/tls-ca.pem`. Build with `TLS_CA_BUNDLE=config/service-roots.pem` to replace it, or `TLS_CA_BUNDLE=` to omit it. A single transfer can select a different PEM file with `--cacert`.
2. Use a seeded kernel RNG. QEMU's standard `make run` supplies virtio-rng. On physical hardware a supported trusted entropy source must seed the kernel. With TLS compiled in, upstream libcurl also needs random bytes for its hash tables at global initialization. Without them the CLI exits with status 2 even for HTTP, and `curl_global_init` returns `CURLE_FAILED_INIT`.
3. With `make run` on a trusted synchronized host, init confirms UTC automatically. On physical hardware, after snapshot restore or after the 24-hour confirmation expires, use `/sbin/tlsclock VERIFIED_UTC_UNIX_SECONDS` with fresh UTC from a trusted external clock. HTTP transfers require neither a CA bundle nor clock confirmation. [Entropy, time, trust anchors and VM snapshots](tls.md)

Use the DNS name from the server certificate in the URL. For a service on a QEMU host, `--resolve` can map that name to the host's IP while retaining SNI and hostname verification.

```sh
curl --version
curl -fL --max-time 15 --resolve service.test:8443:10.0.2.2 -o /home/data.bin https://service.test:8443/data
curl -f --data-binary @/home/data.bin http://10.0.2.2:8000/upload
```

If curl exits with status 6 immediately after boot, check that `netctl dhcp 0 status` reports `bound` and that `netctl network status` lists a DNS server. The CLI reports status 60 for a failed certificate or unconfirmed time, 77 for an unreadable or invalid CA file and 28 for a timeout. TLS session resumption is disabled so that a new connection checks the current trust store and certificate dates. A live HTTP connection can serve multiple requests.

### Link a client with the SDK

```sh
MENIOS_ENABLE_SSE=1 build/sdk/bin/menios-gcc example.c -Lbuild/sdk/lib \
  -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -o example.elf
```

The easy interface uses the same trust defaults as the CLI. `CURLOPT_CAINFO` selects a PEM file. `CURLOPT_TIMEOUT` bounds a transfer and `CURLOPT_XFERINFOFUNCTION` can cancel it. The guest test exercises the easy interface, including a verification failure before the write callback receives any bytes. [Native libcurl exercise](../../test/user_curl_check.c)

### Sources and verification

| Component | Pinned source | SHA-256 | License |
| --- | --- | --- | --- |
| curl 8.24.0 | [Release archive](https://curl.se/download/curl-8.24.0.tar.xz) | `fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174` | [curl](../../vendor/curl-dist/COPYING) |
| Mbed TLS 3.6.8 | [Release](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8) | `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b` | [Apache-2.0 option](../../vendor/mbedtls-dist/LICENSE) |

For an upgrade, verify the upstream release and digest, replace the vendored archive and license, update the version and digest in the port script and Makefile, then rebase the target patch. Check the Mbed TLS profile and rerun the HTTP, TLS and HTTPS fixtures. The curl patch keeps upstream's nonblocking handshake and transfer loop and connects it to the SDK's kernel randomness, trusted time and bounded CA-file loader.

```sh
make build curl-check-payload tls-check-payload
python3 scripts/qemu_iso_validation.py --http --timeout 180
python3 scripts/qemu_iso_validation.py --tls seeded --timeout 180
python3 scripts/qemu_iso_validation.py --tls unseeded --timeout 180
python3 scripts/qemu_iso_validation.py --https seeded --timeout 180
python3 scripts/qemu_iso_validation.py --https unseeded --timeout 180
```

The HTTP fixture also checks DNS, NXDOMAIN, cancellation by signal, uploads from a pipe and a saved download after reboot. Twenty transfers on one easy handle reused a single connection in QEMU. The first free descriptor stayed at 6 and the allocator reserved 128 MiB throughout.

The HTTPS fixture generates its own CA, requires SNI, exercises servers that select only ChaCha20-Poly1305 or only AES-128-GCM, follows redirects, compares a 1 MiB binary download byte-for-byte and verifies its upload. It checks rejected chains, hostname and validity dates, progress-callback cancellation, timeouts, truncated responses and TLS closure. The x86-64 Linux SDK produced a 1,269,000-byte unstripped CLI and a 1,375,226-byte libcurl archive. The default image includes zero bytes of CA certificates. The disposable single-root PEM in the reference run occupied 518 bytes. The operator's bundle is copied verbatim up to 256 KiB.

## jq

The system image installs jq 1.8.2 in `/usr/bin/jq`. It reads JSON from stdin
or from named files. In Mosh, `-r` prints an unquoted string and `-c` writes
compact JSON. Put filters with spaces, quotes or pipe operators in a `.jq`
file and pass it with `-f` so Mosh only parses the outer pipeline.

```sh
jq --version
curl -fsS https://api.flyfalcon.com.br/health | jq -r .status
jq -c -f /home/filter.jq /home/data.json
```

The SDK cross-compiles libjq, bundled decNumber and Oniguruma into one static
guest executable. Decimal input retains its literal precision on output. Many
arithmetic operations convert to double. Regex filters include `test`, `match`
and `sub`. jq adopts the environment locale and keeps the JSON decimal point
when a regional locale uses a decimal comma. It uses the SDK math library. Use `tgamma`
or `lgamma` for the respective gamma operations. The legacy `gamma` filter
reports an unavailable math function. jq uses its bundled `strptime` parser
with libc's UTC and local time functions. On meniOS it skips the optional
lookup of local abbreviations through `tzname`. Object hashing reads a seed
from `/dev/urandom`. On QEMU the normal `make run` supplies virtio-rng.
[Source release](https://github.com/jqlang/jq/releases/tag/jq-1.8.2) · [Math ABI](../design/userland_toolchain.md#floating-point-math)

The build verifies the vendored source tarball against SHA-256
`71b8d6e8f5fe81f6c6d0d110e3892251f6ce76ed095abd315e26e6e1193af3af`.
The image carries the license notices in `/usr/share/doc/jq`. To check the
packaged executable, build the image and run the fixture from the repository root.

```sh
make build
python3 scripts/qemu_iso_validation.py --jq --timeout 180
```

The fixture checks Mosh pipelines, files, Unicode, decimal literals, regexes,
redirection and `jq -e` statuses. It also runs the upstream manual, regex,
Base64, URI and optional date fixtures with the guest binary.
