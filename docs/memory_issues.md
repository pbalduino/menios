# Memory Allocation Review

Reviewed on 2026-12-07 against `user/libc/stdlib.c`,
`src/kernel/mem/kmalloc.c`, and their tests.

This file tracks current work. Resolved findings and claims unsupported by the
implementation have been removed; history remains in Git. Original numbers are
preserved where applicable. New findings use the `N` prefix.

## Confirmed corrections

### N1. Descriptor exhaustion frees heap frames twice

`heap_grow()` calls `heap_unmap_pages()` when region registration fails, then
calls `pmm_free_pages()` on the same physical run. The unmap operation already
frees each frame. Exhausting the descriptor pool can therefore corrupt physical
page ownership. Keep one owner for rollback and test registration failure.

### N2. Coalescing crosses independently tracked heap regions

`nodes_are_contiguous()` checks addresses only. A free tail in one region can
merge with a block from the next region. The resulting node no longer matches
either descriptor, so `heap_release_region_if_unused()` cannot return the empty
region. Preserve region boundaries during coalescing and test adjacent regions.

### N3. Kernel allocation sizes can wrap before allocation

`kmalloc()` rounds sizes and adds header bytes without overflow checks;
`heap_grow()` rounds again to pages. Requests near `SIZE_MAX` can become small
allocations. Reject unrepresentable requests before rounding or allocating;
verify that failed `krealloc()` preserves the original allocation.

### 14. Arena growth logs unconditionally in production

`grow_heap()` uses a stack buffer and `write()`, so the original claim about
`fprintf()` recursion is obsolete. Successful growth still writes to stderr on
every arena creation. Gate this trace with the existing `MENIOS_ENABLE_MALLOC_LOGS`
option, like the other allocation traces.

### 15. The heap compactor scrubs every free payload under its lock

`heap_compactor()` zeroes all free bytes during its sweep. This is not a reliable
zero-on-allocation guarantee: blocks can be reused before the next sweep.
`kcalloc()` already zeroes its requested allocation. Remove the unconditional
scrubbing work while preserving coalescing and live allocations.

### 16. Completely free user arenas remain mapped

`buddy_release_block()` coalesces an arena but never returns its mapping.
Retire fully free excess arenas, remove all global order-list references, and
retain a reusable arena. Handle `munmap()` failure without losing the arena.
This does not require merging distinct arenas and cannot reclaim arenas that
still contain live allocations.

## Conditional work, not current defects

- **4 — Buddy order bounds:** production callers use orders between 7 and 27;
  no valid allocation path producing the alleged oversized shift was found.
  Compile-time assertions can preserve these bounds if configuration changes.
- **6 — Invalid-free diagnostics:** the magic check exists and rejects mismatches;
  logging instead of panicking is not a bypass. Stronger diagnostics may be
  useful when debugging an actual invalid free. Arbitrary invalid pointers are
  not valid allocator inputs, and a magic word is not an authentication boundary.
- **11 — Descriptor capacity:** the pool contains 8192 entries, not 64, and the
  virtual heap window is 256 MiB, not 64 MiB. Dynamic descriptors should follow
  evidence of legitimate capacity pressure. Failure cleanup is addressed by N1.
- **19 — Profiling:** allocator statistics already exist. Call-site attribution,
  histograms, and stack traces remain optional diagnostic features.

## Deferred features

- **10 / 12 — Memory quotas:** a libc arena cap does not limit direct mappings or
  other memory consumers. Define and enforce resource limits in the kernel if
  this becomes a requirement; do not introduce an arbitrary arena count here.
- **17 — NUMA:** requires topology discovery and NUMA-aware physical allocation.
- **18 — Slab caches:** assess fragmentation and allocation profiles before adding
  another allocator layer.

Multi-user support remains a nice-to-have, deferred without a target date.
