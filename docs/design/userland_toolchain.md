# Userland SDK and static executables

`make sdk` stages the toolchain under `build/sdk`. Application code includes
the exported headers and implements `main`. The compiler wrapper supplies the
startup object, libraries and linker script. For example, from the repository
root, build an existing utility with:

```sh
make sdk
build/sdk/bin/menios-gcc app/echo/echo.c -o /tmp/echo.elf
readelf -lW /tmp/echo.elf
```

| SDK path | Purpose |
| --- | --- |
| `include/` | C library and meniOS ABI headers |
| `lib/crt0.o` | Entry, libc initialization, call to main and process exit |
| `lib/libmeniosc.a` | C runtime and syscall wrappers |
| `lib/libm.a` | Real math functions and the x86-64 floating-point environment |
| `lib/user_elf.ld` | Static ELF layout shared with the kernel |
| `bin/menios-gcc` | Selects the compiler and supplies the freestanding compile and link flags |
| `bin/menios-ar`, `bin/menios-ranlib` | Archive tools for SDK libraries |

The build preprocesses `linker/user_elf.ld.S` with `include/kernel/vm_layout.h`.
New binaries have separate executable, read-only and writable load segments.
The linker also emits the TLS initialization image for the runtime. Older
compact SDK binaries remain loadable. See the [ELF loader](../architecture/elf_loader.md)
and the [address windows](../architecture/per_process_vm.md#address-windows).

The SDK includes `getdelim`, `getline`, `popen`/​`pclose`, temporary-file functions, stream buffer selection and descriptor formatting with `dprintf`. The inflate-only static library is `libzinflate.a` (use `Z_SOLO` and supply allocation callbacks). The pthread runtime gives each worker its own thread-local objects and
errno. See the [userspace pthread guide](../userspace/pthreads.md).

`make build` stages the in-tree programs and builds the boot image.
`make vm-check-payload` links the guest regression executable with the SDK.
`make check-vm` exercises it under QEMU. The shared syscall numbers are in
`include/menios/syscall.h`. The [ABI reference](../architecture/syscall_abi.md)
describes calling conventions and supported operations.

## Static ELF startup and termination

Today `crt0` preserves `argc`, `argv` and `envp` while libc initializes the
main pthread, TLS and environment, then calls `main`. The linker script folds
`.init_array*` and `.fini_array*` into `.data`. The runtime never walks them,
so a program with GCC constructor or destructor attributes can link even
though those functions never run automatically. On return from `main`, both
`crt0` and `exit` call the libc finalizer. It flushes streams **before**
draining the LIFO `atexit` list and releasing the environment. An explicit
`exit` therefore offers no final flush for output buffered by those handlers.
[Startup assembly](../../user/crt/crt0.S) · [Linker script](../../linker/user_elf.ld.S) · [Libc initialization](../../user/libc/init.c) · [Exit implementation](../../user/libc/stdlib.c)

Issue #487 proposes the following contract for statically linked x86-64
executables. It is open. [Runtime implementation and acceptance criteria](https://github.com/pbalduino/menios/issues/487)

| Entry point | Planned execution order |
| --- | --- |
| New image | Initialize libc, main-thread TLS and environment → walk `.preinit_array` forward → walk `.init_array` forward → call `main(argc, argv, envp)`. Lower constructor priorities run first. |
| Return from `main` or explicit `exit(status)` | Enter `exit` once → run `atexit` handlers in LIFO order → walk `.fini_array` backward → flush streams → release the environment → call `_exit(status)`. Callbacks retain access to libc, and the parent receives the requested status. |
| Direct `_exit(status)` | Terminate immediately, bypassing callbacks and buffered I/O. |
| `fork`, successful `exec`, worker-thread exit | A fork inherits initialized state. Exec replaces the old image without normal finalization and starts the new image's hooks. Ordinary thread exit performs thread-specific cleanup only. |

The proposed linker script gives each array pointer-aligned start/end symbols
in a non-executable segment. Empty arrays have equal bounds. Priority-suffixed
entries sort by GCC initialization priority before default entries, so default
destructors run first on reverse traversal. `KEEP` retains entries from selected
objects under `--gc-sections`. To include a hook from an otherwise unused
static archive member, reference a symbol in that member or deliberately use
`--whole-archive` around that library. Legacy `.ctors`/`.dtors`, standalone
`.init`/`.fini`, dynamic loading and C++ ABI finalization fall outside #487.

Acceptance requires an SDK-built guest fixture with a referenced archive
member and section garbage collection. Inspect the ELF ranges with `readelf`,
then verify hook order, exact-once execution, callback output and the status
observed by `waitpid` in QEMU. Pixman can enable its upstream constructor
configuration once this regression passes. [Pixman SDK configuration](https://github.com/pbalduino/menios/issues/481)

## UTF-8 and wide characters

The kernel and the SDK share the UTF-8 codec in `<string.h>`. Use
`utf8_decode_n` on a byte span and `utf8_decode` on a NUL-terminated string.
Both return zero for a complete Unicode scalar. The bounded decoder returns
−2 for an incomplete prefix and −1 for malformed input. `utf8_validate`
checks exactly the supplied length, including embedded NUL bytes.
`utf8_strlen` counts scalars and returns `(size_t)-1` for malformed input.
`utf8_encode` writes up to four bytes and returns their count.

In userspace, `wchar_t` holds one scalar in a 32-bit object. The multibyte
encoding is UTF-8 across the currently supported locale selections. Initialize
an `mbstate_t` to zero and keep it across calls to `mbrtowc` when reading
chunks. A result of `(size_t)-2` means the decoder retained a prefix. Supply
the next bytes on the following call. An illegal sequence returns
`(size_t)-1` and sets `errno` to `EILSEQ`. Use `mbsrtowcs` and
`wcsrtombs` for bounded string conversions that can resume.

The first byte or wide I/O operation selects a stream's orientation.
`fwide(stream, 0)` queries it, and a successful `freopen` resets it.
Use `fgetwc`, `fputwc`, `fwprintf` and `fwscanf` on wide streams.
The wide string and formatted I/O routines use the pinned musl sources in
the SDK build. meniOS supplies UTF-8 conversion, file positioning, buffering
and locking. Programs that pass floating-point variadic arguments need
`MENIOS_ENABLE_SSE=1` when compiling with the SDK wrapper.

```sh
make build unicode-check-payload
python3 scripts/qemu_iso_validation.py --unicode
```

Use `<menios/unicode.h>` for NFC, NFD, simple upper/lower/title case,
character properties, and canonical comparison. The kernel and SDK use
utf8proc 2.11.3 with Unicode 17.0.0 data. Normalization and case conversion
return the required UTF-8 byte length for a NULL output pointer. Supply
one more byte for the terminator. A short buffer or malformed input returns
`(size_t)-1` and leaves the destination untouched.

`unicode_compare(a, b, ignore_case, &order)` returns zero on success.
It compares folded base letters, then canonically ordered accents, then
case when requested. For example, `Straße` and `STRASSE` compare equal
with `ignore_case`. This ordering is locale-neutral. Use `strcoll` and
`strxfrm` for regional ordering. See [regional settings](../userspace/locales.md)
for category selection, currency, localized dates and message catalogs.

Run `unicode-demo` for a multilingual rendering sample and scalar widths.
`unicode-demo --bench` times 1,000 canonical caseless comparisons using
the guest monotonic clock. See [the Unicode console guide](../userspace/unicode.md)
for keyboard shortcuts, font coverage and test commands.

## Floating-point math

Compile floating-point programs with the x86-64 floating-point ABI enabled and put
`-lm` after the source or object files that call the library.

```sh
MENIOS_ENABLE_SSE=1 build/sdk/bin/menios-gcc example.c -lm -o example.elf
```

The SDK builds the math and floating-point environment sources from musl 1.2.5.
`<math.h>` exposes real functions for `float`, `double` and x87 extended
`long double` (64-bit significand). The existing `fabs`, `frexp`, `ldexp`
and `modf` families are also available in libc. [Upstream source](https://musl.libc.org/releases/musl-1.2.5.tar.gz)

`math_errhandling` is `MATH_ERREXCEPT`. To detect a domain or range error,
clear the relevant flags with `feclearexcept`, perform the operation, then
inspect them with `fetestexcept` from `<fenv.h>`. Math errors leave `errno`
unchanged. Compile code that changes rounding modes with `-frounding-math`.

```sh
make math-check-payload
python3 scripts/qemu_iso_validation.py --math
```

Add `--native-ld` to check that guest TCC can compile and link a program against
the installed `/usr/lib/libm.a` on an image built with native binutils.

## System image

`make build` stages essential commands in `/bin`, administrative tools in `/sbin`, and additional utilities in `/usr/bin` on the ext2 root. The builder sets mode 0755, installs files as root, and creates the relative aliases `/bin/sh -> mosh` and `/bin/printenv -> env`. Init and the shell use `PATH=/bin:/usr/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/local/sbin`. Limine and the kernel are on the FAT32 ESP mounted at `/boot`.

The builder requires e2fsprogs, GPT fdisk and mtools. On macOS, `make build` checks the selected Docker image for the e2fsprogs tools and rebuilds a missing or outdated image before compiling. Use `make build DISK_LAYOUT=fat32` for the FAT-only image. Both layouts are built in a temporary file before replacing the output. For native QEMU fixture editing, install debugfs or select a Docker image containing e2fsprogs with `MENIOS_FS_TOOLS_IMAGE`.

To carry locally installed binaries forward, build with `LEGACY_BIN_IMAGE=path/to/old.hdd`. The migration reads `/bin` from the legacy meniOS FAT-only layout at offset 2 MiB. The current build supplies updated copies of tools with matching names and installs the shell aliases. Keep the input image at a separate path to retain it after the build.

Optional GNU tools have separate host and guest installation prefixes. The image accepts only the native installation, verified against the SDK linker script. [Host and guest binutils](../tools.md#host-and-guest-binutils)
