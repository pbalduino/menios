# User Page Fault Handling

`vm_region_handle_fault()` classifies user faults using the owning region and the
access type supplied by the x86 page-fault entry. Guard pages, protection faults,
invalid addresses, and allocation failures return failure to the existing
`SIGSEGV` path. Reserved-bit and other architectural faults never allocate pages.

## Page Population

Regions marked `VM_REGION_FLAG_LAZY` reserve virtual addresses without requiring
physical pages. Text, rodata, data, BSS, heap, stack, and private mmap regions use
the same population path. A new frame is zeroed, optionally filled from an
immutable backing snapshot, and mapped with the region's write/execute flags.
NX support is required to populate non-executable lazy mappings. Guarded
reservations include an unmapped page before and after the payload; overlap
checks preserve those margins through allocation, fork, and unmap. Shared-memory
and device mappings retain their separate ownership rules.

A backing snapshot records initialized bytes and their virtual placement. Bytes
before or after that span remain zero, including partial pages and BSS tails.
Snapshots are reference-counted across fork; committed user frames are copied
privately. The final region unmap releases the backing reference. This mechanism
supports retained ELF images without filesystem I/O in an exception handler.
Regular-file mmap snapshots are read from the VFS before returning from mmap,
using positional reads that preserve the descriptor offset. VFS reads inside
page faults and a shared file-page cache are not implemented.

`committed_base` and `committed_top` summarize the mapped span, while
`committed_pages` counts populated pages. The page tables determine whether a
specific page exists: sparse holes inside the summary still need allocation.
A non-present fault on an already mapped page is rejected to avoid retry loops.
Lazy frames are owned by their PTEs rather than the legacy user-segment array.
Allocation or mapping failures leave the region uncommitted and release any
newly allocated frame exactly once.

## Kernel Access and Diagnostics

Kernel copies to/from user memory validate each region and PTE, reject guards
and incompatible permissions, and populate valid lazy pages before copying.
This includes pathname and argument checks, so untouched BSS can be used as a
syscall buffer. Wrapped ranges and kernel addresses are rejected.

Each process keeps `vm_fault_stats`: allocations by region type, guard hits,
protection/invalid faults, and allocation failures. Build with
`EXTRA_CFLAGS=-DCONFIG_DEBUG_VM_FAULT=1` to log address, access, region type and
allocation/rejection decisions. The exception entry logs the faulting instruction
pointer when tracing is enabled; fatal faults always include that information.

Exception diagnostics bypass process stdout. `exception_log()` formats each
message once, writes it directly to serial and framebuffer, and does not follow
shell redirection or the TTY's serial mirror. This prevents duplicated serial
lines without hiding separate faults. The historical duplication in #321 came
from the two output paths; it did not demonstrate exception-handler re-entry.

`make test-exception-log` checks one emission per physical sink. The native
[VM validation](per_process_vm.md#validation) checks one diagnostic for each of
its five intentionally fatal user faults, alongside the memory behavior checks.

The current process model has one execution context per address space. Concurrent
threads sharing an address space will require VM locking and TLB shootdowns.
