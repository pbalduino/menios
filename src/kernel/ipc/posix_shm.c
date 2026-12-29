#include <kernel/shm.h>
#include <kernel/file.h>
#include <kernel/heap.h>
#include <kernel/mutex.h>
#include <kernel/proc.h>
#include <kernel/pmm.h>
#include <kernel/vm_region.h>
#include <sys/fcntl.h>
#include <sys/mman.h>
#include <errno.h>
#include <string.h>

// The namespace and open descriptions own objects. VM regions independently
// retain the backing, including after the last close of an unlinked object.
struct shm_object {
  struct shm_object* next;
  char name[256];
  mode_t mode;
  unsigned opens;
  size_t size;
  phys_addr_t phys;
  vm_backing_t* backing;
};

static kmutex_t namespace_lock;
static struct shm_object* names;

static void release_unused(struct shm_object* obj) {
  if(!obj->opens && !obj->name[0]) {
    vm_backing_unref(obj->backing);
    kfree(obj);
  }
}

static int resize_locked(struct shm_object* obj, uint64_t size) {
  if(size == obj->size) { return 0; }
  if(size > SIZE_MAX - (PAGE_SIZE - 1)) { return -EFBIG; }
  if(vm_backing_is_mapped(obj->backing)) { return -EBUSY; }
  size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
  phys_addr_t phys = 0;
  vm_backing_t* backing = NULL;
  if(pages) {
    phys = pmm_alloc_pages(pages);
    if(!phys) { return -ENOMEM; }
    backing = vm_backing_take_pages(phys, pages);
    if(!backing) { pmm_free_pages(phys, pages); return -ENOMEM; }
    void* dest = (void*)physical_to_virtual(phys);
    size_t keep = size < obj->size ? size : obj->size;
    if(keep) { memcpy(dest, (void*)physical_to_virtual(obj->phys), keep); }
    memset((char*)dest + keep, 0, pages * PAGE_SIZE - keep);
  }
  vm_backing_unref(obj->backing);
  obj->phys = phys;
  obj->size = size;
  obj->backing = backing;
  return 0;
}

static int shm_truncate(file_t* file, uint64_t size) {
  kmutex_lock(&namespace_lock);
  int rc = resize_locked(file->private_data, size);
  kmutex_unlock(&namespace_lock);
  return rc;
}

static int shm_map(file_t* file, const file_mmap_request_t* req, file_mmap_result_t* result) {
  if(req->flags != MAP_SHARED || req->offset < 0 || !req->length) { return -EINVAL; }
  if((req->prot & ~(PROT_READ | PROT_WRITE)) || !(req->prot & PROT_READ)) { return -EACCES; }
  struct shm_object* obj = file->private_data;
  kmutex_lock(&namespace_lock);
  int rc = -EINVAL;
  size_t rounded = (obj->size + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
  size_t offset = req->offset;
  if(offset < obj->size && req->length <= rounded - offset) {
    *result = (file_mmap_result_t){.phys_addr=obj->phys + offset, .length=req->length,
      .writable=(file->mode & FILE_MODE_WRITE) != 0, .share_on_fork=true, .backing=obj->backing};
    vm_backing_ref(result->backing);
    rc = 0;
  }
  kmutex_unlock(&namespace_lock);
  return rc;
}

static int shm_close(file_t* file) {
  struct shm_object* obj = file->private_data;
  kmutex_lock(&namespace_lock);
  --obj->opens;
  release_unused(obj);
  kmutex_unlock(&namespace_lock);
  return 0;
}

static int shm_stat(file_t* file, struct stat* st) {
  struct shm_object* obj = file->private_data;
  kmutex_lock(&namespace_lock);
  *st = (struct stat){.st_mode=S_IFREG | obj->mode, .st_size=obj->size,
    .st_nlink=!!obj->name[0], .st_blksize=PAGE_SIZE};
  kmutex_unlock(&namespace_lock);
  return 0;
}

static const file_ops_t shm_ops = {
  .close=shm_close, .truncate=shm_truncate, .mmap=shm_map, .stat=shm_stat
};

static struct shm_object** lookup(const char* name) {
  struct shm_object** link = &names;
  while(*link && strcmp((*link)->name, name)) { link = &(*link)->next; }
  return link;
}

int posix_shm_unlink(const char* name) {
  kmutex_lock(&namespace_lock);
  struct shm_object** link = lookup(name);
  struct shm_object* obj = *link;
  bool found = obj != NULL;
  if(found) {
    *link = obj->next;
    obj->name[0] = 0;
    release_unused(obj);
  }
  kmutex_unlock(&namespace_lock);
  return found ? 0 : -ENOENT;
}

int posix_shm_open(const char* name, int flags, unsigned mode) {
  int access = flags & O_ACCMODE;
  if((access != O_RDONLY && access != O_RDWR) || ((flags & O_TRUNC) && access != O_RDWR) ||
     (flags & ~(O_ACCMODE | O_CREAT | O_TRUNC | O_EXCL | O_CLOEXEC))) { return -EINVAL; }
  kmutex_lock(&namespace_lock);
  struct shm_object** link = lookup(name);
  struct shm_object* obj = *link;
  bool create = obj == NULL;
  file_t* file = NULL;
  int rc;
  if(create) {
    if(!(flags & O_CREAT)) { rc = -ENOENT; goto done; }
    obj = kmalloc(sizeof(*obj));
    if(!obj) { rc = -ENOMEM; goto done; }
    *obj = (struct shm_object){.mode=mode & 0777};
  } else {
    if((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) { rc = -EEXIST; goto done; }
    if(!(obj->mode & S_IRUSR) || (access == O_RDWR && !(obj->mode & S_IWUSR))) {
      rc = -EACCES; goto done;
    }
    if((flags & O_TRUNC) && vm_backing_is_mapped(obj->backing)) { rc = -EBUSY; goto done; }
  }
  file = file_create(&shm_ops, obj, FILE_MODE_READ | (access == O_RDWR ? FILE_MODE_WRITE : 0));
  if(!file) { release_unused(obj); rc = -ENOMEM; goto done; }
  ++obj->opens;
  rc = proc_file_install(current, file, FD_FLAG_CLOEXEC);
  if(rc >= 0) {
    if(create) { strcpy(obj->name, name); *link = obj; }
    if(flags & O_TRUNC) { resize_locked(obj, 0); }
  }
done:
  kmutex_unlock(&namespace_lock);
  if(file) { file_unref(file); }
  return rc;
}
