# kmalloc & Virtual Memory Integration

The kernel heap uses a managed virtual arena at `KHEAP_BASE`, with a 256 MiB
window defined by `KHEAP_SIZE`. Physical pages are mapped into that arena before
they are handed to the allocator. HHDM remains available for physical-memory
access, but the normal heap is not a raw HHDM allocation range.

## Region Lifecycle

`heap_grow()` obtains physical pages, then `heap_map_region()` finds a virtual range and maps those pages.
Region descriptors track the mapping and its ownership. Failure paths roll back
partial allocations and mappings.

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

_Last updated: 2026-12-09_
