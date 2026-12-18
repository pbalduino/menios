#include <unity.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/kernel/block/partition.c"

static uint8_t media[128][512];
static block_device_t disk = {.name="disk", .block_size=512, .block_count=128};
static block_device_t* children[4];
static unsigned registered;
void* kmalloc(size_t n) { return malloc(n); }
void* kcalloc(size_t count, size_t size) { return calloc(count,size); }
void kfree(void* p) { free(p); }
int vprintk(char* dest, const char* fmt, ...) {
  va_list args; va_start(args,fmt);
  int rc = vsnprintf(dest,32,fmt,args);
  va_end(args);
  return rc;
}
bool block_device_read(block_device_t* dev,uint64_t start,void* buf,size_t count) {
  if(dev != &disk || start >= 128 || count > 128-start) { return false; }
  memcpy(buf,media[start],count*512);
  return true;
}
bool block_device_write(block_device_t* dev,uint64_t start,const void* buf,size_t count) {
  if(dev != &disk || start >= 128 || count > 128-start) { return false; }
  memcpy(media[start],buf,count*512);
  return true;
}
bool block_device_flush(block_device_t* dev) { return dev == &disk; }
bool block_device_register(block_device_t* dev) {
  if(registered == 4) { return false; }
  children[registered++] = dev;
  return true;
}
void block_device_unregister(block_device_t* dev) { (void)dev; --registered; }
void setUp(void) {
  memset(media,0,sizeof(media));
  media[0][510] = 0x55; media[0][511] = 0xaa;
  registered = 0;
}
void tearDown(void) { while(registered) { free(children[--registered]); } }
static void put32(uint8_t* p,uint32_t n) { memcpy(p,&n,4); }
static void put64(uint8_t* p,uint64_t n) { memcpy(p,&n,8); }
static void mbr_entry(unsigned i,uint8_t type,uint32_t first,uint32_t count) {
  uint8_t* e = media[0]+446+16*i;
  e[4] = type; put32(e+8,first); put32(e+12,count);
}
static void gpt_header(unsigned block,unsigned array,unsigned other) {
  uint8_t* h = media[block];
  memcpy(h,"EFI PART",8);
  put32(h+8,0x10000); put32(h+12,92); put64(h+24,block); put64(h+32,other);
  put64(h+40,3); put64(h+48,125); put64(h+72,array); put32(h+80,4); put32(h+84,128);
  uint8_t* e = media[array]+128;
  e[0]=1; put64(e+32,10); put64(e+40,24);
  put32(h+88,crc32(media[array],512)); put32(h+16,crc32(h,92));
}
static void test_mbr_bounds(void) {
  mbr_entry(1,0x83,6,8);
  TEST_ASSERT_TRUE(partition_scan(&disk));
  TEST_ASSERT_EQUAL_UINT(1,registered);
  block_device_t* s = children[0];
  TEST_ASSERT_EQUAL_STRING("diskp2",s->name);
  TEST_ASSERT_EQUAL_UINT(PART_LINUX,s->partition_kind);
  uint8_t block[512] = {93};
  TEST_ASSERT_TRUE(s->ops->write_blocks(s,7,block,1));
  TEST_ASSERT_EQUAL_UINT(93,media[13][0]);
  TEST_ASSERT_FALSE(s->ops->write_blocks(s,7,block,2));
}
static void test_overlap(void) {
  mbr_entry(0,0x0c,8,20); mbr_entry(3,0x83,25,4);
  TEST_ASSERT_FALSE(partition_scan(&disk));
  TEST_ASSERT_EQUAL_UINT(0,registered);
}
static void test_gpt_backup(void) {
  TEST_ASSERT_EQUAL_HEX32(0xcbf43926,crc32((const uint8_t*)"123456789",9));
  mbr_entry(0,0xee,1,127); gpt_header(1,2,127); gpt_header(127,126,1);
  media[1][16] ^= 1;
  TEST_ASSERT_TRUE(partition_scan(&disk));
  TEST_ASSERT_EQUAL_UINT(1,registered);
  TEST_ASSERT_EQUAL_STRING("diskp2",children[0]->name);
  TEST_ASSERT_EQUAL_UINT64(15,children[0]->block_count);
}
static void test_bad_array(void) {
  mbr_entry(0,0xee,1,127); gpt_header(1,2,127); gpt_header(127,126,1);
  media[2][0] ^= 1; media[126][0] ^= 1;
  TEST_ASSERT_FALSE(partition_scan(&disk));
  TEST_ASSERT_EQUAL_UINT(0,registered);
}
static void test_boot_range(void) {
  block_device_t root = {.protected_start=10,.protected_count=5};
  block_device_t slice = {.parent=&root,.first_sector=10};
  TEST_ASSERT_FALSE(block_device_protected(&root,8,2));
  TEST_ASSERT_TRUE(block_device_protected(&root,8,3));
  TEST_ASSERT_TRUE(block_device_protected(&root,14,3));
  TEST_ASSERT_FALSE(block_device_protected(&root,15,3));
  TEST_ASSERT_TRUE(block_device_protected(&slice,0,1));
  TEST_ASSERT_FALSE(block_device_protected(&root,UINT64_MAX,1));
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_boot_range); RUN_TEST(test_mbr_bounds); RUN_TEST(test_overlap); RUN_TEST(test_gpt_backup); RUN_TEST(test_bad_array);
  return UNITY_END();
}
