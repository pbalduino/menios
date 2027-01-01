#ifndef MENIOS_INCLUDE_KERNEL_FILE_H
#define MENIOS_INCLUDE_KERNEL_FILE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include <types.h>
#include <sys/stat.h>
#include <time.h>

struct proc_info_t;

typedef struct file file_t;

typedef struct file_mmap_request_t {
  size_t length;
  off_t  offset;
  int    prot;
  int    flags;
} file_mmap_request_t;

typedef struct file_mmap_result_t {
  phys_addr_t phys_addr;
  size_t      length;
  bool        writable;
  enum { FILE_MMAP_PHYSICAL, FILE_MMAP_SHARED_PAGES } kind;
  size_t      backing_offset;
  struct vm_backing* backing; // Retained on success, NULL for permanent device memory.
} file_mmap_result_t;

typedef struct file_ops_t {
  short (*poll)(file_t* file); // Nonconsuming readiness; callbacks publish changes via poll_file_notify.
  bool packet_empty; // Packet devices may opt into zero-length I/O (UDP).
  size_t stream_max; // Nonzero: one bounded partial stream operation, never wait to fill a large read.
  size_t packet_max; // Nonzero: one read/write is one packet, never chunked.
  int64_t (*read)(file_t* file, void* buffer, size_t length);
  // Optional user-destination read. It must copy before consuming, so a fault
  // leaves the data queued. Without it, reads bounce through a kernel buffer.
  int64_t (*read_user)(file_t* file, void* user_buffer, size_t length);
  // Kernel-buffer positional read; never changes the shared descriptor offset.
  int64_t (*read_at)(file_t* file, void* buffer, size_t length, size_t offset);
  int64_t (*write)(file_t* file, const void* buffer, size_t length);
  int (*close)(file_t* file);
  int (*truncate)(file_t* file, uint64_t size);
  int (*sync)(file_t* file);
  int (*check_error)(file_t* file);
  int64_t (*seek)(file_t* file, int64_t offset, int whence);
  int (*ioctl)(file_t* file, unsigned long request, void* argp);
  int (*mmap)(file_t* file,
              const file_mmap_request_t* request,
              file_mmap_result_t* result);
  int (*stat)(file_t* file, struct stat* out_stat);
  int (*chmod)(file_t* file, mode_t mode);
  int (*utimens)(file_t* file, const struct timespec times[2]);
} file_ops_t;

struct file {
  const file_ops_t* ops;
  void*             private_data;
  struct poll_subscription* subscriptions;
  file_t*           device_next;
  unsigned long     mount_flags;
  void*             mount;
  void              (*release_mount)(void*);
  int64_t           refcount;
  uint32_t          mode;
};

#define FILE_MODE_READ   (1u << 0)
#define FILE_MODE_WRITE  (1u << 1)

#define PROC_MAX_FILES 256

typedef struct file_descriptor_entry_t {
  file_t*  file;
  uint32_t flags;
} file_descriptor_entry_t;

#define FD_FLAG_CLOEXEC  (1u << 0)

void file_system_initialize(void);
void stdin_release_owner(uint32_t pid);
file_t* file_create(const file_ops_t* ops, void* private_data, uint32_t mode);
void file_ref(file_t* file);
int file_unref(file_t* file);
int64_t file_read(file_t* file, void* buffer, size_t length);
int64_t file_write(file_t* file, const void* buffer, size_t length);
// Trusted kernel buffers, including console output during a user syscall.
int64_t file_write_kernel(file_t* file, const void* buffer, size_t length);
int64_t file_seek(file_t* file, int64_t offset, int whence);
int file_ioctl(file_t* file, unsigned long request, void* argp);
int file_mmap(file_t* file,
              const file_mmap_request_t* request,
              file_mmap_result_t* result);
int file_chmod(file_t* file, mode_t mode);
int file_utimens(file_t* file, const struct timespec times[2]);

void proc_file_table_initialize(struct proc_info_t* proc);
void proc_file_table_clone(struct proc_info_t* child, struct proc_info_t* parent);
void proc_file_table_cleanup(struct proc_info_t* proc);
void proc_file_table_prepare_exec(struct proc_info_t* proc);
int  proc_file_install(struct proc_info_t* proc, file_t* file, uint32_t flags);
int  proc_file_install_at(struct proc_info_t* proc, int fd, file_t* file, uint32_t flags);
file_t* proc_file_get(struct proc_info_t* proc, int fd, uint32_t* flags_out);
int  proc_file_set_flags(struct proc_info_t* proc, int fd, uint32_t flags);
int  proc_file_close(struct proc_info_t* proc, int fd);
int  proc_file_dup(struct proc_info_t* proc, int oldfd, int newfd, bool cloexec);

file_t* file_create_serial_console_file(void);
file_t* file_create_framebuffer_console_file(void);
file_t* file_create_framebuffer_device_file(void);
file_t* file_create_tty_console_file(void);

typedef file_t* file_descriptor_t;
file_descriptor_t fd_get(int fd);
int pipe_file_flags(file_t* file, int command, unsigned flags);
int pipe_create(file_t** read_end, file_t** write_end);
void stdin_enqueue_bytes(const uint8_t *bytes, size_t length);
void stdin_enqueue_char(uint8_t ch);
bool stdin_try_pop(uint8_t* ch);

#endif
