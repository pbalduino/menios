# Scheduler Reliability & Performance Issues

Reviewed on 2026-12-07 against the current implementation.

No confirmed, actionable issues from the original list remain. Resolved items
were removed; their changes and regression tests are preserved in Git.

## Validation

- `make test`: the complete suite passes, including the scheduler regression tests.
- `make test-scheduler`: 9 passing tests using the real scheduler, VM unmapping,
  and file reference-counting code. Coverage includes interrupt-state
  preservation, wakeup queue integrity, `waitpid` resource release, shared file
  descriptors, kernel page-table preservation, and deferred cleanup of the
  outgoing process after a context switch. Reaping is also repeated 32 times.
- Regression checks against the previous implementations fail for the missing
  interrupt protection and for freeing the page-table root without unmapping
  user memory.
- The kernel image builds successfully in Docker.
- QEMU recognizes the SATA disk, mounts the FAT32 root, and reaches the first
  context switch, matching the earlier smoke test. Reaching the shell remains
  unconfirmed.

The host tests replace privileged interrupt operations, the physical-memory
manager, and the assembly context switch with test doubles. They verify cleanup
ordering and ownership, but do not establish end-to-end scheduler correctness
on hardware. The interrupt guards apply to the current scheduler; concurrent
scheduling across CPUs would require additional synchronization.
