# kmalloc & Virtual Memory Integration

The kernel heap uses a managed virtual arena at `KHEAP_BASE`, with a 256 MiB
window defined by `KHEAP_SIZE`. Physical pages are mapped into that arena before
they are handed to the allocator. HHDM remains available for physical-memory
access, but the normal heap is not a raw HHDM allocation range.

## Region Lifecycle

The heap reserves a contiguous virtual span and maps separately allocated PMM
frames into its pages. A region descriptor records ownership. A failed install
unwinds only the new mappings and releases their frames. The caller can use a
single contiguous virtual allocation even when free physical frames are scattered.

When a managed region becomes entirely free, `heap_release_region_if_unused()`
unlinks its allocation metadata before unmapping it, returns its virtual range
for reuse, and unregisters its descriptor. Static externally supplied regions
are not released through this path. Heap metadata operations use an IRQ-masked
spinlock.

## Diagnostics and Validation

`heap_get_stats()` reports total/free/used allocator bytes and region count.
Both the snapshot and `/proc/heapinfo` also report the fixed `reserved_bytes`
window, `committed_bytes` for currently mapped managed regions (including
allocator headers), and cumulative `released_pages` from successful heap
unmaps, including descriptor-registration rollback. The externally supplied
boot region contributes to allocator totals only. The PMM unmap drops the
backing frame reference. Freed virtual holes coalesce for later growth. Rejected free/realloc operations, procfs diagnostics and
optional profiling are described in [allocator diagnostics](allocator_diagnostics.md).

`make test-heap-lifecycle test-arena-retirement` covers heap growth and retirement
in the host environment. The broader allocator tests run through `make test`.
The heap lock serializes callers across CPUs. Unmapping waits for remote TLB
acknowledgements before backing frames can be reused. See the [SMP lock order](../road/road_to_smp.md#ownership-and-lock-order).

Generic 16-, 32- and 64-byte slab classes and a typed VM region cache are
optional build configurations. First-fit remains the default. [Workload,
measurements and selection criteria](allocator_diagnostics.md)
