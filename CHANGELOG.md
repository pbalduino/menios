# meniOS changelog

Dates use UTC. Historical entries follow version tags in Git. The 2024-10-29 entry was also published as a GitHub pre-release. `before-tty0` is a development checkpoint inside the v0.1.0 range. Navigation and test references in the v0.2.0 entry describe the tagged source.

## [Unreleased]

### Added

- Added optional kernel allocation profiling, page-backed object caches, small allocation classes and a typed VM region cache. [Measurements and build options](docs/architecture/allocator_diagnostics.md)

### Changed

- Kernel heap growth maps individual physical frames into contiguous virtual ranges. [Heap lifecycle](docs/architecture/kmalloc_vm.md)
- Syscalls share checked user-memory transfers with x86 exception recovery. A Clang check enforces common access rules in CI. [Transfer contract](docs/architecture/per_process_vm.md#supervisor-access-to-user-pages)

### Fixed

- Signal handlers now preserve the interrupted thread’s x87, XMM and MXCSR state, including across nested delivery. [Signal frame](docs/diagrams/signal_stack_frame.png)

## [v0.2.0] — 2027-01-01

### Added

- **Persistent system disk.** The kernel discovers GPT and primary MBR partitions, mounts a writable ext2 root and mounts the FAT32 EFI System Partition at `/boot`. The VFS gained mount/unmount, tmpfs mount options, component-wise symlinks, hard links and inode lifetime across unlink. Ext2 supports replacement rename, sparse files, truncation, persisted ownership and timestamps. Open descriptors and current directories pin mounts. [Filesystem contract](docs/architecture/filesystem.md) · [Disk inspection and recovery](docs/filesystem/README.md)
- **USB and hardware discovery.** PCI root-bridge discovery covers ECAM windows. uACPI gained kernel-backed I/O, IRQ registration and deferred work. `lsh | less` lists detected hardware and driver bindings. xHCI and EHCI support enumeration, hubs, queued transfers and Bulk-Only Transport disks, including partition scans and multiple LUNs. HID keyboards and mice support report parsing and boot fallback. The 8042 driver recognizes standard, wheel and Explorer PS/2 mice. The console `mouse` command shows device identity, coordinates, presses, clicks, drags and scrolling. [USB and pointer devices](docs/architecture/usb.md) · [Mouse event delivery](https://github.com/pbalduino/menios/issues/518)
- **Processes and SMP.** Firmware CPU enumeration, per-CPU data, private stacks, directed interrupts, TLB invalidation and per-CPU queues brought secondary x86-64 processors online. Kernel threads and user pthreads can run on secondary CPUs. PID 1 supervises services and adopts orphaned children. The SDK gained kernel-backed pthreads, futex wait/wake, synchronization primitives, robust mutex recovery, thread-local libc state and GDB inspection. Kernel mutexes gained timed waits, owner tracking and priority handoff. [SMP validation](docs/road/road_to_smp.md) · [Threads](docs/userspace/pthreads.md)
- **Virtual memory and IPC.** Guarded, demand-paged ELF images and private mappings use typed page faults and a per-address-space red-black tree. The default limit is 4,096 reservations. Private mappings support protection changes. POSIX shared-memory objects can present a contiguous mapping backed by scattered frames. Local Unix sockets support descriptor passing, including shared-memory descriptors. This extends the System V shared-memory API from earlier releases. [Address-space layout and limits](docs/architecture/per_process_vm.md) · [IPC](docs/design/shared_memory.md)
- **ELF and SDK.** Static startup runs constructors and handles normal-exit cleanup. The AMD64 loader now accepts supported PIE and interpreted executables. The native interpreter maps dependency graphs, resolves eager relocations, applies RELRO, runs module initializers/finalizers and manages dynamic TLS. The SDK supplies shared libc and libm, runtime plugin loading, opt-in lazy PLT binding and sharing of immutable DSO frames. [Dynamic linker ABI, search rules and limits](docs/userspace/dynamic_linker.md)
- **Networking.** Intel e1000 Ethernet, ARP, loopback, IPv4 routing, ICMP, UDP and TCP gained kernel and libc interfaces. `netctl` provides ping statistics, routes, DHCP status, name resolution and UDP/TCP test clients and servers. DHCP leases, DNS with TCP fallback and boot-time policy in `/etc/network.conf` support persistent network configuration. Readiness support includes `poll`, targeted notifications, `pselect`/`ppoll` and epoll. [Network setup and limits](docs/userspace/network.md) · [Descriptor readiness](docs/architecture/poll.md)
- **Authenticated HTTPS and entropy.** curl, libcurl and the Mbed TLS client port support authenticated HTTP/1.1 over TLS 1.2. Kernel random devices share a generator seeded from virtio-rng. The guest uses a confirmed UTC sample for certificate validity. The standard QEMU launch supplies host UTC and the standard image installs Amazon Root CA 1. `TLS_CA_BUNDLE` selects replacement trust anchors. [TLS configuration and supported profile](docs/userspace/tls.md) · [Randomness and VM restore](docs/architecture/random.md)
- **Native development and utilities.** The guest can assemble, link and inspect ELF files with GNU binutils 2.45 and compile C with x86-64 TCC 0.9.27. The SDK gained x86-64 libm and floating-point environment support. jq 1.8.2 supports regular expressions and decimal handling. New tools include `moe`, `less`, `grep`, `xargs`, `gzip`, `tar`, `ln`, `readlink`, `touch`, `realpath`, `stat`, `head`, `time`, `shutdown`, `uptime`, `motd`, `date`, `tzselect` and cron tooling. Mosh gained executable completion from PATH. The console editor checks saves, detects conflicts and preserves backups. [Native tools](docs/userspace/native_tools.md) · [Editor](docs/userspace/moe.md) · [Clock and cron](docs/userspace/clock_and_cron.md)
- **Unicode and locales.** A shared UTF-8 codec serves the kernel and SDK. The framebuffer console renders Terminus glyphs, PS/2 and USB keyboards feed translated Unicode input, and FAT long names and ext2 paths support UTF-8. The SDK supplies wide stdio, normalization, case handling, regional formatting and message catalogs. Supported profiles include C/POSIX, US English, Spanish and Brazilian Portuguese. [Unicode behavior and coverage](docs/userspace/unicode.md) · [Locale selection](docs/userspace/locales.md)

### Changed

- The standard image builder creates a fresh GPT disk. The legacy FAT32 system root and the boot ESP are read-only. **Back up an existing disk before rebuilding.** The legacy image import option copies the old `/bin` tree. Export other valuable files separately and restore them to the new ext2 volume. Booting from the ISO still requires the matching HDD for userspace. [Build and migration options](README.md#quick-start) · [Offline backup and restore](docs/filesystem/README.md)
- Linux-hosted cross-binutils and binaries that run on meniOS have separate installation paths. Build `binutils-native` before the image to include the guest linker. Static linking remains the SDK default. Select `MENIOS_LINK_MODE=dynamic` to build for the new interpreter and ship compatible DSOs with the executable. [Toolchain layout](docs/tools.md) · [ELF startup contract](docs/design/userland_toolchain.md)
- The libc heap uses an mmap-backed brk compatibility layer. The user allocator releases excess arenas and caches small objects in bounded slabs. The kernel tracks heap commitment and exposes optional allocation profiling through procfs. Timing now distinguishes raw/boot and task CPU clocks, timer delivery and scheduler wake latency. Local timezone data, process accounting and the `ps` display were expanded. [Allocator diagnostics](docs/architecture/allocator_diagnostics.md) · [Timing](docs/architecture/timing.md)
- Docker builds select a usable image tag in detached checkouts and extracted source archives. Native builds pin GNU C11 and document Limine and disk-tool prerequisites. Source directories were reorganized around kernel subsystems. Host, QEMU, gcov and CI checks cover the native toolchain, filesystem images and recovery, IPC, scheduler/VM behavior, ELF lifecycle, TLS, shell and input. Documentation gained subsystem diagrams, userspace guides and reproduction commands. The tree includes the Terminus font license and attribution for imported libraries. [CI workflow](.github/workflows/filesystems.yml) · [Source layout](docs/architecture/code_structure.md) · [Font license](fonts/OFL.TXT)

### Fixed

- Dirty block-cache entries survive writeback failures, concurrent fills remain unique and flushes respect ownership. Ext2 propagates delayed errors to open descriptions and `fsync`. Removing an idle writable USB volume reports lost media on the first unmount and releases it on retry. FAT32 handles long names across cluster boundaries, avoids repeated short-name collision scans and reports richer metadata. AHCI timeout cleanup respects DMA ownership. [Storage error semantics](docs/architecture/filesystem.md)
- Fixed kernel heap boundary, overflow, frame-ownership and reclamation errors. Scheduler fixes cover lost wakeups, condition registration, interrupted waits, task cleanup and remote mutex owners. Descriptor waits detect replacement, and Unix sockets wake writers when peer read shutdown makes progress impossible. [Synchronization](docs/architecture/synchronization.md) · [Socket behavior](docs/architecture/network.md)
- Fixed shell handling of interrupted streams, Delete, looping, redirection and stopped jobs. Directory listings respect mount scope, sort by default and accept a regular file operand. Libc gained reliable exit flushing, dynamic printf width/precision and fixes across filesystem metadata operations and path resolution. [Mosh guide](docs/userspace/mosh.md) · [ls behavior](docs/userspace/ls.md)

### Security

- Hardened syscall user-buffer and path/argument handling. Signal delivery preserves the AMD64 red zone and applies handler masks. Signal return validates user context. Supporting CPUs enable SMEP and SMAP. Framebuffer mappings retain frame ownership through unmap and mode changes, and tmpfs clears sparse gaps.
- Protected boot storage through filesystem mounts and raw-disk writes. Randomness and verified TLS time are invalidated on a detected VM generation change. Physical machines still require a trusted entropy source and verified time. [Boot protection](docs/architecture/filesystem.md) · [TLS operational limits](docs/userspace/tls.md)

### Known limitations

- QEMU is the validated target. Physical controller routing, laptop trackpads, trusted entropy and clock behavior still need hardware tests. EHCI companion devices may require UHCI/OHCI. Network support targets IPv4 and e1000. Multiuser access enforcement remains future work.
- Preservation of floating-point and SIMD registers across asynchronous signal handlers remains under investigation. [Signal ABI tracking issue](https://github.com/pbalduino/menios/issues/482)
- The framebuffer and Doom port are available. Pixman 0.46.4 has test-only scalar and SSE2 builds and a guarded upstream row regression. Installing a supported Pixman SDK package, validating accelerated rendering, porting Cairo, and delivering a compositor/window manager remain open. Native GCC and its C++ runtime also remain separate work. [Pixman status](https://github.com/pbalduino/menios/issues/481) · [Graphics architecture](docs/architecture/gui.md)

[Full changes since v0.1.666](https://github.com/pbalduino/menios/compare/v0.1.666...v0.2.0)

## [v0.1.666] — 2025-10-20

- **Added** the Doomgeneric userland port, raw keyboard input and a mapped framebuffer with selectable modes, backbuffer flushing and console restoration. The packaged executable uses an IWAD supplied separately.
- **Added** a dedicated x86-64 userspace SDK and documented the syscall ABI. Userland gained a thread-safe buddy allocator, procfs memory reporting, buffered and formatted stdio, scanf, environment, filesystem and time functions. Added clocks, nanosleep, interval timers, alarms and `.moshrc`.
- **Changed** system calls from `int 0x80` to the AMD64 `syscall` instruction. FAT32 gained writable files, creation/truncation and cache-backed readahead/write-behind. The scheduler integrated waitpid, signals and uACPI sleep/events.
- **Fixed** allocator alignment, coalescing, allocation failure and double-free handling, user fault containment, full-width syscall return values, signal stack handling and Doom input/rendering failures. [Comparison](https://github.com/pbalduino/menios/compare/v0.1.0...v0.1.666)

## [v0.1.0] — 2025-10-09

- **Added** PID 1, VFS-backed exec, tty console, devfs and tmpfs. Mosh gained pipelines, redirection, jobs, foreground/background control, command history/search, completion, environment variables and the beginnings of shell scripting. `ps` and `kill` exposed process control.
- **Added** named pipes, signal syscalls and user handlers, ioctl, System V shared memory with attachment cleanup, working-directory syscalls and disk I/O scheduling.
- **Fixed** pipe interruption, console I/O and process launch during shell bring-up. The tag predates the “SHELL READY” milestone entry dated 2025-10-13. [Comparison](https://github.com/pbalduino/menios/compare/v0.0.4...v0.1.0)

## [v0.0.4] — 2025-09-29

- **Added** ring-3 execution with a TSS, private page tables, an embedded ELF demo, syscall dispatch, fork/exec, mmap, file descriptors, pipes and stdin. Added atomic operations, spinlocks, counting semaphores, reader/writer locks and priority-based preemptive scheduling with condition variables.
- **Added** ACPI device/driver enumeration, PS/2 scancode decoding, ANSI console handling, AHCI DMA storage, a block cache, FAT32 access, the VFS and basic filesystem syscalls.
- **Fixed** page-table walking, page-fault and general-protection diagnostics, interrupt stack alignment, thread exit and heap allocation failures. The project adopted the MIT license and added contribution and security guidance. [Comparison](https://github.com/pbalduino/menios/compare/0.0.3_20241029...v0.0.4)

## [0.0.3_20241029] — 2024-10-29

- **Added** a physical page bitmap and early kernel memory allocation/mapping, the Unity host tests, updated Terminus glyphs and Limine 8.x boot support. Replaced the initial ACPICA integration with uACPI and added LAPIC timer and RTC support.
- **Fixed** kernel-thread execution and context switching. A bootable HDD and a QEMU invocation accompanied the GitHub pre-release. [Published pre-release](https://github.com/pbalduino/menios/releases/tag/0.0.3_20241029) · [Comparison](https://github.com/pbalduino/menios/compare/v0.0.2...0.0.3_20241029)

## [v0.0.2] — 2024-08-20

- **Changed** the kernel and build around a fresh ELF kernel and a multistage Docker build.
- **Added** GDT/IDT setup and fault handlers, early multiprocessor initialization, memory-map reporting, LAPIC setup, serial output and a file/stdout abstraction. The tag annotation records this as an unfinished second attempt. [Comparison](https://github.com/pbalduino/menios/compare/v0.0.1...v0.0.2)

## [v0.0.1] — 2023-08-30

- **Added** an experimental x86 bootloader, C kernel, formatted console output, paging, exceptions, PCI/ATA discovery, keyboard and early shell work. After restarting the kernel, development brought up keyboard interrupts, timers and early heap code.
- This first historical tag records a prototype. Some experiments were superseded during the restart. [History through v0.0.1](https://github.com/pbalduino/menios/commits/v0.0.1/)

[Unreleased]: https://github.com/pbalduino/menios/compare/v0.2.0...trunk
[v0.2.0]: https://github.com/pbalduino/menios/releases/tag/v0.2.0
[v0.1.666]: https://github.com/pbalduino/menios/tree/v0.1.666
[v0.1.0]: https://github.com/pbalduino/menios/tree/v0.1.0
[v0.0.4]: https://github.com/pbalduino/menios/tree/v0.0.4
[0.0.3_20241029]: https://github.com/pbalduino/menios/tree/0.0.3_20241029
[v0.0.2]: https://github.com/pbalduino/menios/tree/v0.0.2
[v0.0.1]: https://github.com/pbalduino/menios/tree/v0.0.1
