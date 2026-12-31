# Userland ELF loader

The kernel starts the embedded init image with `proc_create_init` and loads
filesystem executables through `proc_exec_image`. Exec selects the static or
interpreted path in `elf64_load_exec`. Both use the
[per-process VM layout](per_process_vm.md#address-windows).

The static loader accepts little-endian x86-64 ET_EXEC images. It validates
the program header table, file and memory extents, the virtual window of each
nonempty PT_LOAD and the executable segment containing the entry point.
The SDK linker script and the loader consume the same window definitions.

Each segment reserves a page-aligned range and retains a reference to the
immutable image snapshot. The first access allocates a frame, copies the
initialized portion and zero-fills the rest. Segment flags determine write and
execute permissions. The previous SDK used compact images starting at 4 MiB,
including combined writable/executable loads. The loader preserves their ELF
permissions when the entire image fits the compact window.

A failed load rolls back the reservations and backing references it acquired.
Exec stages the replacement address space before installing it. A malformed ELF
returns `ENOEXEC` and the caller keeps its previous image. A failure to load
the embedded boot image halts startup.

Inspect an SDK executable with `readelf -lW build/bin/vm_check.elf`.
`make test-vm-region` checks malformed segments, layout boundaries and rollback.
`make check-vm` exercises the new image, read-only data, guards and lazy BSS
inside the guest.

## Interpreted executables

The kernel stages a fixed ET_EXEC or PIE main and the target ET_DYN interpreter
in disjoint guarded reservations. It validates file extents, page congruence,
entry, PT_INTERP and the program-header address. After both images and the
initial stack are ready, exec transfers to the interpreter. Startup failures
leave the caller's executable, descriptors and other threads in place.

The userspace interpreter maps DSOs, resolves symbols, applies RELA entries,
seals RELRO and validates callbacks. The dynamic startup object initializes
per-module TLS and the process runtime before invoking application code. The same interpreter handles later plugin loads and releases. Fully file-backed immutable DSO pages can share physical frames across processes.
[Initial stack](per_process_vm.md#interpreter-process-entry) ·
[Interpreter and lifecycle ABI](../userspace/dynamic_linker.md)

![Kernel, interpreter and shared libc execution paths](../diagrams/dynamic_linking.png)
