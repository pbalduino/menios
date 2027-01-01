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

### Adversarial user-pointer suite

`test/user_uaccess_check.c` adds three guest cases to the VM suite. Each table
row names one pointer argument, its direction (input, output, both or a
NUL-terminated string) and the bytes the kernel transfers through it. A new
syscall adds a row, plus prepare/after hooks when it consumes queued state.

| Family | Rows |
| --- | --- |
| File and pipe data | `read`, `write`, pipe `read` |
| Pathnames and exec | `open`, `stat`, `chdir`, `mkdir`, `unlink`, `readlink`, `SYS_LISTDIR`, `shm_open`, `execve` path, `argv`, `argv[0]` and `envp` |
| Results | `fstat`, `stat`, `readlink`, directory listing, `getcwd`, `pipe`, `getrandom`, `shmctl(IPC_STAT)` |
| Time and signals | `nanosleep`, `clock_gettime`, `clock_getres`, `gettimeofday`, `time`, `setitimer` (new and old), `getitimer`, `sigprocmask` (set and old), `sigaction` (new and old), `sigpending` |
| Readiness and waits | `poll`, `ppoll` timeout and mask, `select` set and timeout, `epoll_ctl`, `epoll_wait`, futex word, `TIOCGWINSZ`, `waitpid` status |
| Unix sockets | `sendto`, `sendmsg` header, vector array, vector base, control and name, `bind`, `setsockopt`, `recvfrom` data, address and length, `recvmsg` header, vector array, vector base, name and control, `getsockname` address and length, `getsockopt` value and length |
| UDP over loopback | `sendto` data and address, `recvfrom` data and address, `bind`, `getsockname` |

Every row runs against these address classes:

| Class | Placement | Expected result |
| --- | --- | --- |
| `null` | 0 | `EFAULT`, unless the row documents an optional argument or another errno |
| `unmapped` | below the ELF text base, where no region is created | `EFAULT` |
| `guard` | the lower guard page of an anonymous mapping | `EFAULT` |
| `prot-none` | a `PROT_NONE` page | `EFAULT` |
| `readonly` | a read-only page | the row's valid result for input, `EFAULT` for output |
| `valid-prefix` | a writable page followed by `PROT_NONE` | exact result if the required bytes fit, otherwise `EFAULT` with the prefix unchanged except for complete directory entries |
| `kernel`, `noncanonical` | `0xffffffff80000000`, `0x8000000000000000` | `EFAULT` |
| `user-limit`, `wrap` | spans crossing `VM_USER_LIMIT` or the top of the address space | `EFAULT` |
| `lazy` | untouched anonymous pages crossing a page boundary | the row's valid result |
| `final-nul` | a string whose terminator is the last readable byte | the row's valid result |

A row's valid result is one exact return value, such as a byte count, a pid
or 0, or one specific errno, for example `ENOENT` for a path that names a
missing file or `ENOEXEC` for an image that is not ELF. Rows that produce data
also check it: file and datagram bytes, the link target, the working
directory, the reference listing, stat fields, socket names and the child's
exit status. `getrandom` returns 16 bytes when the VM has entropy and `EAGAIN`
otherwise, and the suite probes which applies. A misaligned futex word returns
`EINVAL` before the word is read; in the `lazy` class the word starts the second
untouched page. Documented exceptions:

- `readlink`, `getcwd`, `SYS_LISTDIR` and pipe reads validate only the bytes
  they produce within the user address window. The test computes the required
  size before inspecting memory. When the result fits, the case counts as
  positive and must succeed with the exact value and data, leaving the rest
  untouched. On a listing fault, the prefix must contain every complete
  newline-terminated entry that fits and no fragment of the next one. The
  trailing NUL needs one more accessible byte.
- NULL is an optional argument for old-value outputs, `clock_getres`,
  `gettimeofday`, `time`, `select` sets, `ppoll` masks and socket addresses. It
  returns `EINVAL` for `getcwd`, `SYS_LISTDIR` paths, `TIOCGWINSZ` and other
  device ioctls. A connected Unix socket ignores a missing destination name.
- Hooks check that a failed transfer moves no file offset, consumes no queued
  pipe byte or datagram and installs no descriptor. A successful send queues
  exactly one datagram with the expected bytes and length. A failed `waitpid` status copy
  still reaps the child, as on Linux.
- A zero-length `read`, `write`, `getrandom`, `poll`, `send`, `recv` or
  `sendmsg` inspects no buffer, even at an invalid address. Descriptor access
  is checked first, so a zero-length write to a read-only descriptor, or read
  from a write-only one, returns `EBADF`. `select` reads each supplied set in
  full even when its count is zero.
- Regular-file writes validate the whole span before writing anything.
  Regular-file reads validate and fill one 16 KiB bounce chunk at a time and
  return the completed chunks when a later chunk faults, a short read like
  Linux's. A pipe read copies straight from the 4 KiB ring; when the queued
  data wraps and the second piece faults, it returns the first piece and keeps
  the rest. Bounded streams such as `getrandom`, and `epoll_wait`, clamp the
  request to one kernel chunk (256 bytes, 64 events) and validate only that
  span. `poll` and `select` reject counts above their limits with `EINVAL`,
  and `sendmsg` rejects vector counts and length sums with `EMSGSIZE`.

`syscall-invalid-pointers` runs complete cycles of fixture setup, every
applicable row and class, size and chunk-boundary checks, and teardown.
After two warm-up cycles, the third checks free pages and open descriptors
across the entire cycle. It also verifies the signal mask, SIGPIPE handler,
interval timer and working directory. Cleanup failures fail the test.

`syscall-pointer-random` executes 512 cases with seed 1287 (0x507). It redraws
inapplicable pairs and prints the seed and iteration of any failure. It takes
resource counts before setup and after teardown. Standalone stress warms up
with a deterministic cycle first. The seed and count are decimal, including
when written with leading zeros. The seed must be a nonzero 64-bit unsigned
integer and the count must be between 4 and 1,000,000.

`syscall-mapping-churn` runs in disposable children. Three threads issue
`read`, `clock_gettime`, `stat`, `getrandom`, pipe transfers, `FUTEX_WAKE` and
2 ms `FUTEX_WAIT` calls on a shared buffer. Meanwhile the main thread changes
its protection and replaces the mapping with a fresh, untouched one. Each call
must return its exact successful result or `EFAULT` (`EAGAIN` only without
entropy, `ETIMEDOUT` for a wait). Every worker must observe both outcomes. With
several CPUs online the workers must run on more than one and migrate between
them; each reads its APIC id with `cpuid`. A worker that does not finish within
five seconds fails the child instead of hanging the suite.

Two readers wait on one pipe before a single eight-byte write. A failed
copy leaves all eight bytes for the next reader. A four-byte read leaves
four bytes for the next reader. In both cases the second reader must finish
while the writer stays open. The parent checks completion with `WNOHANG`.
Recovery reads in the boundary tests use nonblocking pipes.

In the following rounds the process leader blocks. A helper waits until
`/proc/processes` shows the leader in state `S` and changes the mapping.
The leader publishes its return before joining the helper. The helper
rejects a change after that return or after the earliest futex deadline.

| Call | Change while it sleeps | Expected result |
| --- | --- | --- |
| pipe `read`, 4 rounds | none, then 8 bytes arrive | 8, with the data |
| pipe `read`, 4 rounds | destination made read-only, then 8 bytes arrive | `EFAULT`; the next read returns the same 8 bytes |
| `FUTEX_WAIT`, 2 rounds | none, then `FUTEX_WAKE` | wake returns 1, wait returns 0 |
| `FUTEX_WAIT`, 2 rounds | word made `PROT_NONE`, `FUTEX_WAKE`, access restored, `FUTEX_WAKE` | first wake `EFAULT`, second wake 1, wait returns 0 |
| `FUTEX_WAIT`, 2 rounds | word unmapped, then `FUTEX_WAKE` | wake `EFAULT`, wait `ETIMEDOUT` after 300 ms |

A pipe read copies queued bytes to the destination before consuming them, so
a destination revoked during the wait loses no data. `FUTEX_WAKE` reads the
word before waking, unlike Linux, which keys private futexes by address alone.
A waiter whose word is revoked is therefore woken only after access returns,
or ends at its timeout. The pipe, the thread and the free page count must
remain as they were.

`test/test_uaccess_contract.c` checks the primitives in `<kernel/uaccess.h>` on
the host against a simulated address space. Window, wrap and element-offset
arithmetic must reject a span before any page is inspected, and a rejected
transfer must copy nothing. It also covers the terminator in the final readable
byte. `test/test_pipe.c` covers the pipe's user reads with a denied range: a
fault consumes nothing, a wrapped ring returns its first piece, and only the
queued bytes are validated.

To repeat the randomized pass with another seed and a longer run, together
with the churn rounds:

```sh
python3 scripts/qemu_vm_validation.py --cpus 2 --cpu-protection both --uaccess-stress 1287:20000 --timeout 600
```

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
The standard kernel omits the fixture.

A separate diagnostic build adds `MENIOS_UACCESS_FATAL_SELFTEST`. After the
recoverable cases pass, it faults at the annotated copy instruction in the same
private-root layout, but without publishing a copy window. The fixup must
reject the fault, so the kernel prints its page-fault report and halts before
userspace starts. `--expect-kernel-fault` requires the recoverable markers
first, exactly two recovered faults and zero unmatched faults before injection.
The address must match the announcement and RIP must identify the exact
`rep movsb` instruction registered in `.menios_ex_table`. Pass the matching ELF
with `--kernel` if it differs from `build/bin/kernel.elf`. The runner checks CR4
on every vCPU when a protection mode is selected and requires the report
to end in `System halted.` with no further output.

CI sets `MENIOS_VM_ARTIFACTS` to keep each run's `serial.log` and `command.json`
in the `vm-logs` artifact even on failure. The following example uses a disposable
VM and restores the standard kernel on exit.

```sh
(
    set -e
    set -- src/kernel/core/main.o src/kernel/arch/x86_64/cpu.o src/kernel/fs/core/poll.o
    trap 'make -B "$@" && make build' EXIT
    make -B "$@" EXTRA_CFLAGS="-DMENIOS_UACCESS_SELFTEST -DMENIOS_UACCESS_FATAL_SELFTEST"
    make build vm-check-payload IMAGE_NAME=build/test/uaccess-fatal
    python3 scripts/qemu_vm_validation.py --expect-kernel-fault --image build/test/uaccess-fatal.hdd --cpu-protection both
)
```

The suite is not an exhaustive fuzzer and does not claim that every syscall
is memory-safe. Mapping changes and syscalls from other threads run
concurrently, but the interleavings are scheduled, not enumerated. Physical
hardware is tracked in [#511](https://github.com/pbalduino/menios/issues/511).

After building the disk image and VM test payload, exercise the four feature
combinations with one and several vCPUs. The runner reads CR4 on every vCPU and then runs the
guest VM suite, including cross-page copies, terminal I/O and worker migration.

```sh
make build vm-check-payload
for cpus in 1 4; do
    for mode in none smep smap both; do
        python3 scripts/qemu_vm_validation.py --cpus "$cpus" --cpu-protection "$mode" || exit 1
    done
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
