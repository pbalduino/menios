// Exercise the kernel adapter and real lwext4 allocator against an e2fsprogs volume.
#include <kernel/fs/ext2.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/heap.h>
#include <kernel/tsc.h>
#include <unity.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/mount.h>
#include <fcntl.h>
#include <errno.h>
#include <ext4.h>

static FILE* image;
static bool writable;
static bool fail_write, fail_flush, fail_attach;
static size_t live;
static const vfs_fs_driver_t* mounted;
static void* context;
static block_device_t parent;
static block_device_t disk = {.name="testp1", .parent=&parent, .block_size=512, .block_count=8192};
void* kmalloc(size_t size) { void* p=malloc(size); live += p != NULL; return p; }
void* kcalloc(size_t n,size_t size) { void* p=calloc(n,size); live += p != NULL; return p; }
void* krealloc(void* p,size_t size) {
  if(!p) { return kmalloc(size); }
  if(!size) { kfree(p); return NULL; }
  return realloc(p,size);
}
void kfree(void* p) { if(p) { --live; free(p); } }
file_t* file_create(const file_ops_t* ops, void* data, uint32_t mode) {
  file_t* f = kcalloc(1, sizeof(*f));
  if(f) { f->ops = ops; f->private_data = data; f->mode = mode; f->refcount = 1; }
  return f;
}
int file_unref(file_t* f) {
  if(--f->refcount == 0) { int rc = f->ops->close(f); kfree(f); return rc; }
  return 0;
}
int kmutex_lock(kmutex_t* lock) { (void)lock; return 0; }
int kmutex_unlock(kmutex_t* lock) { (void)lock; return 0; }
useconds_t unix_time_us(void) { return 1000000; }
int vprintk(char* dest,const char* fmt,...) {
  va_list args; va_start(args,fmt);
  int rc=vsnprintf(dest,40,fmt,args);
  va_end(args); return rc;
}
int vfs_attach(const char* path,const vfs_fs_driver_t* driver,void* ctx,const char* source,unsigned long flags) {
  (void)path; (void)source; (void)flags;
  if(fail_attach) { return -EBUSY; }
  mounted=driver; context=ctx; return 0;
}
bool block_device_read(block_device_t* d,uint64_t start,void* buf,size_t count) {
  return d == &disk && start < d->block_count && count <= d->block_count-start &&
         !fseek(image,start*512,SEEK_SET) && fread(buf,512,count,image)==count;
}
bool block_device_write(block_device_t* d,uint64_t start,const void* buf,size_t count) {
  if(fail_write) { return false; }
  if(!writable) { TEST_FAIL_MESSAGE("read-only mount attempted a block write"); return false; }
  return d == &disk && start < d->block_count && count <= d->block_count-start &&
         !fseek(image,start*512,SEEK_SET) && fwrite(buf,512,count,image)==count;
}
bool block_device_flush(block_device_t* d) {
  if(fail_flush) { block_device_writeback_failed(d); return false; }
  return d == &disk && !fflush(image);
}
void setUp(void) {}
void tearDown(void) {}
static void test_read_only_cycles(void) {
  for(unsigned cycle=0; cycle<16; ++cycle) {
    TEST_ASSERT_EQUAL_INT(0,ext2_mount_at(&disk,"/test",MS_RDONLY));
    fs_path_info_t info;
    TEST_ASSERT_TRUE(mounted->stat(context,"/sample",&info));
    TEST_ASSERT_EQUAL_UINT64(8,info.size);
    size_t n=0;
    char text[8];
    TEST_ASSERT_TRUE(mounted->read(context,"/sample",0,text,sizeof(text),&n));
    TEST_ASSERT_EQUAL_UINT(8,n);
    TEST_ASSERT_EQUAL_MEMORY("ext2test",text,n);
    mounted->destroy(context);
    TEST_ASSERT_EQUAL_UINT(0,live);
  }
}
static void test_retry_failed_mount_rollback(void) {
  fail_attach = fail_flush = true;
  TEST_ASSERT_EQUAL_INT(-EBUSY, ext2_mount_at(&disk,"/test",0));
  fail_attach = false;
  TEST_ASSERT_EQUAL_INT(-EIO, ext2_mount_at(&disk,"/test",0));
  fail_flush = false;
  TEST_ASSERT_EQUAL_INT(0, ext2_mount_at(&disk,"/test",0));
  TEST_ASSERT_EQUAL_INT(0, mounted->unmount(context));
  mounted->destroy(context);
  TEST_ASSERT_EQUAL_UINT(0,live);
}

static void test_sync_retry_and_visibility(void) {
  file_t *writer, *reader, *directory, *fresh;
  TEST_ASSERT_EQUAL_INT(0, ext2_mount_at(&disk,"/test",0));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/sync",O_CREAT|O_RDWR,0600,&writer));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/sync",O_RDONLY,0,&reader));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/",O_DIRECTORY|O_RDONLY,0,&directory));
  TEST_ASSERT_EQUAL_INT(5, writer->ops->write(writer,"saved",5));
  fail_write = true;
  TEST_ASSERT_EQUAL_INT(-EIO, writer->ops->sync(writer));
  fail_write = false;
  TEST_ASSERT_EQUAL_INT(0, writer->ops->sync(writer));
  TEST_ASSERT_EQUAL_INT(-EIO, reader->ops->sync(reader));
  TEST_ASSERT_EQUAL_INT(0, reader->ops->sync(reader));
  fail_flush = true;
  TEST_ASSERT_EQUAL_INT(-EIO, writer->ops->sync(writer));
  fail_flush = false;
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/sync",O_RDONLY,0,&fresh));
  TEST_ASSERT_EQUAL_INT(0, fresh->ops->sync(fresh));
  TEST_ASSERT_EQUAL_INT(0, file_unref(fresh));
  TEST_ASSERT_EQUAL_INT(-EIO, file_unref(reader));
  TEST_ASSERT_EQUAL_INT(-EIO, directory->ops->sync(directory));
  TEST_ASSERT_EQUAL_INT(0, directory->ops->sync(directory));
  TEST_ASSERT_EQUAL_INT(0, file_unref(directory));
  TEST_ASSERT_EQUAL_INT(0, file_unref(writer));
  TEST_ASSERT_EQUAL_INT(-EIO, mounted->unmount(context)); // earlier delayed error
  fail_flush = true;
  TEST_ASSERT_EQUAL_INT(-EIO, mounted->unmount(context)); // current disk failure
  fail_flush = false;
  char data[5];
  size_t count = 0;
  TEST_ASSERT_TRUE(mounted->read(context,"/sync",0,data,sizeof(data),&count));
  TEST_ASSERT_EQUAL_UINT(sizeof(data),count);
  TEST_ASSERT_EQUAL_MEMORY("saved",data,count);
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/sync"));
  TEST_ASSERT_EQUAL_INT(0, mounted->unmount(context));
  mounted->destroy(context);
  TEST_ASSERT_EQUAL_UINT(0,live);
}

static void test_unlinked_descriptions(void) {
  TEST_ASSERT_EQUAL_INT(0, ext2_mount_at(&disk, "/test", 0));
  struct ext4_mount_stats before, after;
  TEST_ASSERT_EQUAL_INT(0, ext4_mount_point_stats("/testp1/", &before));
  file_t *original, *other, *replacement;
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/a",O_CREAT|O_RDWR,0600,&original));
  TEST_ASSERT_EQUAL_INT(3, original->ops->write(original, "old", 3));
  TEST_ASSERT_EQUAL_INT(0, mounted->link(context,"/a","/alias"));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/alias",O_RDWR|O_APPEND,0,&other));
  TEST_ASSERT_EQUAL_INT(0, mounted->rename(context,"/a","/renamed"));
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/alias"));
  struct stat st;
  TEST_ASSERT_EQUAL_INT(0, original->ops->stat(original,&st));
  TEST_ASSERT_EQUAL_UINT(1, st.st_nlink);
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/renamed"));
  fs_path_info_t info;
  TEST_ASSERT_FALSE(mounted->stat(context,"/renamed",&info));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/renamed",O_CREAT|O_RDWR,0644,&replacement));
  TEST_ASSERT_EQUAL_INT(3, replacement->ops->write(replacement,"new",3));
  TEST_ASSERT_EQUAL_INT(0, original->ops->chmod(original,0640));
  const struct timespec times[2] = {{99,0},{192,0}};
  TEST_ASSERT_EQUAL_INT(0, other->ops->utimens(other,times));
  TEST_ASSERT_EQUAL_INT(0, original->ops->stat(original,&st));
  TEST_ASSERT_EQUAL_UINT(0, st.st_nlink);
  TEST_ASSERT_EQUAL_UINT(0640, st.st_mode & 0777);
  TEST_ASSERT_EQUAL_UINT(192, st.st_mtime);
  TEST_ASSERT_EQUAL_INT(3, original->ops->seek(original,0,SEEK_CUR));
  TEST_ASSERT_EQUAL_INT(0, other->ops->seek(other,0,SEEK_SET));
  TEST_ASSERT_EQUAL_INT(1, other->ops->write(other,"!",1));
  char text[4];
  TEST_ASSERT_EQUAL_INT(4, original->ops->read_at(original,text,sizeof(text),0));
  TEST_ASSERT_EQUAL_MEMORY("old!",text,4);
  TEST_ASSERT_EQUAL_INT(3, original->ops->seek(original,0,SEEK_CUR));
  file_unref(original);
  TEST_ASSERT_EQUAL_INT(1, other->ops->write(other,"?",1));
  file_unref(other);
  TEST_ASSERT_EQUAL_INT(3, replacement->ops->read_at(replacement,text,sizeof(text),0));
  TEST_ASSERT_EQUAL_MEMORY("new",text,3);
  TEST_ASSERT_EQUAL_INT(0, replacement->ops->stat(replacement,&st));
  TEST_ASSERT_EQUAL_UINT(1, st.st_nlink);
  TEST_ASSERT_EQUAL_UINT(0644, st.st_mode & 0777);
  file_t* truncated;
  TEST_ASSERT_EQUAL_INT(3, replacement->ops->seek(replacement,3,SEEK_SET));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/renamed",O_RDWR|O_TRUNC,0,&truncated));
  TEST_ASSERT_EQUAL_INT(0, replacement->ops->read(replacement,text,1));
  TEST_ASSERT_EQUAL_INT(1, replacement->ops->write(replacement,"!",1));
  TEST_ASSERT_EQUAL_INT(4, truncated->ops->read(truncated,text,sizeof(text)));
  TEST_ASSERT_EQUAL_MEMORY("\0\0\0!",text,4);
  file_unref(truncated);
  file_unref(replacement);
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/renamed"));
  TEST_ASSERT_EQUAL_INT(0, ext4_mount_point_stats("/testp1/", &after));
  TEST_ASSERT_EQUAL_UINT(before.free_inodes_count, after.free_inodes_count);
  TEST_ASSERT_EQUAL_UINT64(before.free_blocks_count, after.free_blocks_count);
  mounted->destroy(context);
  TEST_ASSERT_EQUAL_UINT(0, live);
}

// Each phase runs in a fresh host process. The crash phase exits with two
// descriptions open and skips both the driver's close and the unmount hook.
static void test_interrupted(void) {
  TEST_ASSERT_EQUAL_INT(0, ext2_mount_at(&disk, "/test", 0));
  file_t *a, *b;
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/gone",O_CREAT|O_RDWR,0600,&a));
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/other",O_CREAT|O_RDWR,0600,&b));
  static char block[4096];
  // Cross a block-group boundary and the double-indirect threshold.
  for(unsigned i=0; i<144; ++i) {
    TEST_ASSERT_EQUAL_INT(sizeof(block), a->ops->write(a,block,sizeof(block)));
    TEST_ASSERT_EQUAL_INT(sizeof(block), b->ops->write(b,block,sizeof(block)));
  }
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/gone"));
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/other"));
  TEST_ASSERT_EQUAL_INT(1, a->ops->write(a,"!",1));
  file_t* survivor;
  TEST_ASSERT_EQUAL_INT(0, mounted->open(context,"/gone",O_CREAT|O_EXCL|O_RDWR,0644,&survivor));
  TEST_ASSERT_EQUAL_INT(4, survivor->ops->write(survivor,"kept",4));
  file_unref(survivor);
  TEST_ASSERT_EQUAL_INT(0, fflush(image));
}

static void test_recovered(void) {
  TEST_ASSERT_EQUAL_INT(0, ext2_mount_at(&disk,"/test",0));
  fs_path_info_t info;
  char bytes[4];
  size_t got = 0;
  TEST_ASSERT_TRUE(mounted->read(context,"/gone",0,bytes,sizeof(bytes),&got));
  TEST_ASSERT_EQUAL_UINT(4, got);
  TEST_ASSERT_EQUAL_MEMORY("kept",bytes,got);
  TEST_ASSERT_EQUAL_INT(0, mounted->unlink(context,"/gone"));
  TEST_ASSERT_FALSE(mounted->stat(context,"/other",&info));
  TEST_ASSERT_TRUE(mounted->stat(context,"/sample",&info));
  mounted->destroy(context);
  TEST_ASSERT_EQUAL_UINT(0, live);
}

int main(int argc,char** argv) {
  if(argc < 2 || argc > 3 || !(image=fopen(argv[1],"r+b"))) { return 1; }
  UNITY_BEGIN();
  if(argc == 2) {
    RUN_TEST(test_read_only_cycles);
    writable = true;
    RUN_TEST(test_unlinked_descriptions);
    RUN_TEST(test_sync_retry_and_visibility);
    RUN_TEST(test_retry_failed_mount_rollback);
  } else {
    if(!strcmp(argv[2],"recover")) { RUN_TEST(test_read_only_cycles); }
    writable = true;
    if(!strcmp(argv[2],"crash")) { RUN_TEST(test_interrupted); }
    else if(!strcmp(argv[2],"recover")) { RUN_TEST(test_recovered); }
    else { return 1; }
  }
  fclose(image);
  return UNITY_END();
}
