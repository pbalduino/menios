# Scheduler Reliability & Performance Issues

## Process Teardown Leaks Resources

- **File**: `src/kernel/proc/proc.c`, `scheduler_cleanup_process` and `proc_free_resources`.
- **Bug**: Scheduler/waitpid teardown bypasses file descriptor cleanup and VM unmapping. It frees tracked data frames directly but leaves intermediate page tables allocated and file handles referenced. It also omits framebuffer ownership release.
- **Required correction**: Share the complete resource cleanup path, preserve the kernel page-table root, and avoid freeing the active stack or address space before switching away from a terminated process.
