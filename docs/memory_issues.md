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

- **11 — Descriptor capacity:** the pool contains 8192 entries, not 64, and the
  virtual heap window is 256 MiB, not 64 MiB. Dynamic descriptors should follow
  evidence of legitimate capacity pressure.


## Deferred features

- **10 / 12 — Memory quotas:** a libc arena cap does not limit direct mappings or
  other memory consumers. Define and enforce resource limits in the kernel if
  this becomes a requirement; do not introduce an arbitrary arena count here.
- **17 — NUMA:** requires topology discovery and NUMA-aware physical allocation.


Multi-user support remains a nice-to-have, deferred without a target date.

## Implementation notes

Diagnostics, slab caches, and optional allocation profiling are documented in
[Allocator diagnostics](architecture/allocator_diagnostics.md), including APIs,
build flags, record limits, and the distinction from top/htop process statistics.

## Validation

Targeted allocator tests cover profiling enabled/disabled, slabs enabled/disabled,
strict pointer validation, table exhaustion, failed unmaps, and reallocations.
Final full-suite and image-build results will be recorded after validation.
