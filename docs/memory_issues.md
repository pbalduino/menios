# Memory Allocation Review

Reviewed on 2026-12-07 against `user/libc/stdlib.c`,
`src/kernel/mem/kmalloc.c`, and their tests.

This file tracks current work. Resolved findings and claims unsupported by the
implementation have been removed; history remains in Git. Original numbers are
preserved where applicable. New findings use the `N` prefix.

## Current status

No confirmed, actionable allocator defects from this review remain in the queue.
The conditional improvements and deferred features below are not claimed as fixed.

## Conditional work, not current defects

- **6 — Invalid-free diagnostics:** the magic check exists and rejects mismatches;
  logging instead of panicking is not a bypass. Stronger diagnostics may be
  useful when debugging an actual invalid free. Arbitrary invalid pointers are
  not valid allocator inputs, and a magic word is not an authentication boundary.
- **11 — Descriptor capacity:** the pool contains 8192 entries, not 64, and the
  virtual heap window is 256 MiB, not 64 MiB. Dynamic descriptors should follow
  evidence of legitimate capacity pressure.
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

## Validation

- `make test`: the complete suite passes, including all 12 new allocator tests.
- `make test-heap-lifecycle`: 7 tests cover frame ownership on descriptor
  exhaustion, virtual-span reuse, region boundaries, size overflow, failed
  reallocation, zeroed `kcalloc()` memory, and interrupt-state preservation on
  success and failure paths.
- `make test-arena-retirement`: 5 tests cover oldest/middle/newest arenas,
  preservation of live allocations, failed `munmap()`, and repeated growth after
  mapping exhaustion. The corresponding regression cases fail with the previous
  implementations.
- The kernel image builds in Docker. The libc also compiles with
  `MENIOS_ENABLE_MALLOC_LOGS`; growth traces are absent from the default object
  and present when explicitly enabled.
- QEMU recognizes the SATA disk, mounts the FAT32 root, and reaches the first
  context switch, matching the earlier smoke tests. Reaching the shell remains
  unconfirmed.

The new host tests execute the real allocator code with simulated mappings,
physical-frame ownership, and interrupt state. They do not replace hardware
validation or establish end-to-end scheduler correctness.
