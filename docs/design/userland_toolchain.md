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

`user/crt/crt0.S` preserves argc, argv and envp across libc initialization.
The runtime initializes the main pthread and environment, calls main, flushes
streams, runs registered exit functions and exits with the program's return
code. The SDK includes `getdelim`, `getline`, `popen`/​`pclose`, temporary-file functions, stream buffer selection and descriptor formatting with `dprintf`. The inflate-only static library is `libzinflate.a` (use `Z_SOLO` and supply allocation callbacks). The pthread runtime gives each worker its own thread-local objects and
errno. See the [userspace pthread guide](../userspace/pthreads.md).

`make build` stages the in-tree programs and builds the boot image.
`make vm-check-payload` links the guest regression executable with the SDK.
`make check-vm` exercises it under QEMU. The shared syscall numbers are in
`include/menios/syscall.h`. The [ABI reference](../architecture/syscall_abi.md)
describes calling conventions and supported operations.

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
