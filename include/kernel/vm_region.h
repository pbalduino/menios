#ifndef MENIOS_INCLUDE_KERNEL_VM_REGION_H
#define MENIOS_INCLUDE_KERNEL_VM_REGION_H

#include <types.h>
#include <kernel/rbtree.h>

#ifndef CONFIG_VM_REGION_LIMIT
#define CONFIG_VM_REGION_LIMIT 4096u
#endif

struct proc_info_t;
typedef struct proc_info_t* proc_info_p;

typedef enum vm_region_type_t {
    VM_REGION_TEXT = 0,
    VM_REGION_RODATA,
    VM_REGION_DATA,
    VM_REGION_HEAP,
    VM_REGION_STACK,
    VM_REGION_MMAP,
    VM_REGION_SHARED,
    VM_REGION_BSS,
    VM_REGION_GUARD,
    VM_REGION_THREAD_STACK,
    VM_REGION_IMAGE_SEGMENT,
    VM_REGION_IMAGE_GAP,
    VM_REGION_TYPE_COUNT
} vm_region_type_t;

#define VM_REGION_FLAG_READ       (1u << 0)
#define VM_REGION_FLAG_WRITE      (1u << 1)
#define VM_REGION_FLAG_EXEC       (1u << 2)
#define VM_REGION_FLAG_USER       (1u << 3)
#define VM_REGION_FLAG_GROW_DOWN  (1u << 4)
#define VM_REGION_FLAG_GROW_UP    (1u << 5)
#define VM_REGION_FLAG_LAZY       (1u << 6)
#define VM_REGION_FLAG_GUARDED    (1u << 7)
#define VM_REGION_FLAG_DEVICE     (1u << 8) // Process borrows these frames.

#define VM_REGION_FLAG_SHARED_FRAMES (1u << 9)

typedef struct vm_backing vm_backing_t;
void vm_backing_identify_image(vm_backing_t*, dev_t, ino_t);
bool vm_backing_is_mapped(vm_backing_t* backing);

typedef struct {
  size_t allocated[VM_REGION_TYPE_COUNT];
  size_t guard_hits;
  size_t protection_faults;
  size_t invalid_faults;
  size_t allocation_failures;
} vm_fault_stats_t;

// Permission changes within one payload; its reservation and guards stay intact.
typedef struct {
    virt_addr_t start;
    uint32_t access;
} vm_protection_run_t;

#define VM_REGION_ACCESS (VM_REGION_FLAG_READ | VM_REGION_FLAG_WRITE | VM_REGION_FLAG_EXEC)

typedef struct vm_region_t {
    rb_node_t node;
    virt_addr_t base;
    size_t      length;
    vm_region_type_t type;
    uint32_t    flags;
    virt_addr_t image_base;
    size_t image_span;
    uint32_t max_access; // Zero for regions outside private mmap.
    size_t run_count;
    vm_protection_run_t* runs;
    virt_addr_t committed_base;
    virt_addr_t committed_top;
    size_t committed_pages;
    vm_backing_t* backing;
    virt_addr_t data_start;
    size_t data_length;
    size_t backing_offset;
} vm_region_t;

// Immutable snapshots can be shared by fork; populated user pages stay private.
// On success the backing owns the PMM allocation until its last reference.
int vm_backing_resize_pages(vm_backing_t** slot, size_t length);
phys_addr_t vm_backing_page(vm_backing_t* backing, size_t index);
vm_backing_t* vm_backing_take_pages(phys_addr_t phys, size_t pages);
vm_backing_t* vm_backing_create(const void* bytes, size_t length);
struct file;
vm_backing_t* vm_backing_from_file(struct file* file, size_t offset, size_t length,
                                  size_t* data_length, int* error);
void vm_backing_ref(vm_backing_t* backing);
void vm_backing_unref(vm_backing_t* backing);
bool vm_region_set_backing(vm_region_t* region, vm_backing_t* backing,
                          virt_addr_t data_start, size_t offset, size_t length);
uint32_t vm_region_access(const vm_region_t* region, virt_addr_t address);
int vm_region_set_access(vm_region_t* region, virt_addr_t start, virt_addr_t end, uint32_t access);
bool vm_region_copy_access(vm_region_t* dst, const vm_region_t* src);
bool vm_region_handle_fault(proc_info_p proc, virt_addr_t address,
                            bool present, bool write, bool user, bool execute);

typedef struct {
  rb_tree_t tree;
  size_t high_water;
  size_t limit; // Zero selects CONFIG_VM_REGION_LIMIT.
} vm_region_map_t;

struct vm_image_stats { size_t frames, mappings, private_pages; };
void vm_image_stats_read(struct vm_image_stats* out);
void vm_image_detach_page(proc_info_p proc, vm_region_t* region, virt_addr_t page);
void vm_image_private_copy(void);

vm_region_t* vm_region_first(proc_info_p proc);
vm_region_t* vm_region_next(vm_region_t* region);
void vm_region_remove(proc_info_p proc, vm_region_t* region);
int vm_region_place(proc_info_p owner, virt_addr_t hint, size_t length, size_t guard, virt_addr_t* out);
vm_region_t* vm_region_add(proc_info_p proc,
                   virt_addr_t base,
                   size_t length,
                   vm_region_type_t type,
                   uint32_t flags);

virt_addr_t vm_region_reserved_base(const vm_region_t* region);
virt_addr_t vm_region_reserved_top(const vm_region_t* region);
bool vm_region_is_guard(const vm_region_t* region, virt_addr_t address);

vm_region_t* vm_region_find(proc_info_p proc, virt_addr_t address);

bool vm_region_note_mapping(vm_region_t* region, virt_addr_t base, size_t length);

bool vm_region_handle_page_fault(proc_info_p proc,
                                 virt_addr_t fault_addr,
                                 bool present,
                                 bool is_write,
                                 bool is_user_mode);

#endif
