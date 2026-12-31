// The internal mount prefix is unique per block device. VFS supplies relative paths.
#include <kernel/fs/ext2.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/heap.h>
#include <kernel/mutex.h>
#include <kernel/console.h>
#include <kernel/serial.h>
#include <ext4.h>
#include <ext4_types.h>
#include <ext4_fs.h>
#include <ext4_inode.h>
#include <kernel/tsc.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <unistd.h>
#include <string.h>

struct volume {
  struct ext4_blockdev bd;
  struct ext4_blockdev_iface io;
  block_device_t* disk;
  char prefix[40];
  struct open_file* open_files;
  struct volume* next_teardown;
  bool mounted, removal_reported;
  uint64_t unmount_errors;
};
// lwext4 resolves every path through a shared mountpoint array.
static kmutex_t library_lock;
static struct volume* pending_teardowns;
#define EXT_PATH (VFS_PATH_MAX + 40)
static void unlock(kmutex_t** lock) { kmutex_unlock(*lock); }
#define LOCK_LIBRARY() kmutex_t* held __attribute__((cleanup(unlock))) = &library_lock; kmutex_lock(held)

static int disk_open(struct ext4_blockdev* bd) { (void)bd; return 0; }
static int disk_close(struct ext4_blockdev* bd) { (void)bd; return 0; }
static int disk_sync(struct ext4_blockdev* bd) { return block_device_flush(bd->bdif->p_user) ? 0 : EIO; }
static int disk_read(struct ext4_blockdev* bd, void* buf, uint64_t start, uint32_t count) {
  return block_device_read(bd->bdif->p_user, start, buf, count) ? 0 : EIO;
}
static int disk_write(struct ext4_blockdev* bd, const void* buf, uint64_t start, uint32_t count) {
  block_device_t* disk = bd->bdif->p_user;
  if(block_device_write(disk, start, buf, count)) { return 0; }
  block_device_writeback_failed(disk);
  return EIO;
}
static void full_path(struct volume* v, const char* relative, char out[EXT_PATH]) {
  strcpy(out,v->prefix);
  strcat(out,relative + (*relative == '/'));
}
static void inode_info(struct volume* v, uint32_t number, struct ext4_inode* inode, fs_path_info_t* info) {
  *info = (fs_path_info_t){.has_mode=true, .mode=inode->mode, .inode=number,
    .uid=ext4_inode_get_uid(inode), .gid=ext4_inode_get_gid(inode),
    .has_nlink=true, .nlink=ext4_inode_get_links_cnt(inode), .is_directory=S_ISDIR(inode->mode), .block_size=v->bd.lg_bsize,
    .has_blocks=true, .blocks=inode->blocks_count_lo, .size=inode->size_lo, .has_times=true, .atime={inode->access_time,0},
    .mtime={inode->modification_time,0}, .ctime={inode->change_inode_time,0}};
  if(S_ISREG(inode->mode)) { info->size |= (uint64_t)inode->size_hi << 32; }
}
static bool stat_path(void* ctx, const char* path, fs_path_info_t* info) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH];
  full_path(v,path,name);
  struct ext4_inode inode;
  uint32_t number;
  if(ext4_raw_inode_fill(name,&number,&inode)) { return false; }
  inode_info(v, number, &inode, info);
  return true;
}
static bool list(void* ctx, const char* path, vfs_dir_iter_t iter, void* arg) {
  struct volume* v = ctx;
  char name[EXT_PATH];
  full_path(v,path,name);
  ext4_dir dir;
  kmutex_lock(&library_lock);
  if(ext4_dir_open(&dir,name)) { kmutex_unlock(&library_lock); return false; }
  const ext4_direntry* e;
  while((e = ext4_dir_entry_next(&dir))) {
    fs_dir_entry_t item = {.is_directory=e->inode_type == EXT4_DE_DIR};
    memcpy(item.name,e->name,e->name_length);
    if(!strcmp(item.name,".") || !strcmp(item.name,"..")) { continue; }
    kmutex_unlock(&library_lock);
    bool more = iter(&item,arg);
    kmutex_lock(&library_lock);
    if(!more) { break; }
  }
  int rc = ext4_dir_close(&dir);
  kmutex_unlock(&library_lock);
  return rc == 0;
}
static bool read_bytes(void* ctx,const char* path,size_t off,void* buf,size_t n,size_t* got) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  ext4_file f;
  if(ext4_fopen(&f,name,"rb")) { return false; }
  *got = 0;
  int rc = 0;
  if(off < f.fsize) { f.fpos = off; rc = ext4_fread(&f,buf,n,got); }
  ext4_fclose(&f);
  return !rc;
}
static bool read_all(void* ctx,const char* path,void** buf,size_t* size) {
  fs_path_info_t st;
  if(!stat_path(ctx,path,&st) || !S_ISREG(st.mode) || st.size >= SIZE_MAX) { return false; }
  void* data = kmalloc(st.size+1);
  if(!data) { return false; }
  if(!read_bytes(ctx,path,0,data,st.size,size) || *size != st.size) { kfree(data); return false; }
  ((char*)data)[*size] = 0;
  *buf = data;
  return true;
}
static int update_times(const char* path, bool created) {
  uint32_t now = unix_time_us() / 1000000ull;
  int rc = ext4_mtime_set(path, now);
  if(!rc) { rc = ext4_ctime_set(path, now); }
  if(!rc && created) { rc = ext4_atime_set(path, now); }
  return rc;
}
struct open_file {
  ext4_file handle;
  struct volume* volume;
  struct open_file* next;
  bool unlinked;
  uint64_t seen_errors;
};

static struct open_file* find_open(struct volume* volume, uint32_t inode) {
  for(struct open_file* f = volume->open_files; f; f = f->next) {
    if(f->handle.inode == inode) { return f; }
  }
  return NULL;
}

static int handle_info(struct open_file* f, fs_path_info_t* info) {
  struct ext4_inode inode;
  int rc = ext4_finode_get(&f->handle, &inode);
  if(!rc) { inode_info(f->volume, f->handle.inode, &inode, info); }
  return -rc;
}

static int64_t read_at_locked(ext4_file* handle, void* data, size_t length) {
  size_t done = 0;
  int rc = ext4_fread(handle, data, length, &done);
  return rc && !done ? -(int64_t)rc : (int64_t)done;
}

static int64_t handle_read(file_t* file, void* data, size_t length) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  return read_at_locked(&f->handle, data, length);
}

static int64_t handle_read_at(file_t* file, void* data, size_t length, size_t offset) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  ext4_file view = f->handle;
  view.fpos = offset;
  return read_at_locked(&view, data, length);
}

static int64_t handle_write(file_t* file, const void* data, size_t length) {
  if(!length) { return 0; }
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  fs_path_info_t info;
  int rc = handle_info(f, &info);
  if(rc) { return rc; }
  ext4_file view = f->handle;
  uint64_t offset = (view.flags & O_APPEND) ? info.size : view.fpos;
  if(offset > INT64_MAX || length > INT64_MAX-offset) { return -EFBIG; }

  view.fpos = offset;
  size_t done = 0;
  rc = ext4_fwrite(&view, data, length, &done);
  if(done) {
    f->handle.fpos = view.fpos;
    uint32_t now = unix_time_us() / 1000000ull;
    int meta = ext4_finode_set(&view, NULL, NULL, &now, now);
    if(meta) { return -meta; }
  }
  return done ? (int64_t)done : -(int64_t)rc;
}

static int64_t handle_seek(file_t* file, int64_t delta, int whence) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  int64_t base = 0;
  if(whence == SEEK_END) {
    fs_path_info_t info;
    int rc = handle_info(f, &info);
    if(rc) { return rc; }
    if(info.size > INT64_MAX) { return -EOVERFLOW; }
    base = (int64_t)info.size;
  } else if(whence == SEEK_CUR) {
    base = (int64_t)f->handle.fpos;
  } else if(whence != SEEK_SET) { return -EINVAL; }
  int64_t result;
  if(__builtin_add_overflow(base, delta, &result)) { return -EOVERFLOW; }
  if(result < 0) { return -EINVAL; }
  f->handle.fpos = result;
  return result;
}

static int handle_stat(file_t* file, struct stat* result) {
  LOCK_LIBRARY();
  fs_path_info_t info;
  int rc = handle_info(file->private_data, &info);
  if(!rc) { fs_path_info_to_stat(&info, result); }
  return rc;
}

static int resize_inode(ext4_file* handle, uint64_t size) {
  int rc = ext4_ftruncate(handle, size);
  if(rc) { return -rc; }
  uint32_t now = unix_time_us() / 1000000ull;
  return -ext4_finode_set(handle, NULL, NULL, &now, now);
}

static int handle_truncate(file_t* file, uint64_t size) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  return resize_inode(&f->handle, size);
}

static int truncate_path(void* ctx, const char* path, uint64_t size) {
  LOCK_LIBRARY();
  char name[EXT_PATH];
  full_path(ctx,path,name);
  struct ext4_inode inode;
  int rc = ext4_raw_inode_fill(name,NULL,&inode);
  if(rc) { return -rc; }
  if(!S_ISREG(inode.mode)) { return S_ISDIR(inode.mode) ? -EISDIR : -EINVAL; }
  ext4_file handle;
  rc = ext4_fopen2(&handle,name,O_WRONLY);
  if(rc) { return -rc; }
  rc = resize_inode(&handle,size);
  ext4_fclose(&handle);
  return rc;
}

static int handle_chmod(file_t* file, mode_t mode) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  uint32_t bits = mode;
  return -ext4_finode_set(&f->handle, &bits, NULL, NULL, unix_time_us() / 1000000ull);
}

static int handle_utimens(file_t* file, const struct timespec times[2]) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  uint32_t now = unix_time_us() / 1000000ull;
  uint32_t atime = times ? times[0].tv_sec : now;
  uint32_t mtime = times ? times[1].tv_sec : now;
  return -ext4_finode_set(&f->handle, NULL, &atime, &mtime, now);
}

// One cursor per open description. dup and fork share it; independent opens
// each observe failures since their own open, including background eviction.
static int consume_error(struct open_file* f) {
  uint64_t seq = block_device_error_seq(f->volume->disk);
  if(f->seen_errors == seq) { return 0; }
  f->seen_errors = seq;
  return -EIO;
}

static int handle_check_error(file_t* file) {
  LOCK_LIBRARY();
  return consume_error(file->private_data);
}

static int handle_sync(file_t* file) {
  struct open_file* f = file->private_data;
  LOCK_LIBRARY();
  int rc = ext4_volume_sync(f->volume->prefix);
  int pending = consume_error(f);
  return rc ? -rc : pending;
}

static int handle_close(file_t* file) {
  struct open_file* f = file->private_data;
  if(!f) { return 0; }
  LOCK_LIBRARY();
  struct open_file** entry = &f->volume->open_files;
  while(*entry != f) { entry = &(*entry)->next; }
  *entry = f->next;
  int rc = 0;
  if(f->unlinked && !find_open(f->volume, f->handle.inode)) { rc = ext4_reap_unlinked(&f->handle); }
  ext4_fclose(&f->handle);
  int pending = consume_error(f);
  kfree(f);
  return rc ? -rc : pending;
}

static const file_ops_t regular_ops = {
  .read = handle_read, .read_at = handle_read_at, .write = handle_write,
  .truncate = handle_truncate, .seek = handle_seek, .stat = handle_stat, .chmod = handle_chmod,
  .utimens = handle_utimens, .close = handle_close,
  .sync = handle_sync, .check_error = handle_check_error,
};

static const file_ops_t directory_ops = {
  .stat = handle_stat, .close = handle_close, .sync = handle_sync,
  .check_error = handle_check_error, .chmod = handle_chmod, .utimens = handle_utimens,
};

static int open_inode(void* ctx, const char* path, int flags, mode_t mode, file_t** out) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH];
  full_path(v, path, name);
  struct ext4_inode inode;
  int status = ext4_raw_inode_fill(name, NULL, &inode);
  if(status && (status != ENOENT || !(flags & O_CREAT))) { return -status; }
  if(!status && (flags & O_CREAT) && (flags & O_EXCL)) { return -EEXIST; }
  bool directory = !status && S_ISDIR(inode.mode);
  if(directory && (flags & (O_ACCMODE | O_CREAT | O_TRUNC))) { return -EISDIR; }
  if(!directory && (flags & O_DIRECTORY)) { return -ENOTDIR; }
  if(!directory && !status && !S_ISREG(inode.mode)) { return -EINVAL; }
  int access = flags & O_ACCMODE;
  if(access == O_ACCMODE || ((flags & O_EXCL) && !(flags & O_CREAT))) { return -EINVAL; }
  struct open_file* f = kcalloc(1, sizeof(*f));
  if(!f) { return -ENOMEM; }
  uint32_t rights = access == O_RDONLY ? FILE_MODE_READ : FILE_MODE_WRITE;
  if(access == O_RDWR) { rights |= FILE_MODE_READ; }
  file_t* file = file_create(directory ? &directory_ops : &regular_ops, NULL, rights);
  if(!file) { kfree(f); return -ENOMEM; }
  int rc;
  if(directory) {
    ext4_dir dir;
    rc = ext4_dir_open(&dir, name);
    if(!rc) { f->handle = dir.f; }
  } else {
    rc = ext4_fopen2(&f->handle, name, flags);
  }
  if(!rc && status == ENOENT) {
    uint32_t now = unix_time_us() / 1000000ull, bits = mode;
    rc = ext4_finode_set(&f->handle, &bits, &now, &now, now);
    if(rc) {
      ext4_fclose(&f->handle);
      ext4_fremove(name);
    }
  }
  if(rc) { kfree(f); file_unref(file); return -rc; }
  file->private_data = f;
  f->volume = v;
  f->seen_errors = block_device_error_seq(v->disk);
  f->next = v->open_files;
  v->open_files = f;
  *out = file;
  return 0;
}

static int make_dir(void* ctx,const char* path,bool exclusive,mode_t mode) {
  (void)exclusive;
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  int rc = ext4_dir_mk(name);
  if(rc) { return -rc; }
  rc = ext4_mode_set(name, mode);
  if(!rc) { rc = update_times(name,true); }
  if(rc) { ext4_dir_rm(name); }
  return -rc;
}
static int remove_dir(void* ctx,const char* path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  ext4_dir dir;
  int rc = ext4_dir_open(&dir,name);
  if(rc) { return -rc; }
  if(find_open(v, dir.f.inode)) { ext4_dir_close(&dir); return -EBUSY; }
  const ext4_direntry* e;
  while((e = ext4_dir_entry_next(&dir))) {
    if((e->name_length == 1 && e->name[0] == '.') ||
       (e->name_length == 2 && !memcmp(e->name,"..",2))) { continue; }
    rc = ENOTEMPTY;
    break;
  }
  ext4_dir_close(&dir);
  return rc ? -rc : -ext4_dir_rm(name);
}
static int remove_file(void* ctx,const char* path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  uint32_t ino;
  struct ext4_inode inode;
  int rc = ext4_raw_inode_fill(name, &ino, &inode);
  if(rc) { return -rc; }
  bool defer = inode.links_count == 1 && find_open(v, ino);
  rc = ext4_fremove_held(name, defer ? ino : 0);
  if(defer) {
    for(struct open_file* f = v->open_files; f; f = f->next) {
      if(f->handle.inode == ino) { f->unlinked = true; }
    }
  }
  return -rc;
}
static int rename_file(void* ctx,const char* old,const char* new_path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char a[EXT_PATH], b[EXT_PATH]; full_path(v,old,a); full_path(v,new_path,b);
  if(!strcmp(old,"/") || !strcmp(new_path,"/")) { return -EBUSY; }
  size_t len = strlen(old);
  if(!strncmp(old,new_path,len) && new_path[len] == '/') { return -EINVAL; }
  struct ext4_inode inode;
  uint32_t ino = 0;
  int rc = ext4_raw_inode_fill(b,&ino,&inode);
  if(rc && rc != ENOENT) { return -rc; }
  uint32_t held_inode = !rc && find_open(v,ino) ? ino : 0;
  bool orphaned = false;
  rc = ext4_frename_held(a,b,held_inode,&orphaned);
  if(orphaned) {
    for(struct open_file* f = v->open_files; f; f = f->next) {
      if(f->handle.inode == held_inode) {
        f->unlinked = true;
      }
    }
  }
  return -rc;
}
static int hard_link(void* ctx, const char* old, const char* path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char source[EXT_PATH], destination[EXT_PATH];
  full_path(v, old, source);
  full_path(v, path, destination);
  return -ext4_flink(source, destination);
}
static int change_owner(void* ctx, const char* path, uid_t uid, gid_t gid) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH];
  full_path(v, path, name);
  uint32_t old_uid, old_gid;
  int rc = ext4_owner_get(name, &old_uid, &old_gid);
  if(rc) { return -rc; }
  return -ext4_owner_set(name, uid == (uid_t)-1 ? old_uid : uid, gid == (gid_t)-1 ? old_gid : gid);
}
static int change_mode(void* ctx,const char* path,mode_t mode) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  return -ext4_mode_set(name,mode);
}
static int change_times(void* ctx,const char* path,const struct timespec times[2]) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  uint32_t now = unix_time_us() / 1000000ull;
  int rc = ext4_atime_set(name,times ? times[0].tv_sec : now);
  return rc ? -rc : -ext4_mtime_set(name,times ? times[1].tv_sec : now);
}
static bool medium_removed(struct volume* v) {
  return __atomic_load_n(&block_device_origin(v->disk)->removed,__ATOMIC_ACQUIRE);
}

static int unmount_volume(void* ctx) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  if(medium_removed(v)) {
    if(!v->removal_reported && !v->bd.fs->read_only) {
      v->removal_reported = true;
      return -EIO;
    }
    int rc = ext4_umount_removed(v->prefix);
    if(!rc) { v->mounted = false; }
    return -rc;
  }
  uint64_t seq = block_device_error_seq(v->disk);
  if(v->unmount_errors != seq) {
    v->unmount_errors = seq;
    return -EIO;
  }
  int rc = ext4_umount(v->prefix);
  v->unmount_errors = block_device_error_seq(v->disk);
  if(!rc) { v->mounted = false; }
  return -rc;
}
static int release_volume(struct volume* v) {
  int rc = 0;
  if(v->mounted) rc = medium_removed(v) ? ext4_umount_removed(v->prefix) : ext4_umount(v->prefix);
  if(rc) { return -rc; }
  ext4_device_unregister(v->disk->name);
  block_device_put(v->disk);
  kfree(v->io.ph_bbuf);
  kfree(v);
  return 0;
}

static void destroy_locked(struct volume* v) {
  if(release_volume(v)) {
    // A failed attach or forced shutdown has no VFS entry to retry through.
    // Keep the dirty cache until the next mount of this device.
    v->next_teardown = pending_teardowns;
    pending_teardowns = v;
    serial_printf("ext2: pending teardown for %s\n", v->prefix);
  }
}

static int retry_teardown(block_device_t* disk) {
  struct volume** slot = &pending_teardowns;
  while(*slot) {
    struct volume* v = *slot;
    if(v->disk != disk && !medium_removed(v)) { slot = &v->next_teardown; continue; }
    struct volume* next = v->next_teardown;
    int rc = release_volume(v);
    if(rc) { return rc; }
    *slot = next;
  }
  return 0;
}
static void destroy(void* ctx) {
  LOCK_LIBRARY();
  destroy_locked(ctx);
}
static int make_link(void* ctx,const char* target,const char* path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  struct ext4_inode inode;
  if(!ext4_raw_inode_fill(name,NULL,&inode)) { return -EEXIST; }
  return -ext4_fsymlink(target,name);
}
static int read_link(void* ctx,const char* path,char* buf,size_t size) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  struct ext4_inode inode;
  int rc = ext4_raw_inode_fill(name,NULL,&inode);
  if(rc) { return -rc; }
  if(!S_ISLNK(inode.mode)) { return -EINVAL; }
  size_t copied = 0;
  rc = ext4_readlink(name,buf,size,&copied);
  return rc ? -rc : (int)copied;
}
static const vfs_fs_driver_t driver = {
  .name="ext2", .symlink=make_link, .readlink=read_link, .list=list, .stat=stat_path, .read=read_bytes, .read_all=read_all,
  .open=open_inode, .truncate=truncate_path, .mkdir=make_dir,
  .rmdir=remove_dir, .unlink=remove_file, .rename=rename_file, .chmod=change_mode,
  .link=hard_link, .chown=change_owner, .utimens=change_times, .destroy=destroy, .unmount=unmount_volume,
};
int ext2_mount_at(block_device_t* d,const char* path,unsigned long flags) {
  if(!d || !d->parent || d->block_size < 512 || d->block_size > 4096 ||
     (d->block_size & (d->block_size-1)) || d->block_count > UINT64_MAX/d->block_size) { return -ENODEV; }
  LOCK_LIBRARY();
  int rc = retry_teardown(d);
  if(rc) { return rc; }
  struct volume* v = kcalloc(1,sizeof(*v));
  if(!v) { return -ENOMEM; }
  v->io = (struct ext4_blockdev_iface){.open=disk_open,.close=disk_close,.sync=disk_sync,
    .bread=disk_read,.bwrite=disk_write,.ph_bsize=d->block_size,.ph_bcnt=d->block_count,.p_user=d};
  v->io.ph_bbuf = kmalloc(d->block_size);
  if(!v->io.ph_bbuf) { kfree(v); return -ENOMEM; }
  // Probe before mounting. lwext4 can otherwise accept a journaled volume or
  // silently downgrade a requested writable mount to read-only.
  uint8_t* sector = v->io.ph_bbuf;
  bool recover = false;
  int probe = -EIO;
  if(block_device_read(d, 1024 / d->block_size, sector, 1)) {
    const struct ext4_sblock* sb = (const void*)(sector + 1024 % d->block_size);
    recover = !(flags & MS_RDONLY) && sb->state != EXT4_SUPERBLOCK_STATE_VALID_FS;
    probe = 0;
    if(sb->magic != EXT4_SUPERBLOCK_MAGIC || (sb->features_compatible & EXT4_FCOM_HAS_JOURNAL)) {
      probe = -ENODEV;
    } else if(!(flags & MS_RDONLY) && (sb->features_read_only & ~EXT2_SUPPORTED_FRO_COM)) {
      probe = -EROFS;
    }
  }
  if(probe) { kfree(sector); kfree(v); return probe; }
  v->bd.bdif = &v->io;
  v->bd.part_size = d->block_count*d->block_size;
  v->disk = d;
  v->unmount_errors = block_device_error_seq(d);
  vprintk(v->prefix,"/%s/",d->name);
  rc = ext4_device_register(&v->bd,d->name);
  if(!rc) {
    rc = ext4_mount(d->name,v->prefix,!!(flags & MS_RDONLY));
    if(!rc) {
      block_device_get(d);
      v->mounted = true;
      char source[40]; vprintk(source,"/dev/%s",d->name);
      int result = recover ? -ext4_recover_unlinked(v->prefix) : 0;
      if(!result) { result = vfs_attach(path,&driver,v,source,flags); }
      if(result) { destroy_locked(v); }
      return result;
    }
    ext4_device_unregister(d->name);
  }
  kfree(v->io.ph_bbuf); kfree(v);
  return rc == EEXIST ? -EBUSY : -rc;
}
