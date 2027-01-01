#include <unity.h>
#include "../src/kernel/fs/core/file.c"

proc_info_p current;
static proc_info_t process;
static page_map_l4_entry_t l4;
static page_directory_pointer_entry_t l3;
static page_directory_entry_t l2;
static page_table_entry_t l1;
static unsigned calls;
static bool touch_ok;
void* kmalloc(size_t size) { return malloc(size); }
void kfree(void* ptr) { free(ptr); }
bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t size, bool write) {
  (void)proc;
  return touch_ok && uaccess_range(addr, size) && l4.present && l3.present && l2.present && l1.present &&
         l4.user && l3.user && l2.user && l1.user &&
         (!write || (l4.writable && l3.writable && l2.writable && l1.writable));
}
pml4_walk_result_t pmm_walk_address(phys_addr_t root, virt_addr_t addr) {
  (void)root; (void)addr;
  return (pml4_walk_result_t){&l4, &l3, &l2, &l1};
}
bool proc_user_copy_in(proc_info_p proc, void* dest, virt_addr_t src, size_t size) {
  if(!proc_user_touch_range(proc, src, size, false)) return false;
  (void)proc; memcpy(dest, (void*)src, size); return true;
}
bool proc_user_copy_out(proc_info_p proc, virt_addr_t dest, const void* src, size_t size) {
  if(!proc_user_touch_range(proc, dest, size, true)) return false;
  (void)proc; memcpy((void*)dest, src, size); return true;
}
static int64_t receive(file_t* file, void* data, size_t size) {
  (void)file; calls++;
  if(size < 60) { return -EMSGSIZE; }
  memset(data, 42, 60); return 60;
}
static int64_t transmit(file_t* file, const void* data, size_t size) {
  (void)file; (void)data; calls++; return size;
}
static const file_ops_t ops = {.packet_max=1514, .read=receive, .write=transmit};
static file_t packet;
void setUp(void) {
  process = (proc_info_t){.user_mode=true, .address_space_root=1};
  current=&process;
  l4 = (page_map_l4_entry_t){.user=1,.writable=1,.present=1};
  l3 = (page_directory_pointer_entry_t){.user=1,.writable=1,.present=1};
  l2 = (page_directory_entry_t){.user=1,.writable=1,.present=1};
  l1 = (page_table_entry_t){.user=1,.writable=1,.present=1};
  calls=0; touch_ok=true;
  packet=(file_t){.ops=&ops,.mode=FILE_MODE_READ|FILE_MODE_WRITE};
}
void tearDown(void) {}
static void test_single_packet_per_syscall(void) {
  char data[60];
  TEST_ASSERT_EQUAL_INT(60,file_read(&packet,data,60));
  TEST_ASSERT_EQUAL_UINT(1,calls);
  TEST_ASSERT_EQUAL_INT(42,data[59]);
  TEST_ASSERT_EQUAL_INT(60,file_write(&packet,data,60));
  TEST_ASSERT_EQUAL_UINT(2,calls);
}
static void test_invalid_memory_does_not_consume_or_transmit(void) {
  char data[60];
  touch_ok=false;
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_read(&packet,data,60));
  touch_ok=true;
  l1.writable=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_read(&packet,data,60));
  l1.writable=1; l4.writable=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_read(&packet,data,60));
  l4.writable=1; l2.user=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_write(&packet,data,60));
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_read(&packet,(void*)0xffff800000000000ull,60));
  TEST_ASSERT_EQUAL_INT(-EFAULT,file_write(&packet,(void*)0x800000000000ull,60));
  TEST_ASSERT_EQUAL_UINT(0,calls);
}
static void test_packet_limits_modes_and_zero(void) {
  char data[60];
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,file_write(&packet,data,20000));
  TEST_ASSERT_EQUAL_UINT(0,calls);
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,file_read(&packet,data,59));
  TEST_ASSERT_EQUAL_INT(0,file_read(&packet,NULL,0));
  TEST_ASSERT_EQUAL_INT(0,file_write(&packet,NULL,0));
  packet.mode=FILE_MODE_READ;
  TEST_ASSERT_EQUAL_INT(-EBADF,file_write(&packet,data,60));
  packet.mode=FILE_MODE_WRITE;
  TEST_ASSERT_EQUAL_INT(-EBADF,file_read(&packet,data,60));
  TEST_ASSERT_EQUAL_INT(-ESPIPE,file_seek(&packet,0,0));
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_single_packet_per_syscall);
  RUN_TEST(test_invalid_memory_does_not_consume_or_transmit);
  RUN_TEST(test_packet_limits_modes_and_zero);
  return UNITY_END();
}

#ifndef MENIOS_TEST_REAL_POLL
void poll_file_notify(file_t* file, short events) { (void)file; (void)events; }
void poll_file_final(file_t* file) { (void)file; }
void poll_fd_closed(proc_info_p group, int fd, file_t* file) { (void)group; (void)fd; (void)file; }
#endif
