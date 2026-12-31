# Userland SDK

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
| `lib/crt0-dynamic.o` | AMD64 interpreter handoff and registration of process-wide dynamic lifecycle hooks |
| `lib/crt0.o` | Entry, libc initialization, call to main and process exit |
| `lib/libmeniosc.so.1`, `lib/libm.so.1` | Shared C, pthread, runtime loading and math interfaces |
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

The static x86-64 SDK initializes the main pthread, TLS and environment before
calling user hooks. Each process image follows this order.

| Entry point | Execution order |
| --- | --- |
| New image | Walk `.preinit_array` forward, walk `.init_array` forward, then call `main(argc, argv, envp)`. Lower constructor priorities run first. |
| Return from `main` or explicit `exit(status)` | Drain `atexit` handlers in LIFO order, walk `.fini_array` backward, flush open streams, release the environment and call `_exit(status)`. Handlers can register further handlers until the list drains. Subsequent registration fails with `EBUSY`. |
| Concurrent or recursive `exit` | The first thread owns process finalization and supplies the status. A competing thread leaves via `pthread_exit`. A recursive exit by the owner terminates immediately with the new status. |
| Direct `_exit` or forced termination | The process terminates without running hooks or flushing buffered output. |
| `fork` or successful `exec` | A fork inherits the initialized image. Exec discards it without finalization and starts the new image's hooks. |
| `pthread_exit` | Thread-specific cleanup runs. When the last thread exits this way, the kernel reports status zero without process-level finalization. |

The linker places pointer-aligned arrays in the writable, non-executable data
segment. Empty arrays have equal start and end addresses. Priority-suffixed
entries precede default entries, so default destructors run first. `KEEP`
retains entries from selected objects under `--gc-sections`. Reference a
symbol to extract an archive member, or bracket the archive with
`--whole-archive` and `--no-whole-archive`. The contract covers GCC's static
ELF arrays. Legacy `.ctors`/`.dtors`, standalone `.init`/`.fini`, dynamic
loading and C++ ABI finalization are outside its scope.

Run `make elf-lifecycle-check-payload` and
`python3 scripts/qemu_iso_validation.py --elf-lifecycle` against a built
image. The SDK-built guest checks priority order, archive hooks, buffered
output, process and thread exit paths, fork, exec and the parent's observed
status. Pixman's static build can now enable upstream constructor initialization.
[Guest fixture](../../test/elf_lifecycle) · [Pixman build](https://github.com/pbalduino/menios/issues/481)

## Interpreted ELF fixtures

`make dynamic-elf-check-payload` builds fixed and PIE mains, a relocation-free
test interpreter, PIC shared objects and a lifecycle example using the SDK libc.
The default compiler wrapper continues to select static linkage. Set `MENIOS_LINK_MODE=dynamic` for a dynamic PIE and pass `-shared` for a PIC library. The SDK selects the target interpreter, SysV hashing and eager binding.
[Build recipes](../../test/dynamic_elf/build.sh) ·
[Target interpreter ABI](../userspace/dynamic_linker.md)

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
