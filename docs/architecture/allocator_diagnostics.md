# Allocator diagnostics, small-object caches, and profiling

Implemented in December 2026. These facilities describe allocator activity;
requested bytes are not resident physical memory and are not per-process RSS.

## Kernel heap diagnostics

`heap_get_diagnostics()` returns counters for rejected frees, duplicate frees,
and invalid reallocations, plus the last pointer, return address of the caller,
and operation kind. `/proc/heapinfo` exposes these counters and heap totals.
Counters reset when the heap is initialized. Repeated errors log on occurrences
1, 2, 4, 8, ... to limit serial output. Rejected operations set the current
process's errno to `EINVAL` and leave the allocation unchanged.

The normal path checks alignment, membership in a mapped heap region, header
bounds, magic, status, and size before mutating the heap. Compile kmalloc with
`MENIOS_HEAP_VERIFY_POINTERS` for an additional exact allocation-list membership
check. That check is linear in the number of blocks; it is intended for debugging.
It catches interior pointers with forged/stale headers. Arbitrary memory
corruption and invalid frees are still not supported allocator inputs. A pointer
into an already unmapped region is reported as invalid, not necessarily duplicate.

## Userland slab caches

`malloc()` uses 4096-byte buddy backing blocks for size classes 16, 32, 64, 128,
256, 512, and 1024. Objects have no individual headers, remain 16-byte aligned,
and are tracked by a bitmap. Allocation uses per-class available lists; lookup
for free/realloc uses a hash of backing-page addresses and validates slot bounds.
Larger allocations and explicit larger alignments keep the buddy/direct paths.
`calloc`, `realloc`, and `malloc_usable_size` work across all three paths.

At most one empty slab per class is retained (28 KiB of buddy backing in total).
Other empty slabs return their backing blocks to the buddy allocator. Statistics
from `menios_malloc_stats()` include slab count, reserved backing bytes, live
objects, free slot capacity, and invalid slab-free attempts. Slab free capacity
is separate from the buddy freelist capacity; do not sum reserved bytes and live
payload as independent allocations.

The 1024-object/16-byte regression test reserves less than 32 KiB of buddy blocks,
compared with a minimum of 128 KiB using one buddy block per object. This is an
internal fragmentation comparison, not a claim of reduced process RSS or a
runtime speed benchmark. Define `MENIOS_DISABLE_SLAB` to use only buddy/direct
allocation paths for comparison or troubleshooting.

## Optional allocation profiling

Compile both kernel and libc with `MENIOS_ALLOC_PROFILE` to enable profiling.
The existing `EXTRA_CFLAGS` build variable accepts this define. Rebuild objects
when changing flags; the build does not invalidate existing objects solely
because a compiler flag changed. Profiling is disabled by default and the fixed
record tables are absent from disabled builds.

For example, inside the project build container, force recompilation of the
instrumented translation units and build a separate image:

```sh
make -B src/kernel/mem/kmalloc.o src/kernel/mem/pmm.o src/kernel/fs/procfs/procfs.o build/sdk/obj/user/libc/stdlib.o EXTRA_CFLAGS=-DMENIOS_ALLOC_PROFILE
make IMAGE_NAME=build/test/allocator-profile EXTRA_CFLAGS=-DMENIOS_ALLOC_PROFILE build
```

To return to the default configuration, repeat both commands with empty
`EXTRA_CFLAGS=` and the desired image name. Add `-DMENIOS_HEAP_VERIFY_POINTERS`
to the flag list when strict kernel pointer validation is also wanted.

`heap_profile_snapshot()` and `menios_malloc_profile()` accept a summary, an
optional caller-provided record array, and its capacity. Passing NULL records
with capacity zero obtains only the summary. They return the number of copied
records; the summary reports how many live records exist if the output is short.
The kernel returns a negative errno on invalid arguments; libc returns -1 and
sets errno. Disabled builds return an empty summary with `enabled = false`.

Each allocator has a fixed table of 256 live records. A record contains the
pointer, requested byte count, caller return address, and allocation-event
sequence. Snapshots require no allocations. Attribution captures one caller
address, not an unwound stack or a symbol name. Resolve addresses against the
matching kernel/program ELF, for example using `addr2line`.

The summary contains allocation/update events, accepted release events, a size
histogram, tracked live objects/bytes, peak tracked bytes, and dropped records.
Successful in-place reallocations update the requested size and caller and count
as new events. A moving reallocation can temporarily contribute both allocations
to the peak. Failure to allocate leaves the old record unchanged. Allocator
backing blocks are not counted as additional user allocations.

When the table fills, allocations continue normally and `dropped_records`
increases. Live and peak byte counts then describe tracked records only; they
must not be presented as complete heap usage. Histograms still count successful
allocation/update events. Buckets 0 through 14 contain requests up to
`16 * 2^index` bytes; the final bucket contains larger requests. Profiling scans
a bounded table under the allocator lock and therefore adds overhead.

Inspect the kernel with `cat /proc/heap_profile`. The file contains the summary,
histogram, and active records at snapshot time. Opening the file itself allocates
buffers, which can appear in that snapshot. `malloc_stress --profile` displays
the calling process's summary and the first 32 tracked allocations before cleanup.
It reports when profiling is disabled. One process cannot inspect another
process's libc table through this API.

## Relationship to a future process monitor

The current `ps` interface exposes PID, state, and command; `/proc/meminfo` exposes
global physical-memory totals. Profiling adds allocation origins and leak
investigation, but does not implement the statistics required by top/htop.
A process monitor still needs a stable per-process snapshot with accumulated CPU
time, virtual/resident memory, and process lifecycle identifiers. CPU percentage
would be computed from successive samples. Heap requested bytes cannot substitute
for RSS because mappings, executable pages, stacks, and shared memory also matter.
NUMA and memory quotas are outside this implementation.

## Kernel allocation measurements

Run the same workload on the profiling image with one and two virtual CPUs.

```sh
for cpu in 1 2; do
  python3 scripts/qemu_shell_validation.py --allocator-profile --cpus "$cpu" \
    --image build/test/allocator-profile.hdd --artifacts "/tmp/allocator-$cpu"
done
```

The guest boots with e1000, starts processes, runs the fixed-seed mixed-lifetime
`malloc_stress 2048` (seed `0xc0ffee`), lists ext2 and reads network state.
The JSON records cumulative kernel activity from boot. Reboot to reset. Reading
procfs allocates buffers. The heap and bitmap snapshots each hold their own
lock. They can reflect slightly different instants. The constrained PMM snapshot
counts the longest eligible run in pages. Only an explicit read scans the bitmap.
The host fragmentation and concurrent ownership fixtures run in `make test-vm-region`.

Distribution rows are sample count, p50, p95, p99 and maximum. Quantiles report
upper bounds in log2 buckets capped at the maximum. Bucket counters saturate at
UINT64_MAX. Heap request counts include successful internal allocations during a
moving realloc. Realloc calls also have a separate counter. Size buckets include
in-place updates. Peak requested bytes include all allocations, even if the live
caller table overflows. Peak block bytes include allocated capacity and headers.
Heap reserve is fixed at 256 MiB. Peak committed counts managed backing frames.

All successful first-fit allocations and frees are sampled. Heap timings begin
after masking interrupts and include lock acquisition. The wait measurement ends
after acquiring the lock. IRQ duration ends just before unlocking. PMM operation
timings measure work under the bitmap lock. The counter is the guest TSC read
after LFENCE. Quantiles include instrumentation and QEMU scheduling effects.
The baseline guest reported no calibrated TSC frequency, so results use raw ticks.

### Backing and frame ownership

Heap growth reserves a virtually contiguous span and maps independent physical
frames into it. The heap lock serializes range allocation. The page-table lock
protects leaf installation, and the PMM bitmap lock protects frame ownership.
Published leaves record the frames. A failed map frees the uninstalled frame,
detaches each installed leaf and restores the reservation. Detaching includes
the existing higher-half SMP TLB invalidation before a frame can be reused.
An unexpected detach failure quarantines the span. The upper-half PDPT is shared
with process roots. The initial heap mapping is established before cloning roots.
External static regions remain caller-owned. DMA uses the separate constrained
physical allocator. At most 8,191 managed ranges can be outstanding, leaving
capacity for virtual hole descriptors during rollback.
