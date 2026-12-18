# Native C compilation and HTTP transfers

## Compile inside meniOS

The disk includes TCC 0.9.27, the x86-64 SDK headers in `/usr/include`, the runtime and the linker script in `/usr/lib`. TCC can preprocess and create relocatable objects on the standard image. To link applications that use the C library, run `make binutils-native` in the Linux build environment before `make build`. On macOS, run the native binutils target in the project’s Linux container. The guest driver invokes `/bin/ld` with the same static memory layout as the cross-compiler. [Tiny C Compiler](https://bellard.org/tcc/)

```sh
tcc -c /home/hello.c -o /tmp/hello.o
tcc /home/hello.c -o /tmp/hello
/tmp/hello
```

The driver accepts one source file, attached `-Ipath` and `-Dname` options, and `-o`. Use the guest assembler and linker directly for multi-object builds. Use `-nostdlib -static` for freestanding sources that supply their own entry point. The port emits ELF files. In-process execution with `-run` is disabled.

## curl and libcurl

The image build cross-compiles the pinned curl 8.24.0 source with the meniOS SDK. It installs the static CLI in `/bin/curl`, the library in `build/sdk/lib/libcurl.a`, and public headers in `build/sdk/include/curl`. The build checks the vendored archive's SHA-256. The port uses the IPv4 resolver, TCP sockets and polling. It supports HTTP/1.1. Authenticated HTTPS depends on the TLS backend and its curl integration. [TLS backend](https://github.com/pbalduino/menios/issues/441) · [curl HTTPS integration](https://github.com/pbalduino/menios/issues/478). [curl source releases](https://curl.se/download/)

With a configured interface, use a local HTTP server reachable from the guest. With QEMU user networking, the host is reachable at `10.0.2.2`.

```sh
curl --version
curl -fL --max-time 15 -o /home/data.bin http://10.0.2.2:8000/data
curl -f --data-binary @/home/data.bin http://10.0.2.2:8000/upload
```

Run `python3 scripts/qemu_iso_validation.py --http` after `make build curl-check-payload` to exercise a controlled HTTP server. It checks redirects, response framing, binary transfers and error statuses. The test creates a disposable disk.

The x86-64 Linux SDK build produced an 890,000-byte unstripped CLI and a 1,229,504-byte static library. In QEMU, twenty transfers on one easy handle reused a single TCP connection. The first free descriptor stayed at 6 and the allocator's arena payload plus direct allocation reservations held at 128 MiB. That figure measures reserved allocator space, not resident or live payload bytes. The native checks also cover an interrupted CLI, a controlled DNS name and NXDOMAIN, POST from a pipe, 1 MiB uploads/downloads, and reading a saved response after restarting QEMU with the same secondary FAT32 volume.
