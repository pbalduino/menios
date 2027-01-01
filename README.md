# MeniOS

<img alt="MeniOS screenshot" src="https://github.com/user-attachments/assets/90634816-da18-4e3c-8132-bba2ea291940" width="640">

> A hobby x86-64 operating system written in C and Assembly. Doom runs in userland today; the long-term target is reliable boots on real hardware.

**Current release: v0.2.0.** [Release notes](docs/releases/v0.2.0.md) · [Changelog](CHANGELOG.md)

## Overview

- Limine-based boot, SMP-ready kernel, and uACPI hardware discovery.
- Preemptive scheduler with fork/exec/wait, signals and fast syscalls.
- The x86-64 SDK builds static binaries by default. Set `MENIOS_LINK_MODE=dynamic` to use shared libc and libm. The native interpreter supports per-thread data, runtime plugins through `dlopen`, eager binding with RELRO and opt-in lazy PLT binding. [Dynamic linking ABI](docs/userspace/dynamic_linker.md)
- The kernel heap can grow using scattered physical pages. First-fit remains the default, with optional small-object caches for measured workloads. [Allocator measurements](docs/architecture/allocator_diagnostics.md)
- Each address space allocates VM regions on demand. The default ceiling is 4,096 reservations and the guest regression touches 1,024 independent mappings. [Process address spaces](docs/architecture/per_process_vm.md#ordered-region-map)
- Processes can share a virtually contiguous buffer backed by scattered physical pages and pass its POSIX shared-memory descriptor over a Unix socket. [Shared memory](docs/design/shared_memory.md) · [Local sockets](docs/architecture/network.md#unix-domain-sockets)
- Writable ext2 root (`/`) for programs, configuration and home directories. The FAT32 EFI System Partition is mounted read-only at `/boot`. [Disk layout and filesystem support](docs/architecture/filesystem.md)
- Block cache and device nodes under `/dev`, including `null`, `zero`, `tty0` and `fb0`.
- Mosh interactive shell (history, completion, job control), moe text editor, and core `/bin` utilities.
- e1000 networking with IPv4/ARP/ICMP, UDP/TCP sockets, DHCP, DNS and persistent boot configuration.
- doomgeneric port bundled as a userland game target.
- Native x86-64 Tiny C Compiler 0.9.27. [Building and running C programs](docs/userspace/native_tools.md)
- Vendored [GNU binutils 2.45](https://www.gnu.org/software/binutils/) under `vendor/binutils-2.45/` for native assembler/linker work.

## Goals

- ✅ Run classic Doom in userland
- 🚀 Bring-up on real hardware (current long-term objective)
- 🎨 Complete graphical user interface with compositor and window manager (next major milestone)

## Quick Start

### Prerequisites

| Platform | Requirements |
|----------|--------------|
| Linux x86-64 | GCC, GNU Make/binutils, Git, NASM, `sgdisk`, mtools, e2fsprogs, Python 3, `xorriso`, and the Limine binary release prepared below; QEMU for running the image |
| macOS | Docker, Make, Git and `qemu-system-x86_64`; the Docker build installs NASM, disk-image tools and Limine |

The native kernel build uses `/usr/bin/gcc`, `/usr/bin/ld` and `/usr/bin/nasm`
by default (`GCC_DIR` can override this directory). Userland prefers an
`x86_64-elf` cross-compiler when available and otherwise uses host GCC.
All target C sources explicitly use GNU C11. Python 3 builds the disk image and runs the
QEMU validation scripts; `cppcheck` is optional for `make check`.

#### Arch Linux

Install the build and run dependencies:

```sh
sudo pacman -Syu --needed base-devel git nasm gptfdisk mtools e2fsprogs libisoburn qemu-system-x86 qemu-ui-gtk python
```

`base-devel` supplies GCC, Make and GNU binutils. The image tools are supplied by
[`gptfdisk`](https://archlinux.org/packages/extra/x86_64/gptfdisk/files/)
(`sgdisk`), `mtools` (`mformat`, `mmd`, `mcopy`), `e2fsprogs` (`mke2fs`, `debugfs`) and
[`libisoburn`](https://archlinux.org/packages/extra/x86_64/libisoburn/files/)
(`xorriso`). `qemu-ui-gtk` supplies a graphical display backend for `make run`.
Then prepare Limine as described below.

#### Debian / Ubuntu (x86-64)

```sh
sudo apt-get update
sudo apt-get install build-essential binutils git nasm gdisk mtools e2fsprogs xorriso qemu-system-x86 qemu-system-gui python3
```

The package containing `sgdisk` is named `gdisk` on these distributions.
The ext2 image builder uses `mke2fs` and `debugfs` from `e2fsprogs`.
Then prepare Limine as described below.

#### Limine for native Linux builds

Prepare the same `v10.x-binary` release branch used by the Docker build. The
binary release includes BIOS/UEFI assets; `make` builds its host utility. Keep
this checkout outside the project's generated `build/` directory:

```sh
mkdir -p "$HOME/.local/share/menios"
git clone --depth=1 --branch=v10.x-binary https://codeberg.org/Limine/Limine.git "$HOME/.local/share/menios/limine-v10"
make -C "$HOME/.local/share/menios/limine-v10"
export LIMINE_PATH="$HOME/.local/share/menios/limine-v10/limine"
```

Run the clone/build steps once. Export `LIMINE_PATH` in each new shell, add that
export to your shell profile, or pass it directly to Make:

```sh
make LIMINE_PATH="$HOME/.local/share/menios/limine-v10/limine" build
```

By default, the Makefile looks for `limine` on `PATH`, then in
`build/bin/limine`. It does not download Limine during a native Linux build.
`LIMINE_PATH` overrides discovery; the asset directory defaults to the same
directory as that executable. A packaged installation with assets elsewhere
also needs `LIMINE_DIR=/path/to/assets`. Copying only the executable is
insufficient: `limine-bios.sys`, `limine-bios-cd.bin`, `limine-uefi-cd.bin` and
`BOOTX64.EFI` are required too.

`Limine binary not found at build/bin/limine` means this preparation or path
selection is missing. `Missing required tool: sgdisk` means the image-tool
package is missing; use `gptfdisk` on Arch or `gdisk` on Debian/Ubuntu.

The guest CPU must support x86-64 with NX (execute-disable) for protected user pages.
The default QEMU CPU provides this capability.

### Build & Run

```bash
make userland    # build libc and user programs only
make build       # build kernel + disk image (runs userland build when needed)
make run         # launch meniOS in QEMU
make check       # run cppcheck against kernel sources
```

`make build` creates fresh `menios.hdd` and `menios.iso` images. It does not
preserve files created inside a previous guest disk. Run `make binutils-native` before `make build` to include GNU development tools in the guest. `make binutils-host` builds Linux-hosted cross tools. `make binutils` builds both in separate directories on Linux and through Docker on macOS. [Tool paths and ELF validation](docs/tools.md#host-and-guest-binutils)

Inside Mosh, run `cat /proc/mounts`. On the default QEMU disk, `/dev/sata0p3`
is ext2 at `/`, and `/dev/sata0p2` is read-only FAT32 at `/boot`. To build the legacy
layout with a read-only FAT32 root, use `make build DISK_LAYOUT=fat32`. Set `DISK_SIZE_MIB`
to choose the disk size. [Image tools, diagnostics and benchmarks](docs/filesystem/README.md)

To point userland at a custom toolchain:

```bash
export MENIOS_HOST_CC=/opt/cross/bin/x86_64-elf-gcc
export MENIOS_CROSS_PREFIX=x86_64-elf   # default prefix
```

### Running an existing image

Use `make run` from the repository root after a successful build. It boots
`menios.hdd` with the AHCI controller required by the current root filesystem.
It does not rebuild the image. A minimal equivalent manual command is:

```sh
qemu-system-x86_64 -M q35,hpet=on -m 2G -smp 2 -vga std \
  -device ahci,id=ahci \
  -drive file=menios.hdd,format=raw,if=none,id=hd0 \
  -device ide-hd,drive=hd0,bus=ahci.0 \
  -nic user,model=e1000
```

To boot the generated ISO, append these options to that command:

```sh
-drive file=menios.iso,format=raw,media=cdrom,readonly=on,if=none,id=cd0 \
-device ide-cd,drive=cd0,bus=ahci.1,bootindex=1
```

Keep the HDD attached: the ISO supplies the bootloader and kernel, while init
mounts the ext2 partition on the default HDD for `/bin`, `/home` and `/etc`.
Use HDD and ISO images from the same build.

A bare `menios.iso` argument is interpreted as a hard disk, not a CD-ROM.
`-drive` requires `file=PATH` and comma-separated options; `-drive menios.hdd`
and `-drive -file menios.hdd` are invalid. Explicit `format=raw` also avoids
QEMU's image-format probing warnings.

If Limine shows `[config file not found]`, check that the selected boot image
contains `limine.conf`. Older builds omitted it from the ISO even though HDD
boot worked. Update and rebuild to regenerate the ISO, or use `make run`
with the existing HDD. Rebuilding replaces guest files as described above.

If init repeatedly prints `shell exited, restarting`, first retry with
`make run` or the AHCI command above. A manual launch with a bare ISO argument
and an HDD attached through the default controller can boot the kernel without
making `/bin/mosh` available to init. If the loop also occurs with `make run`,
collect the serial log from that failing run and check the root-mount and shell
exec messages; the restart message alone does not identify the cause.

## Userland Tools

MeniOS ships with a growing collection of userland utilities under `/bin`, `/usr/bin` and `/sbin`.

### Shell & Core Utilities
- **[mosh](docs/userspace/mosh.md)** — Interactive shell with history, tab completion, and job control
- **[moe](docs/userspace/moe.md)** — meniOS editor: multiline editing, scrolling, undo and verified saves with backups
- **[ls](docs/userspace/ls.md)** — Sort names by default; `ls -U` preserves directory enumeration order
- **[lsh](docs/userspace/lsh.md)** — List detected hardware, driver names and identifiers. Use `lsh | less` to page through the inventory.
- **cat**, **echo**, **env**, **true**, **false** — Standard POSIX utilities
- **grep** — Search files or stdin for a literal byte string. Supports `-i`, `-v`, `-n` and `-c`. Status 0 means a match, 1 means no match and 2 indicates an error.
- **xargs** — Batch whitespace-separated input into command arguments. Use `-n N` to bound each batch. Quotes and backslashes preserve spaces in an argument.
- **gzip**, **gunzip**, **tar** — Run `gzip -dc archive.tar.gz | tar -t` to list a ustar archive, or pipe into `tar -x` in a writable directory to extract directories and regular files. Extraction rejects parent traversal and existing output files.
- **uptime**, **ps** — Show elapsed uptime, runnable-task load averages or the process table. `uptime -s` shows boot time and `uptime -p` prints elapsed time in words. `ps -p PID` filters a process and `ps -f` includes CPU seconds and allocated user memory in KiB. The system currently has zero authenticated login sessions.
- **motd** — Show a message from `/etc/motd` at shell startup. [Mosh startup and aliases](docs/userspace/mosh.md#command-aliases)
- **date**, **tzselect**, **crontab**, **crond** — Display local time, change the IANA timezone or schedule commands. [Time and cron](docs/userspace/clock_and_cron.md)
- **touch** — Create files and update timestamps
- **realpath** — Canonicalize file paths
- **head** — Display first lines of files
- **stat** — Display detailed file metadata (validated)
- **shutdown** — Clean ACPI power-off (#372)

On the ext2 image, UID 0 owns `/root` with mode `0700`. Multiuser support must restrict both its contents and the boot files to root, including access through device nodes. [Root home and boot visibility](docs/road/road_to_multiuser.md#root-home-and-boot-file-visibility)

### Networking

- **USB** — PCI xHCI and EHCI support removable disks, hubs and HID input. Use `lsh | less` to inspect devices. [USB driver and QEMU checks](docs/architecture/usb.md)
- **Unicode text** — The framebuffer displays UTF-8 with Terminus glyphs. Mosh accepts accented input from the international PS/2 layout, and FAT32 decodes UTF-16 long names. Run `unicode-demo` to inspect characters and their display widths. [Console and keyboard](docs/userspace/unicode.md) · [SDK text APIs](docs/design/userland_toolchain.md#utf-8-and-wide-characters)
- **Regional settings** — Applications can select Brazilian Portuguese, Spanish and US English. The SDK formats numbers, currencies and dates, sorts text, and reads translated messages. [Locales and Mosh examples](docs/userspace/locales.md)
- **Static ELF startup** — The SDK runs GCC constructors after libc initialization and destructors on normal process exit. A QEMU regression checks archive hooks, buffered output and exit status. [Static ELF hook order](docs/design/userland_toolchain.md#static-elf-startup-and-termination)
- **SDK math library** — `-lm` supplies real math functions in three precisions and floating-point error flags. [Building a floating-point program](docs/design/userland_toolchain.md#floating-point-math)
- **jq** — JSON filtering in Mosh pipelines and files, including decimal literals and regular expressions. [Examples](docs/userspace/native_tools.md#jq)
- **curl** — HTTP and authenticated HTTPS over IPv4 using HTTP/1.1. The SDK provides static libcurl and its headers after building the image. [Native tools](docs/userspace/native_tools.md)
- **[netctl](docs/userspace/network.md)** — Inspect interfaces/routes/ARP, manage DHCP and network policy, resolve DNS names, ping an address or hostname, run UDP/TCP echo clients/servers, transfer TCP streams, and inspect TCP connections
- **`/etc/network.conf`** — Persistent per-interface DHCP/static/disabled configuration and DNS servers, applied by an init-supervised service
- **[poll()](docs/architecture/poll.md)** — Wait for socket, pipe and file readiness with timeouts and signal interruption
- **IPv4 sockets** — UDP datagrams and TCP streams through libc's BSD-style socket API; see the [network architecture](docs/architecture/network.md) for supported operations and bounds

### Development Tools (binutils 2.45) ✅
- **as** — GNU assembler (x86-64)
- **ld** — GNU linker
- **objdump** — Object file disassembler and analyzer
- **nm** — Symbol table viewer
- **ar** — Archive creator and manager
- **ranlib** — Archive index generator
- **objcopy** — Binary format translator
- **strip** — Binary symbol stripper
- **strings** — Extract ASCII strings from binaries
- **size** — Section size analyzer
- **readelf** — ELF header and section viewer

The optional native tool installation supplies these commands. The image builder validates every ELF before copying it into the guest.

### Example Workflow

```bash
# In meniOS shell (/bin/mosh)
cd /home

# Assemble, link, and inspect a binary
as --64 -o hello.o hello.s
ld -o hello hello.o
objdump -d hello
nm hello

# Create a static library
ar rcs libhello.a hello.o
ranlib libhello.a
nm libhello.a

# Analyze binaries
size hello
readelf -h hello
strings hello
```

The example uses the case-sensitive ext2 root. It stores Unix ownership,
permissions and timestamps in each inode. Under `/tmp`, the same metadata
lives in memory. FAT32 maps its read-only attribute to write permissions.

The native binutils validation on 2025-10-29 covered the then-current FAT32
and tmpfs paths. The filesystem regression suite covers the current ext2 root.

See [issue #191 (CLOSED)](https://github.com/pbalduino/menios/issues/191) for the complete binutils integration documentation.

## Documentation

The [USB stack diagram](docs/diagrams/usb_stack.png) follows a device from PCI discovery to its guest interface. For an unplugged ext2 volume, see [unmount behavior and recovery](docs/architecture/filesystem.md#unmount-after-usb-removal).

- [Roadmaps](docs/road/) — milestone breakdowns for shell, buddy allocator, GCC toolchain, Doom integration, **GUI stack**, and more.
  - [docs/road/road_to_gui.md](docs/road/road_to_gui.md) — complete GUI roadmap (Cairo, compositor, window manager, desktop environment)
- Run `mouse` in the guest to try the cursor and identify the active PS/2 or USB mouse. Press `q` to exit. [Pointer devices](docs/architecture/usb.md#pointer-devices)
- [mosh](docs/userspace/mosh.md), [moe](docs/userspace/moe.md), [ls](docs/userspace/ls.md), and [network usage](docs/userspace/network.md) — guest commands, examples and limits.
- [Network architecture](docs/architecture/network.md) — driver, protocol/socket APIs, DHCP/DNS policy and validation.
- [docs/tools.md](docs/tools.md) — overview of the Menios toolchain wrapper scripts.
- [docs/MILESTONES.md](docs/MILESTONES.md) — high-level progress tracker.
- [docs/architecture/code_structure.md](docs/architecture/code_structure.md) — reference for the current kernel/userland layout and naming conventions.
- [Scheduler](docs/architecture/scheduler.md) — scheduling, ready queues and process lifecycle.
- [CONTRIBUTING.md](CONTRIBUTING.md) & [CODING.md](CODING.md) — contribution workflow and style guide.

## Networking

`make run` includes an Intel e1000 (82540EM) NIC. Supported devices appear as
`eth0`–`eth3`, with raw frames at `/dev/ethN` and statistics at `/proc/netdev`.
The default image uses DHCP on eth0 at boot; no `.moshrc` command is needed.

```sh
# Inside meniOS, after the lease is acquired
netctl network status
netctl dhcp 0 status
netctl ping 10.0.2.2
netctl resolve example.com
netctl ping example.com

# Edit persistent policy; Ctrl+S saves and Ctrl+Q exits moe
moe /etc/network.conf
netctl network validate
netctl network reload
```

The file also holds DNS settings. Omitting `dns=` in a DHCP section uses the
leased servers; specifying it overrides them. No `/etc/resolv.conf` is needed.
Saved changes survive reboot of the same disk; `make build` creates a fresh
image from `config/network.conf`. See [network usage](docs/userspace/network.md)
for static configuration, multiple NICs, manual DHCP and troubleshooting.

The SDK provides IPv4 UDP/TCP sockets, A/PTR DNS resolution and authenticated
TLS 1.2 client connections. The standard image includes Amazon Root CA 1. On a synchronized host,
`make run` supplies boot UTC and virtio-rng so HTTPS works after network setup. The native curl and SDK libcurl use that backend for HTTPS over HTTP/1.1.
QEMU covers the networking tests. Physical hardware validation, IPv6, fragmentation
and forwarding remain open. [TLS setup](docs/userspace/tls.md) · [Networking roadmap](https://github.com/pbalduino/menios/issues/431)

## Testing

- `make test` — build and run the host Unity suite (uses Docker automatically on macOS).
- `make coverage` — rerun the suite with `gcov` instrumentation and write a summary to `build/gcov/summary.txt`.
- `make coverage-report` — regenerate the coverage summary from existing `.gcda/.gcno` data.
- `make test-scheduler test-block-cache test-workqueue test-exception-log` — focused wakeup, concurrent cache, IRQ submission and diagnostic regressions.
- `make build vm-check-payload` followed by `python3 scripts/qemu_vm_validation.py` — lazy memory, guards, permissions and fault diagnostics on a disposable disk copy.
- `python3 scripts/qemu_shell_validation.py --powerdown-only` — disk/network smoke checks followed by a real ACPI power-button interrupt and deferred shutdown; see [shell validation](docs/shell_validation.md).
- `make test-ext2` — check rename, sparse files, truncation, full volumes and offline recovery on disposable images. After `make build vm-check-payload`, run `python3 scripts/qemu_vm_validation.py --storage` to check persistence across two QEMU boots.
- `make test-ls test-moe` — focused directory-ordering and editor tests.
- `make test-net test-socket test-tcp test-dns` — protocol, socket, DHCP/policy and resolver regressions.
- `python3 scripts/qemu_moe_validation.py` — real keyboard/editor workflow and same-disk reboot persistence on a disposable copy.
- Boot with `make run` after kernel, IPC, filesystem, or other low-level changes to catch runtime regressions that host tests will miss.

## Repository Layout

```
app/        user programs (doom helpers, shell utilities, demos)
build/      generated artifacts (kernel, userland, disk images, SDK)
docs/       architecture notes, roadmaps, design references
include/    exported kernel/libc headers (mirrors source hierarchy)
src/        kernel and shared libc sources
test/       Unity-based host tests and stubs
user/       libc runtime pieces (crt0, stdio glue) shared by apps
vendor/     third-party dependencies (uACPI, doomgeneric, binutils)
tools/      build helpers and automation scripts
```

Kernel assembly lives in `src/kernel/arch/x86_64/`, alongside the x86-64 C
implementation. Architecture headers live in `include/kernel/arch/x86_64/`.
The build currently targets x86-64 only. Separate builds for other architectures
are future work.

## Contributing

Bug reports, documentation updates, and code patches are welcome. Start with the issues tagged `good first issue` or `nice to have`, and check [`tasks.json`](tasks.json) because it is the source of truth for tracked work. Keep C and assembly changes on the existing two-space, brace-on-same-line style, and update tests or docs when behavior changes. The full workflow lives in [CONTRIBUTING.md](CONTRIBUTING.md) and [CODING.md](CODING.md). Please also review the [Code of Conduct](CODE_OF_CONDUCT.md) and [Security Policy](SECURITY.md) before submitting changes.

## License

MeniOS is released under the MIT License. See [LICENSE](LICENSE) for details.
Bundled third-party components retain their respective licenses. The Terminus
bitmap fonts in `fonts/` are licensed under the SIL Open Font License 1.1; the
original copyright notice and complete terms are in [fonts/OFL.TXT](fonts/OFL.TXT).

## Acknowledgments

Key third-party components:

- [Limine](https://codeberg.org/Limine/Limine) — modern x86-64 bootloader.
- [uACPI](https://github.com/uACPI/uACPI) — ACPI interpreter and tables.
- [doomgeneric](https://github.com/ozkl/doomgeneric) — portable Doom engine interface.
- Terminus Font — console bitmap fonts by Dimitar Toshkov Zhekov.

Special thanks to the broader OSDev community and everyone sharing documentation and tooling that make projects like this possible.

![MeniOS artwork](https://user-images.githubusercontent.com/32979/212723683-73387eaf-4a48-4193-83b6-5ec155360a50.png)
