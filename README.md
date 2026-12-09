# MeniOS

<img alt="MeniOS screenshot" src="https://github.com/user-attachments/assets/90634816-da18-4e3c-8132-bba2ea291940" width="640">

> A hobby x86-64 operating system written in C and Assembly. Doom runs in userland today; the long-term target is reliable boots on real hardware.

## Overview

- Limine-based boot, SMP-ready kernel, and uACPI hardware discovery.
- Preemptive scheduler with fork/exec/wait, signals, shared memory, and fast syscalls.
- Virtual file system with FAT32 read/write, block cache, and `/dev` nodes (`null`, `zero`, `tty0`, `fb0`).
- Mosh interactive shell (history, completion, job control), moe text editor, and core `/bin` utilities.
- e1000 networking with IPv4/ARP/ICMP, UDP/TCP sockets, DHCP, DNS and persistent boot configuration.
- doomgeneric port bundled as a userland game target.
- Vendored [Tiny C Compiler (TCC) 0.9.24](https://bellard.org/tcc/) under `vendor/tcc-0.9.24/`.
- Vendored [GNU binutils 2.45](https://www.gnu.org/software/binutils/) under `vendor/binutils-2.45/` for native assembler/linker work.

## Goals

- ✅ Run classic Doom in userland
- 🚀 Bring-up on real hardware (current long-term objective)
- 🎨 Complete graphical user interface with compositor and window manager (next major milestone)

## Quick Start

### Prerequisites

| Platform | Requirements |
|----------|--------------|
| Linux    | `gcc`, `make`, `ld`, `qemu-system-x86_64` |
| macOS    | `docker`, `make`, `qemu-system-x86_64`, optional `x86_64-elf` toolchain via Homebrew |

An `x86_64-elf` cross-compiler is preferred; the build falls back to the host compiler when unavailable.

The guest CPU must support x86-64 with NX (execute-disable) for protected user pages.
The default QEMU CPU provides this capability.

### Build & Run

```bash
make binutils    # build the native binutils toolchain into build/bin/
make userland    # build libc and user programs only
make build       # build kernel + disk image (runs userland build when needed)
make run         # launch meniOS in QEMU
make check       # run cppcheck against kernel sources
```

To point at a custom toolchain:

```bash
export MENIOS_HOST_CC=/opt/cross/bin/x86_64-elf-gcc
export MENIOS_CROSS_PREFIX=x86_64-elf   # default prefix
```

## Userland Tools

MeniOS ships with a growing collection of userland utilities in `/bin`:

### Shell & Core Utilities
- **mosh** — Interactive shell with history, tab completion, and job control
- **[moe](docs/userspace/moe.md)** — meniOS editor: multiline editing, scrolling, undo and verified saves with backups
- **[ls](docs/userspace/ls.md)** — Sort names by default; `ls -U` preserves directory enumeration order
- **cat**, **echo**, **env**, **true**, **false** — Standard POSIX utilities
- **touch** — Create files and update timestamps
- **realpath** — Canonicalize file paths
- **head** — Display first lines of files
- **stat** — Display detailed file metadata (validated)
- **shutdown** — Clean ACPI power-off (#372)

### Networking

- **[netctl](docs/userspace/network.md)** — Inspect interfaces/routes/ARP, manage DHCP and network policy, resolve DNS names, and ping an address or hostname
- **`/etc/network.conf`** — Persistent per-interface DHCP/static/disabled configuration and DNS servers, applied by an init-supervised service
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

All binutils tools fully operational on meniOS!

### Example Workflow

```bash
# In meniOS shell (/bin/mosh)
cd /HOME

# Assemble, link, and inspect a binary
as --64 -o hello.o HELLO.S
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

The complete binutils 2.45 suite is fully operational on meniOS with native metadata support on tmpfs and FAT32. Core tools, including `ar` and `ranlib`, now preserve permissions when working in `/tmp` or FAT-based paths; read-only pseudo filesystems (`/dev`, `/proc`) continue to refuse metadata changes by design.

**Implementation Details:**
- Native syscalls: `chmod`/`fchmod`/`utime` implemented across tmpfs and FAT32 (pseudo-fs remain read-only and ignore metadata changes)
- FAT32 stat metadata now surfaces DOS attributes and timestamp fields (archived/hidden/system flags preserved)
- Host harness: Forwards metadata operations to host OS for cross-platform testing
- Printf formatting: Dynamic field width support (`*`) enables proper table display in `size`

**Verification:** Complete native validation sweep performed on 2025-10-29 confirmed all 11 tools working correctly.

See [issue #191 (CLOSED)](https://github.com/pbalduino/menios/issues/191) for the complete binutils integration documentation.

## Documentation

- [Roadmaps](docs/road/) — milestone breakdowns for shell, buddy allocator, GCC toolchain, Doom integration, **GUI stack**, and more.
  - [docs/road/road_to_gui.md](docs/road/road_to_gui.md) — complete GUI roadmap (Cairo, compositor, window manager, desktop environment)
- [moe](docs/userspace/moe.md), [ls](docs/userspace/ls.md), and [network usage](docs/userspace/network.md) — guest commands, examples and limits.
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

IPv4 UDP and TCP sockets and libc A/PTR DNS resolution are implemented. IPv6,
fragmentation, forwarding, TLS and general-purpose connection tools remain
outside this delivery; [issue #431](https://github.com/pbalduino/menios/issues/431)
tracks the remaining work. Physical hardware has not yet been validated.

## Testing

- `make test` — build and run the host Unity suite (uses Docker automatically on macOS).
- `make coverage` — rerun the suite with `gcov` instrumentation and write a summary to `build/gcov/summary.txt`.
- `make coverage-report` — regenerate the coverage summary from existing `.gcda/.gcno` data.
- `make test-scheduler test-block-cache test-workqueue test-exception-log` — focused wakeup, concurrent cache, IRQ submission and diagnostic regressions.
- `make build vm-check-payload` followed by `python3 scripts/qemu_vm_validation.py` — lazy memory, guards, permissions and fault diagnostics on a disposable disk copy.
- `python3 scripts/qemu_shell_validation.py --powerdown-only` — disk/network smoke checks followed by a real ACPI power-button interrupt and deferred shutdown; see [shell validation](docs/shell_validation.md).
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
