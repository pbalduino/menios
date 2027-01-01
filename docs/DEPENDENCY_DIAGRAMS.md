# Project diagrams

The project map covers the 492 issues through #518. The full view records the v0.2.0 source release (#515). [Release history](../CHANGELOG.md) The 2026-12-31 update records the delivery of the dynamic linker (#346), per-module TLS (#496), shared SDK (#497), plugin API (#498) and memory-sharing and lazy-binding optimizations (#499). The compiler view follows SDK prerequisites. The libc and full views include all nine phases.
[Interpreter ABI and regressions](userspace/dynamic_linker.md)

The hardware and full views record the USB host, transfer, enumeration, hub, HID and storage work (#121–#126). The libc and full views show the seven prerequisites of the Unicode regression suite (#134). The hardware and full views show how the pointer registry (#517) feeds the PS/2 and USB mouse drivers (#143 and #144) and the console command and event display (#516 and #518). The storage diagram shows removable LUNs and their partitions. [USB architecture and validation](architecture/usb.md)

The full view includes the intrusive tree (#490), its VM region-map consumer (#489) and downstream GUI scale validation. The full and libc views include the 2026-12-29 local IPC and shared-surface backing updates (#105, #401 and #488) and the completed SDK lifecycle prerequisite (#487) for the Pixman build (#481). They were updated on 2026-12-19 for the Unicode console, keyboard, filenames, text processing and regional locales (#128–#133), UTF-8 codec (#127) and wide-character libc support (#343). The other focused views were last checked on 2026-12-17. Green boxes are closed issues
and yellow boxes are open issues. A solid arrow runs from a prerequisite to
the issue that uses it. Dashed blue arrows connect a subtask to its tracker.
A dotted arrow identifies a duplicate. Closure can also mean that work moved to
another issue, as happened with #341 and the socket tracker #71.

| View | Contents | Source | Image |
| --- | --- | --- | --- |
| Native compilation | TCC #190 and its signal, math and native binutils dependencies | [DOT](diagrams/issue_dependencies_critical.dot) | [PNG](diagrams/issue_dependencies_critical.png) |
| libc | SDK facilities, static ELF lifecycle, POSIX threads, sockets and descriptor readiness | [DOT](diagrams/issue_dependencies_libc.dot) | [PNG](diagrams/issue_dependencies_libc.png) |
| Hardware | ACPI, PCI, USB, e1000, host IPv4, socket delivery and audio | [DOT](diagrams/issue_dependencies_hardware.dot) | [PNG](diagrams/issue_dependencies_hardware.png) |
| USB stack | Host controllers, hub enumeration, HID input, removable disks and live inventory | [DOT](diagrams/usb_stack.dot) | [PNG](diagrams/usb_stack.png) |
| ext2 unmount | Writeback, permanent media removal and retry behavior | [DOT](diagrams/ext2_unmount.dot) | [PNG](diagrams/ext2_unmount.png) |
| Full project | All issues in the snapshot, including issues with no recorded relationship | [DOT](diagrams/issue_dependencies_full.dot) | [PNG](diagrams/issue_dependencies_full.png) |
| Signal delivery | AMD64 user stack at handler entry, including the red zone and optional signal information | [DOT](diagrams/signal_stack_frame.dot) | [PNG](diagrams/signal_stack_frame.png) |
| Framebuffer mappings | Display memory, backbuffer references and the lifetime of a forked copy | [DOT](diagrams/framebuffer_mapping.dot) | [PNG](diagrams/framebuffer_mapping.png) |
| Kernel randomness | First seed, periodic reseeding, request limit and VM restore | [DOT](diagrams/kernel_random.dot) | [PNG](diagrams/kernel_random.png) |
| Default disk | BIOS boot partition, FAT32 ESP, ext2 root, VFS mount paths and removable USB disks | [DOT](diagrams/storage_layout.dot) | [PNG](diagrams/storage_layout.png) |
| Dynamic linking | Executable startup, shared DSO mappings, TLS and runtime loading | [DOT](diagrams/dynamic_linking.dot) | [PNG](diagrams/dynamic_linking.png) |
| Kernel dispatch | User pthread placement, service on the bootstrap processor, blocking and wakeup | [DOT](diagrams/kernel_dispatch.dot) | [PNG](diagrams/kernel_dispatch.png) |

The full graph includes GitHub blocking relations and sub-issues, prerequisites
listed in issue descriptions, and the implementation relations shown in the
focused views. Issue labels give the status explicitly so they remain readable
in monochrome. The [SMP roadmap](road/road_to_smp.md) describes the execution
paths shown in the dispatch diagram.

The full graph includes the SQLite port (#466) used by hibernation metadata,
the package database and structured logging. Archive support (#467) supplies
tar and gzip for timezone data. Symbolic links (#468) work in tmpfs and ext2.
The edge from ext2 (#227) records the dependency for persistent links used by the system image. The libc and full views
show #342 as a duplicate of the completed locale framework (#133).

After editing documentation, check which diagrams describe the changed facts.
For a change to an issue's status or dependencies, review both the full graph
and any focused view that includes the issue. For an architecture change,
review diagrams that show the affected components or execution paths.
Update each affected DOT source and regenerate its PNG in the same commit
as the documentation.

To regenerate all PNGs, run Graphviz from the repository root. Each source
specifies its layout where it differs from the default.

```sh
for source in docs/diagrams/*.dot; do
    dot -Tpng "$source" -o "${source%.dot}.png"
done
```
