#include "unity.h"

#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>

#include <kernel/file.h>
#include <kernel/pmm.h>
#include <menios/fb.h>
#include <kernel/proc.h>
#include <kernel/syscall.h>

extern proc_info_p current;

static proc_info_t proc_state;

static uint64_t dispatch_syscall(uint64_t number,
                                 uint64_t arg0,
                                 uint64_t arg1,
                                 uint64_t arg2) {
  syscall_frame_t frame = {
    .rax = number,
    .rdi = arg0,
    .rsi = arg1,
    .rdx = arg2,
  };
  syscall_dispatch(&frame);
  return frame.rax;
}

static int install_tty_fd(void) {
  file_t* tty = file_create_tty_console_file();
  TEST_ASSERT_NOT_NULL(tty);
  int fd = proc_file_install(&proc_state, tty, 0);
  file_unref(tty);
  TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
  return fd;
}

void setUp(void) {
  memset(&proc_state, 0, sizeof(proc_state));
  proc_file_table_initialize(&proc_state);
  current = &proc_state;
  syscall_initialize();
}

void tearDown(void) {
  proc_file_table_cleanup(&proc_state);
  current = NULL;
  pmm_set_kernel_offset(0);
}

void test_ioctl_tty_get_winsize_returns_default(void) {
  int fd = install_tty_fd();

  struct winsize ws;
  memset(&ws, 0, sizeof(ws));

  uint64_t rc = dispatch_syscall(SYS_IOCTL, (uint64_t)fd, (uint64_t)TIOCGWINSZ, (uint64_t)&ws);
  TEST_ASSERT_EQUAL_UINT64(0, rc);
  TEST_ASSERT_EQUAL_UINT16(25, ws.ws_row);
  TEST_ASSERT_EQUAL_UINT16(80, ws.ws_col);
}

void test_ioctl_tty_unknown_command_returns_enotty(void) {
  int fd = install_tty_fd();

  uint64_t rc = dispatch_syscall(SYS_IOCTL, (uint64_t)fd, (uint64_t)_IO('x', 0), 0);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(-ENOTTY), rc);
}

void test_ioctl_invalid_fd_returns_ebadf(void) {
  uint64_t rc = dispatch_syscall(SYS_IOCTL, 99u, 0, 0);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(-EBADF), rc);
}

void test_tty_reservation_preserves_input_and_releases_on_exit_or_exec(void) {
  proc_state.pid = 10;
  int fd = install_tty_fd();
  TEST_ASSERT_EQUAL_UINT64(0, dispatch_syscall(SYS_IOCTL, fd, MENIOS_TTY_CLAIM, 0));
  stdin_enqueue_char(26);
  proc_info_t other;
  memset(&other, 0, sizeof(other));
  other.pid = 11;
  current = &other;
  uint8_t ch = 0;
  TEST_ASSERT_FALSE(stdin_try_pop(&ch));
  file_t* tty = file_create_tty_console_file();
  TEST_ASSERT_EQUAL_INT(-EBUSY, file_ioctl(tty, MENIOS_TTY_CLAIM, NULL));
  TEST_ASSERT_EQUAL_INT(0, file_ioctl(tty, MENIOS_TTY_RELEASE, NULL));
  TEST_ASSERT_FALSE(stdin_try_pop(&ch));
  current = &proc_state;
  TEST_ASSERT_TRUE(stdin_try_pop(&ch));
  TEST_ASSERT_EQUAL_UINT8(26, ch);
  stdin_enqueue_char(19);
  proc_file_table_prepare_exec(&proc_state);
  current = &other;
  TEST_ASSERT_TRUE(stdin_try_pop(&ch));
  TEST_ASSERT_EQUAL_UINT8(19, ch);
  current = &proc_state;
  TEST_ASSERT_EQUAL_INT(0, file_ioctl(tty, MENIOS_TTY_CLAIM, NULL));
  proc_file_table_cleanup(&proc_state);
  current = &other;
  TEST_ASSERT_EQUAL_INT(0, file_ioctl(tty, MENIOS_TTY_CLAIM, NULL));
  proc_file_table_cleanup(&other);
  file_unref(tty);
  current = &proc_state;
}

// Permissions are modeled in page tables. Both backing buffers are ordinary
// writable host memory so a failed assertion cannot fault the host test.
// Simulated physical frames 1 through 4 are contiguous in host memory.
static struct {
  pml4_t root;
  page_directory_pointer_t pdpt;
  page_directory_t pd;
  page_table_t pt;
} tables;
static struct {
  menios_fb_modes_request_t request;
  menios_fb_info_t geometry;
  menios_fb_mode_request_t change;
} __attribute__((aligned(PAGE_SIZE))) header;
static menios_fb_mode_t mode __attribute__((aligned(PAGE_SIZE)));

// This fixture installs real page tables in host memory. Use their effective
// permissions for preflight and for the shared checked-copy host adapter.
bool proc_user_touch_range(proc_info_p task, virt_addr_t addr, size_t length, bool write) {
  if(!task || !task->user_mode) return true;
  while(length) {
    bool writable, user;
    if(!pmm_get_mapping(task->address_space_root, addr, NULL, &writable, &user) ||
       !user || (write && !writable)) return false;
    size_t step = PAGE_SIZE - addr % PAGE_SIZE;
    if(step >= length) break;
    length -= step;
    addr += step;
  }
  return true;
}

static void map_test_buffer(void* buffer, bool writable) {
  uintptr_t addr = (uintptr_t)buffer;
  tables.root.entries[(addr >> 39) & 511] = (page_map_l4_entry_t){
    .present=1, .user=1, .writable=1, .page_directory_base=2};
  tables.pdpt.entries[(addr >> 30) & 511] = (page_directory_pointer_entry_t){
    .present=1, .user=1, .writable=1, .page_directory_base=3};
  tables.pd.entries[(addr >> 21) & 511] = (page_directory_entry_t){
    .present=1, .user=1, .writable=1, .page_table_base=4};
  tables.pt.entries[(addr >> 12) & 511] = (page_table_entry_t){.present=1, .user=1, .writable=writable};
}

static void test_framebuffer_ioctl_checks_both_output_buffers(void) {
  file_t* fb = file_create_framebuffer_device_file();
  TEST_ASSERT_NOT_NULL(fb);
  int fd = proc_file_install(&proc_state, fb, 0);
  file_unref(fb);
  TEST_ASSERT_GREATER_OR_EQUAL(0, fd);
  proc_state.user_mode = true;
  pmm_set_kernel_offset((uintptr_t)&tables - PAGE_SIZE);
  proc_state.address_space_root = PAGE_SIZE;
  header.request = (menios_fb_modes_request_t){.modes=&mode, .capacity=1, .written=7};
  mode.width = 17;
  header.geometry.width = 23;
  header.change = (menios_fb_mode_request_t){.width=320, .height=200, .bpp=32};
  map_test_buffer(&header, false);
  map_test_buffer(&mode, true);
  // A read-only SET_MODE request reaches the ownership check for a non-boot mode.
  TEST_ASSERT_EQUAL_INT64(-EPERM, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_SET_MODE, (uintptr_t)&header.change));
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_GET_INFO, (uintptr_t)&header.geometry));
  TEST_ASSERT_EQUAL_UINT64(23, header.geometry.width);
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_ENUM_MODES, (uintptr_t)&header.request));
  TEST_ASSERT_EQUAL_UINT64(17, mode.width);

  map_test_buffer(&header, true);
  map_test_buffer(&mode, false);
  TEST_ASSERT_EQUAL_INT64(-EFAULT, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_ENUM_MODES, (uintptr_t)&header.request));
  TEST_ASSERT_EQUAL_UINT64(7, header.request.written);
  TEST_ASSERT_EQUAL_UINT64(17, mode.width);

  map_test_buffer(&mode, true);
  TEST_ASSERT_EQUAL_INT64(0, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_GET_INFO, (uintptr_t)&header.geometry));
  TEST_ASSERT_EQUAL_UINT64(640, header.geometry.width);
  TEST_ASSERT_EQUAL_INT64(0, dispatch_syscall(SYS_IOCTL, fd, MENIOS_FB_IOCTL_ENUM_MODES, (uintptr_t)&header.request));
  TEST_ASSERT_EQUAL_UINT64(1, header.request.written);
  TEST_ASSERT_EQUAL_UINT64(header.geometry.width, mode.width);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_ioctl_tty_get_winsize_returns_default);
  RUN_TEST(test_ioctl_tty_unknown_command_returns_enotty);
  RUN_TEST(test_ioctl_invalid_fd_returns_ebadf);
  RUN_TEST(test_tty_reservation_preserves_input_and_releases_on_exit_or_exec);
  RUN_TEST(test_framebuffer_ioctl_checks_both_output_buffers);
  return UNITY_END();
}
