# Tools Directory Overview

The `tools/` directory hosts thin wrapper scripts that standardize how the build
system and developers invoke compiler and binutils entrypoints for Menios. The
wrappers provide consistent defaults, enforce the correct sysroot, and respect
environment overrides so both cross and host builds stay reproducible.

## Wrapper Scripts

- `tools/menios-gcc.sh` — front-end for the C compiler and linker. It discovers
  the preferred toolchain (explicit `MENIOS_HOST_CC`, `${MENIOS_CROSS_PREFIX}-gcc`,
  or plain `gcc`) and prepends Menios-required flags:
  - `MENIOS_HOST_BUILD=1` switches the wrapper into host tool mode, allowing
    unit tests to compile with a native compiler.
  - Otherwise the script selects GNU C11 (`-std=gnu11`), injects freestanding and
    architecture flags, disables the red zone and SSE by default, and points to
    the SDK sysroot populated by `make sdk`. `MENIOS_ENABLE_SSE=1` relaxes the
    floating-point restrictions.
  - `MENIOS_HOST_CFLAGS`, `MENIOS_HOST_LDFLAGS`, and `MENIOS_HOST_BUILD` let
    developers tune host builds without touching makefiles.

- `tools/menios-ar.sh` — chooses the correct archiver (`MENIOS_HOST_AR`,
  `x86_64-elf-ar`, or `ar`) and forwards all arguments unchanged.

- `tools/menios-ranlib.sh` — mirrors the archiver wrapper for `ranlib`, checking
  `MENIOS_HOST_RANLIB` first, then `x86_64-elf-ranlib`, and finally `ranlib`.

All scripts treat `MENIOS_SDK_ROOT` as the canonical sysroot. If the variable is
unset they fall back to `${repo}/build/sdk` and, for backward compatibility,
the repository root.

## Native Build Prerequisites

Compiler wrappers do not install the image tools or bootloader. Native Linux
builds also need NASM, `sgdisk`, mtools, `xorriso` and a prepared Limine binary
release. The [README](../README.md#prerequisites) provides package commands and
the Limine setup used for Arch validation.

`LIMINE_PATH` selects the host executable. `LIMINE_DIR` selects its BIOS/UEFI
assets and defaults to the executable's directory. The Docker image prepares
these dependencies automatically; native Linux `make build` does not.

## Build Integration

The kernel, user libc, applications, and Doom explicitly select GNU C11 so that
compiler default changes do not change the language dialect used by the build.
Host tool mode keeps the compiler defaults or the supplied `MENIOS_HOST_CFLAGS`.

A clean full build was validated on 2026-12-09 with the native Arch Linux
x86_64 toolchain: GCC 16.2.1 (20260810), GNU binutils 2.47, and NASM 3.02.
The build included the kernel, libc, applications, Doom, and HDD/ISO images;
the reported Doom enum error and atomic initializer deprecations were absent.
The current Arch-built image also passed all 34 VM checks in native macOS QEMU
(`scripts/qemu_vm_validation.py --image IMAGE --cpus 1`). See issue #349 for
the container version and build commands. That validation explicitly installed
the image tools and built Limine before running Make; it did not validate the
previously incomplete README setup instructions. After the missing setup steps
were reported, a fresh Arch container completed the full HDD/ISO build using
the documented package list and Limine commands.

When `make sdk` runs, the build copies these wrappers into
`build/sdk/bin/menios-*` (and the matching `x86_64-menios-*` aliases) so that
userland components can rely on a self-contained toolchain. User applications
and helper makefiles reference the staged copies—for example,
`vendor/genericdoom/Makefile.menios` exports `MENIOS_GCC=$(ROOT_DIR)/build/sdk/bin/menios-gcc`.

## Host and guest binutils

| Make target | Runs on | Installed linker |
| --- | --- | --- |
| `binutils-host` | Linux x86-64, generates meniOS objects | `build/toolchains/host/bin/x86_64-menios-ld` |
| `binutils-native` | meniOS x86-64, linked with the meniOS SDK | `build/toolchains/native/bin/ld` |
| `binutils` | Builds both installations | Both paths above |

Linux runs these targets directly. macOS uses the Linux x86-64 build container. The SDK compiler wrappers and C library stay in `build/sdk`. Older installations can contain binaries in `build/sdk/bin`. Image builds pick up programs exclusively from the native prefix. The installer checks the ELF type, architecture, absence of dynamic linking and presence of the meniOS linker script's TLS symbol before copying the tools.

```sh
make binutils
readelf -hW build/toolchains/native/bin/ld
readelf -lW build/toolchains/native/bin/ld
readelf -sW build/toolchains/native/bin/ld | grep __menios_tls_size
make build
python3 scripts/qemu_iso_validation.py --utilities --native-ld
```

The native linker should be an x86-64 ELF64 `EXEC` with no `PT_INTERP` segment. In QEMU, the test assembles and links the bundled assembly sample, then uses TCC and the packaged GNU linker to build a program against the SDK and verifies its signal handler executes.

### ISO boot validation

The image recipe stages `limine.conf` alongside `kernel.elf` before running
xorriso. Both the HDD and ISO must contain the configuration; successfully
building an ISO does not by itself establish that it boots.

After `make build`, run this on the host with QEMU, mtools and either host `debugfs` or the meniOS build container available:

```sh
python3 scripts/qemu_iso_validation.py
```

The runner copies the HDD, removes its `limine.conf` so it cannot conceal a
missing ISO configuration, and boots the ISO as an AHCI CD-ROM. It checks
kernel startup, the root mount selected by the HDD layout (ext2 by default), Mosh and an external command from
`.moshrc`. The source images are unchanged. Use `--image PATH --iso PATH` for
images outside the repository root. See the
[README](../README.md#running-an-existing-image) for manual launch commands.

## Typical Usage

Developers normally invoke the wrappers indirectly via `make userland` or
feature-specific make targets. They can also run them by hand, e.g.:

```sh
MENIOS_HOST_BUILD=1 tools/menios-gcc.sh -o test test.c
```

When doing so, ensure `MENIOS_SDK_ROOT` points at a populated SDK (usually
`build/sdk`) if the default layout does not match the working tree.
