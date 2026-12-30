#include <kernel/futex.h>
#include <kernel/arch/x86_64/gdt.h>
#include <kernel/vm_layout.h>
#include <kernel/socket.h>
#include <errno.h>
#include <kernel/poll.h>
#include <kernel/random.h>
#include <kernel/console.h>
#include <kernel/file.h>
#include <kernel/fs/tmpfs/tmpfs.h>
#include <sys/mount.h>
#include <kernel/fs/ext2.h>
#include <kernel/block_cache.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/mman.h>
#include <kernel/msr.h>
#include <kernel/proc.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>
#include <kernel/shm.h>
#include <kernel/signal.h>
#include <kernel/syscall.h>
#include <kernel/syscall_entry.h>
#include <kernel/tsc.h>
#include <kernel/fs/vfs/vfs.h>
#include <kernel/vm.h>
#include <kernel/input.h>
#include <menios/signal_frame.h>
#include <menios/input.h>
#include <kernel/acpi.h>
#include <kernel/signal.h>
#include <sys/fcntl.h>
#include <sys/shm.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>
#include <limits.h>
#include <sys/wait.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include <stdint.h>

#ifndef MENIOS_HOST_TEST

#ifndef CONFIG_DEBUG_SYSCALL
#define CONFIG_DEBUG_SYSCALL 0
#endif

#if CONFIG_DEBUG_SYSCALL
#define SYSCALL_TRACE_ENABLED 1
#else
#define SYSCALL_TRACE_ENABLED 0
#endif

extern uint64_t syscall_last_return_value;
extern uint64_t syscall_last_return_slot_value;

#if SYSCALL_TRACE_ENABLED
void syscall_trace_return(uint64_t value) {
  serial_printf("[sysret-trace] pid=%u rax=%lx\n",
                current ? current->pid : 0u,
                (unsigned long)value);
}
#else
void syscall_trace_return(uint64_t value) {
  (void)value;
}
#endif

#if SYSCALL_TRACE_ENABLED
#define SYSCALL_TRACE(...) serial_printf(__VA_ARGS__)
#else
#define SYSCALL_TRACE(...) ((void)0)
#endif

#else

#define SYSCALL_TRACE_ENABLED 0
#define SYSCALL_TRACE(...) ((void)0)

#endif

#define SYSCALL_MAX 256

static bool syscall_copy_from_user(void* dest, const void* user_src, size_t size) {
  if(size == 0) {
    return true;
  }
  if(dest == NULL || user_src == NULL || current == NULL) {
    return false;
  }
  return proc_user_copy_in(current, dest, (virt_addr_t)(uintptr_t)user_src, size);
}

static bool syscall_copy_to_user(void* user_dest, const void* src, size_t size) {
  if(size == 0) {
    return true;
  }
  if(user_dest == NULL || src == NULL || current == NULL) {
    return false;
  }
  return proc_user_copy_out(current, (virt_addr_t)(uintptr_t)user_dest, src, size);
}

static uint64_t syscall_stub_unimplemented(syscall_frame_t* frame);
static uint64_t syscall_read_handler(syscall_frame_t* frame);
static uint64_t syscall_write_handler(syscall_frame_t* frame);
static uint64_t syscall_fsync_handler(syscall_frame_t* frame);
static uint64_t syscall_resize_handler(syscall_frame_t* frame);
static uint64_t syscall_close_handler(syscall_frame_t* frame);
static uint64_t syscall_open_handler(syscall_frame_t* frame);
static uint64_t syscall_stat_handler(syscall_frame_t* frame);
static uint64_t syscall_fstat_handler(syscall_frame_t* frame);
static uint64_t syscall_lstat_handler(syscall_frame_t* frame);
static uint64_t syscall_lseek_handler(syscall_frame_t* frame);
static uint64_t syscall_mmap_handler(syscall_frame_t* frame);
static uint64_t syscall_munmap_handler(syscall_frame_t* frame);
static uint64_t syscall_pipe_handler(syscall_frame_t* frame);
static uint64_t syscall_dup_handler(syscall_frame_t* frame);
static uint64_t syscall_dup2_handler(syscall_frame_t* frame);
static uint64_t syscall_fork_handler(syscall_frame_t* frame);
static uint64_t syscall_getpid_handler(syscall_frame_t* frame);
static uint64_t syscall_execve_handler(syscall_frame_t* frame);
static uint64_t syscall_yield_handler(syscall_frame_t* frame);
static uint64_t syscall_sleep_handler(syscall_frame_t* frame);
static uint64_t syscall_nanosleep_handler(syscall_frame_t* frame);
static uint64_t syscall_clock_gettime_handler(syscall_frame_t* frame);
static uint64_t syscall_clock_settime_handler(syscall_frame_t* frame);
static uint64_t syscall_clock_getres_handler(syscall_frame_t* frame);
static uint64_t syscall_setitimer_handler(syscall_frame_t* frame);
static uint64_t syscall_getitimer_handler(syscall_frame_t* frame);
static uint64_t syscall_alarm_handler(syscall_frame_t* frame);
static uint64_t syscall_sigreturn_handler(syscall_frame_t* frame);
static uint64_t syscall_exit_handler(syscall_frame_t* frame);
static uint64_t syscall_fcntl_handler(syscall_frame_t* frame);
static uint64_t syscall_waitpid_handler(syscall_frame_t* frame);
static uint64_t syscall_listdir_handler(syscall_frame_t* frame);
static uint64_t syscall_stdin_poll_handler(syscall_frame_t* frame);
static uint64_t syscall_input_event_handler(syscall_frame_t* frame);
static uint64_t syscall_chdir_handler(syscall_frame_t* frame);
static uint64_t syscall_getcwd_handler(syscall_frame_t* frame);
static uint64_t syscall_unlink_handler(syscall_frame_t* frame);
static uint64_t syscall_mkdir_handler(syscall_frame_t* frame);
static uint64_t syscall_rmdir_handler(syscall_frame_t* frame);
static uint64_t syscall_rename_handler(syscall_frame_t* frame);
static uint64_t syscall_mknod_handler(syscall_frame_t* frame);
static uint64_t syscall_chmod_handler(syscall_frame_t* frame);
static uint64_t syscall_fchmod_handler(syscall_frame_t* frame);
static uint64_t syscall_utime_handler(syscall_frame_t* frame);
static uint64_t syscall_mknod_handler(syscall_frame_t* frame);
static uint64_t syscall_proc_kill_handler(syscall_frame_t* frame);
static uint64_t syscall_kill_handler(syscall_frame_t* frame);
static uint64_t syscall_sigaction_handler(syscall_frame_t* frame);
static uint64_t syscall_sigprocmask_handler(syscall_frame_t* frame);
static uint64_t syscall_sigpending_handler(syscall_frame_t* frame);
static uint64_t syscall_sigwaitinfo_handler(syscall_frame_t* frame);
static uint64_t syscall_sigsuspend_handler(syscall_frame_t* frame);
static uint64_t syscall_proc_list_handler(syscall_frame_t* frame);
static uint64_t syscall_ioctl_handler(syscall_frame_t* frame);
static uint64_t syscall_shmget_handler(syscall_frame_t* frame);
static uint64_t syscall_shmat_handler(syscall_frame_t* frame);
static uint64_t syscall_shmdt_handler(syscall_frame_t* frame);
static uint64_t syscall_shmctl_handler(syscall_frame_t* frame);
static uint64_t syscall_getpagesize_handler(syscall_frame_t* frame);
static uint64_t syscall_time_handler(syscall_frame_t* frame);
static uint64_t syscall_gettimeofday_handler(syscall_frame_t* frame);
static uint64_t syscall_shutdown_handler(syscall_frame_t* frame);

static syscall_handler_t syscall_table[SYSCALL_MAX];

#define SYSCALL_PATH_MAX 256
#define EXECVE_MAX_IMAGE_SIZE (32u * 1024u * 1024u)
#define EXECVE_MAX_ARGS   64
#define EXECVE_MAX_ENVP   64
#define EXECVE_MAX_STRING 4096

static int64_t realtime_offset_us = 0;

static size_t page_align_up_size(size_t value) {
  if(value == 0) {
    return PAGE_SIZE;
  }
  size_t remainder = value % PAGE_SIZE;
  if(remainder == 0) {
    return value;
  }
  return value + (PAGE_SIZE - remainder);
}

static virt_addr_t page_align_down_addr(virt_addr_t value) {
  return value & ~((virt_addr_t)PAGE_SIZE - 1);
}

static virt_addr_t page_align_up_addr(virt_addr_t value) {
  if((value & (PAGE_SIZE - 1)) == 0) {
    return value;
  }
  return (value + PAGE_SIZE) & ~((virt_addr_t)PAGE_SIZE - 1);
}

static bool check_overflow(virt_addr_t base, size_t length) {
  return length > (size_t)(UINT64_MAX - base);
}

static uint32_t prot_to_region_flags(int prot) {
  uint32_t flags = VM_REGION_FLAG_USER;
  if(prot & PROT_READ) {
    flags |= VM_REGION_FLAG_READ;
  }
  if(prot & PROT_WRITE) {
    flags |= VM_REGION_FLAG_WRITE;
  }
  if(prot & PROT_EXEC) {
    flags |= VM_REGION_FLAG_EXEC;
  }
  return flags;
}

static bool mmap_select_base(void* addr_hint,
                             size_t aligned_len,
                             virt_addr_t* base_out,
                             bool* used_hint) {
  if(current == NULL) {
    return false;
  }

  virt_addr_t base_hint = proc_group(current)->mmap_next ? proc_group(current)->mmap_next : proc_group(current)->mmap_base;
  virt_addr_t base = addr_hint ? page_align_down_addr((virt_addr_t)addr_hint)
                               : page_align_up_addr(base_hint);
  bool hint = (addr_hint != NULL);

  if(check_overflow(base, aligned_len)) {
    return false;
  }

  virt_addr_t end = base + aligned_len;
  if(base < proc_group(current)->mmap_base || end > proc_group(current)->mmap_limit || base >= end) {
    return false;
  }

  if(!hint) {
    while(end <= proc_group(current)->mmap_limit && vm_range_overlaps(proc_group(current), base, aligned_len)) {
      base = page_align_up_addr(end);
      if(check_overflow(base, aligned_len)) {
        return false;
      }
      end = base + aligned_len;
    }

    if(end > proc_group(current)->mmap_limit || base >= end) {
      return false;
    }
  } else if(vm_range_overlaps(proc_group(current), base, aligned_len)) {
    return false;
  }

  if(base_out != NULL) {
    *base_out = base;
  }
  if(used_hint != NULL) {
    *used_hint = hint;
  }
  return true;
}

static uint64_t realtime_now_us(void) {
  uint64_t base = unix_time_us();
  int64_t adjusted = (int64_t)base + realtime_offset_us;
  if(adjusted < 0) {
    adjusted = 0;
  }
  return (uint64_t)adjusted;
}

static void fill_timespec_from_us(struct timespec* ts, uint64_t usec) {
  if(ts == NULL) {
    return;
  }
  ts->tv_sec = (time_t)(usec / 1000000ull);
  uint64_t rem = usec % 1000000ull;
  ts->tv_nsec = (long)(rem * 1000ull);
}

static void fill_timespec_from_ns(struct timespec* ts, uint64_t nsec) {
  if(ts == NULL) {
    return;
  }
  ts->tv_sec = (time_t)(nsec / 1000000000ull);
  ts->tv_nsec = (long)(nsec % 1000000000ull);
}

static bool timespec_valid(const struct timespec* ts) {
  if(ts == NULL) {
    return false;
  }
  if(ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) {
    return false;
  }
  return true;
}

static bool timespec_to_microseconds(const struct timespec* ts, uint64_t* out_us) {
  if(!timespec_valid(ts) || out_us == NULL) {
    return false;
  }

  if(ts->tv_sec < 0) {
    return false;
  }

  uint64_t sec = (uint64_t)ts->tv_sec;
  if(sec > UINT64_MAX / 1000000ull) {
    return false;
  }

  uint64_t base_us = sec * 1000000ull;
  uint64_t extra_us = ((uint64_t)ts->tv_nsec + 999ull) / 1000ull;

  if(UINT64_MAX - base_us < extra_us) {
    return false;
  }

  *out_us = base_us + extra_us;
  return true;
}

static bool timeval_valid(const struct timeval* tv) {
  if(tv == NULL) {
    return false;
  }
  if(tv->tv_sec < 0) {
    return false;
  }
  if(tv->tv_usec < 0 || tv->tv_usec >= 1000000) {
    return false;
  }
  return true;
}

static bool timeval_to_microseconds(const struct timeval* tv, uint64_t* out_us) {
  if(!timeval_valid(tv) || out_us == NULL) {
    return false;
  }
  uint64_t sec = (uint64_t)tv->tv_sec;
  if(sec > UINT64_MAX / 1000000ull) {
    return false;
  }

  uint64_t base_us = sec * 1000000ull;
  uint64_t extra = (uint64_t)tv->tv_usec;
  if(UINT64_MAX - base_us < extra) {
    return false;
  }

  *out_us = base_us + extra;
  return true;
}

static void microseconds_to_timeval(uint64_t usec, struct timeval* tv) {
  if(tv == NULL) {
    return;
  }
  tv->tv_sec = (time_t)(usec / 1000000ull);
  tv->tv_usec = (suseconds_t)(usec % 1000000ull);
}

// Return the byte count including NUL. A terminator at the end of a mapping
// is sufficient even when the following page is inaccessible.
static int copy_user_string(const char* source, char* dest, size_t capacity) {
  uintptr_t address = (uintptr_t)source;
  for(size_t i = 0; i < capacity; i++) {
    if(!syscall_copy_from_user(&dest[i], (const void*)(address + i), 1)) {
      return -EFAULT;
    }
    if(dest[i] == '\0') { return (int)(i + 1); }
  }
  return -ENAMETOOLONG;
}

static uint64_t syscall_posix_shm_handler(syscall_frame_t* frame) {
  char name[256];
  int rc = copy_user_string((const char*)frame->rdi, name, sizeof(name));
  if(rc < 0) { return rc; }
  if(name[0] != '/' || !name[1] || strchr(name + 1, '/') ||
     !strcmp(name, "/.") || !strcmp(name, "/..")) { return -EINVAL; }
  return frame->rax == SYS_SHM_OPEN ? posix_shm_open(name, frame->rsi, frame->rdx)
                                    : posix_shm_unlink(name);
}

static uint64_t syscall_mount_handler(syscall_frame_t* frame) {
  char target[VFS_PATH_MAX], absolute[VFS_PATH_MAX];
  const char* user_target = (const char*)(frame->rax == SYS_UMOUNT ? frame->rdi : frame->rsi);
  int rc = copy_user_string(user_target, target, sizeof(target));
  if(rc < 0) { return rc; }
  if(!*target) { return -ENOENT; }
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, target, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }
  if(frame->rax == SYS_UMOUNT) { return vfs_unmount(absolute); }
  if((frame->r10 & ~(MS_RDONLY | MS_NOEXEC)) || frame->r8) { return -EINVAL; }
  char type[32], source[VFS_PATH_MAX] = {0};
  rc = copy_user_string((const char*)frame->rdx, type, sizeof(type));
  if(rc < 0) { return rc; }
  if(frame->rdi) {
    rc = copy_user_string((const char*)frame->rdi, source, sizeof(source));
    if(rc < 0) { return rc; }
  }
  fs_path_info_t info;
  if(!vfs_path_info(absolute, &info)) { return -ENOENT; }
  if(!info.is_directory) { return -ENOTDIR; }
  if(!strcmp(type, "tmpfs")) { return tmpfs_mount_at(absolute, frame->r10); }
  if(strcmp(type,"ext2") && strcmp(type,"fat32")) { return -ENODEV; }
  if(strncmp(source,"/dev/",5)) { return -ENODEV; }
  block_device_t* disk = block_device_lookup(source+5);
  if(!disk || !disk->parent) { return -ENODEV; }
  return !strcmp(type,"ext2") ? ext2_mount_at(disk,absolute,frame->r10) :
                                vfs_mount_fat32_slice(disk,absolute,frame->r10);
}

static uint64_t syscall_link_handler(syscall_frame_t* frame) {
  bool creating = frame->rax == SYS_SYMLINK;
  char path[VFS_PATH_MAX], absolute[VFS_PATH_MAX], target[VFS_PATH_MAX];
  int rc = copy_user_string((const char*)(creating ? frame->rsi : frame->rdi),path,sizeof(path));
  if(rc < 0) { return rc; }
  rc = vfs_walk_path(proc_group(current)->cwd,path,absolute,sizeof(absolute),false);
  if(rc < 0) { return rc; }
  if(creating) {
    rc = copy_user_string((const char*)frame->rdi,target,sizeof(target));
    return rc < 0 ? rc : vfs_symlink(target,absolute);
  }
  if(!frame->rdx) { return -EINVAL; }
  size_t size = frame->rdx < sizeof(target) ? frame->rdx : sizeof(target);
  rc = vfs_readlink(absolute,target,size);
  if(rc > 0 && !syscall_copy_to_user((void*)frame->rsi,target,rc)) { return -EFAULT; }
  return rc;
}

static void free_string_vector(char** vector, size_t count) {
  if(vector == NULL) {
    return;
  }
  for(size_t i = 0; i < count; i++) {
    if(vector[i]) {
      kfree(vector[i]);
    }
  }
  kfree(vector);
}

static size_t shm_region_length_bytes(const shm_region_t* region) {
  size_t pages = shm_region_page_count(region);
  return pages * PAGE_SIZE;
}

static virt_addr_t shm_align_down_hint(virt_addr_t addr, int flags) {
  if(flags & SHM_RND) {
    return addr & ~((virt_addr_t)SHMLBA - 1);
  }
  return addr & ~((virt_addr_t)PAGE_SIZE - 1);
}

static virt_addr_t shm_align_up_page(virt_addr_t addr) {
  if((addr & (PAGE_SIZE - 1)) == 0) {
    return addr;
  }
  return (addr + PAGE_SIZE) & ~((virt_addr_t)PAGE_SIZE - 1);
}

static bool shm_range_within_bounds(proc_info_p proc, virt_addr_t base, size_t length) {
  if(proc == NULL) {
    return false;
  }
  virt_addr_t end;
  if(__builtin_add_overflow(base, length, &end)) {
    return false;
  }
  if(base < proc->mmap_base || end > proc->mmap_limit || base >= end) {
    return false;
  }
  return true;
}

static int shm_select_address(proc_info_p proc,
                              size_t length,
                              void* addr_hint,
                              int flags,
                              virt_addr_t* base_out) {
  if(proc == NULL || length == 0 || base_out == NULL) {
    return EINVAL;
  }

  bool hint = (addr_hint != NULL);
  virt_addr_t base;

  if(hint) {
    base = shm_align_down_hint((virt_addr_t)addr_hint, flags);
    if(!shm_range_within_bounds(proc, base, length)) {
      return EINVAL;
    }
    if(vm_range_overlaps(proc, base, length)) {
      return EINVAL;
    }
    *base_out = base;
    return 0;
  }

  base = proc->mmap_next ? proc->mmap_next : proc->mmap_base;
  base = shm_align_up_page(base);

  while(true) {
    virt_addr_t end;
    if(__builtin_add_overflow(base, length, &end)) {
      return ENOMEM;
    }
    if(end > proc->mmap_limit || base < proc->mmap_base || base >= end) {
      return ENOMEM;
    }
    if(!vm_range_overlaps(proc, base, length)) {
      *base_out = base;
      return 0;
    }
    base = shm_align_up_page(end);
  }
}

typedef struct {
  char*  user_buffer;
  size_t capacity;
  size_t length;
  int    error;
} listdir_context_t;

static bool listdir_iter_callback(const fs_dir_entry_t* entry, void* context) {
  listdir_context_t* ctx = (listdir_context_t*)context;
  if(ctx == NULL || entry == NULL) {
    return false;
  }

  if(ctx->error != 0) {
    return false;
  }

  size_t name_len = 0;
  while(name_len < sizeof(entry->name) && entry->name[name_len] != '\0') {
    name_len++;
  }
  if(name_len == 0) {
    return true;
  }

  size_t required = name_len + 1; // newline
  if(entry->is_directory) {
    required += 1;
  }

  if(ctx->capacity == 0 || ctx->user_buffer == NULL) {
    ctx->length += required;
    return true;
  }

  if(ctx->length + required > ctx->capacity) {
    ctx->error = -ENOSPC;
    return false;
  }

  char line[sizeof(entry->name) + 3u];
  size_t offset = name_len;
  memcpy(line, entry->name, name_len);
  if(entry->is_directory) {
    line[offset++] = '/';
  }
  line[offset++] = '\n';
  line[offset] = '\0';

  if(!syscall_copy_to_user(ctx->user_buffer + ctx->length, line, offset)) {
    ctx->error = -EFAULT;
    return false;
  }

  ctx->length += offset;
  return true;
}

static uint64_t syscall_finalize(syscall_frame_t* frame) {
  if(current == NULL) {
    return frame->rax;
  }

  SYSCALL_TRACE("syscall_finalize: entry pid=%u rax=%lx\n",
                current ? current->pid : 0u,
                (unsigned long)frame->rax);

  if(current != NULL && current->pid == 2 && frame != NULL) {
    SYSCALL_TRACE("syscall_finalize frame pid=2 rip=%lx rsp=%lx rdi=%lx rsi=%lx rdx=%lx rcx=%lx\n",
                  (unsigned long)frame->rip,
                  (unsigned long)frame->rsp,
                  (unsigned long)frame->rdi,
                  (unsigned long)frame->rsi,
                  (unsigned long)frame->rdx,
                  (unsigned long)frame->rcx);
  }

#ifndef MENIOS_HOST_TEST
  syscall_last_return_value = frame->rax;
#endif

  if(current != NULL && current->cpu_state != NULL) {
    current->cpu_state->rax = frame->rax;
  }

  // Blocking socket operations have now released waiters, buffers and file refs.
  if(current) {
    current->syscall_defer_signals = false;
    proc_deliver_cancel(current, (cpu_state_p)frame);
    current->cancel_point = false;
  }
  proc_signal_delivery_t delivery =
      proc_signal_handle_pending(current, (cpu_state_t*)frame);
  if(current) { current->preserve_wait_result = false; }
  if(current && current->masked_wait_interrupted) {
    proc_signal_set_blocked(current,current->masked_wait_oldmask);
    current->masked_wait_interrupted = false;
  }
  if(delivery == PROC_SIGNAL_DELIVERY_TERMINATED ||
     delivery == PROC_SIGNAL_DELIVERY_STOPPED) {
    frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
  }

  SYSCALL_TRACE("syscall_finalize: exit pid=%u rax=%lx delivery=%d\n",
                current ? current->pid : 0u,
                (unsigned long)frame->rax,
                (int)delivery);
  if(current != NULL && current->pid == 2 && frame != NULL) {
    SYSCALL_TRACE("syscall_finalize exit frame pid=2 rip=%lx rsp=%lx rdi=%lx rsi=%lx rdx=%lx rcx=%lx\n",
                  (unsigned long)frame->rip,
                  (unsigned long)frame->rsp,
                  (unsigned long)frame->rdi,
                  (unsigned long)frame->rsi,
                  (unsigned long)frame->rdx,
                  (unsigned long)frame->rcx);
  }
#ifndef MENIOS_HOST_TEST
  SYSCALL_TRACE("syscall_finalize: stored=%lx slot=%lx\n",
                (unsigned long)syscall_last_return_value,
                (unsigned long)syscall_last_return_slot_value);
#endif
  if(current != NULL) {
    current->syscall_gs_active = false;
    current->syscall_gs_needs_restore = false;
  }
  return frame->rax;
}

static int clone_user_vector(const char* const* user_vec, size_t max_entries,
                             char*** out_vec, size_t* out_count) {
  *out_vec = NULL;
  *out_count = 0;
  if(!user_vec) { return 0; }

  char** vector = NULL;
  char* scratch = NULL;
  size_t count = 0;
  int error = 0;
  while(true) {
    const char* entry;
    uintptr_t slot = (uintptr_t)user_vec + count * sizeof(entry);
    if(!syscall_copy_from_user(&entry, (const void*)slot, sizeof(entry))) {
      error = -EFAULT;
      break;
    }
    if(!entry) { break; }
    if(count == max_entries) {
      error = -E2BIG;
      break;
    }
    if(!vector) {
      vector = kmalloc(max_entries * sizeof(*vector));
      if(vector) { scratch = kmalloc(EXECVE_MAX_STRING); }
      if(!scratch) {
        error = -ENOMEM;
        break;
      }
    }
    int length = copy_user_string(entry, scratch, EXECVE_MAX_STRING);
    if(length < 0) {
      error = length == -ENAMETOOLONG ? -E2BIG : length;
      break;
    }
    vector[count] = kmalloc((size_t)length);
    if(!vector[count]) {
      error = -ENOMEM;
      break;
    }
    memcpy(vector[count], scratch, (size_t)length);
    count++;
  }
  kfree(scratch);
  if(error) {
    free_string_vector(vector, count);
    return error;
  }
  *out_vec = vector;
  *out_count = count;
  return 0;
}

static size_t thread_trace(proc_info_p task, cpu_state_p regs, uintptr_t* trace, size_t capacity) {
  if(!capacity || !regs || (regs->cs & 3) != 3 || !task->user_stack_size) { return 0; }
  uintptr_t fp = regs->rbp, pc = regs->rip;
  uintptr_t base = task->user_stack_base_vaddr, top = base + task->user_stack_size;
  size_t count = 0;
  while(count < capacity) {
    vm_region_t* code = vm_region_find(proc_group(task), pc);
    if(!code || !(code->flags & VM_REGION_FLAG_EXEC) || !(code->flags & VM_REGION_FLAG_USER)) { break; }
    trace[count++] = pc;
    uintptr_t pair[2];
    if(fp < base || fp > top - sizeof(pair) || (fp & 7) ||
       !proc_user_copy_in(task, pair, fp, sizeof(pair)) || pair[0] <= fp) { break; }
    fp = pair[0];
    pc = pair[1];
  }
  return count;
}

static uint64_t syscall_thread_debug(syscall_frame_t* frame) {
  if(!current || !current->user_mode) { return -EPERM; }
  proc_info_p group = proc_group(current);
  if(frame->rax == SYS_THREAD_LIST) {
    size_t count = 0;
    struct menios_thread_info info;
    for(unsigned i = 0; i < PROC_MAX; ++i) {
      proc_info_p t = procs[i];
      if(!t || proc_group(t) != group) { continue; }
      if(frame->rdi && count < frame->rsi) {
        cpu_state_p r = t == current ? (cpu_state_p)frame : t->cpu_state;
        proc_info_p owner = t->joining ? t->joining : t->wait_owner;
        info = (struct menios_thread_info){
          .tid = t->tid, .pid = t->pid, .state = t->thread_finished ? PROC_STATE_ZOMBIE : t->state,
          .base_priority = t->base_priority, .priority = t->priority, .waiting_for = owner ? owner->tid : 0,
          .cpu_us = t->exec_time, .dispatches = t->dispatch_count, .syscalls = t->syscall_count,
          .user_page_faults = t->user_page_faults, .waits = t->wait_count, .wait_ns = t->wait_ns, .deadlocks = t->deadlock_count,
          .last_deadlock_owner = t->last_deadlock_owner, .waiting_address = t->waiting_address,
          .stack_base = t->user_stack_base_vaddr, .stack_size = t->user_stack_size
        };
        if(r && (r->cs & 3) == 3) { info.stack_pointer = r->rsp; info.instruction = r->rip; }
        if(t->waiting_address) { info.wait_ns += (uint64_t)ns_from_boot() - t->wait_started_ns; }
        memcpy(info.name, t->thread_name_set ? t->thread_name : t->name, sizeof(info.name));
        if(!proc_user_copy_out(current, frame->rdi + count * sizeof(info), &info, sizeof(info))) { return -EFAULT; }
      }
      ++count;
    }
    return count;
  }
  if(frame->rax == SYS_THREAD_LOCK_SAMPLES) {
    size_t count = 0;
    while(count < MENIOS_THREAD_LOCK_SAMPLES && group->lock_samples[count].address) { ++count; }
    size_t copied = count < frame->rsi ? count : frame->rsi;
    if(frame->rdi && !proc_user_copy_out(current, frame->rdi, group->lock_samples,
                                         copied * sizeof(*group->lock_samples))) { return -EFAULT; }
    return count;
  }
  proc_info_p t = proc_thread_lookup(frame->rdi);
  if(!t) { return -ESRCH; }
  if(frame->rax == SYS_THREAD_TRACE) {
    uintptr_t trace[MENIOS_THREAD_TRACE_MAX];
    size_t cap = frame->rdx < MENIOS_THREAD_TRACE_MAX ? frame->rdx : MENIOS_THREAD_TRACE_MAX;
    size_t n = thread_trace(t, t == current ? (cpu_state_p)frame : t->cpu_state, trace, cap);
    return proc_user_copy_out(current, frame->rsi, trace, n * sizeof(*trace)) ? n : (uint64_t)-EFAULT;
  }
  if(frame->rax == SYS_THREAD_SETNAME) {
    char name[MENIOS_THREAD_NAME_SIZE] = {0};
    for(unsigned i = 0; i < sizeof(name); ++i) {
      if(!proc_user_copy_in(current, &name[i], frame->rsi + i, 1)) { return -EFAULT; }
      if(!name[i]) {
        memcpy(t->thread_name, name, sizeof(name));
        t->thread_name_set = true;
        return 0;
      }
    }
    return -ERANGE;
  }
  const char* name = t->thread_name_set ? t->thread_name : t->name;
  size_t len = strlen(name) + 1;
  if(frame->rdx < len) { return -ERANGE; }
  return proc_user_copy_out(current, frame->rsi, name, len) ? 0 : (uint64_t)-EFAULT;
}

static uint64_t syscall_thread_handler(syscall_frame_t* frame) {
  if(!current || !current->user_mode) { return -EPERM; }
  switch(frame->rax) {
    case SYS_THREAD_CREATE:
      if(frame->r8 > 1) { return -EINVAL; }
      return proc_thread_create(frame->rdi, frame->rsi, frame->rdx, frame->r10, frame->r8);
    case SYS_THREAD_EXIT:
      proc_thread_exit(frame->rdi);
      proc_switch((cpu_state_p)frame);
      return 0;
    case SYS_THREAD_JOIN: return proc_thread_join(frame->rdi, frame->rsi, frame);
    case SYS_THREAD_DETACH: return proc_thread_detach(frame->rdi);
    case SYS_THREAD_SELF: return current->tid;
    case SYS_THREAD_CONTEXT: return current->thread_context;
    case SYS_THREAD_SET_CONTEXT:
      if(frame->rdi >= (1ull << 47)) { return -EINVAL; }
      if(frame->rsi >= (1ull << 47)) { return -EINVAL; }
      current->cancel_handler = frame->rsi;
      current->thread_context = frame->rdi;
      msr_write(IA32_FS_BASE, frame->rdi);
      return 0;
    case SYS_THREAD_CANCEL: {
      proc_info_p t = proc_thread_lookup(frame->rdi);
      if(!t || t->thread_finished) { return -ESRCH; }
      t->cancel_pending = true;
      if(proc_cancel_requested(t) && (t->state == PROC_STATE_WAITING || t->state == PROC_STATE_SLEEPING)) {
        proc_mark_ready(t);
      }
      return 0;
    }
    case SYS_THREAD_CANCELSTATE:
    case SYS_THREAD_CANCELTYPE: {
      if(frame->rdi > 1) { return -EINVAL; }
      bool* setting = frame->rax == SYS_THREAD_CANCELSTATE ? &current->cancel_disabled : &current->cancel_async;
      int old = *setting;
      if(frame->rsi && !proc_user_copy_out(current, frame->rsi, &old, sizeof(old))) { return -EFAULT; }
      *setting = frame->rdi;
      return 0;
    }
    case SYS_THREAD_TESTCANCEL: return 0;
    case SYS_THREAD_KILL: {
      proc_info_p target = proc_thread_lookup(frame->rdi);
      if(!target || target->thread_finished) { return -ESRCH; }
      return frame->rsi ? proc_signal_send(target, frame->rsi) : 0;
    }
    default: return -ENOSYS;
  }
}

static void syscall_register(uint64_t number, syscall_handler_t handler) {
  if(number >= SYSCALL_MAX) {
    serial_printf("syscall_register: number %lu out of range\n", number);
    return;
  }
  syscall_table[number] = handler ? handler : syscall_stub_unimplemented;
}

void syscall_initialize(void) {
  syscall_arch_initialize();

  for(size_t i = 0; i < SYSCALL_MAX; i++) {
    syscall_table[i] = syscall_stub_unimplemented;
  }

  for(unsigned i = SYS_THREAD_CREATE; i <= SYS_THREAD_TESTCANCEL; i++) {
    syscall_register(i, syscall_thread_handler);
  }
  for(unsigned i = SYS_THREAD_SETNAME; i <= SYS_THREAD_LOCK_SAMPLES; ++i) {
    syscall_register(i, syscall_thread_debug);
  }
  syscall_register(SYS_SYMLINK, syscall_link_handler);
  syscall_register(SYS_READLINK, syscall_link_handler);
  syscall_register(SYS_MOUNT, syscall_mount_handler);
  syscall_register(SYS_UMOUNT, syscall_mount_handler);
  syscall_register(SYS_GETRANDOM, random_syscall);
  syscall_register(SYS_FUTEX, futex_syscall);
  syscall_register(SYS_PPOLL, poll_syscall);
  syscall_register(SYS_SELECT, poll_syscall);
  syscall_register(SYS_PSELECT, poll_syscall);
  syscall_register(SYS_EPOLL_CREATE1, epoll_syscall);
  syscall_register(SYS_EPOLL_CTL, epoll_syscall);
  syscall_register(SYS_EPOLL_WAIT, epoll_syscall);
  syscall_register(SYS_POLL, poll_syscall);
  syscall_register(SYS_READ, syscall_read_handler);
  syscall_register(SYS_WRITE, syscall_write_handler);
  syscall_register(SYS_OPEN, syscall_open_handler);
  syscall_register(SYS_STAT, syscall_stat_handler);
  syscall_register(SYS_FSTAT, syscall_fstat_handler);
  syscall_register(SYS_LSTAT, syscall_lstat_handler);
  syscall_register(SYS_SHM_OPEN, syscall_posix_shm_handler);
  syscall_register(SYS_SHM_UNLINK, syscall_posix_shm_handler);
  syscall_register(SYS_TRUNCATE, syscall_resize_handler);
  syscall_register(SYS_FTRUNCATE, syscall_resize_handler);
  syscall_register(SYS_FSYNC, syscall_fsync_handler);
  syscall_register(SYS_CLOSE, syscall_close_handler);
  syscall_register(SYS_LSEEK, syscall_lseek_handler);
  syscall_register(SYS_MMAP, syscall_mmap_handler);
  syscall_register(SYS_MUNMAP, syscall_munmap_handler);
  syscall_register(SYS_PIPE, syscall_pipe_handler);
  syscall_register(SYS_DUP, syscall_dup_handler);
  syscall_register(SYS_DUP2, syscall_dup2_handler);
  syscall_register(SYS_FORK, syscall_fork_handler);
  syscall_register(SYS_GETPID, syscall_getpid_handler);
  syscall_register(SYS_EXECVE, syscall_execve_handler);
  syscall_register(SYS_WAITPID, syscall_waitpid_handler);
  syscall_register(SYS_LISTDIR, syscall_listdir_handler);
  syscall_register(SYS_STDIN_POLL, syscall_stdin_poll_handler);
  syscall_register(SYS_INPUT_EVENT, syscall_input_event_handler);
  syscall_register(SYS_PROC_KILL, syscall_proc_kill_handler);
  syscall_register(SYS_KILL, syscall_kill_handler);
  syscall_register(SYS_SIGACTION, syscall_sigaction_handler);
  syscall_register(SYS_SIGPROCMASK, syscall_sigprocmask_handler);
  syscall_register(SYS_SIGPENDING, syscall_sigpending_handler);
  syscall_register(SYS_SIGWAITINFO, syscall_sigwaitinfo_handler);
  syscall_register(SYS_SIGSUSPEND, syscall_sigsuspend_handler);
  syscall_register(SYS_GETSOCKOPT, socket_syscall);
  syscall_register(SYS_SOCKET, socket_syscall);
  syscall_register(SYS_BIND, socket_syscall);
  syscall_register(SYS_CONNECT, socket_syscall);
  syscall_register(SYS_LISTEN, socket_syscall);
  syscall_register(SYS_ACCEPT, socket_syscall);
  syscall_register(SYS_SOCKET_SHUTDOWN, socket_syscall);
  syscall_register(SYS_GETSOCKNAME, socket_syscall);
  syscall_register(SYS_GETPEERNAME, socket_syscall);
  syscall_register(SYS_SETSOCKOPT, socket_syscall);
  syscall_register(SYS_SENDTO, socket_syscall);
  syscall_register(SYS_RECVFROM, socket_syscall);
  syscall_register(SYS_SENDMSG, socket_syscall);
  syscall_register(SYS_RECVMSG, socket_syscall);
  syscall_register(SYS_PROC_LIST, syscall_proc_list_handler);
  syscall_register(SYS_YIELD, syscall_yield_handler);
  syscall_register(SYS_SLEEP, syscall_sleep_handler);
  syscall_register(SYS_NANOSLEEP, syscall_nanosleep_handler);
  syscall_register(SYS_CLOCK_GETTIME, syscall_clock_gettime_handler);
  syscall_register(SYS_CLOCK_SETTIME, syscall_clock_settime_handler);
  syscall_register(SYS_CLOCK_GETRES, syscall_clock_getres_handler);
  syscall_register(SYS_SETITIMER, syscall_setitimer_handler);
  syscall_register(SYS_GETITIMER, syscall_getitimer_handler);
  syscall_register(SYS_ALARM, syscall_alarm_handler);
  syscall_register(SYS_SIGRETURN, syscall_sigreturn_handler);
  syscall_register(SYS_EXIT, syscall_exit_handler);
  syscall_register(SYS_FCNTL, syscall_fcntl_handler);
  syscall_register(SYS_IOCTL, syscall_ioctl_handler);
  syscall_register(SYS_SHMGET, syscall_shmget_handler);
  syscall_register(SYS_SHMAT, syscall_shmat_handler);
  syscall_register(SYS_SHMDT, syscall_shmdt_handler);
  syscall_register(SYS_SHMCTL, syscall_shmctl_handler);
  syscall_register(SYS_CHDIR, syscall_chdir_handler);
  syscall_register(SYS_GETCWD, syscall_getcwd_handler);
  syscall_register(SYS_UNLINK, syscall_unlink_handler);
  syscall_register(SYS_MKDIR, syscall_mkdir_handler);
  syscall_register(SYS_RMDIR, syscall_rmdir_handler);
  syscall_register(SYS_LINK, syscall_rename_handler);
  syscall_register(SYS_CHOWN, syscall_chmod_handler);
  syscall_register(SYS_RENAME, syscall_rename_handler);
  syscall_register(SYS_MKNOD, syscall_mknod_handler);
  syscall_register(SYS_CHMOD, syscall_chmod_handler);
  syscall_register(SYS_FCHMOD, syscall_fchmod_handler);
  syscall_register(SYS_UTIME, syscall_utime_handler);
  syscall_register(SYS_SHUTDOWN, syscall_shutdown_handler);
  syscall_register(SYS_GETPAGESIZE, syscall_getpagesize_handler);
  syscall_register(SYS_TIME, syscall_time_handler);
  syscall_register(SYS_GETTIMEOFDAY, syscall_gettimeofday_handler);

  serial_printf("syscall_initialize: dispatcher ready (syscall/sysret)\n");
}

uint64_t syscall_dispatch(syscall_frame_t* frame) {
  uint64_t number = frame->rax;

  if(current != NULL) {
    ++current->syscall_count;
    current->preserve_wait_result = number == SYS_SIGRETURN || number == SYS_GETRANDOM ||
      number == SYS_THREAD_SELF || number == SYS_THREAD_KILL ||
      number == SYS_POLL || number == SYS_PPOLL ||
      number == SYS_SELECT || number == SYS_PSELECT || number == SYS_EPOLL_WAIT;
    current->cancel_point = number == SYS_THREAD_TESTCANCEL || number == SYS_THREAD_JOIN ||
      number == SYS_GETRANDOM || number == SYS_READ || number == SYS_WRITE || number == SYS_OPEN || number == SYS_CLOSE ||
      number == SYS_WAITPID || number == SYS_NANOSLEEP || number == SYS_POLL ||
      number == SYS_PPOLL || number == SYS_SELECT || number == SYS_PSELECT || number == SYS_EPOLL_WAIT ||
      number == SYS_SIGSUSPEND || number == SYS_SIGWAITINFO || number == SYS_CONNECT ||
      number == SYS_ACCEPT || number == SYS_RECVFROM || number == SYS_RECVMSG ||
      number == SYS_SENDTO || number == SYS_SENDMSG;
    current->syscall_defer_signals = true;
    current->syscall_gs_active = (frame->cs & 3u) == 3u;
    current->syscall_gs_needs_restore = false;
  }

  SYSCALL_TRACE("syscall_dispatch: pid=%u number=%lu rip=%lx cs=%lx rsp=%lx\n",
                current ? current->pid : 0u,
                number,
                (unsigned long)frame->rip,
                (unsigned long)frame->cs,
                (unsigned long)frame->rsp);

  if(number < SYSCALL_MAX) {
    syscall_handler_t handler = syscall_table[number];
    if(handler) {
      if(proc_cancel_requested(current)) { return syscall_finalize(frame); }
      uint64_t result = handler(frame);
      frame->rax = result;
      SYSCALL_TRACE("syscall_dispatch: post-handler rip=%lx cs=%lx rsp=%lx rax=%lx\n",
                    (unsigned long)frame->rip,
                    (unsigned long)frame->cs,
                    (unsigned long)frame->rsp,
                    (unsigned long)frame->rax);
      return syscall_finalize(frame);
    }
  }

  frame->rax = (uint64_t)(-ENOSYS);
  SYSCALL_TRACE("syscall_dispatch: unknown syscall rip=%lx\n",
                (unsigned long)frame->rip);
  return syscall_finalize(frame);
}

static uint64_t syscall_stub_unimplemented(syscall_frame_t* frame) {
  serial_printf("syscall_stub_unimplemented: number %lu not implemented\n", frame->rax);
  return (uint64_t)(-ENOSYS);
}

static uint64_t syscall_read_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  void* buffer = (void*)frame->rsi;
  size_t length = (size_t)frame->rdx;
  serial_printf("syscall_read: pid=%u fd=%d len=%lu buf=%lx\n",
                current->pid,
                fd,
                (unsigned long)length,
                (unsigned long)(uintptr_t)buffer);
  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    serial_printf("syscall_read: pid=%u fd=%d err=%d\n", current->pid, fd, err);
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  int64_t result = file_read(file, buffer, length);
  // Keep bytes already copied to userspace visible across signal delivery.
  if(result > 0) { current->preserve_wait_result = true; }
  file_unref(file);
  serial_printf("syscall_read: pid=%u fd=%d rc=%lld\n",
                current->pid,
                fd,
                (long long)result);
  frame->rax = (uint64_t)result;
  return frame->rax;
}

static uint64_t syscall_write_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  const void* buffer = (const void*)frame->rsi;
  size_t length = (size_t)frame->rdx;
  SYSCALL_TRACE("write: pid=%u fd=%d len=%lu\n", current->pid, fd, (unsigned long)length);
  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  int64_t result = file_write(file, buffer, length);
  file_unref(file);
  frame->rax = (uint64_t)result;
  return frame->rax;
}

static uint64_t syscall_resize_handler(syscall_frame_t* frame) {
  if((int64_t)frame->rsi < 0) { return -EINVAL; }
  if(frame->rax == SYS_TRUNCATE) {
    char path[VFS_PATH_MAX], absolute[VFS_PATH_MAX];
    int rc = copy_user_string((const char*)frame->rdi,path,sizeof(path));
    if(rc < 0) { return rc; }
    rc = vfs_walk_path(proc_group(current)->cwd,path,absolute,sizeof(absolute),true);
    return rc < 0 ? rc : vfs_truncate(absolute,frame->rsi);
  }
  file_t* file = proc_file_get(current,(int)frame->rdi,NULL);
  if(!file) { return -EBADF; }
  int rc = -EINVAL;
  if((file->mode & FILE_MODE_WRITE) && file->ops && file->ops->truncate) {
    rc = file->ops->truncate(file,frame->rsi);
  }
  file_unref(file);
  return rc;
}

static uint64_t syscall_fsync_handler(syscall_frame_t* frame) {
  file_t* file = proc_file_get(current, (int)frame->rdi, NULL);
  if(!file) { return -EBADF; }
  int rc = file->ops && file->ops->sync ? file->ops->sync(file) : -EINVAL;
  file_unref(file);
  return rc;
}

static uint64_t syscall_close_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  int rc = proc_file_close(current, fd);
  serial_printf("syscall_close: pid=%u fd=%d rc=%d\n", current->pid, fd, rc);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_open_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  int flags = (int)frame->rsi;

  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), !((flags & O_CREAT) && (flags & O_EXCL)));
  if(absolute_rc < 0) { return absolute_rc; }

  uint32_t install_flags = 0;
  if(flags & O_CLOEXEC) {
    install_flags |= FD_FLAG_CLOEXEC;
  }

  file_t* file = NULL;
  int rc = vfs_open_mode(absolute, flags, frame->rdx, &file);
  if(rc < 0) {
    SYSCALL_TRACE("syscall_open: pid=%u path=%s flags=0x%x rc=%d\n",
                  current->pid,
                  absolute,
                  flags,
                  rc);
    frame->rax = (uint64_t)rc;
    return frame->rax;
  }

  int fd = proc_file_install(current, file, install_flags);
  file_unref(file);
  if(fd < 0) {
    frame->rax = (uint64_t)fd;
    return frame->rax;
  }

  serial_printf("syscall_open: pid=%u path=%s flags=0x%x fd=%d\n",
                current->pid,
                absolute,
                flags,
                fd);
  frame->rax = (uint64_t)fd;
  return frame->rax;
}

static int kernel_stat_copy_to_user(const char* user_path, struct stat* user_buf, bool follow) {
  if(user_path == NULL || user_buf == NULL) {
    return -EFAULT;
  }
  if(current == NULL) {
    return -EINVAL;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), follow);
  if(absolute_rc < 0) { return absolute_rc; }

  fs_path_info_t info;
  if(!vfs_path_info(absolute, &info)) {
    return -ENOENT;
  }

  struct stat kstat;
  fs_path_info_to_stat(&info, &kstat);

  if(!syscall_copy_to_user(user_buf, &kstat, sizeof(kstat))) {
    return -EFAULT;
  }
  return 0;
}

static uint64_t syscall_stat_handler(syscall_frame_t* frame) {
  int rc = kernel_stat_copy_to_user((const char*)frame->rdi, (struct stat*)frame->rsi, true);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_lstat_handler(syscall_frame_t* frame) {
  int rc = kernel_stat_copy_to_user((const char*)frame->rdi, (struct stat*)frame->rsi, false);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_fstat_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  struct stat* user_buf = (struct stat*)frame->rsi;
  if(user_buf == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  struct stat kstat;
  int rc = -ENOSYS;
  if(file->ops != NULL && file->ops->stat != NULL) {
    rc = file->ops->stat(file, &kstat);
  }
  file_unref(file);

  if(rc < 0) {
    frame->rax = (uint64_t)rc;
    return frame->rax;
  }

  if(!syscall_copy_to_user(user_buf, &kstat, sizeof(kstat))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_lseek_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  int64_t offset = (int64_t)frame->rsi;
  int whence = (int)frame->rdx;
  serial_printf("syscall_lseek: pid=%u fd=%d offset=%lld whence=%d\n",
                current->pid,
                fd,
                (long long)offset,
                whence);

  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    serial_printf("syscall_lseek: pid=%u fd=%d err=%d\n",
                  current->pid,
                  fd,
                  err);
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  int64_t result = file_seek(file, offset, whence);
  file_unref(file);
  serial_printf("syscall_lseek: pid=%u fd=%d rc=%lld\n",
                current->pid,
                fd,
                (long long)result);
  frame->rax = (uint64_t)result;
  return frame->rax;
}

static int64_t map_file_result(const file_mmap_result_t* result, void* hint, size_t length, int prot) {
  if(result->kind != FILE_MMAP_SHARED_PAGES && result->kind != FILE_MMAP_PHYSICAL) { return -EINVAL; }
  size_t offset = result->kind == FILE_MMAP_SHARED_PAGES ? result->backing_offset : result->phys_addr;
  if(!result->length || (offset & (PAGE_SIZE - 1))) { return -EINVAL; }
  if((prot & PROT_WRITE) && !result->writable) { return -EACCES; }
  if(length > result->length) { length = result->length; }
  if(!length || length > SIZE_MAX - (PAGE_SIZE - 1)) { return -EINVAL; }
  size_t aligned_len = page_align_up_size(length);
  virt_addr_t base;
  bool used_hint;
  if(!mmap_select_base(hint, aligned_len, &base, &used_hint)) { return -ENOMEM; }
  proc_info_p owner = proc_group(current);
  uint32_t flags = prot_to_region_flags(prot);
  bool mapped;
  if(result->kind == FILE_MMAP_SHARED_PAGES) {
    mapped = vm_map_backing_pages(owner, base, aligned_len, flags, result->backing, result->backing_offset);
  } else {
    mapped = vm_map_physical(owner, base, result->phys_addr, aligned_len, flags, result->backing);
  }
  if(!mapped) { return -ENOMEM; }
  if(!used_hint) {
    virt_addr_t next = base + aligned_len;
    owner->mmap_next = next < owner->mmap_limit ? next : owner->mmap_base;
  }
  return base;
}

static uint64_t syscall_mmap_handler(syscall_frame_t* frame) {
  void* addr = (void*)frame->rdi;
  size_t length = (size_t)frame->rsi;
  int prot = (int)frame->rdx;
  int flags = (int)frame->r10;
  int fd = (int)frame->r8;
  off_t offset = (off_t)frame->r9;

  if((flags & (MAP_ANON | MAP_PRIVATE)) != 0 || fd < 0) {
    void* result = kmmap(addr, length, prot, flags, fd, offset);
    if(result == MAP_FAILED) {
      int err = current ? current->err_no : ENOMEM;
      if(err == 0) {
        err = ENOMEM;
      }
      frame->rax = (uint64_t)(-err);
      return frame->rax;
    }

    frame->rax = (uint64_t)result;
    return frame->rax;
  }

  if(current == NULL || !current->user_mode) {
    if(current) {
      current->err_no = ENOSYS;
    }
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    if(current) {
      current->err_no = err;
    }
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  if((prot & PROT_EXEC) && (file->mount_flags & MS_NOEXEC)) {
    file_unref(file);
    return -EACCES;
  }
  if(file->ops == NULL || file->ops->mmap == NULL) {
    file_unref(file);
    if(current) {
      current->err_no = ENOSYS;
    }
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  if((flags & MAP_SHARED) == 0) {
    file_unref(file);
    if(current) {
      current->err_no = EINVAL;
    }
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(offset % PAGE_SIZE != 0) {
    file_unref(file);
    if(current) {
      current->err_no = EINVAL;
    }
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  file_mmap_request_t request = {
    .length = length,
    .offset = offset,
    .prot = prot,
    .flags = flags,
  };

  file_mmap_result_t result = {0};
  int64_t rc = file_mmap(file, &request, &result);
  file_unref(file);
  if(rc == 0) {
    rc = map_file_result(&result, addr, length, prot);
    vm_backing_unref(result.backing);
  }
  current->err_no = rc < 0 ? (int)-rc : 0;
  return (frame->rax = (uint64_t)rc);
}

static uint64_t syscall_munmap_handler(syscall_frame_t* frame) {
  void* addr = (void*)frame->rdi;
  size_t length = (size_t)frame->rsi;

  int rc = kmunmap(addr, length);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_pipe_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int* fds = (int*)frame->rdi;
  if(fds == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  file_t* read_end = NULL;
  file_t* write_end = NULL;

  int rc = pipe_create(&read_end, &write_end);
  if(rc < 0) {
    frame->rax = (uint64_t)rc;
    return frame->rax;
  }

  int read_fd = proc_file_install(current, read_end, 0);
  if(read_fd < 0) {
    file_unref(read_end);
    file_unref(write_end);
    frame->rax = (uint64_t)read_fd;
    return frame->rax;
  }

  int write_fd = proc_file_install(current, write_end, 0);
  if(write_fd < 0) {
    proc_file_close(current, read_fd);
    file_unref(read_end);
    file_unref(write_end);
    frame->rax = (uint64_t)write_fd;
    return frame->rax;
  }

  file_unref(read_end);
  file_unref(write_end);

  int fds_local[2] = { read_fd, write_fd };
  if(!syscall_copy_to_user(fds, fds_local, sizeof(fds_local))) {
    proc_file_close(current, read_fd);
    proc_file_close(current, write_fd);
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_dup_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int oldfd = (int)frame->rdi;
  int rc = proc_file_dup(current, oldfd, -1, false);
  serial_printf("syscall_dup: pid=%u oldfd=%d newfd=%d\n",
                current->pid,
                oldfd,
                rc);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_dup2_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int oldfd = (int)frame->rdi;
  int newfd = (int)frame->rsi;
  int rc = proc_file_dup(current, oldfd, newfd, false);
  serial_printf("syscall_dup2: pid=%u oldfd=%d newfd=%d rc=%d\n",
                current->pid,
                oldfd,
                newfd,
                rc);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_fork_handler(syscall_frame_t* frame) {
  int err = 0;
  SYSCALL_TRACE("syscall_fork: pid=%u entering\n", current ? current->pid : 0);
  proc_info_p child = proc_fork(current, frame, &err);
  if(child == NULL) {
    SYSCALL_TRACE("syscall_fork: failure err=%d\n", err);
    if(err == 0) {
      err = -ENOMEM;
    }
    frame->rax = (uint64_t)err;
    return frame->rax;
  }

  frame->rax = (uint64_t)child->pid;
  SYSCALL_TRACE("syscall_fork: returning child pid=%lu\n", frame->rax);
  return frame->rax;
}

static uint64_t syscall_getpid_handler(syscall_frame_t* frame) {
  (void)frame;
  if(current == NULL) {
    return 0;
  }
  return (uint64_t)current->pid;
}

static uint64_t syscall_execve_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) {
    current->err_no = -path_length;
    return path_length;
  }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }

  SYSCALL_TRACE("execve: pid=%u path=%s\n", current ? current->pid : 0, absolute);
  SYSCALL_TRACE("execve: frame->rsi=%p frame->rdx=%p\n", (void*)frame->rsi, (void*)frame->rdx);

  char** argv = NULL;
  size_t argc = 0;
  int vector_err = clone_user_vector((const char* const*)frame->rsi, EXECVE_MAX_ARGS, &argv, &argc);
  if(vector_err) {
    current->err_no = -vector_err;
    return vector_err;
  }

  char** envp = NULL;
  size_t envc = 0;
  vector_err = clone_user_vector((const char* const*)frame->rdx, EXECVE_MAX_ENVP, &envp, &envc);
  if(vector_err) {
    free_string_vector(argv, argc);
    current->err_no = -vector_err;
    return vector_err;
  }
  SYSCALL_TRACE("execve: argc=%lu envc=%lu\n",
                (unsigned long)argc,
                (unsigned long)envc);

  void* image = NULL;
  size_t size = 0;
  int err = vfs_read_all_bounded(absolute, EXECVE_MAX_IMAGE_SIZE, &image, &size);
  if(!err && !size) { err = -ENOENT; }
  if(!err) {
    proc_exec_args_t exec_args = {.argc=argc, .argv=argv, .envc=envc, .envp=envp};
    err = proc_exec_image(current, image, size, frame, &exec_args);
  }
  if(err < 0) { current->err_no = -err; }
  kfree(image);
  free_string_vector(argv, argc);
  free_string_vector(envp, envc);
  frame->rax = (uint64_t)err;
  return frame->rax;
}

static uint64_t syscall_waitpid_handler(syscall_frame_t* frame) {
  proc_info_p caller = current;
  if(caller == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  SYSCALL_TRACE("waitpid: caller pid=%u pid=%d\n", caller->pid, (int)frame->rdi);

  int pid = (int)frame->rdi;
  int* status_ptr = (int*)frame->rsi;
  int options = (int)frame->rdx;
  bool nonblock = (options & WNOHANG) != 0;

  for(;;) {
    int status = 0;
    if(proc_signal_has_unblocked(caller)) { return -EINTR; }
    int result = proc_waitpid(caller, pid, options, &status);
    SYSCALL_TRACE("waitpid: loop result=%d status=%d\n", result, status);

    if(result > 0) {
      if(status_ptr != NULL) {
        if(!syscall_copy_to_user(status_ptr, &status, sizeof(status))) {
          caller->waitpid_waiting = false;
          caller->waitpid_target = -1;
          frame->rax = (uint64_t)(-EFAULT);
          return frame->rax;
        }
      }
      caller->waitpid_waiting = false;
      caller->waitpid_target = -1;
      frame->rax = (uint64_t)result;
      return frame->rax;
    }

    if(result < 0) {
      caller->waitpid_waiting = false;
      caller->waitpid_target = -1;
      frame->rax = (uint64_t)result;
      return frame->rax;
    }

    if(nonblock) {
      caller->waitpid_waiting = false;
      caller->waitpid_target = -1;
      frame->rax = 0;
      return frame->rax;
    }

    caller->waitpid_waiting = true;
    caller->waitpid_target = (pid <= 0) ? -1 : pid;
    caller->state = PROC_STATE_WAITING;
    proc_request_block();
    do {
      frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
    } while(current != caller);
    caller->state = PROC_STATE_RUNNING;
    continue;
  }
}

static uint64_t syscall_listdir_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  char* user_buffer = (char*)frame->rsi;
  size_t buffer_size = (size_t)frame->rdx;

  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }

  bool list_only = (user_buffer == NULL || buffer_size == 0);
  listdir_context_t ctx = {
    .user_buffer = list_only ? NULL : user_buffer,
    .capacity = list_only ? 0 : buffer_size,
    .length = 0,
    .error = 0,
  };

  bool ok = vfs_list(absolute, listdir_iter_callback, &ctx);
  if(!ok && ctx.error == 0) {
    ctx.error = -ENOENT;
  }

  if(ctx.error != 0) {
    frame->rax = (uint64_t)ctx.error;
    return frame->rax;
  }

  if(!list_only && ctx.length < ctx.capacity) {
    char nul = '\0';
    if(!syscall_copy_to_user(user_buffer + ctx.length, &nul, 1)) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = ctx.length;
  return frame->rax;
}

static uint64_t syscall_chdir_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }

  if(!vfs_path_is_directory(absolute)) {
    file_t* probe = NULL;
    int rc = vfs_open(absolute, O_RDONLY, &probe);
    if(probe != NULL) {
      file_unref(probe);
    }
    if(rc == 0) {
      frame->rax = (uint64_t)(-ENOTDIR);
      return frame->rax;
    }
    if(rc == -ENOSYS) {
      frame->rax = (uint64_t)(-ENOTDIR);
      return frame->rax;
    }
    frame->rax = (uint64_t)(rc != 0 ? rc : -ENOENT);
    return frame->rax;
  }

  size_t len = strlen(absolute);
  if(len >= PROC_CWD_MAX) {
    frame->rax = (uint64_t)(-ENAMETOOLONG);
    return frame->rax;
  }

  memcpy(proc_group(current)->cwd, absolute, len + 1);
  proc_group(current)->cwd_len = len;
  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_getcwd_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char* user_buffer = (char*)frame->rdi;
  size_t size = (size_t)frame->rsi;
  if(user_buffer == NULL || size == 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  size_t length = proc_group(current)->cwd_len ? proc_group(current)->cwd_len : 1;
  size_t needed = length + 1;
  if(needed > size) {
    frame->rax = (uint64_t)(-ERANGE);
    return frame->rax;
  }

  if(!syscall_copy_to_user(user_buffer, proc_group(current)->cwd, needed)) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = (uint64_t)user_buffer;
  return frame->rax;
}

static uint64_t syscall_unlink_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), false);
  if(absolute_rc < 0) { return absolute_rc; }

  int rc = vfs_unlink(absolute);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_mkdir_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;

  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  if(path[0] == '\0') {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), false);
  if(absolute_rc < 0) { return absolute_rc; }

  int rc = vfs_mkdir_mode(absolute, frame->rsi);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_rmdir_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), false);
  if(absolute_rc < 0) { return absolute_rc; }

  int rc = vfs_rmdir(absolute);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_rename_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* old_user = (const char*)frame->rdi;
  const char* new_user = (const char*)frame->rsi;
  if(old_user == NULL || new_user == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char old_path[SYSCALL_PATH_MAX];
  int old_path_length = copy_user_string(old_user, old_path, sizeof(old_path));
  if(old_path_length < 0) { return old_path_length; }

  char new_path[SYSCALL_PATH_MAX];
  int new_path_length = copy_user_string(new_user, new_path, sizeof(new_path));
  if(new_path_length < 0) { return new_path_length; }

  char old_absolute[VFS_PATH_MAX];
  int old_absolute_rc = vfs_walk_path(proc_group(current)->cwd, old_path, old_absolute, sizeof(old_absolute), false);
  if(old_absolute_rc < 0) { return old_absolute_rc; }

  char new_absolute[VFS_PATH_MAX];
  int new_absolute_rc = vfs_walk_path(proc_group(current)->cwd, new_path, new_absolute, sizeof(new_absolute), false);
  if(new_absolute_rc < 0) { return new_absolute_rc; }

  int rc = frame->rax == SYS_LINK ? vfs_link(old_absolute, new_absolute) : vfs_rename(old_absolute, new_absolute);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_mknod_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  mode_t mode = (mode_t)frame->rsi;
  dev_t dev = (dev_t)frame->rdx;

  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  if(!S_ISCHR(mode)) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  if(path[0] == '\0') {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), false);
  if(absolute_rc < 0) { return absolute_rc; }

  mode_t final_mode = (mode & 07777) | S_IFCHR;
  int rc = vfs_mknod(absolute, final_mode, dev);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_chmod_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  mode_t mode = (mode_t)frame->rsi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }

  int rc = frame->rax == SYS_CHOWN ? vfs_chown(absolute,frame->rsi,frame->rdx) : vfs_chmod(absolute, mode);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_fchmod_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  mode_t mode = (mode_t)frame->rsi;

  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  int rc = file_chmod(file, mode);
  file_unref(file);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_utime_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const char* user_path = (const char*)frame->rdi;
  const struct utimbuf* user_times = (const struct utimbuf*)frame->rsi;
  if(user_path == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  char path[SYSCALL_PATH_MAX];
  int path_length = copy_user_string(user_path, path, sizeof(path));
  if(path_length < 0) { return path_length; }

  char absolute[VFS_PATH_MAX];
  int absolute_rc = vfs_walk_path(proc_group(current)->cwd, path, absolute, sizeof(absolute), true);
  if(absolute_rc < 0) { return absolute_rc; }

  struct timespec times[2];
  const struct timespec* times_ptr = NULL;

  if(user_times != NULL) {
    struct utimbuf tmp;
    if(!syscall_copy_from_user(&tmp, user_times, sizeof(tmp))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
    times[0].tv_sec = tmp.actime;
    times[0].tv_nsec = 0;
    times[1].tv_sec = tmp.modtime;
    times[1].tv_nsec = 0;
    times_ptr = times;
  } else {
    uint64_t now_us = realtime_now_us();
    fill_timespec_from_us(&times[0], now_us);
    times[1] = times[0];
    times_ptr = times;
  }

  int rc = vfs_utimens(absolute, times_ptr);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static char proc_state_code(proc_state_t state) {
  switch(state) {
    case PROC_STATE_RUNNING:
      return 'R';
    case PROC_STATE_STOPPED:
      return 'T';
    case PROC_STATE_READY:
      return 'R';
    case PROC_STATE_WAITING:
      return 'W';
    case PROC_STATE_SLEEPING:
      return 'S';
    case PROC_STATE_ZOMBIE:
      return 'Z';
    case PROC_STATE_NEW:
      return 'I';
    default:
      return '?';
  }
}

static uint64_t syscall_proc_list_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char* user_buffer = (char*)frame->rdi;
  size_t capacity = (size_t)frame->rsi;

  if(user_buffer == NULL || capacity == 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  char output[(PROC_MAX * 64) + 32];
  size_t out_len = 0;

  const char header[] = "  PID STAT CMD\n";
  size_t header_len = strlen(header);
  if(header_len >= sizeof(output)) {
    frame->rax = (uint64_t)(-ENOSPC);
    return frame->rax;
  }
  memcpy(output + out_len, header, header_len);
  out_len += header_len;

  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p proc = procs[i];
    if(proc == NULL || proc->group_leader) {
      continue;
    }

    if(proc->state == PROC_STATE_TERMINATED ||
       proc->state == PROC_STATE_ZOMBIE) {
      continue;
    }

    const char* name = proc->name[0] != '\0' ? proc->name : "(unnamed)";
    char state_code = proc_state_code(proc->state);

    char pid_buf[32];
    memset(pid_buf, 0, sizeof(pid_buf));
    lutoa((uint64_t)proc->pid, pid_buf, 10);
    size_t pid_len = strlen(pid_buf);
    size_t name_len = strnlen(name, sizeof(proc->name));

    char line[sizeof(proc->name) + 32];
    size_t line_len = 0;

    size_t pid_field = 5;
    if(pid_len < pid_field) {
      for(size_t pad = 0; pad < pid_field - pid_len; ++pad) {
        line[line_len++] = ' ';
      }
    }
    memcpy(line + line_len, pid_buf, pid_len);
    line_len += pid_len;
    line[line_len++] = ' ';

    for(size_t pad = 0; pad < 3; ++pad) {
      line[line_len++] = ' ';
    }
    line[line_len++] = state_code;
    line[line_len++] = ' ';

    memcpy(line + line_len, name, name_len);
    line_len += name_len;
    line[line_len++] = '\n';
    line[line_len] = '\0';

    if(out_len + line_len >= sizeof(output)) {
      frame->rax = (uint64_t)(-ENOSPC);
      return frame->rax;
    }

    memcpy(output + out_len, line, line_len);
    out_len += line_len;
  }

  if(out_len >= capacity) {
    frame->rax = (uint64_t)(-ENOSPC);
    return frame->rax;
  }

  output[out_len] = '\0';
  if(!syscall_copy_to_user(user_buffer, output, out_len + 1)) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  frame->rax = out_len;
  return frame->rax;
}

static uint64_t syscall_stdin_poll_handler(syscall_frame_t* frame) {
  (void)frame;
  uint8_t ch = 0;
  if(stdin_try_pop(&ch)) {
    frame->rax = (uint64_t)ch;
  } else {
    frame->rax = (uint64_t)(-EAGAIN);
  }
  return frame->rax;
}

static uint64_t syscall_input_event_handler(syscall_frame_t* frame) {
  menios_key_event_t* user_event = (menios_key_event_t*)frame->rdi;
  if(user_event == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  menios_key_event_t event;
  if(!keyboard_event_try_pop(&event)) {
    frame->rax = (uint64_t)(-EAGAIN);
    return frame->rax;
  }

  if(!syscall_copy_to_user(user_event, &event, sizeof(event))) {
    keyboard_event_push(&event);
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_kill_handler(syscall_frame_t* frame) {
  int pid = (int)frame->rdi;
  int signo = (int)frame->rsi;

  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(sigbit(signo) == 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(pid <= 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  proc_info_p target = proc_find_by_pid((uint32_t)pid);
  if(target == NULL) {
    frame->rax = (uint64_t)(-ESRCH);
    return frame->rax;
  }

  if(target == &kernel_process_info ||
     (target->pid == PROC_INIT_PID && proc_group(current) != target &&
      target->signal_actions[signo].sa_handler == SIG_DFL)) {
    frame->rax = (uint64_t)(-EPERM);
    return frame->rax;
  }

  // Prefer an eligible thread for process-directed signals.
  for(size_t i = 0; i < PROC_MAX; i++) {
    proc_info_p t = procs[i];
    if(t && proc_group(t) == proc_group(target) && !t->thread_finished &&
       (target->thread_finished || !(t->signal_blocked & sigbit(signo)))) {
      target = t;
      if(!(t->signal_blocked & sigbit(signo))) { break; }
    }
  }
  int rc = proc_signal_send(target, signo);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_sigaction_handler(syscall_frame_t* frame) {
  int signo = (int)frame->rdi;
  const struct sigaction* user_act = (const struct sigaction*)frame->rsi;
  struct sigaction* user_oldact = (struct sigaction*)frame->rdx;

  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  struct sigaction new_action;
  struct sigaction* new_action_ptr = NULL;
  if(user_act != NULL) {
    if(!syscall_copy_from_user(&new_action, user_act, sizeof(new_action))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
    new_action_ptr = &new_action;
  }

  struct sigaction old_action;
  struct sigaction* old_action_ptr = (user_oldact != NULL) ? &old_action : NULL;

  int rc = proc_signal_configure_action(current, signo, new_action_ptr, old_action_ptr);
  if(rc != 0) {
    frame->rax = (uint64_t)rc;
    return frame->rax;
  }

  if(user_oldact != NULL) {
    if(!syscall_copy_to_user(user_oldact, &old_action, sizeof(old_action))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_sigprocmask_handler(syscall_frame_t* frame) {
  int how = (int)frame->rdi;
  const sigset_t* user_set = (const sigset_t*)frame->rsi;
  sigset_t* user_oldset = (sigset_t*)frame->rdx;

  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint32_t previous_mask = 0;
  int rc = 0;

  if(user_set != NULL) {
    sigset_t mask_value;
    if(!syscall_copy_from_user(&mask_value, user_set, sizeof(mask_value))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
    rc = proc_signal_modify_mask(current, how, (uint32_t)mask_value, &previous_mask);
    if(rc != 0) {
      frame->rax = (uint64_t)rc;
      return frame->rax;
    }
  } else {
    previous_mask = current->signal_blocked;
  }

  if(user_oldset != NULL) {
    sigset_t value = (sigset_t)previous_mask;
    if(!syscall_copy_to_user(user_oldset, &value, sizeof(value))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_sigpending_handler(syscall_frame_t* frame) {
  sigset_t* user_set = (sigset_t*)frame->rdi;

  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(user_set == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  sigset_t pending = (sigset_t)(current->signal_pending);
  if(!syscall_copy_to_user(user_set, &pending, sizeof(pending))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_sigwaitinfo_handler(syscall_frame_t* frame) {
  proc_info_p caller = current;
  if(caller == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const sigset_t* user_set = (const sigset_t*)frame->rdi;
  siginfo_t* user_info = (siginfo_t*)frame->rsi;
  const struct timespec* user_timeout = (const struct timespec*)frame->rdx;

  if(user_set == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  sigset_t set_value;
  if(!syscall_copy_from_user(&set_value, user_set, sizeof(set_value))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  uint32_t mask = ((uint32_t)set_value) & SIGNAL_ALLOWED_MASK;
  mask &= ~(sigbit(SIGKILL) | sigbit(SIGSTOP));
  if(mask == 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  bool capture_info = (user_info != NULL);

  bool has_timeout = false;
  uint64_t timeout_ns = 0;
  struct timespec timeout;
  if(user_timeout != NULL) {
    if(!syscall_copy_from_user(&timeout, user_timeout, sizeof(timeout))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
    if(timeout.tv_sec < 0 ||
       timeout.tv_nsec < 0 ||
       timeout.tv_nsec >= 1000000000L) {
      frame->rax = (uint64_t)(-EINVAL);
      return frame->rax;
    }
    has_timeout = true;
    timeout_ns = (uint64_t)timeout.tv_sec * 1000000000ull +
                 (uint64_t)timeout.tv_nsec;
  }

  uint64_t deadline_ns = has_timeout ? ((uint64_t)ns_from_boot() + timeout_ns) : 0;

  siginfo_t info_local;

  for(;;) {
    if(proc_signal_has_unblocked(caller)) { return -EINTR; }
    int signo = proc_signal_take_pending(caller, mask, capture_info ? &info_local : NULL);
    if(signo < 0) {
      frame->rax = (uint64_t)signo;
      return frame->rax;
    }

    if(signo > 0) {
      caller->signal_wait_active = false;
      caller->signal_wait_consume = false;
      caller->signal_wait_capture_info = false;
      caller->signal_wait_result_ready = false;
      if(capture_info) {
        if(!syscall_copy_to_user(user_info, &info_local, sizeof(info_local))) {
          frame->rax = (uint64_t)(-EFAULT);
          return frame->rax;
        }
      }
      frame->rax = (uint64_t)signo;
      caller->err_no = 0;
      return frame->rax;
    }

    if(has_timeout) {
      uint64_t now_ns = (uint64_t)ns_from_boot();
      if(now_ns >= deadline_ns) {
        caller->signal_wait_active = false;
        caller->signal_wait_consume = false;
        caller->signal_wait_capture_info = false;
        caller->signal_wait_result_ready = false;
        frame->rax = (uint64_t)(-EAGAIN);
        caller->err_no = EAGAIN;
        return frame->rax;
      }
    }

    uint64_t flags;
    __asm__ volatile("pushfq; pop %0" : "=r"(flags));
    disable_interrupts();

    signo = proc_signal_take_pending(caller, mask, capture_info ? &info_local : NULL);
    if(signo > 0) {
      if(flags & (1ull << 9)) {
        enable_interrupts();
      }
      if(capture_info) {
        if(!proc_user_copy_out(caller, (virt_addr_t)user_info, &info_local, sizeof(info_local))) {
          frame->rax = (uint64_t)(-EFAULT);
          return frame->rax;
        }
      }
      frame->rax = (uint64_t)signo;
      caller->err_no = 0;
      return frame->rax;
    }

    caller->signal_wait_active = true;
    caller->signal_wait_consume = true;
    caller->signal_wait_capture_info = capture_info;
    caller->signal_wait_mask = mask;
    caller->signal_wait_result_ready = false;
    caller->signal_wait_result = 0;
    memset(&caller->signal_wait_info, 0, sizeof(caller->signal_wait_info));

    if(flags & (1ull << 9)) {
      enable_interrupts();
    }

    if(has_timeout) {
      uint64_t now_ns = (uint64_t)ns_from_boot();
      if(now_ns >= deadline_ns) {
        caller->signal_wait_active = false;
        caller->signal_wait_consume = false;
        caller->signal_wait_capture_info = false;
        caller->signal_wait_result_ready = false;
        frame->rax = (uint64_t)(-EAGAIN);
        caller->err_no = EAGAIN;
        return frame->rax;
      }
      uint64_t remaining_ns = deadline_ns - now_ns;
      uint64_t remaining_us = remaining_ns / 1000ull;
      if(remaining_us == 0) {
        remaining_us = 1;
      }
      caller->state = PROC_STATE_SLEEPING;
      proc_request_sleep(remaining_us);
    } else {
      caller->state = PROC_STATE_WAITING;
      proc_request_block();
    }

    do {
      frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
    } while(current != caller);

    caller->state = PROC_STATE_RUNNING;

    if(caller->signal_wait_result_ready) {
      caller->signal_wait_active = false;
      caller->signal_wait_consume = false;
      caller->signal_wait_capture_info = false;
      caller->signal_wait_result_ready = false;
      int result = caller->signal_wait_result;
      siginfo_t stored = caller->signal_wait_info;
      if(capture_info) {
        if(!proc_user_copy_out(caller, (virt_addr_t)user_info, &stored, sizeof(stored))) {
          frame->rax = (uint64_t)(-EFAULT);
          return frame->rax;
        }
      }
      frame->rax = (uint64_t)result;
      caller->err_no = 0;
      return frame->rax;
    }

    caller->signal_wait_active = false;
    caller->signal_wait_consume = false;
    caller->signal_wait_capture_info = false;
    caller->signal_wait_result_ready = false;

    if(has_timeout) {
      uint64_t now_ns = (uint64_t)ns_from_boot();
      if(now_ns >= deadline_ns) {
        frame->rax = (uint64_t)(-EAGAIN);
        caller->err_no = EAGAIN;
        return frame->rax;
      }
    }
  }
}

static uint64_t syscall_sigsuspend_handler(syscall_frame_t* frame) {
  proc_info_p caller = current;
  if(caller == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  const sigset_t* user_mask = (const sigset_t*)frame->rdi;
  if(user_mask == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  sigset_t mask_value;
  if(!syscall_copy_from_user(&mask_value, user_mask, sizeof(mask_value))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  uint64_t flags = interrupts_save_disable();
  caller->masked_wait_oldmask = caller->signal_blocked;
  proc_signal_set_blocked(caller, mask_value);
  while(!proc_signal_has_unblocked(caller)) {
    proc_park_until(0);
    proc_wait_parked();
  }
  // Delivery uses the temporary mask. sigreturn restores the pre-wait mask.
  caller->masked_wait_interrupted = true;
  interrupts_restore(flags);

  caller->err_no = EINTR;
  frame->rax = (uint64_t)(-EINTR);
  return frame->rax;
}

static uint64_t syscall_sigreturn_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  virt_addr_t user_frame_addr = (virt_addr_t)frame->rdi;
  if(user_frame_addr == 0) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  menios_signal_frame_t user_frame;
  if(!proc_user_copy_in(current, &user_frame, user_frame_addr, sizeof(user_frame))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  if(!user_frame.context.rip || user_frame.context.rip >= VM_USER_LIMIT ||
     !user_frame.context.rsp || user_frame.context.rsp >= VM_USER_LIMIT) {
    return (frame->rax = (uint64_t)-EFAULT);
  }

  // Only arithmetic status and the direction flag belong to the saved user
  // context. The kernel supplies the privilege level, IF and reserved bit 1.
  const uint64_t user_flags = 0xcd5; // CF, PF, AF, ZF, SF, DF, OF
  user_frame.context.cs = USER_CODE_SEGMENT;
  user_frame.context.ss = USER_DATA_SEGMENT;
  user_frame.context.rflags = (user_frame.context.rflags & user_flags) | 0x202;
  proc_signal_set_blocked(current, (uint32_t)user_frame.signal_mask);

#if SYSCALL_TRACE_ENABLED
  menios_signal_context_t context_copy = user_frame.context;
  serial_printf("sigreturn: frame_ptr=%lx rip=%lx rax=%lx rflags=%lx rsp=%lx cs=%x ss=%x signo=%d\n",
                user_frame_addr,
                context_copy.rip,
                context_copy.rax,
                context_copy.rflags,
                context_copy.rsp,
                (unsigned int)context_copy.cs,
                (unsigned int)context_copy.ss,
                user_frame.signo);

  uint64_t ctx_words[sizeof(context_copy) / sizeof(uint64_t)];
  memcpy(ctx_words, &context_copy, sizeof(context_copy));
  serial_printf("frame words: %lx %lx %lx %lx %lx %lx\n",
                ctx_words[14], ctx_words[15], ctx_words[16], ctx_words[17], ctx_words[18], ctx_words[19]);
#endif

  memcpy(frame, &user_frame.context, sizeof(user_frame.context));

  return frame->rax;
}

static uint64_t syscall_proc_kill_handler(syscall_frame_t* frame) {
  uint32_t pid = (uint32_t)frame->rdi;
  int code = (int)frame->rsi;
  int rc = proc_kill_pid(pid, code);
  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_yield_handler(syscall_frame_t* frame) {
  proc_info_p caller = current;
  proc_request_yield();
  do {
    frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
  } while(current != caller);
  frame->rax = 0;
  return 0;
}

static uint64_t syscall_sleep_handler(syscall_frame_t* frame) {
  uint64_t usec = frame->rdi;
  proc_info_p caller = current;
  proc_request_sleep(usec);
  do {
    frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
  } while(current != caller);
  frame->rax = 0;
  return 0;
}

static uint64_t syscall_nanosleep_handler(syscall_frame_t* frame) {
  const struct timespec* user_req = (const struct timespec*)frame->rdi;
  struct timespec* user_rem = (struct timespec*)frame->rsi;

  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(user_req == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  struct timespec req;
  if(!syscall_copy_from_user(&req, user_req, sizeof(req))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  if(req.tv_sec < 0 || req.tv_nsec < 0 || req.tv_nsec >= 1000000000L) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(req.tv_sec == 0 && req.tv_nsec == 0) {
    if(user_rem != NULL) {
      struct timespec zero = {0, 0};
      if(!syscall_copy_to_user(user_rem, &zero, sizeof(zero))) {
        frame->rax = (uint64_t)(-EFAULT);
        return frame->rax;
      }
    }
    frame->rax = 0;
    return 0;
  }

  uint64_t sec = (uint64_t)req.tv_sec;
  if(sec > UINT64_MAX / 1000000ull) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint64_t duration_us = sec * 1000000ull;
  uint64_t extra_us = ((uint64_t)req.tv_nsec + 999ull) / 1000ull;
  if(extra_us == 0) {
    extra_us = (req.tv_nsec == 0) ? 0 : 1;
  }
  if(UINT64_MAX - duration_us < extra_us) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }
  duration_us += extra_us;
  uint64_t start_us = unix_time_us();
  uint64_t target_us = (UINT64_MAX - duration_us < start_us)
                         ? UINT64_MAX
                         : start_us + duration_us;

  proc_info_p caller = current;
  proc_request_sleep(duration_us);

  do {
    frame = (syscall_frame_t*)proc_switch((cpu_state_p)frame);
  } while(current != caller);

  uint64_t end_us = unix_time_us();
  uint64_t remaining_us = (target_us > end_us) ? (target_us - end_us) : 0;

  if(remaining_us > 0) {
    if(user_rem != NULL) {
      struct timespec rem;
      rem.tv_sec = (time_t)(remaining_us / 1000000ull);
      rem.tv_nsec = (long)((remaining_us % 1000000ull) * 1000ull);
      if(!syscall_copy_to_user(user_rem, &rem, sizeof(rem))) {
        frame->rax = (uint64_t)(-EFAULT);
        return frame->rax;
      }
    }
    frame->rax = (uint64_t)(-EINTR);
    return frame->rax;
  }

  if(user_rem != NULL) {
    struct timespec zero = {0, 0};
    if(!syscall_copy_to_user(user_rem, &zero, sizeof(zero))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_clock_gettime_handler(syscall_frame_t* frame) {
  clockid_t clk_id = (clockid_t)frame->rdi;
  struct timespec* user_tp = (struct timespec*)frame->rsi;

  if(user_tp == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  struct timespec ts;

  switch(clk_id) {
    case CLOCK_REALTIME: {
      uint64_t now_us = realtime_now_us();
      fill_timespec_from_us(&ts, now_us);
      break;
    }
    case CLOCK_PROCESS_CPUTIME_ID:
    case CLOCK_THREAD_CPUTIME_ID:
      fill_timespec_from_us(&ts, proc_cpu_time_us(clk_id == CLOCK_PROCESS_CPUTIME_ID));
      break;
    case CLOCK_BOOTTIME:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_MONOTONIC: {
      uint64_t ns = (uint64_t)ns_from_boot();
      fill_timespec_from_ns(&ts, ns);
      break;
    }
    default:
      frame->rax = (uint64_t)(-EINVAL);
      return frame->rax;
  }

  if(!syscall_copy_to_user(user_tp, &ts, sizeof(ts))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = 0;
  return 0;
}

static uint64_t syscall_clock_settime_handler(syscall_frame_t* frame) {
  clockid_t clk_id = (clockid_t)frame->rdi;
  const struct timespec* user_tp = (const struct timespec*)frame->rsi;

  if(clk_id != CLOCK_REALTIME) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(user_tp == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  struct timespec ts;
  if(!syscall_copy_from_user(&ts, user_tp, sizeof(ts))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  uint64_t desired_us;
  if(!timespec_to_microseconds(&ts, &desired_us)) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint64_t now_us = unix_time_us();
  int64_t delta = (int64_t)desired_us - (int64_t)now_us;
  realtime_offset_us = delta;

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_clock_getres_handler(syscall_frame_t* frame) {
  clockid_t clk_id = (clockid_t)frame->rdi;
  struct timespec* user_res = (struct timespec*)frame->rsi;

  struct timespec ts;

  switch(clk_id) {
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:
    case CLOCK_BOOTTIME:
      fill_timespec_from_ns(&ts,clocksource_resolution_ns());
      break;
    case CLOCK_REALTIME:
    case CLOCK_PROCESS_CPUTIME_ID:
    case CLOCK_THREAD_CPUTIME_ID:
      ts = (struct timespec){0,1000};
      break;
    default:
      frame->rax = (uint64_t)(-EINVAL);
      return frame->rax;
  }

  if(user_res && !syscall_copy_to_user(user_res, &ts, sizeof(ts))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }
  frame->rax = 0;
  return 0;
}

static proc_itimer_t* proc_get_itimer(proc_info_p proc, int which) {
  if(proc == NULL) {
    return NULL;
  }

  switch(which) {
    case ITIMER_REAL:
      return &proc_group(proc)->timers[PROC_ITIMER_REAL];
    default:
      return NULL;
  }
}

static uint64_t syscall_setitimer_handler(syscall_frame_t* frame) {
  int which = (int)frame->rdi;
  const struct itimerval* user_new = (const struct itimerval*)frame->rsi;
  struct itimerval* user_old = (struct itimerval*)frame->rdx;

  proc_info_p proc = current;
  if(proc == NULL || !proc->user_mode) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  proc_itimer_t* timer = proc_get_itimer(proc, which);
  if(timer == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  struct itimerval new_value;
  if(user_new == NULL ||
     !syscall_copy_from_user(&new_value, user_new, sizeof(new_value))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  uint64_t now = realtime_now_us();

  if(user_old != NULL) {
    struct itimerval old_value;
    if(timer->active && timer->expires_us > now) {
      uint64_t remaining = timer->expires_us - now;
      microseconds_to_timeval(remaining, &old_value.it_value);
    } else {
      old_value.it_value.tv_sec = 0;
      old_value.it_value.tv_usec = 0;
    }
    microseconds_to_timeval(timer->interval_us, &old_value.it_interval);
    if(!syscall_copy_to_user(user_old, &old_value, sizeof(old_value))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  uint64_t value_us = 0;
  uint64_t interval_us = 0;

  if(!timeval_to_microseconds(&new_value.it_value, &value_us)) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }
  if(!timeval_to_microseconds(&new_value.it_interval, &interval_us)) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(value_us == 0) {
    timer->active = false;
    timer->interval_us = interval_us;
    timer->expires_us = 0;
    frame->rax = 0;
    return 0;
  }

  timer->interval_us = interval_us;
  timer->active = true;

  if(UINT64_MAX - now <= value_us) {
    timer->expires_us = UINT64_MAX;
  } else {
    timer->expires_us = now + value_us;
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_getitimer_handler(syscall_frame_t* frame) {
  int which = (int)frame->rdi;
  struct itimerval* user_value = (struct itimerval*)frame->rsi;

  proc_info_p proc = current;
  if(proc == NULL || !proc->user_mode) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  if(user_value == NULL) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  proc_itimer_t* timer = proc_get_itimer(proc, which);
  if(timer == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint64_t now = realtime_now_us();
  struct itimerval value;

  if(timer->active && timer->expires_us > now) {
    uint64_t remaining = timer->expires_us - now;
    microseconds_to_timeval(remaining, &value.it_value);
  } else {
    value.it_value.tv_sec = 0;
    value.it_value.tv_usec = 0;
  }

  microseconds_to_timeval(timer->interval_us, &value.it_interval);
  if(!syscall_copy_to_user(user_value, &value, sizeof(value))) {
    frame->rax = (uint64_t)(-EFAULT);
    return frame->rax;
  }

  frame->rax = 0;
  return 0;
}

static uint64_t syscall_alarm_handler(syscall_frame_t* frame) {
  unsigned int seconds = (unsigned int)frame->rdi;

  proc_info_p proc = current;
  if(proc == NULL || !proc->user_mode) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  proc_itimer_t* timer = proc_get_itimer(proc, ITIMER_REAL);
  if(timer == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint64_t now = realtime_now_us();
  uint64_t remaining_seconds = 0;

  if(timer->active && timer->expires_us > now) {
    uint64_t delta = timer->expires_us - now;
    remaining_seconds = delta / 1000000ull;
    if((delta % 1000000ull) != 0) {
      remaining_seconds++;
    }
    if(remaining_seconds > UINT_MAX) {
      remaining_seconds = UINT_MAX;
    }
  }

  if(seconds == 0) {
    timer->active = false;
    timer->interval_us = 0;
    timer->expires_us = 0;
    frame->rax = (uint64_t)((unsigned int)remaining_seconds);
    return frame->rax;
  }

  uint64_t value_us = (uint64_t)seconds * 1000000ull;

  timer->interval_us = 0;
  timer->active = true;

  if(UINT64_MAX - now <= value_us) {
    timer->expires_us = UINT64_MAX;
  } else {
    timer->expires_us = now + value_us;
  }

  frame->rax = (uint64_t)((unsigned int)remaining_seconds);
  return frame->rax;
}

static uint64_t syscall_exit_handler(syscall_frame_t* frame) {
  int status = (int)frame->rdi;

  proc_exit(status);

  syscall_frame_t* resumed =
      (syscall_frame_t*)proc_switch((cpu_state_p)frame);

  serial_printf("sys_exit: proc_switch returned frame=%p current_pid=%u\n",
                (void*)resumed,
                current ? current->pid : 0u);

  if(resumed == NULL) {
    halt();
  }

  syscall_frame_t* source = resumed;
  if(current != NULL && current->cpu_state != NULL) {
    source = (syscall_frame_t*)current->cpu_state;
  }

  if(source != frame) {
    serial_printf("sys_exit: copying resumed frame from %p to %p size=%zu\n",
                  (void*)source,
                  (void*)frame,
                  sizeof(syscall_frame_t));
    memcpy(frame, source, sizeof(syscall_frame_t));
  }

  return frame->rax;
}

static uint64_t syscall_fcntl_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  int cmd = (int)frame->rsi;
  uint64_t arg = frame->rdx;

  uint32_t fd_flags = 0;
  file_t* file = proc_file_get(current, fd, &fd_flags);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  if(cmd == F_GETFL || cmd == F_SETFL) {
    int rc = socket_file_flags(file, cmd, arg);
    if(rc == -EINVAL) { rc = pipe_file_flags(file, cmd, arg); }
    if(rc == -EINVAL) { rc = random_file_flags(file, cmd, arg); }
    file_unref(file);
    return (frame->rax = rc);
  }

  file_unref(file);

  switch(cmd) {
    case F_GETFD: {
      int result = (fd_flags & FD_FLAG_CLOEXEC) ? FD_CLOEXEC : 0;
      frame->rax = (uint64_t)result;
      return frame->rax;
    }
    case F_SETFD: {
      uint32_t new_flags = fd_flags;
      if(arg & FD_CLOEXEC) {
        new_flags |= FD_FLAG_CLOEXEC;
      } else {
        new_flags &= ~FD_FLAG_CLOEXEC;
      }
      int rc = proc_file_set_flags(current, fd, new_flags);
      frame->rax = (uint64_t)rc;
      return frame->rax;
    }
    default:
      frame->rax = (uint64_t)(-ENOSYS);
      return frame->rax;
  }
}

static uint64_t syscall_ioctl_handler(syscall_frame_t* frame) {
  if(current == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  int fd = (int)frame->rdi;
  unsigned long request = (unsigned long)frame->rsi;
  void* argp = (void*)frame->rdx;

  file_t* file = proc_file_get(current, fd, NULL);
  if(file == NULL) {
    int err = current->err_no ? current->err_no : EBADF;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  int rc = file_ioctl(file, request, argp);
  file_unref(file);

  frame->rax = (uint64_t)rc;
  return frame->rax;
}

static uint64_t syscall_shmget_handler(syscall_frame_t* frame) {
  shm_key_t key = (shm_key_t)frame->rdi;
  size_t size = (size_t)frame->rsi;
  int shmflg = (int)frame->rdx;

  if(size == 0 && key == IPC_PRIVATE) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(size == 0) {
    size = 1;
  }

  uint16_t mode = (uint16_t)(shmflg & 0x1FF);
  bool create = (shmflg & IPC_CREAT) != 0;
  bool exclusive = create && ((shmflg & IPC_EXCL) != 0);

  if(key != IPC_PRIVATE) {
    shm_region_t* existing = shm_region_get_by_key(key);
    if(existing != NULL) {
      if(exclusive) {
        shm_region_unref(existing);
        frame->rax = (uint64_t)(-EEXIST);
        return frame->rax;
      }
      if(create && size > shm_region_size(existing)) {
        shm_region_unref(existing);
        frame->rax = (uint64_t)(-EINVAL);
        return frame->rax;
      }
      int id = shm_region_id(existing);
      shm_region_unref(existing);
      frame->rax = (uint64_t)id;
      return frame->rax;
    }

    if(!create) {
      frame->rax = (uint64_t)(-ENOENT);
      return frame->rax;
    }
  }

  size_t aligned = (size + PAGE_SIZE - 1) & ~((size_t)PAGE_SIZE - 1);
  if(aligned == 0) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  shm_region_create_status_t status;
  shm_region_t* region = shm_region_create(key, aligned, mode, NULL, &status);
  if(region == NULL) {
    int err = (status == SHM_REGION_CREATE_INVALID_ARGUMENT) ? EINVAL : ENOMEM;
    frame->rax = (uint64_t)(-err);
    return frame->rax;
  }

  frame->rax = (uint64_t)shm_region_id(region);
  return frame->rax;
}

static uint64_t syscall_shmat_handler(syscall_frame_t* frame) {
  if(current == NULL || !current->user_mode) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  int shmid = (int)frame->rdi;
  void* shmaddr = (void*)frame->rsi;
  int shmflg = (int)frame->rdx;

  if(shmflg & SHM_REMAP) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  shm_region_t* region = shm_region_get_by_id(shmid);
  if(region == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  if(shm_region_marked_for_removal(region)) {
    shm_region_unref(region);
    frame->rax = (uint64_t)(-EIDRM);
    return frame->rax;
  }

  size_t length = shm_region_length_bytes(region);
  if(length == 0) {
    shm_region_unref(region);
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  bool writable = (shmflg & SHM_RDONLY) == 0;
  uint32_t flags = VM_REGION_FLAG_USER | VM_REGION_FLAG_READ;
  if(writable) {
    flags |= VM_REGION_FLAG_WRITE;
  }

  virt_addr_t base;
  int sel_rc = shm_select_address(proc_group(current), length, shmaddr, shmflg, &base);
  if(sel_rc != 0) {
    shm_region_unref(region);
    frame->rax = (uint64_t)(-sel_rc);
    return frame->rax;
  }

  if(!vm_map_shared(proc_group(current), region, base, flags, writable)) {
    shm_region_unref(region);
    frame->rax = (uint64_t)(-ENOMEM);
    return frame->rax;
  }

  if(!proc_shm_track_attachment(proc_group(current), region, base, length, shmid, shmflg)) {
    vm_unmap(proc_group(current), base, length);
    shm_region_unref(region);
    frame->rax = (uint64_t)(-ENOSPC);
    return frame->rax;
  }

  virt_addr_t end = base + length;
  virt_addr_t next = shm_align_up_page(end);
  if(next > proc_group(current)->mmap_next) {
    proc_group(current)->mmap_next = next < proc_group(current)->mmap_limit ? next : proc_group(current)->mmap_base;
  }

  frame->rax = (uint64_t)base;
  return frame->rax;
}

static uint64_t syscall_shmdt_handler(syscall_frame_t* frame) {
  if(current == NULL || !current->user_mode) {
    frame->rax = (uint64_t)(-ENOSYS);
    return frame->rax;
  }

  void* addr = (void*)frame->rdi;
  if(addr == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  virt_addr_t base = (virt_addr_t)addr;
  base = shm_align_down_hint(base, 0);

  if(!proc_shm_detach(proc_group(current), base)) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_shmctl_handler(syscall_frame_t* frame) {
  int shmid = (int)frame->rdi;
  int cmd = (int)frame->rsi;
  struct shmid_ds* user_buf = (struct shmid_ds*)frame->rdx;

  shm_region_t* region = shm_region_get_by_id(shmid);
  if(region == NULL) {
    frame->rax = (uint64_t)(-EINVAL);
    return frame->rax;
  }

  uint64_t result = 0;

  switch(cmd) {
    case IPC_RMID:
      shm_region_set_marked_for_removal(region, true);
      break;
    case IPC_STAT: {
      if(user_buf == NULL) {
        result = (uint64_t)(-EFAULT);
        break;
      }

      struct shmid_ds info;
      memset(&info, 0, sizeof(info));
      info.shm_perm.key = shm_region_key(region);
      info.shm_perm.mode = shm_region_mode(region);
      info.shm_segsz = shm_region_size(region);
      info.shm_nattch = (unsigned short)shm_region_attachment_count(region);
      if(!syscall_copy_to_user(user_buf, &info, sizeof(info))) {
        result = (uint64_t)(-EFAULT);
        break;
      }
      break;
    }
    default:
      result = (uint64_t)(-ENOSYS);
      break;
  }

  shm_region_unref(region);
  frame->rax = result;
  return frame->rax;
}

static uint64_t syscall_getpagesize_handler(syscall_frame_t* frame) {
  (void)frame;
  return (uint64_t)PAGE_SIZE;
}

static uint64_t syscall_time_handler(syscall_frame_t* frame) {
  time_t* user_ptr = (time_t*)frame->rdi;
  uint64_t now_us = realtime_now_us();
  time_t now = (time_t)(now_us / 1000000ull);

  if(user_ptr != NULL) {
    if(!syscall_copy_to_user(user_ptr, &now, sizeof(now))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = (uint64_t)now;
  return frame->rax;
}

static uint64_t syscall_gettimeofday_handler(syscall_frame_t* frame) {
  struct timeval* tv = (struct timeval*)frame->rdi;
  struct timezone* tz = (struct timezone*)frame->rsi;

  uint64_t now_us = realtime_now_us();

  if(tv != NULL) {
    struct timeval tv_local;
    tv_local.tv_sec = (time_t)(now_us / 1000000ull);
    tv_local.tv_usec = (suseconds_t)(now_us % 1000000ull);
    if(!syscall_copy_to_user(tv, &tv_local, sizeof(tv_local))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  if(tz != NULL) {
    struct timezone tz_local = {0, 0};
    if(!syscall_copy_to_user(tz, &tz_local, sizeof(tz_local))) {
      frame->rax = (uint64_t)(-EFAULT);
      return frame->rax;
    }
  }

  frame->rax = 0;
  return frame->rax;
}

static uint64_t syscall_shutdown_handler(syscall_frame_t* frame) {
  (void)frame;

  vfs_shutdown();
  block_cache_shutdown();

  int rc = acpi_shutdown();
  if(rc < 0) {
    frame->rax = (uint64_t)rc;
    return frame->rax;
  }

  frame->rax = 0;
  return frame->rax;
}
