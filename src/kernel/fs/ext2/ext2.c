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
static int update_times(const char* path, bool created) {
  uint32_t now = unix_time_us() / 1000000ull;
  int rc = ext4_mtime_set(path, now);
  if(!rc) { rc = ext4_ctime_set(path, now); }
  if(!rc && created) { rc = ext4_atime_set(path, now); }
  return rc;
}
static bool write_bytes(void* ctx,const char* path,size_t off,const void* buf,size_t n,size_t* written) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  ext4_file f;
  if(ext4_fopen(&f,name,"r+")) { return false; }
  int rc = 0;
  // lwext4 cannot seek past EOF. Extend with initialized bytes before writing.
  static const uint8_t zero[4096];
  f.fpos = f.fsize;
  while(!rc && f.fpos < off) {
    size_t gap = off - f.fpos, done = 0;
    rc = ext4_fwrite(&f,zero,gap < sizeof(zero) ? gap : sizeof(zero),&done);
    if(!done) { rc = EIO; }
  }
  if(!rc) { f.fpos = off; rc = ext4_fwrite(&f,buf,n,written); }
  ext4_fclose(&f);
  return !rc && !update_times(name, false);
}
static bool create(void* ctx,const char* path,bool exclusive,mode_t mode) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  ext4_file f;
  int status = ext4_inode_exist(name,EXT4_DE_UNKNOWN);
  if(status == 0) { return !exclusive && !ext4_inode_exist(name,EXT4_DE_REG_FILE); }
  if(status != ENOENT || ext4_fopen2(&f,name,O_WRONLY|O_CREAT)) { return false; }
  int rc = ext4_fclose(&f);
  if(!rc) { rc = ext4_mode_set(name,mode); }
  if(!rc) { rc = update_times(name,true); }
  if(rc) { ext4_fremove(name); }
  return !rc;
}
static bool truncate_file(void* ctx,const char* path) {
  struct volume* v = ctx;
  LOCK_LIBRARY();
  char name[EXT_PATH]; full_path(v,path,name);
  ext4_file f;
  return !ext4_fopen2(&f,name,O_WRONLY|O_TRUNC) && !ext4_fclose(&f);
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
  return -ext4_fremove(name);
}
static int rename_file(void* ctx,const char* old,const char* new_path) {
  struct volume* v = ctx; LOCK_LIBRARY();
  char a[EXT_PATH], b[EXT_PATH]; full_path(v,old,a); full_path(v,new_path,b);
  return -ext4_frename(a,b);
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
  .write=write_bytes, .create_file=create, .truncate_file=truncate_file, .mkdir=make_dir,
  .rmdir=remove_dir, .unlink=remove_file, .rename=rename_file, .chmod=change_mode,
  .link=hard_link, .chown=change_owner, .utimens=change_times, .destroy=destroy,
};
int ext2_mount_at(block_device_t* d,const char* path,unsigned long flags) {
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
