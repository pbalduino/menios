# Memory Architecture Notes

This note collects the decisions we have made around memory management in meniOS and the current state of the implementation. The focus is to document the boot-time virtual address layout, the physical allocator, and how user processes consume address space today (and what is planned next).

## Boot Environment

* meniOS boots via Limine. We request the following services and use their responses during memory bring-up:
  * **Memory map** (`LIMINE_MEMMAP_REQUEST`) to enumerate usable, reserved, framebuffer, and other regions.
  * **Higher-Half Direct Map (HHDM)** (`LIMINE_HHDM_REQUEST`) so the kernel can directly address all physical memory using a single offset (`kernel_offset`).
* The bootloader leaves the kernel running in long mode with a 64-bit page table already active. We keep that mapping, but normalise our own bookkeeping via `init_cr3()`.

## Physical Memory Manager

* The PMM is a bitmap allocator defined in `src/kernel/mem/pmm.c`.
* Page size is 4 KiB; the bitmap is sized by `PAGE_BITMAP_SIZE` (see `include/kernel/pmm.h`). Each bit tracks the availability of one physical page.
* During `pmm_initialize()` we:
  1. Initialise the bitmap marking everything used (`init_page_bitmap`).
  2. Iterate Limine's memory map and mark usable ranges as free (`bulk_page_bitmap_as_free`).
  3. Capture the HHDM offset so we can translate physical↔virtual addresses via `physical_to_virtual()` / `virtual_to_physical()`.
  4. Record the kernel's current CR3 so we know the original PML4 and can clone it for new address spaces.
* Allocation helpers (`pmm_alloc_pages`, `pmm_free_pages`) operate on contiguous runs of pages. There is no buddy allocator yet; the bitmap search is linear.
* DMA-aware helpers (`pmm_alloc_aligned_pages`) can reserve contiguous spans under a
  caller-specified physical ceiling and alignment, used by `dma_buffer_alloc`
  to provide device-friendly buffers.

## Kernel Virtual Address Layout

The kernel currently relies on two key mappings:

1. **Higher-Half Direct Map**: The HHDM covers all physical memory starting at `kernel_offset` (reported by Limine). We use it for quick physical-to-virtual translations when touching page tables or zeroing newly allocated pages.
2. **Higher-Half Kernel Image**: The kernel ELF is loaded in the higher half (Limine's default). We keep Limine's layout: kernel text/data/BSS live above the canonical base (0xffffff8000000000). There is no explicit relocator; we simply reuse the bootloader's mapping.

Other points:

* Page-table helpers in `pmm.c` operate on 4-level structures (`pml4_t`, `page_directory_pointer_t`, etc.). When we need a new mapping we allocate intermediate tables on demand and set permissions (`pmm_map_page_in_root`).
* `clear_kernel_user_permissions()` walks all kernel entries and ensures the user bit is cleared so user address spaces cannot access kernel pages even if cloned.

## Heap & Kernel Allocations

* The kernel heap is initialised by `heap_initialize(NULL, PAGE_SIZE * HEAP_SIZE)` in `memory_initialize()`. It maps physical pages into a managed 256 MiB virtual window at `KHEAP_BASE`; unused managed regions can be unmapped and their virtual ranges reused. See [kernel heap integration](kmalloc_vm.md).
* The heap feeds `kmalloc`, `kfree`, and related APIs. `heap_compactor()` coalesces adjacent free blocks; unused managed regions can be released by the allocator.

## User Address Spaces (Current State)

* `proc_create_user()` still clones the kernel PML4 via `pmm_clone_kernel_address_space()`, giving each process the shared higher-half mappings while providing a unique CR3 for user pages.
* Each process carries `vm_regions[]` metadata. Stacks reserve guarded, non-executable ranges with four top pages initially committed for startup arguments; additional pages are populated on access.
* The ELF loader validates PT_LOAD regions and retains an immutable image snapshot. First access populates the region with initialized bytes and zero-filled BSS. Lazy frames are owned by their page-table entries; `user_segments` remains for legacy explicit physical mappings.
* A userland heap shim (`brk`/`sbrk`) has been implemented via `src/libc/brk.c`. It maintains a locked arena backed by `mmap(MAP_ANONYMOUS)`, providing the brk/sbrk interface without dedicated brk/sbrk syscalls. Native kernel-side heap regions remain planned for future work.
* `vm_region_handle_fault()` handles lazy ELF, stack, anonymous and private file-snapshot pages, enforcing region permissions and guards. Invalid accesses or allocation failures take the `SIGSEGV` path. Kernel copies validate and populate user ranges before accessing them.
* Private regular-file mappings snapshot data during mmap, preserve descriptor position and survive descriptor closure. The fault handler does not perform disk I/O. See [per-process VM](per_process_vm.md) and [fault diagnostics](page_fault_handler.md).

## User Copy Concurrency (Reviewed 2026-12-07)

`proc_user_copy_in()` and `proc_user_copy_out()` prepare mappings with
`proc_user_touch_range()` and then copy bytes. They do not pin pages or provide a
general fault-recovery mechanism for a concurrent unmap.

The current user API does not create threads sharing one address space:
`include/menios/syscall.h` has no clone/thread-creation syscall, and
`proc_fork()` allocates a new page-table root before `vm_clone()` copies the
private regions. `kmunmap()` acts on `current`, not on another process. Shared
memory shares backing pages through separate per-process mappings; detaching
one process does not remove another process's page-table entries. Signal sending
queues delivery rather than synchronously destroying the target's mappings.

Consequently, the code-review scenario of a second user thread unmapping the
same address space during `listdir` is not available through the current API.
This closes that specific hypothesis, not every possible user-pointer fault.
Before adding shared-address-space threads, concurrent address-space teardown,
or SMP execution of such threads, define synchronization/page pinning and
recoverable copy faults, and add concurrent unmap/copy regression tests.

## User Address Spaces (Planned Enhancements)

Work remaining after issue #28 (also expanded in `docs/architecture/per_process_vm.md`):

* **Canonical Layout**: Define fixed bases for text, rodata, data/BSS, heap, stack, and mmappable regions so PIDs no longer influence addresses, preserving the existing guard margins.
* **Native Kernel Heap Region**: Introduce a true kernel-managed grow-up heap region for `brk`/`sbrk` syscalls, and wire it into the existing region-based lazy allocation and cleanup paths. (Currently, userland uses a libc shim backed by `mmap`.)
* **Address-Space Isolation**: Replace the "clone kernel CR3" strategy with a curated template that maps only the required shared kernel ranges plus user regions, and extend protection and teardown for future shared-address-space threads. Region-based unmap already releases lazy frames and backing references.
* **File Paging**: Extend the existing lazy snapshot mechanism with disk I/O on fault and a shared file-page cache if required. Shared writable file mappings and copy-on-write remain future work.

## Open Questions / Future Work

* Backing snapshots retain initialized file bytes in memory. Paging directly from storage would require explicit I/O, lifetime and synchronization rules.
* The kernel heap uses a bounded virtual arena; larger or per-CPU arenas should follow demonstrated demand.
* `/proc/meminfo` (procfs) now reports physical allocator statistics (usable/free bytes) so userland tools can observe system memory without digging through serial logs. For user-mode heap details, libc exposes `menios_malloc_stats()` with arena/direct-mmap counters.

* We have not finalised the layout for kernel modules, PCI MMIO windows, or per-CPU structures. When SMP work begins, the memory map will need to document per-CPU stacks and data segments.

---

_Last updated: 2026-12-09_
