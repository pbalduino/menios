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

## Supervisor access to user pages

At startup each x86-64 CPU checks CPUID leaf 7, subleaf 0, and independently
enables the SMEP and SMAP features it reports. SMEP blocks instruction fetches
from user pages while the kernel is executing. SMAP blocks ordinary kernel data
accesses through user mappings while the access-control flag (AC) is clear.
See the paging access-rights section in volume 3A of the
[Intel system programming guide](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html).

Syscall code imports data with `uaccess_read` and exports it with `uaccess_write`.
Use `uaccess_string` for a bounded NUL-terminated string and `uaccess_pointer_at`
for each element in an argument vector. Pointer fields in copied structures still
belong to the caller. Zero-length transfers inspect neither operand. The underlying
`proc_user_copy_in` and `proc_user_copy_out` check the region and effective page-table permissions
in the requested direction, resolving demand faults before copying. With
interrupts masked and the target page tables active, the copy routine sets AC
with `stac`, copies the bytes with `rep movsb`, and immediately clears AC with
`clac`. On CPUs without SMAP the same validated copy uses plain `rep movsb`.
The fast syscall masks AC on entry. Interrupt, exception and compatibility
syscall handlers clear live AC before calling C. The interrupt return frame
retains the flags for the interrupted context.

If the transfer faults at the registered copy instruction, the x86 handler checks
the active transfer context and the remaining byte count before using its recovery
entry. The caller regains its original page tables and interrupt state. Discard the
kernel snapshot after a failed read. A failed write can have modified a prefix
of the destination. The syscall defines whether the caller sees an error or a
short result. File and socket helpers in `user_buffer.h` also support trusted
kernel callers. Their user-mode path goes through the same checked transfers.

When changing a syscall, trace its arguments through delegated helpers and driver
callbacks. Check the direction and byte count before transferring, validate vector
bounds before multiplying and copy nested data before retaining it across a wait.
`make check-uaccess` runs Clang on kernel C units using syscall frames or checked
access and verifies the architecture transfer boundary in kernel source and headers.
It checks local aliases, direct calls within the same translation unit, pointer
fields of imported structures, memory operations and callback arguments. It also
checks compile-only fixtures in `test/uaccess`. Review cross-unit forwarding,
integer encodings, pointer lifetimes and assembly manually. Architecture and VM
maintainers should review the instruction and raw-copy allowlist whenever the
transfer interface changes.

### Syscall buffer regression coverage

The VM runner requires the named guest cases below. The IPC runner exercises
Unix sockets and shared memory separately. The host poll fixture controls the
timer tick so a permission change during a wait has deterministic ordering.

| Interface | Transfer | Current checks |
| --- | --- | --- |
| File I/O | `write` reads the caller's bytes. `read` writes to the destination. | `file-buffer-permissions` checks rejected buffers and the next read on the same descriptor. `copy-to-untouched-bss` covers lazy destination pages. |
| File metadata | `stat` reads a pathname and writes a structure. | `stat-buffer-permissions` checks a structure spanning two pages, a read-only destination and success after write access is restored. |
| Directories | `SYS_LISTDIR` reads a path and writes newline-delimited names. | `listdir-output` queries the byte count, checks `ENOSPC` for a short buffer, verifies the exact-fit boundary and checks the optional trailing NUL and the `null` entry in a cross-page listing of `/dev`. |
| Execution | `execve` reads a path, pointer vectors and NUL-terminated strings. | `exec-user-page-boundaries` exercises page-end strings and vectors. Host exec tests check copy failures and argument cleanup. |
| Descriptor readiness | `poll` reads descriptor interests and writes readiness. | `poll-buffer-permissions` spans two pages, checks readiness on each side of a pipe and calls `poll(NULL, 0, 0)`. `poll-timeout-writeback` waits on an empty pipe, checks the deadline against the guest monotonic clock, and verifies that the same descriptor reports a subsequent write. The host test `test_poll_copy_out_after_wait` checks `EFAULT` at completion, waiter cleanup and a successful retry. |
| Terminal and framebuffer | A query writes geometry or updates a request header and a nested array. | `tty-window-size` and `framebuffer-mode-queries` exercise the public ABI. The host ioctl test independently controls the write permission of each output. |
| Time and signals | Clock queries write timespecs. Signal delivery writes a frame which sigreturn reads. | `extended-clocks`, `signal-handler-mask`, `sigsuspend-handler-mask` and `signal-fp-state` cover ordinary queries, masks and handler return. |
| Futexes and shared memory | Futex calls read aligned words. Shared mappings also have a lifetime across waits, forks and descriptor closure. | `futex-wait-requeue`, `futex-cancel-fork-unmap`, `user-shared-remap` and `shared-surface-permissions` run in the guest. |
| Unix sockets | `sendmsg` reads message data and control records. `recvmsg` returns data and descriptor information. | The guest IPC payload transfers buffers and file descriptors. Its datagram test sends two segments of two and three bytes, receives them in segments of three and two bytes, and checks that the queue is empty after one receive. |

The diagnostic kernel runs `POLL_COPY_OUT_SELFTEST` at boot. It gives a private
task a pipe and one writable user page for its poll descriptor. Once the waiter
is registered, a boot-only event changes the page to read-only, verifies its
effective page-table permissions and writes a byte to the pipe. The checked
writeback must return `EFAULT`, preserve the original descriptor and detach the
waiter and its subscription. After restoring write access the same descriptor
must report `POLLIN`. The kernel serializes that event before starting userspace.
The check covers the registered wait and writeback in a fixed order. Interleavings
between independently scheduled user threads remain outside this fixture.

CI builds this image with `MENIOS_UACCESS_SELFTEST`. The VM runner requires both
boot markers when passed `--uaccess-selftest` and runs the regular userspace suite
afterwards. To repeat against the diagnostic disk produced by the workflow, run
`python3 scripts/qemu_vm_validation.py --image build/test/uaccess.hdd --uaccess-selftest --cpus 2 --cpu-protection both`.
The standard kernel omits the fixture. Broader syscall error coverage and the
remaining isolation checks are tracked in [#507](https://github.com/pbalduino/menios/issues/507).

After building the disk image and VM test payload, exercise the four feature
combinations with QEMU. The runner reads CR4 on every vCPU and then runs the
guest VM suite, including cross-page copies, terminal I/O and worker migration.

```sh
make build vm-check-payload
for mode in none smep smap both; do
    python3 scripts/qemu_vm_validation.py --cpus 4 --cpu-protection "$mode" || exit 1
done
```

These configurations have been validated under emulation. Repeat the checks
on physical processors when meniOS supports a hardware test target.

## Implementation Snapshot

* Each dynamically allocated region descriptor records each payload range, type, permissions, backing snapshot,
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

## Ordered region map

The process-group leader owns a zero-initialized root. Kernel-only tasks allocate
no region descriptors. Each reservation uses one 112-byte descriptor on x86-64,
including its intrusive node. The default `CONFIG_VM_REGION_LIMIT` is 4,096
entries per address space, or 448 KiB of descriptor payload at capacity.
Allocator overhead is additional. The map records its current count and peak.
The kernel heap can still fail to grow under fragmentation. A quota or metadata
allocation failure makes an otherwise valid mmap return `ENOMEM`. Exact unmap,
rollback and teardown require no additional region allocation.

The ordering key is the inclusive start of the reservation, including a leading
guard. Ends are exclusive. A lower-bound search and its predecessor identify a
containing region or the next occupied range in O(log n). Automatic placement
walks successors past occupied spans and wraps once through the mmap arena.
Finding a suitable gap costs O(log n + k) for k visited regions. Rotations keep
other descriptors at stable addresses. Removing a region invalidates that
pointer. [Tree interface and ownership](../design/rbtree.md)

Syscalls enter with interrupts masked. Remote user CPUs hand kernel entry to
the BSP, and remote user faults retry there before the region lookup. Validation
and user-copy hold interrupts disabled. Region mutations and PTE updates run on
the BSP. Snapshot I/O completes before gap selection and publication. No raw
region pointer crosses blocking I/O. Fork quiesces peer execution before cloning.
Unmap detaches PTEs through the PMM, with its existing TLB invalidation, before
dropping backing and metadata. Exec stops sibling threads, tears down the old
map and moves the staged root. Failed staging frees only the staged map.

### Validation

`make test-vm-region` compares lookups and gap placement with a page-by-page
oracle, injects descriptor and mapping failures, and exercises a fragmented
heap with 128 available descriptor-sized holes. The following measurements
come from one Linux host-test run. Each lookup probes a payload, guard or hole.
The final column combines hole selection and retirement of the regions.

| Regions | Mean comparisons per lookup | Mean comparisons per placement | Insert all (µs) | Look up 4n addresses (µs) | Place and retire (µs) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 32 | 4.98 | 4.06 | 9 | 16 | 13 |
| 128 | 6.95 | 5.77 | 52 | 81 | 49 |
| 512 | 8.94 | 7.72 | 181 | 389 | 208 |
| 1024 | 10.03 | 8.66 | 416 | 892 | 445 |

The VM guest touches both ends of 128, 512 and 1,024 independent private pages,
forks and checks data isolation, then retires every mapping. The exec cases
exercise both the leader and a worker thread. The IPC guest passes and replaces
buffers for 32 concurrent client-style views, plus a separate Full HD workload.
The existing arena, file-descriptor, thread and System V attachment limits
still apply independently.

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
* Each POSIX `MAP_SHARED` view occupies one region and retains a page vector and
  a byte offset. The VM installs each frame at the next virtual page and rolls
  back installed PTEs on failure. Fork reproduces the view from the vector and
  offset with its original permissions, including NX. Close and unlink cannot
  invalidate a live view. [POSIX backing lifetime](../design/shared_memory.md)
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

Regular files support `MAP_PRIVATE` on ext2, FAT32 and tmpfs through positional reads.
The mapping is a snapshot: later file changes are not reflected, and private
writes never modify the file. The final partial page is zero-filled. Whole pages
beyond EOF and empty-file mappings are rejected. Shared writable regular-file
mappings, writeback, paging directly from disk on fault and partial unmap remain outside this ABI. Existing `MAP_SHARED` device mappings continue to
use the driver's mmap callback.

NX-capable x86-64 hardware is required for non-executable lazy pages. Read/write
metadata is also enforced for kernel copies, including untouched BSS buffers.
The SDK exposes `getpagesize()` and `mprotect()`. A private mmap payload accepts
page-aligned protection changes, with length rounded up. Each change must fit
in one payload. Guards, device/SHM views, thread stacks and the static image
are excluded. Accepted modes are NONE, R, RW and RX. A file snapshot can only
restore permissions requested when mapped. Guards and gaps return ENOMEM,
disallowed permissions return EACCES, and malformed arguments return EINVAL.

Protection runs split and coalesce inside the reservation. Fork copies them,
and munmap still takes the complete original mapping. Permission changes quiesce
sibling users and invalidate cached translations. A resident PROT_NONE page
keeps its private frame with the user bit cleared. Untouched pages acquire the
current protection when first faulted in.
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
and private file snapshots on tmpfs and the HDD root (ext2 by default). It also checks stack overflow and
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

## Private image reservations

The SDK entry point `menios_map_image(fd, hint, span, alignment, segments, count)`
in `<menios/image.h>` maps up to 64 ordered segments in one operation. The fd
must be readable and identify a regular file with execute permission bits on
an executable mount. Snapshot size is limited to 32 MiB. Closing the fd or
unlinking the file leaves the private mapping valid.

Span is a positive page multiple. Alignment is a power of two at least as large
as a page. A null hint selects an aligned gap in the mmap arena. A nonzero hint
requires that exact base, including room for the guards. A collision returns
EEXIST. Each segment supplies its relative byte offset, memory size, file byte
offset, file size and R, RW or RX permissions. File-backed displacements must
be congruent modulo page size. Page-rounded segments must be disjoint. Faults
copy only the specified bytes and zero the rest of each page.

The region tree records ownership of the two outside guards, all interior
holes and all payloads. Allocation or validation failure removes the staged
nodes. Fork preserves the image layout and copies private resident pages.
Use mprotect within a single segment to reduce or restore its original access.
Use munmap with the returned base and complete span to release the image.

## Interpreter process entry

Exec stages the program, interpreter and initial stack in a new address space.
The target interpreter path is `/lib/ld-menios-x86-64.so.1`. An interpreted
ET_EXEC uses its linked addresses. PIEs and the ET_DYN interpreter receive
independent aligned spans in the mmap arena. Each image must include the
program headers in a readable LOAD and the entry in file-backed executable
bytes. The kernel rejects overlapping pages, W+X, an unexpected interpreter
path and a recursive PT_INTERP. The static SDK keeps its register startup ABI.

At interpreter entry RSP is 16-byte aligned. The stack holds argc, argv and
a null pointer, envp and a null pointer, then auxiliary type/value pairs
terminated by AT_NULL. AT_PHDR, AT_PHENT, AT_PHNUM and AT_ENTRY describe the
main executable. AT_BASE gives interpreter load bias, AT_MENIOS_BIAS gives
main load bias and AT_PAGESZ gives the page size. AT_SECURE is zero under the
current single-user exec model. The ABI omits AT_RANDOM, AT_EXECFN and IDs.
The interpreter receives control before application code.

## Upstream Pixman guard regression

On the Linux SDK build host, use Meson, Ninja and the Pixman 0.46.4 release
archive. The opt-in fixture verifies the archive digest, lets Meson probe the
target SDK, then builds separate scalar and SSE2 versions of Pixman and its
upstream fence-image-self-test. The test-only patch checks WIFSIGNALED and
SIGSEGV after fork because meniOS reports fatal user page faults through
waitpid. The upstream fence allocator and guarded-row checks run intact.

```sh
make sdk
sh test/pixman_fence/build.sh /path/to/pixman-0.46.4.tar.gz
python3 scripts/qemu_iso_validation.py --pixman-fence
```

The two guest builds exercised six pixel formats, eight expected faults per
format and 96 distinct child processes. Valid 33-pixel OVER rows placed at
the end of accessible pages matched both the independent ARGB oracle and
canary-padded rows. The broader Pixman port and preemption suite are tracked
in #481 and #484.

## Resident shared-library pages

SYS_MAP_IMAGE retains an immutable file snapshot for each mapping. When
faulting a complete read-only or RX file page, the kernel looks up the
VFS mount device, inode and file offset, and compares all 4096 snapshot bytes
before reusing a resident frame. A rewrite, unlink or inode reuse preserves
older views. Partial pages, writable segments, GOT, TLS and BSS have private
frames. Fork can refault immutable image pages from their original snapshot.

The cache holds up to 512 frames. At capacity, an unmatched page is privately
allocated. Each installed PTE owns one reference. Unmap detaches the PTE
before releasing that reference and the last release frees the frame.
Userspace page faults and address-space mutations run on the bootstrap CPU.
Image teardown quiesces sibling threads before invalidation. The
`image_shared_frames`, `image_shared_mappings` and `image_private_pages`
fields of `/proc/meminfo` describe resident image pages. PMM physical
totals already include the underlying frames once. [Guest measurements](../userspace/dynamic_linker.md#guest-regression-and-measurements)
