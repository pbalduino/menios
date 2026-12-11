# Per-Process Virtual Memory

meniOS tracks user virtual address reservations independently from their physical
pages. The VM manager supports demand-paged ELF segments, anonymous mappings,
private file snapshots, and guarded stacks/mappings (issues #413 and #56).
See [User Page Fault Handling](page_fault_handler.md) for fault classification,
permissions, diagnostics, and backing-store ownership.

## Address windows

The kernel and SDK linker share `include/kernel/vm_layout.h`. Addresses are
the same for every PID. Ends in the table are exclusive.

| Use | Start | End | Mapping |
| --- | --- | --- | --- |
| SDK text | `0x00400000` | `0x07fff000` | Read and execute |
| SDK read-only data | `0x08000000` | `0x0ffff000` | Read |
| SDK data, TLS and BSS | `0x10000000` | `0x30000000` | Read and write |
| Main stack payload | `0x3feff000` | `0x3ffff000` | Grows down, one guard page on each side |
| mmap arena | `0x40000000` | `0x80000000` | Anonymous and private file mappings, libc heap, worker stacks, shared memory and device mappings |

The 32 MiB limit on the executable file is checked by `execve`. After loading,
a process can use additional memory in its BSS, stack and mappings. The mmap
arena spans 1 GiB of virtual addresses shared by all of its uses. Available
physical pages, existing reservations and guard pages constrain allocations.
`make check-vm` maps 40 MiB in one process and writes and reads a byte on every
page before unmapping it.

Only actual ELF segments, stacks and mappings consume region descriptors.
The loader and mmap placement rules reserve the gaps without allocating
frames or dummy descriptors. Fork copies reservations and committed pages.
Exec builds the same layout in a fresh root. Worker stacks come from the
mmap arena and keep their guards. Explicit shared-memory and device mappings
use that arena and respect the margins of existing reservations.

For older SDK executables, all loadable bytes can occupy the text window
with the permissions stored in their original program headers. New SDK
images separate code, constants and mutable data.

## Implementation Snapshot

* `vm_regions[]` records each payload range, type, permissions, backing snapshot,
  and committed-page summary. Page tables are authoritative for sparse mappings.
* Stacks reserve `PROC_USER_STACK_SIZE` with one unmapped guard page on each side.
  Four top pages are committed initially for startup arguments; additional pages
  are zero-filled on access. Stack pages are non-executable.
* The ELF loader validates PT_LOAD bounds and the entry point, retains a shared
  immutable copy of the input image, and registers page-aligned regions without
  allocating user frames. First access copies the relevant initialized bytes and
  zero-fills the remainder, including BSS. It preserves the ELF's virtual layout;
  existing holes stay unmapped rather than moving adjacent segments to add gaps.
* Anonymous mmap reserves address space and commits zero-filled pages on access.
  The userland `brk`/`sbrk` compatibility shim (#423) inherits this behavior.
* Private regular-file mappings retain a snapshot read during mmap. Descriptor
  position is preserved, and closing the descriptor does not invalidate the map.
  The page-fault path performs no filesystem I/O.
* Lazy user frames are released through their PTEs. They do not consume entries
  in `user_segments[]`; that legacy tracking remains for explicit physical maps.

## VM Manager API

* `vm_map(proc, params)` registers a lazy reservation. It checks size, alignment,
  address bounds, region capacity, and overlap before changing the region table.
* `VM_REGION_FLAG_GUARDED` reserves an extra page before and after the payload.
  Guards use the payload descriptor rather than consuming extra region slots.
  Region lookup classifies accesses to those margins as guard hits; overlap
  checks include them, so later allocations cannot fill the gaps.
* `vm_unmap(proc, base, length)` requires the whole payload range, releases only
  mapped frames, drops the backing reference, and removes the reservation and
  its guards. Partial unmap remains unsupported.
* `vm_clone(child, parent)` copies committed frames privately and retains backing
  references for untouched pages. It preserves holes, guards, and permissions.
  Copy-on-write and shared file-page caching remain future work.
* Framebuffer mappings borrow their frames. Rollback, unmap and process exit
  remove the page-table entries. A software backbuffer stays allocated while
  the display driver or a mapping holds a reference, including across mode
  changes. Hardware display memory stays outside the page allocator. Fork
  retains the existing private copy of the display view for the child.
* System V shared memory retains its segment-owned frame and attachment lifetimes.

![Framebuffer mapping lifetime](../diagrams/framebuffer_mapping.png)

`make test-vm-region` exercises a partial mapping rollback, a driver dropping
its buffer reference, fork and the PMM bitmap boundary. The guest VM check
also maps `/dev/fb0`, releases display ownership, closes the descriptor, forks
and unmaps the view.

## Process Creation and Exec

`proc_create_user()` creates a private CR3 and guarded stack before registering
ELF regions. `proc_fork()` clones user regions and preserves shared-memory
attachments through their existing inheritance path.

`proc_exec_image()` stages the replacement image and stack in a fresh address
space. On success it releases the old regions, transfers the staged region and
backing ownership, resets fault counters, and installs the new user entry frame.
On failure the staged regions and backing references are released. Argument and
syscall copies validate permissions and populate valid lazy destinations before
accessing them.

## Memory Mapping Syscalls

`SYS_mmap` and `SYS_munmap` expose the VM manager through the libc wrappers in
`src/libc/mman.c`. Anonymous/private mappings use the per-process 1–2 GiB arena,
with guard space included in allocation searches. Freed reservations can be
reused. Invalid sizes, overflow, unaligned offsets/hints, unsupported flags, and
requests overlapping a reservation or guard are rejected.

Regular files support `MAP_PRIVATE` on FAT32 and tmpfs through positional reads.
The mapping is a snapshot: later file changes are not reflected, and private
writes never modify the file. The final partial page is zero-filled. Whole pages
beyond EOF and empty-file mappings are rejected. Shared writable regular-file
mappings, writeback, paging directly from disk on fault, partial unmap, and
`mprotect` are not implemented. Existing `MAP_SHARED` device mappings continue to
use the driver's mmap callback.

NX-capable x86-64 hardware is required for non-executable lazy pages. Read/write
metadata is also enforced for kernel copies, including untouched BSS buffers.
`PROT_NONE` reservations remain unmapped and fault on any access.
As on ordinary x86-64 page tables, a present user page is readable; hardware
permissions independently restrict writes and execution.

## Validation

`make test-vm-region` runs fault-handler and VM lifecycle tests, including sparse
commit, fork/unmap ownership, guard overlap, ELF bounds, and allocation failure.
The regular `make test` target includes these tests. The layout integration run
passed 60 SDK checks on 1, 2, 4, 8 and 16 QEMU CPUs. A saved executable linked
with the preceding compact SDK passed its original 57 checks on two CPUs.

Build the image and payload, run the host VM tests, and boot the QEMU suite with:

```sh
make check-vm
```

The script installs the payload into a disposable image and checks real page
faults, fork isolation, syscall buffers, guards, NX, readonly/PROT_NONE mappings,
and private file snapshots on tmpfs and FAT32. It also checks stack overflow and
a supervisor-only kernel text mapping. To repeat on an existing image with one
configured CPU, run `python3 scripts/qemu_vm_validation.py --cpus 1`.

For issue #59, two children each write to every page of a 16 MiB heap allocation,
then wait on a pipe. While both are alive, the parent reads `/proc/meminfo` and
requires at least 8,192 fewer free physical pages. Each child verifies its own
pattern and exits with the allocation still live. After a warm-up batch, each
of three batches must restore the same free-page count after both waits. The
suite also checks 24 short fork/grow-heap/exit/wait cycles against their own warmed baseline.
`VM_PAGES` records each sample and `VM_BENCH` reports monotonic elapsed time for
the three measured batches. Timing is informational.
