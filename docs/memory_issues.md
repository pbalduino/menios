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

- `make test` passes: 335 Unity PASS results plus the standalone tests.
- Allocator tests exercise profiling enabled/disabled, slabs enabled/disabled,
  strict pointer validation, record-table exhaustion, failed direct unmaps,
  in-place and moving reallocations, and `malloc_stress --profile`.
- VFS tests read `/proc/heapinfo` and `/proc/heap_profile` and verify diagnostics
  and allocation-origin records in their generated output.
- In this allocator run, both the default and profiling-enabled images built in
  Docker. QEMU mounted the then-current FAT32 root and reached the first
  context switch for both images. Shell entry was not confirmed in that allocator validation run.
- Subsequent issue #428 validation reached an interactive shell with the default
  image in four QEMU boots (two each with one/two configured CPUs), including
  repeated commands and a pipeline. The profiling-enabled image was not rerun
  during that boot fix. See [scheduler architecture](architecture/scheduler.md).
- Build artifacts were restored to the default configuration. Profiling tables
  are absent when disabled; strict pointer-list validation is also opt-in.

Host tests simulate mappings, physical-frame ownership, and interrupt state.
They do not establish hardware or end-to-end scheduler correctness. Internal
slab occupancy measurements are not measurements of per-process RSS.
