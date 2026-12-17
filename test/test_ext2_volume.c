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

static FILE* image;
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
  mounted=driver; context=ctx; return 0;
}
bool block_device_read(block_device_t* d,uint64_t start,void* buf,size_t count) {
  return d == &disk && start < d->block_count && count <= d->block_count-start &&
         !fseek(image,start*512,SEEK_SET) && fread(buf,512,count,image)==count;
}
bool block_device_write(block_device_t* d,uint64_t start,const void* buf,size_t count) {
  (void)d; (void)start; (void)buf; (void)count;
  TEST_FAIL_MESSAGE("read-only mount attempted a block write");
  return false;
}
bool block_device_flush(block_device_t* d) { return d == &disk; }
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
int main(int argc,char** argv) {
  if(argc!=2 || !(image=fopen(argv[1],"rb"))) { return 1; }
  UNITY_BEGIN();
  RUN_TEST(test_read_only_cycles);
  fclose(image);
  return UNITY_END();
}
