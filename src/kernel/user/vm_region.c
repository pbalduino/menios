#include <kernel/vm_region.h>
#include <kernel/heap.h>
#include <kernel/object_cache.h>
#include <kernel/vm.h>
#include <kernel/vm_layout.h>
#include <kernel/file.h>
#include <errno.h>
#include <kernel/pmm.h>
#include <kernel/proc.h>
#include <kernel/serial.h>
#include <string.h>

#ifndef CONFIG_DEBUG_VM_FAULT
#define CONFIG_DEBUG_VM_FAULT 0
#endif

struct vm_backing {
  size_t refs;
  size_t length;
  dev_t dev;
  ino_t ino;
  enum { VM_BYTES, VM_CONTIGUOUS, VM_PAGE_VECTOR } kind;
  phys_addr_t owned_phys;
  size_t owned_pages;
  uint8_t bytes[];
};

vm_backing_t* vm_backing_take_pages(phys_addr_t phys, size_t pages) {
  if(!phys || !pages) { return NULL; }
  vm_backing_t* backing = kmalloc(sizeof(*backing));
  if(backing) { *backing = (vm_backing_t){.refs=1, .kind=VM_CONTIGUOUS, .owned_phys=phys, .owned_pages=pages}; }
  return backing;
}

// Page-vector metadata is stored immediately after the aligned backing header.
static phys_addr_t* page_vector(vm_backing_t* backing) {
  return (phys_addr_t*)(backing + 1);
}

phys_addr_t vm_backing_page(vm_backing_t* backing, size_t index) {
  if(!backing || backing->kind != VM_PAGE_VECTOR || index >= backing->owned_pages) { return 0; }
  return page_vector(backing)[index];
}

// The namespace lock serializes resize with acquisition of the first view reference.
int vm_backing_resize_pages(vm_backing_t** slot, size_t length) {
  vm_backing_t* old = *slot;
  if(old && old->kind != VM_PAGE_VECTOR) { return -EINVAL; }
  size_t old_length = old ? old->length : 0;
  if(length == old_length) { return 0; }
  if(vm_backing_is_mapped(old)) { return -EBUSY; }
  if(length > SIZE_MAX - (PAGE_SIZE - 1)) { return -EFBIG; }
  size_t pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
  if(pages > (SIZE_MAX - sizeof(vm_backing_t)) / sizeof(phys_addr_t)) { return -EFBIG; }

  vm_backing_t* next = NULL;
  if(pages) {
    next = kmalloc(sizeof(*next) + pages * sizeof(phys_addr_t));
    if(!next) { return -ENOMEM; }
    *next = (vm_backing_t){.refs=1, .length=length, .kind=VM_PAGE_VECTOR};
    size_t keep = old ? old->owned_pages : 0;
    if(keep > pages) { keep = pages; }
    phys_addr_t* frames = page_vector(next);
    // Keep the old owner intact until every additional page is ready.
    for(size_t i = keep; i < pages; ++i) {
      frames[i] = pmm_alloc_pages(1);
      if(!frames[i]) {
        while(i > keep) { pmm_free_pages(frames[--i], 1); }
        kfree(next);
        return -ENOMEM;
      }
      memset((void*)physical_to_virtual(frames[i]), 0, PAGE_SIZE);
    }
    if(keep) {
      memcpy(frames, page_vector(old), keep * sizeof(*frames));
      size_t common = length < old_length ? length : old_length;
      size_t tail = common % PAGE_SIZE;
      if(tail) {
        uint8_t* last = (uint8_t*)physical_to_virtual(frames[keep - 1]);
        memset(last + tail, 0, PAGE_SIZE - tail);
      }
      // Move the retained prefix to the new owner; release only the old suffix.
      for(size_t i = keep; i < old->owned_pages; ++i) { pmm_free_pages(page_vector(old)[i], 1); }
      old->owned_pages = 0;
    }
    next->owned_pages = pages;
  }
  *slot = next;
  vm_backing_unref(old);
  return 0;
}

vm_backing_t* vm_backing_create(const void* bytes, size_t length) {
  if(bytes == NULL || length == 0 || length > SIZE_MAX - sizeof(vm_backing_t)) {
    return NULL;
  }
  vm_backing_t* backing = kmalloc(sizeof(*backing) + length);
  if(backing != NULL) {
    *backing = (vm_backing_t){.refs=1, .length=length};
    memcpy(backing->bytes, bytes, length);
  }
  return backing;
}

vm_backing_t* vm_backing_from_file(file_t* file, size_t offset, size_t length,
                                  size_t* data_length, int* error) {
  *error = EINVAL;
  if(file == NULL) { *error = EBADF; return NULL; }
  if(length == 0) { return NULL; }
  if(!(file->mode & FILE_MODE_READ)) { *error = EACCES; return NULL; }
  if(file->ops == NULL || file->ops->stat == NULL || file->ops->read_at == NULL) {
    *error = ENOSYS;
    return NULL;
  }
  struct stat st;
  int rc = file->ops->stat(file, &st);
  if(rc < 0) { *error = -rc; return NULL; }
  if(!S_ISREG(st.st_mode) || st.st_size < 0 || offset >= (size_t)st.st_size) { return NULL; }
  size_t available = (size_t)st.st_size - offset;
  // Whole pages beyond EOF are unsupported; only the final partial page is zero-filled.
  if(available > SIZE_MAX - (PAGE_SIZE - 1) ||
     length > ((available + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1))) {
    return NULL;
  }
  size_t bytes = length < available ? length : available;
  if(bytes > SIZE_MAX - sizeof(vm_backing_t)) { return NULL; }
  vm_backing_t* backing = kmalloc(sizeof(*backing) + bytes);
  if(backing == NULL) { *error = ENOMEM; return NULL; }
  *backing = (vm_backing_t){.refs=1, .length=bytes};
  size_t done = 0;
  while(done < bytes) {
    int64_t got = file->ops->read_at(file, backing->bytes + done, bytes - done, offset + done);
    if(got <= 0 || (uint64_t)got > bytes - done) {
      *error = got < 0 ? (int)-got : EIO;
      kfree(backing);
      return NULL;
    }
    done += (size_t)got;
  }
  *data_length = bytes;
  *error = 0;
  return backing;
}

void vm_backing_identify_image(vm_backing_t* backing, dev_t dev, ino_t ino) {
  backing->dev = dev;
  backing->ino = ino;
}

bool vm_backing_is_mapped(vm_backing_t* backing) {
  return backing && __atomic_load_n(&backing->refs, __ATOMIC_ACQUIRE) > 1;
}

void vm_backing_ref(vm_backing_t* backing) {
  if(backing != NULL) {
    __atomic_fetch_add(&backing->refs, 1, __ATOMIC_RELAXED);
  }
}

void vm_backing_unref(vm_backing_t* backing) {
  if(backing != NULL && __atomic_fetch_sub(&backing->refs, 1, __ATOMIC_ACQ_REL) == 1) {
    if(backing->kind == VM_CONTIGUOUS) { pmm_free_pages(backing->owned_phys, backing->owned_pages); }
    if(backing->kind == VM_PAGE_VECTOR) {
      for(size_t i = 0; i < backing->owned_pages; ++i) { pmm_free_pages(page_vector(backing)[i], 1); }
    }
    kfree(backing);
  }
}

bool vm_region_set_backing(vm_region_t* region, vm_backing_t* backing,
                          virt_addr_t start, size_t offset, size_t length) {
  if(region == NULL || backing == NULL || backing->kind != VM_BYTES || region->backing != NULL ||
     start < region->base || start - region->base > region->length ||
     length > region->length - (start - region->base) ||
     offset > backing->length || length > backing->length - offset ||
     region->type == VM_REGION_GUARD) {
    return false;
  }
  vm_backing_ref(backing);
  region->backing = backing;
  region->data_start = start;
  region->backing_offset = offset;
  region->data_length = length;
  region->flags |= VM_REGION_FLAG_LAZY;
  return true;
}

virt_addr_t vm_region_reserved_base(const vm_region_t* region) {
  return region->base - ((region->flags & VM_REGION_FLAG_GUARDED) ? PAGE_SIZE : 0);
}

virt_addr_t vm_region_reserved_top(const vm_region_t* region) {
  return region->base + region->length + ((region->flags & VM_REGION_FLAG_GUARDED) ? PAGE_SIZE : 0);
}

bool vm_region_is_guard(const vm_region_t* region, virt_addr_t address) {
  return region->type == VM_REGION_GUARD || address < region->base || address - region->base >= region->length;
}

static vm_region_t* region_of(rb_node_t* n) {
  return n ? RB_ENTRY(n, vm_region_t, node) : NULL;
}

static int compare_start(const rb_node_t* a, const rb_node_t* b, void* unused) {
#ifdef MENIOS_VM_REGION_PROFILE
  extern void vm_count_region_comparison(void);
  vm_count_region_comparison();
#endif
  virt_addr_t x = vm_region_reserved_base(RB_ENTRY(a, vm_region_t, node));
  virt_addr_t y = vm_region_reserved_base(RB_ENTRY(b, vm_region_t, node));
  return (x > y) - (x < y);
}

vm_region_t* vm_region_first(proc_info_p proc) { return region_of(rb_first(&proc->regions.tree)); }
vm_region_t* vm_region_next(vm_region_t* region) { return region_of(rb_next(&region->node)); }

// First reservation whose exclusive end exceeds the address: containing or next.
static vm_region_t* containing_or_next(proc_info_p proc, virt_addr_t address) {
  vm_region_t probe = {.base=address};
  rb_tree_t* tree = &proc->regions.tree;
  rb_node_t* next = rb_lower_bound(tree, &probe.node, compare_start, NULL);
  vm_region_t* prev = region_of(next ? rb_prev(next) : rb_last(tree));
  if(prev && vm_region_reserved_top(prev) > address) { return prev; }
  return region_of(next);
}

vm_region_t* vm_region_find(proc_info_p proc, virt_addr_t address) {
  vm_region_t* r = proc ? containing_or_next(proc, address) : NULL;
  return r && vm_region_reserved_base(r) <= address ? r : NULL;
}

bool vm_range_overlaps(proc_info_p proc, virt_addr_t base, size_t length) {
  if(!proc || !length) { return false; }
  if(length > UINT64_MAX - base) { return true; }
  vm_region_t* r = containing_or_next(proc, base);
  return r && vm_region_reserved_base(r) < base + length;
}

#ifdef MENIOS_VM_REGION_CACHE
/* Boot-time descriptor. The tree owns each slot from insertion to removal. */
_Static_assert(sizeof(vm_region_t) <= PAGE_SIZE/2 && _Alignof(vm_region_t) <= 16,
               "region descriptor exceeds cache layout");
static object_cache_t region_cache = {
  .object_size = sizeof(vm_region_t), .alignment = 16,
  .stride = (sizeof(vm_region_t) + 15u) & ~(size_t)15
};
void vm_region_cache_snapshot(object_cache_stats_t* out) {
  object_cache_snapshot(&region_cache, out);
}
#endif

static vm_region_t* region_allocate(void) {
#ifdef MENIOS_VM_REGION_CACHE
  return object_cache_alloc(&region_cache);
#else
  return kmalloc(sizeof(vm_region_t));
#endif
}

static void region_release(vm_region_t* r) {
#ifdef MENIOS_VM_REGION_CACHE
  object_cache_free(&region_cache, r);
#else
  kfree(r);
#endif
}

vm_region_t* vm_region_add(proc_info_p proc, virt_addr_t base, size_t length,
                           vm_region_type_t type, uint32_t flags) {
  size_t guard = flags & VM_REGION_FLAG_GUARDED ? PAGE_SIZE : 0;
  if(!proc || !length || (base | length) % PAGE_SIZE || base < guard ||
     base >= VM_USER_LIMIT - guard || length > VM_USER_LIMIT - guard - base ||
     (unsigned)type >= VM_REGION_TYPE_COUNT) { return NULL; }
  vm_region_map_t* map = &proc->regions;
  size_t limit = map->limit ? map->limit : CONFIG_VM_REGION_LIMIT;
  if(map->tree.count >= limit || vm_range_overlaps(proc, base - guard, length + 2 * guard)) { return NULL; }
  vm_region_t* r = region_allocate();
  if(!r) { return NULL; }
  virt_addr_t initial = (flags & VM_REGION_FLAG_GROW_DOWN) ? base + length : base;
  *r = (vm_region_t){.base=base, .length=length, .type=type, .flags=flags,
                     .committed_base=initial, .committed_top=initial};
  if(!rb_insert(&map->tree, &r->node, compare_start, NULL)) { region_release(r); return NULL; }
  if(map->tree.count > map->high_water) { map->high_water = map->tree.count; }
  return r;
}

uint32_t vm_region_access(const vm_region_t* region, virt_addr_t address) {
  size_t low = 0, high = region->run_count;
  while(low < high) {
    size_t mid = low + (high - low) / 2;
    if(region->runs[mid].start <= address) { low = mid + 1; }
    else { high = mid; }
  }
  return low ? region->runs[low - 1].access : region->flags & VM_REGION_ACCESS;
}

bool vm_region_copy_access(vm_region_t* dst, const vm_region_t* src) {
  dst->max_access = src->max_access;
  if(!src->run_count) { return true; }
  size_t bytes = src->run_count * sizeof(*src->runs);
  dst->runs = kmalloc(bytes);
  if(!dst->runs) { return false; }
  memcpy(dst->runs, src->runs, bytes);
  dst->run_count = src->run_count;
  return true;
}

static void append_run(vm_protection_run_t* runs, size_t* count, virt_addr_t start,
                       uint32_t access, uint32_t initial) {
  if(access != (*count ? runs[*count - 1].access : initial)) {
    runs[(*count)++] = (vm_protection_run_t){start, access};
  }
}

int vm_region_set_access(vm_region_t* r, virt_addr_t start, virt_addr_t end, uint32_t access) {
  if(start < r->base || end > r->base + r->length || start >= end) { return -ENOMEM; }
  if(access & ~r->max_access) { return -EACCES; }
  uint32_t initial = start == r->base ? access : r->flags & VM_REGION_ACCESS;
  vm_protection_run_t* next = NULL;
  size_t count = 0;
  if(start != r->base || end != r->base + r->length) {
    next = kmalloc((r->run_count + 2) * sizeof(*next));
    if(!next) { return -ENOMEM; }
    size_t i = 0;
    for(; i < r->run_count && r->runs[i].start < start; ++i) { next[count++] = r->runs[i]; }
    append_run(next, &count, start, access, initial);
    if(end < r->base + r->length) {
      append_run(next, &count, end, vm_region_access(r, end), initial);
    }
    for(; i < r->run_count; ++i) {
      if(r->runs[i].start > end) {
        append_run(next, &count, r->runs[i].start, r->runs[i].access, initial);
      }
    }
    if(count > CONFIG_VM_REGION_LIMIT) { kfree(next); return -ENOMEM; }
    if(!count) { kfree(next); next = NULL; }
  }
  if(r->runs) { kfree(r->runs); }
  r->runs = next;
  r->run_count = count;
  r->flags = (r->flags & ~VM_REGION_ACCESS) | initial;
  return 0;
}

void vm_region_remove(proc_info_p proc, vm_region_t* region) {
  if(region && rb_remove(&proc->regions.tree, &region->node)) {
    vm_backing_unref(region->backing);
    if(region->runs) { kfree(region->runs); }
    region_release(region);
  }
}

static bool find_gap(proc_info_p proc, virt_addr_t start, virt_addr_t stop,
                     size_t span, virt_addr_t* reserved) {
  vm_region_t* r = containing_or_next(proc, start);
  while(start < stop && start <= proc->mmap_limit - span) {
    if(!r || start + span <= vm_region_reserved_base(r)) { *reserved = start; return true; }
    start = vm_region_reserved_top(r);
    r = vm_region_next(r);
  }
  return false;
}

int vm_region_place(proc_info_p proc, virt_addr_t hint, size_t length, size_t guard, virt_addr_t* out) {
  if(!proc || !length || (guard != 0 && guard != PAGE_SIZE) ||
     length > SIZE_MAX - 2 * guard || (length | hint) % PAGE_SIZE) { return -EINVAL; }
  size_t span = length + 2 * guard;
  virt_addr_t low = proc->mmap_base, high = proc->mmap_limit;
  if(high <= low || span > high - low) { return -ENOMEM; }
  if(hint) {
    if(hint < low + guard || hint - guard > high - span) { return -ENOMEM; }
    if(vm_range_overlaps(proc, hint - guard, span)) { return -EINVAL; }
    *out = hint;
    return 0;
  }
  virt_addr_t cursor = proc->mmap_next;
  virt_addr_t start = cursor >= low + guard && cursor < high ? cursor - guard : low;
  virt_addr_t reserved;
  if(!find_gap(proc, start, high, span, &reserved) &&
     (start == low || !find_gap(proc, low, start, span, &reserved))) { return -ENOMEM; }
  *out = reserved + guard;
  return 0;
}

bool vm_region_note_mapping(vm_region_t* region, virt_addr_t base, size_t length) {
  if(region == NULL || length == 0 || base > UINT64_MAX - length) {
    return false;
  }
  if(region->committed_pages == 0 || base < region->committed_base) {
    region->committed_base = base;
  }
  if(base + length > region->committed_top) {
    region->committed_top = base + length;
  }
  region->committed_pages += (length + PAGE_SIZE - 1) / PAGE_SIZE;
  return true;
}

static void trace_fault(proc_info_p proc, vm_region_t* region, virt_addr_t address,
                        bool write, bool execute, const char* decision) {
#if CONFIG_DEBUG_VM_FAULT
  serial_printf("vm_fault: pid=%u addr=%lx access=%s type=%u decision=%s\n",
                proc->pid, address, execute ? "execute" : write ? "write" : "read",
                region ? (unsigned)region->type : (unsigned)VM_REGION_TYPE_COUNT, decision);
#else
  (void)proc; (void)region; (void)address; (void)write; (void)execute; (void)decision;
#endif
}

// The BSP services userspace faults and VM mutations. Each live cache
// reference owns one PTE (or its short-lived in-flight installation).
enum { IMAGE_CACHE_PAGES = 512 };
static struct image_page {
  dev_t dev;
  ino_t ino;
  size_t offset, refs;
  phys_addr_t frame;
} image_pages[IMAGE_CACHE_PAGES];
static struct vm_image_stats image_stats;

void vm_image_stats_read(struct vm_image_stats* out) { *out = image_stats; }

static bool eligible_image_page(vm_region_t* r, virt_addr_t page) {
  return r->type == VM_REGION_IMAGE_SEGMENT && !(r->max_access & VM_REGION_FLAG_WRITE) &&
         r->backing && r->backing->dev && r->backing->ino && page >= r->data_start &&
         r->data_length >= PAGE_SIZE && page-r->data_start <= r->data_length-PAGE_SIZE;
}

static phys_addr_t borrow_image_frame(vm_region_t* r, virt_addr_t page) {
  if(!eligible_image_page(r,page)) { return 0; }
  vm_backing_t* b = r->backing;
  size_t offset = r->backing_offset + page-r->data_start;
  struct image_page* empty = NULL;
  for(unsigned i=0; i<IMAGE_CACHE_PAGES; ++i) {
    struct image_page* p=image_pages+i;
    if(!p->refs) { if(!empty) { empty=p; } continue; }
    // Compare the snapshot bytes as well as identity. Rewrites and inode
    // reuse cannot change the contents seen by an older mapping.
    if(p->dev==b->dev && p->ino==b->ino && p->offset==offset &&
       !memcmp((void*)physical_to_virtual(p->frame),b->bytes+offset,PAGE_SIZE)) {
      ++p->refs; ++image_stats.mappings;
      return p->frame;
    }
  }
  if(!empty) { return 0; }
  phys_addr_t frame = pmm_alloc_pages(1);
  if(!frame) { return 0; }
  memcpy((void*)physical_to_virtual(frame),b->bytes+offset,PAGE_SIZE);
  *empty=(struct image_page){b->dev,b->ino,offset,1,frame};
  ++image_stats.frames; ++image_stats.mappings;
  return frame;
}

static struct image_page* cached_frame(phys_addr_t frame) {
  for(unsigned i=0;i<IMAGE_CACHE_PAGES;++i) {
    if(image_pages[i].refs && image_pages[i].frame==frame) { return image_pages+i; }
  }
  return NULL;
}

static void drop_image_frame(struct image_page* p) {
  --image_stats.mappings;
  if(!--p->refs) { --image_stats.frames; pmm_free_pages(p->frame,1); }
}

void vm_image_detach_page(proc_info_p proc, vm_region_t* region, virt_addr_t page) {
  phys_addr_t frame;
  if(!pmm_get_mapping(proc->address_space_root,page,&frame,NULL,NULL)) { return; }
  struct image_page* p = eligible_image_page(region,page) ? cached_frame(frame) : NULL;
  if(p) {
    if(pmm_remove_mapping_in_root(proc->address_space_root,page)) { drop_image_frame(p); }
  } else if(pmm_unmap_page_in_root(proc->address_space_root,page)) { --image_stats.private_pages; }
}

void vm_image_private_copy(void) { ++image_stats.private_pages; }

bool vm_region_handle_fault(proc_info_p proc, virt_addr_t address,
                            bool present, bool write, bool user, bool execute) {
  if(proc == NULL || !user) {
    return false;
  }
  vm_region_t* region = vm_region_find(proc, address);
  if(region == NULL) {
    proc->vm_fault_stats.invalid_faults++;
    trace_fault(proc, region, address, write, execute, "invalid");
    return false;
  }
  if(vm_region_is_guard(region, address)) {
    proc->vm_fault_stats.guard_hits++;
    trace_fault(proc, region, address, write, execute, "guard");
    return false;
  }
  uint32_t access = execute ? VM_REGION_FLAG_EXEC : write ? VM_REGION_FLAG_WRITE : VM_REGION_FLAG_READ;
  uint32_t allowed = vm_region_access(region, address);
  if(present || !(region->flags & VM_REGION_FLAG_USER) || !(allowed & access)) {
    proc->vm_fault_stats.protection_faults++;
    trace_fault(proc, region, address, write, execute, "protection");
    return false;
  }
  if(!(region->flags & (VM_REGION_FLAG_LAZY | VM_REGION_FLAG_GROW_DOWN | VM_REGION_FLAG_GROW_UP))) {
    proc->vm_fault_stats.invalid_faults++;
    return false;
  }
  virt_addr_t page = address & ~((virt_addr_t)PAGE_SIZE - 1);
  phys_addr_t existing;
  // Bounds are only a summary: sparse regions can have holes inside them.
  // A non-present fault on an already mapped page must never loop forever.
  if(pmm_get_mapping(proc->address_space_root, page, &existing, NULL, NULL)) {
    proc->vm_fault_stats.invalid_faults++;
    return false;
  }
  phys_addr_t borrowed = borrow_image_frame(region,page);
  if(borrowed) {
    if(!pmm_map_page_with_permissions(proc->address_space_root,page,borrowed,false,true,
                                      (allowed & VM_REGION_FLAG_EXEC)!=0)) {
      drop_image_frame(cached_frame(borrowed));
      ++proc->vm_fault_stats.allocation_failures;
      return false;
    }
    vm_region_note_mapping(region,page,PAGE_SIZE);
    return true;
  }
  phys_addr_t phys = pmm_alloc_pages(1);
  if(phys == 0) {
    proc->vm_fault_stats.allocation_failures++;
    trace_fault(proc, region, address, write, execute, "oom");
    return false;
  }
  uint8_t* dest = (uint8_t*)physical_to_virtual(phys);
  memset(dest, 0, PAGE_SIZE);
  if(region->backing != NULL) {
    virt_addr_t start = page > region->data_start ? page : region->data_start;
    virt_addr_t end = page + PAGE_SIZE;
    virt_addr_t data_end = region->data_start + region->data_length;
    if(end > data_end) {
      end = data_end;
    }
    if(start < end) {
      memcpy(dest + (start - page),
             region->backing->bytes + region->backing_offset + (start - region->data_start), end - start);
    }
  }
  bool lazy = (region->flags & VM_REGION_FLAG_LAZY) != 0;
  if(!pmm_map_page_with_permissions(proc->address_space_root, page, phys,
                                    (allowed & VM_REGION_FLAG_WRITE) != 0, true,
                                    !lazy || (allowed & VM_REGION_FLAG_EXEC))) {
    pmm_free_pages(phys, 1);
    proc->vm_fault_stats.allocation_failures++;
    return false;
  }
  if(!lazy && !proc_register_user_segment(proc, phys, 1)) {
    // PMM unmap owns the frame release; do not free it again.
    pmm_unmap_page_in_root(proc->address_space_root, page);
    proc->vm_fault_stats.allocation_failures++;
    return false;
  }
  vm_region_note_mapping(region, page, PAGE_SIZE);
  if(region->type == VM_REGION_IMAGE_SEGMENT) { vm_image_private_copy(); }
  proc->vm_fault_stats.allocated[region->type]++;
  trace_fault(proc, region, address, write, execute, "allocated");
  return true;
}

bool vm_region_handle_page_fault(proc_info_p proc, virt_addr_t address,
                                 bool present, bool write, bool user) {
  return vm_region_handle_fault(proc, address, present, write, user, false);
}
