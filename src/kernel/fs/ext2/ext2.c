// The internal mount prefix is unique per block device. VFS supplies relative paths.
#include <kernel/fs/ext2.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/heap.h>
#include <kernel/mutex.h>
#include <kernel/console.h>
#include <ext4.h>
#include <ext4_types.h>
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
};
// lwext4 resolves every path through a shared mountpoint array.
static kmutex_t library_lock;
#define EXT_PATH (VFS_PATH_MAX + 40)
static void unlock(kmutex_t** lock) { kmutex_unlock(*lock); }
#define LOCK_LIBRARY() kmutex_t* held __attribute__((cleanup(unlock))) = &library_lock; kmutex_lock(held)

static int disk_open(struct ext4_blockdev* bd) { (void)bd; return 0; }
static int disk_close(struct ext4_blockdev* bd) { return block_device_flush(bd->bdif->p_user) ? 0 : EIO; }
static int disk_read(struct ext4_blockdev* bd, void* buf, uint64_t start, uint32_t count) {
  return block_device_read(bd->bdif->p_user, start, buf, count) ? 0 : EIO;
}
static int disk_write(struct ext4_blockdev* bd, const void* buf, uint64_t start, uint32_t count) {
  return block_device_write(bd->bdif->p_user, start, buf, count) ? 0 : EIO;
}
static void full_path(struct volume* v, const char* relative, char out[EXT_PATH]) {
  strcpy(out,v->prefix);
  strcat(out,relative + (*relative == '/'));
}
static bool stat_path(void* ctx, const char* path, fs_path_info_t* info) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH];
  full_path(v,path,name);
  struct ext4_inode inode;
  uint32_t number;
  if(ext4_raw_inode_fill(name,&number,&inode)) { return false; }
  *info = (fs_path_info_t){.has_mode=true, .mode=inode.mode, .inode=number,
    .uid=ext4_inode_get_uid(&inode), .gid=ext4_inode_get_gid(&inode),
    .nlink=ext4_inode_get_links_cnt(&inode), .is_directory=S_ISDIR(inode.mode), .block_size=v->bd.lg_bsize,
    .size=inode.size_lo, .has_times=true, .atime={inode.access_time,0},
    .mtime={inode.modification_time,0}, .ctime={inode.change_inode_time,0}};
  if(S_ISREG(inode.mode)) { info->size |= (uint64_t)inode.size_hi << 32; }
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
static void destroy_locked(void* ctx) {
  struct volume* v = ctx;
  ext4_umount(v->prefix);
  ext4_device_unregister(v->disk->name);
  kfree(v->io.ph_bbuf);
  kfree(v);
}
static void destroy(void* ctx) {
  LOCK_LIBRARY();
  destroy_locked(ctx);
}
static const vfs_fs_driver_t driver = {
  .name="ext2", .list=list, .stat=stat_path, .read=read_bytes, .read_all=read_all, .destroy=destroy,
};
int ext2_mount_at(block_device_t* d,const char* path,unsigned long flags) {
  if(!(flags & MS_RDONLY)) { return -EROFS; }
  if(!d || !d->parent || d->block_size < 512 || d->block_size > 4096 ||
     (d->block_size & (d->block_size-1)) || d->block_count > UINT64_MAX/d->block_size) { return -ENODEV; }
  struct volume* v = kcalloc(1,sizeof(*v));
  if(!v) { return -ENOMEM; }
  v->io = (struct ext4_blockdev_iface){.open=disk_open,.close=disk_close,
    .bread=disk_read,.bwrite=disk_write,.ph_bsize=d->block_size,.ph_bcnt=d->block_count,.p_user=d};
  v->io.ph_bbuf = kmalloc(d->block_size);
  if(!v->io.ph_bbuf) { kfree(v); return -ENOMEM; }
  // Probe before mounting. lwext4 can otherwise accept a journaled volume or
  // silently downgrade a requested writable mount to read-only.
  uint8_t* sector = v->io.ph_bbuf;
  int probe = -EIO;
  if(block_device_read(d, 1024 / d->block_size, sector, 1)) {
    const struct ext4_sblock* sb = (const void*)(sector + 1024 % d->block_size);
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
  vprintk(v->prefix,"/%s/",d->name);
  LOCK_LIBRARY();
  int rc = ext4_device_register(&v->bd,d->name);
  if(!rc) {
    rc = ext4_mount(d->name,v->prefix,!!(flags & MS_RDONLY));
    if(!rc) {
      char source[40]; vprintk(source,"/dev/%s",d->name);
      int result = vfs_attach(path,&driver,v,source,flags);
      if(result) { destroy_locked(v); }
      return result;
    }
    ext4_device_unregister(d->name);
  }
  kfree(v->io.ph_bbuf); kfree(v);
  return rc == EEXIST ? -EBUSY : -rc;
}
