# meniOS System Call ABI

meniOS exposes a 64-bit system call interface for userland programs.  This document
summarises the calling convention, error handling contract, and the catalog of
currently implemented syscalls so the toolchain and libc work can rely on a
stable specification.

## Entry mechanism

- **Fast path**: user mode executes the `syscall` instruction. The MSR-programmed
  entry stub (`src/kernel/arch/x86_64/lidt.s:sym=syscall_entry`) switches to the per-CPU
  kernel stack, materialises a `syscall_frame_t`, and tail-calls
  `syscall_dispatch`. The return path properly preserves full 64-bit return values.
- **Compatibility**: the legacy `int $0x80` gate remains in the IDT for
  debugging, but production binaries should use the wrappers in
  `include/menios/syscall_user.h` which emit `syscall` directly.
- **CPU mode**: long mode (x86-64). All arguments and return values are 64-bit.

Both syscall gates clear AC before dispatch. Kernel services copy buffers through
the checked user-copy routines, including the writable result of `TIOCGWINSZ`.
See [Supervisor access to user pages](per_process_vm.md#supervisor-access-to-user-pages).

### Register usage

| Register | On entry | On return |
| -------- | -------- | --------- |
| `rax`    | System call number (see `include/menios/syscall.h`). | Return value (non-negative success, negative `-errno` on failure). |
| `rdi`    | Argument 0 | Preserved unless documented otherwise. |
| `rsi`    | Argument 1 | Preserved. |
| `rdx`    | Argument 2 | Preserved. |
| `r10`    | Argument 3 | Preserved. |
| `r8`     | Argument 4 | Preserved. |
| `r9`     | Argument 5 | Preserved. |
| `rcx`, `r11` | Used internally by `syscall`; always destroyed. |
| Stack pointer | Must remain 16-byte aligned.  The kernel neither adjusts nor validates the user stack. |

The inline helpers in `include/menios/syscall_user.h` already follow this
convention.  For calls with four or more parameters (for example `mmap`) you must
place arguments manually in `r10`, `r8`, and `r9`, mirroring Linux.

### Error reporting

The kernel returns non-negative values on success.  Failures are reported as a
negative errno (`-E...`) stored in `rax`.  Userland helpers typically convert
negative results into `errno` and return `-1`.  No errno values are written by
the kernel directly into user memory.

The errno namespace is defined in `include/sys/errno.h` and is intentionally
aligned with POSIX where possible.

### Pointer and string handling rules

- A path fits in 256 bytes including its terminating NUL. A readable path
  that exceeds this limit returns `ENAMETOOLONG`. Relative paths are resolved
  against the caller's working directory.
- `execve` accepts up to 64 arguments and 64 environment entries. Each string
  fits in 4096 bytes including its NUL. A longer string or an extra entry returns
  `E2BIG`. A null vector represents an empty list.
- Path bytes, argument and environment bytes, and each pointer slot (including
  the terminating null pointer) go through `proc_user_copy_in`, which keeps the
  mapping stable during each copy. An unreadable required byte returns
  `EFAULT`. Once copied, the kernel uses its own strings and pointers.
- `make test` covers the exact limits and simulated copy failures.
  `make check-vm` runs a child image with a path and argument vector spanning
  page boundaries and an environment string ending at the edge of a mapping.

## System call reference

System call numbers are listed in `include/menios/syscall.h`.  They currently
mirror Linux values for the overlapping subset but that is not a compatibility
promise.  Below is a summary of the calls that ship in meniOS v0.1.0.

### File descriptor I/O

- **`SYS_READ` (0)** — `ssize_t read(int fd, void *buf, size_t count);`
  Reads from an open file descriptor.  Returns the number of bytes read or
  `-EBADF`, `-EFAULT`, or storage-driver specific errors.
- **`SYS_WRITE` (1)** — `ssize_t write(int fd, const void *buf, size_t count);`
  Writes to an open descriptor.  Returns the number of bytes written or
  negative errno on failure.
- **`SYS_OPEN` (2)** — `int open(const char *path, int flags /*mode unused*/);`
  Opens a file relative to the caller's `cwd`.  `O_CLOEXEC` is honoured at file
  installation; the mode parameter is currently ignored.  Returns a descriptor
  number.
- **`SYS_CLOSE` (3)** — `int close(int fd);`
  Releases the descriptor even if it reports a pending storage error.
- **`SYS_SHM_OPEN` (155)** takes a name, open flags and creation mode and returns a close-on-exec descriptor. **`SYS_SHM_UNLINK` (156)** removes the name. `SYS_FTRUNCATE` sets the object's size and `SYS_MMAP` with `MAP_SHARED` maps its data pages. [Object lifetime and limits](../design/shared_memory.md)
- **`SYS_TRUNCATE` (153)** and **`SYS_FTRUNCATE` (154)** resize an ext2 regular file by path or writable descriptor. The SDK takes an `off_t` length. Negative lengths return `EINVAL` and sizes beyond the filesystem limit return `EFBIG`.
- **`SYS_FSYNC` (152)** — `int fsync(int fd)`
  Synchronizes an open ext2 regular file or directory. The SDK returns zero on success or -1 and sets errno. Invalid descriptors produce `EBADF`, unsupported file types produce `EINVAL`, and a failed device write or flush produces `EIO`.
- **`SYS_LSEEK` (8)** — `off_t lseek(int fd, int64_t offset, int whence);`
  Adjusts the file position.
- **`SYS_DUP` (32)** / **`SYS_DUP2` (33)** — `int dup(int oldfd);`,
  `int dup2(int oldfd, int newfd);`
  Duplicate file descriptors.  `dup2` will overwrite the target descriptor.
- **`SYS_PIPE` (22)** — `int pipe(int fds[2]);`
  Creates a unidirectional pipe.  On success `fds[0]` is readable and `fds[1]`
  is writable.
- **`SYS_FCNTL` (72)** — `int fcntl(int fd, int cmd, unsigned long arg);`
  Currently supports `F_GETFD` and `F_SETFD` for the `FD_CLOEXEC` flag.
- **`SYS_IOCTL` (73)** — `int ioctl(int fd, unsigned long request, void *argp);`
  Forwards to the underlying driver.  Only the device filesystem exposes
  handlers today; unsupported requests return `-ENOTTY` or driver-specific
  errors.

  On `/dev/fb0`, `MENIOS_FB_IOCTL_GET_INFO` copies the current geometry to a
  writable `menios_fb_info_t` and returns `ENODEV` when no display is available.
  `MENIOS_FB_IOCTL_SET_MODE` reads its request. For
  `MENIOS_FB_IOCTL_ENUM_MODES`, the request must be readable and writable, and
  the portion of the mode array used for output must be writable. With
  `capacity = 0`, callers may pass a null array to query the count. On success,
  `written` reports the total available even when the array is smaller.
  An output range lacking write permission returns `EFAULT`. The host ioctl
  tests exercise these permissions. `make check-vm` queries geometry, counts
  modes and reads the first mode through a guest descriptor.

### Memory management

- **`SYS_MMAP` (9)** —
  `void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);`
  Anonymous private mappings reserve guarded virtual ranges and allocate zeroed
  pages on first access. Regular files support `MAP_PRIVATE` snapshots on ext2, FAT32
  and tmpfs; the descriptor offset is preserved and private writes are not saved
  to disk. Existing `MAP_SHARED` device mappings use their driver callback.
  `MAP_FIXED`, shared regular-file mappings, and pages wholly beyond EOF remain
  unsupported. See [Per-Process Virtual Memory](per_process_vm.md).
- **`SYS_MUNMAP` (11)** — `int munmap(void *addr, size_t length);`
  Unmaps a whole region previously returned by `mmap`, including its guard
  reservation. Only committed frames are released; partial unmap is unsupported.
- **`SYS_SHMGET` (74)** / **`SYS_SHMAT` (75)** / **`SYS_SHMDT` (76)** /
  **`SYS_SHMCTL` (77)** — System V shared memory primitives.  `SHM_REMAP` is
  rejected, and only `IPC_RMID`/`IPC_STAT` are implemented in `shmctl`.

**Note on heap allocation**: POSIX `brk()`/`sbrk()` are provided by libc
(`src/libc/brk.c`) as a compatibility shim backed by `mmap(MAP_ANONYMOUS)`.
There are no `SYS_BRK` or `SYS_SBRK` syscalls; the shim maintains a locked
arena entirely in userspace.

### Process management

- **`SYS_FORK` (57)** — `pid_t fork(void);`
  Parent receives the child's PID, the child sees zero, and failures return
  `-ENOMEM` or another negative errno.
- **`SYS_EXECVE` (59)** — `int execve(const char *path, char *const argv[], char *const envp[]);`
  Replaces the current image. Path resolution honours the caller's `cwd`.
  The executable file may be up to 32 MiB (33,554,432 bytes). The kernel checks
  the reported file size before allocating an image buffer or reading file
  contents. An oversized file returns `EFBIG`. Reads are bounded by that size.
  A premature EOF or extra data detected at the end discards the image.
  The ELF loader validates the complete image before replacing the process.
  Heap, BSS, stack and mappings have their own address-space constraints.
  [Per-process memory layout](per_process_vm.md#address-windows)
- **`SYS_EXIT` (60)** — `void _exit(int status);`
  Terminates the calling process.  Does not return.
- **`SYS_WAITPID` (61)** — `pid_t waitpid(pid_t pid, int *status, int options);`
  Supports `WNOHANG`.  On success writes a status code that follows traditional
  POSIX `waitpid` encoding.
- **`SYS_PROC_KILL` (64)** — `int proc_kill(pid_t pid, int status);`
  Forcefully transitions the target process to zombie state and records the
  provided status code.  Used by init's supervision loop.
- **`SYS_PROC_LIST` (65)** — `ssize_t proc_list(char *buffer, size_t capacity);`
  Writes a newline-delimited snapshot of active processes beginning with the
  header `PID STATE NAME`.  Requires enough capacity to include a trailing NUL.
- **`SYS_YIELD` (24)** — `int sched_yield(void);`
  Marks the current thread ready and switches to the scheduler.  Always returns
  zero after rescheduling.
- **`SYS_SLEEP` (35)** — `int usleep(uint64_t usec);`
  Parks the caller for at least the requested microseconds (rounded up to the
  scheduler tick).  Always returns zero and is not interruptible by signals.
- **`SYS_NANOSLEEP` (83)** —
  `int nanosleep(const struct timespec *req, struct timespec *rem);`
  Suspends the caller for the requested duration with microsecond resolution.
  Returns zero on success.  If interrupted by a signal, writes the remaining
  time to `rem` (when non-NULL) and returns `-EINTR`.

### Signals

- **`SYS_KILL` (66)** — `int kill(pid_t pid, int signo);`
  Delivers a signal to another process.  The kernel validates the signal number
  and process state.
- **`SYS_SIGACTION` (67)** — `int sigaction(int signo, const struct sigaction *act, struct sigaction *oldact);`
  Handlers run on the user stack. The kernel leaves the 128 bytes immediately
  below the interrupted `rsp` untouched. At handler entry, `rsp + 8` is aligned
  to 16 bytes. Returning from the handler pops the libc restorer address and
  leaves `rsp` pointing at the saved signal frame. With `SA_SIGINFO`, the second
  argument points to a separate `siginfo_t` above the saved frame and the third
  points to the saved frame. `sigreturn` restores the interrupted stack pointer.
  [Stack layout](../diagrams/signal_stack_frame.png) · [AMD64 System V ABI, §3.2.2](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/low-level-sys-info.tex)

  Frame version 1 appends x87 environment, occupied 80-bit registers, MXCSR
  and XMM0–15 after the original context and mask. Each delivery snapshots
  the recipient's state, including nested delivery and a ready thread being
  selected by the scheduler. The restorer still passes the original frame
  pointer. The kernel copies the extension first, validates MXCSR against the
  processor's supported mask and restores from aligned kernel storage.
  Version zero supports the original GPR-only frame. Guest tests keep FP
  values live across ordinary and SA_SIGINFO handlers, nested timer delivery
  and signals from another pthread.

  The handler starts with the interrupted thread's mask plus `sa_mask`. The
  kernel also blocks the delivered signal until the handler returns. With
  `SA_NODEFER`, that signal can enter the handler again unless it is explicitly
  in `sa_mask`. `SIGKILL` and `SIGSTOP` remain unblockable. Each nested delivery
  saves its own return mask. [Signal action flags](https://man7.org/linux/man-pages/man2/sigaction.2.html)

  `make test` checks both layouts at every stack alignment modulo 16.
  `make check-vm` fills all 128 bytes in a leaf function and checks them after
  delivery and return for both handler types.
- **`SYS_SIGPROCMASK` (68)** — `int sigprocmask(int how, const sigset_t *set, sigset_t *oldset);`
  Adjusts or queries the calling thread's signal mask.
- **`SYS_SIGSUSPEND` (98)** — `int sigsuspend(const sigset_t *mask);`
  Temporarily replaces the calling thread's mask while waiting. A handler
  entered from `sigsuspend`, `ppoll` or `pselect` uses the temporary mask as
  its base when one was supplied. On handler return, the thread recovers its
  pre-wait mask. An interrupted `sigsuspend` returns `-1` with `errno = EINTR`.
  `make check-vm` verifies ordinary and nested delivery, an already pending
  signal, and a timer signal during suspension.

### Filesystem utilities

- **`SYS_LISTDIR` (62)** —
  `ssize_t listdir(const char *path, char *buffer, size_t size);`
  Enumerates directory entries into a newline-delimited string.  If `buffer` is
  `NULL` or `size` is zero the call returns the number of bytes that would have
  been written.
- **`SYS_CHDIR` (78)** — `int chdir(const char *path);`
  Updates the process working directory.
- **`SYS_GETCWD` (79)** — `char *getcwd(char *buf, size_t size);`
  Copies the current working directory into user memory.  The return value is
  the provided buffer pointer on success.
- **`SYS_STAT` (99)** — `int stat(const char *path, struct stat *buf);`
  Follows symbolic links and returns the target metadata. Ext2 supplies inode
  metadata. FAT32 derives metadata from directory entries.
- **`SYS_FSTAT` (100)** — `int fstat(int fd, struct stat *buf);`
  Retrieves metadata for an open descriptor. On ext2 this includes an inode
  whose last name was removed while the file was open.
- **`SYS_LSTAT` (101)** — `int lstat(const char *path, struct stat *buf);`
  Returns metadata for the final symbolic link itself when the path names one.
- **`SYS_CHMOD` (102)** — `int chmod(const char *path, mode_t mode);`
  Ext2 stores Unix mode bits on disk. Tmpfs stores them in memory. FAT32 maps
  write permission to its read-only attribute.
- **`SYS_FCHMOD` (103)** — `int fchmod(int fd, mode_t mode);`
  Updates permissions on an open file descriptor.  Behaves like `SYS_CHMOD`
  but operates on an already opened handle.
- **`SYS_UTIME` (104)** — `int utime(const char *path, const struct utimbuf *times);`
  Sets the access and modification timestamps for the provided path.  Passing
  `NULL` updates both to the current realtime clock.  Supported on tmpfs; other
  filesystems currently respond `-ENOSYS`.
- **`SYS_SHUTDOWN` (105)** — `int shutdown(void);`
  Initiates an orderly shutdown by flushing the block cache, dismantling VFS
  mounts, and issuing an ACPI S5 power-off request.  Returns zero on success
  (the system should power down before returning) or `-EIO` if ACPI reports a
  failure.

### Terminal helpers

- **`SYS_STDIN_POLL` (63)** — `int stdin_poll(void);`
  Non-blocking read from the kernel's keyboard buffer.  Returns the next byte
  (0–255) or `-EAGAIN` if no input is waiting.  Used by `mosh`'s interactive
  loop.

### Time and date

- **`SYS_TIME` (81)** — `time_t time(time_t *tloc);`
  Returns the current time as seconds since the Unix epoch (January 1, 1970).
  If `tloc` is non-NULL and accessible, the time is also stored at that address.
  Returns the time value or `-EFAULT` if `tloc` is invalid.
- **`SYS_GETTIMEOFDAY` (82)** — `int gettimeofday(struct timeval *tv, struct timezone *tz);`
  Retrieves the current time with microsecond precision.  The `tv` parameter
  receives seconds and microseconds since the Unix epoch.  The `tz` parameter
  is ignored (for POSIX compatibility).  Returns zero on success or `-EFAULT`
  if `tv` is NULL or inaccessible.
- **`SYS_CLOCK_GETTIME` (84)** —
  `int clock_gettime(clockid_t clk_id, struct timespec *tp);`
  Supports `CLOCK_REALTIME` (wall clock with microsecond resolution and
  adjustable via `clock_settime`) and `CLOCK_MONOTONIC` (time since boot).
  Returns zero on success or `-EINVAL` for unsupported clocks.
- **`SYS_CLOCK_SETTIME` (85)** —
  `int clock_settime(clockid_t clk_id, const struct timespec *tp);`
  Currently allows adjusting `CLOCK_REALTIME`.  Other clocks return `-EINVAL`.
- **`SYS_CLOCK_GETRES` (86)** —
  `int clock_getres(clockid_t clk_id, struct timespec *res);`
  Reports the kernel's nominal resolution (microsecond granularity) for
  `CLOCK_REALTIME` and `CLOCK_MONOTONIC`.
- **`SYS_SETITIMER` (87)** —
  `int setitimer(int which, const struct itimerval *new_value,
  struct itimerval *old_value);`
  Currently supports `ITIMER_REAL` (delivers `SIGALRM`). Interval timers are
  maintained with microsecond granularity.
- **`SYS_GETITIMER` (88)** —
  `int getitimer(int which, struct itimerval *curr_value);`
  Reports the pending expiration and interval for supported timers.
- **`SYS_MPROTECT` (10)** — `int mprotect(void *address, size_t length, int prot);`
  Changes a page-aligned range inside one private mmap reservation. See
  [per-process VM](per_process_vm.md) for access modes and errors.

- **`SYS_GETPAGESIZE` (80)** — `int getpagesize(void);`
  Returns the system page size (typically 4096 bytes).  Used by the userland
  allocator and other memory management utilities.

### IPC status

Pipes, signals, POSIX and System V shared memory, Unix sockets and IPv4 UDP/TCP sockets are available. Socket
syscalls 107–119 cover creation, addressing, connection/listener lifecycle,
shutdown, options and datagram/scatter-gather I/O; `SYS_GETSOCKOPT` retains
number 69. Socket descriptors also support `read`, `write`, `dup`, `close` and
fork/exec lifetime rules. Socket shutdown (112) is distinct from system power-off
(105). See [network architecture](network.md) for byte order, supported flags,
blocking/nonblocking behavior, deadlines and resource bounds.

DNS resolution is a libc service (`getaddrinfo`/`getnameinfo` in `<netdb.h>`)
using UDP/TCP sockets and effective settings from `/dev/netctl`; there is no DNS
syscall. Unix endpoints share the socket syscall numbers and accept ancillary file descriptors and credentials.

`SYS_STDIN_POLL` and console reads honor the process input reservation exposed
by `MENIOS_TTY_CLAIM`/`MENIOS_TTY_RELEASE` through ioctl. This lets `moe` receive
control keys without Mosh consuming them. Stop, exec and exit release ownership;
see [file descriptors](file_descriptors.md#console-input-ownership).

## Example: making a six-argument call

```c
#include <menios/syscall.h>

void *anon_page(void) {
  register long rax asm("rax") = SYS_MMAP;
  register long rdi asm("rdi") = 0;                     // hint address
  register long rsi asm("rsi") = 4096;                  // length
  register long rdx asm("rdx") = PROT_READ | PROT_WRITE;
  register long r10 asm("r10") = MAP_PRIVATE | MAP_ANONYMOUS;
  register long r8  asm("r8")  = -1;                    // fd (ignored)
  register long r9  asm("r9")  = 0;                     // offset

  asm volatile("syscall"
               : "+a"(rax)
               : "D"(rdi), "S"(rsi), "d"(rdx), "r"(r10), "r"(r8), "r"(r9)
               : "rcx", "r11", "memory");

  if(rax < 0) {
    // errno style handling here
    return (void*)-1;
  }
  return (void*)rax;
}
```

## Implementation details

### File metadata (stat family)

The stat family exposes VFS metadata through `struct stat`. Path lookups use
`vfs_path_info()`. Open descriptors can report metadata through their driver's
stat callback. FAT32 derives size, attributes and timestamps from directory
entries. Tmpfs, devfs and procfs also implement stat for their own objects.

`chmod`, `fchmod` and `utime` have kernel syscall handlers. The underlying
filesystem determines which metadata can be changed. The libc wrappers for
`stat`, `lstat` and `fstat` are in `src/libc/stat.c`. The SDK's `pathconf`
covers path length, name length, link count, pipe buffer size and truncation
and ownership restrictions. See the [filesystem architecture](filesystem.md).

## Compatibility notes

- The ABI intentionally mimics Linux where practical, but only the calls listed
  above are guaranteed to exist.  Expect differences in flag handling and error
  coverage.
- **Implementation status**: The `syscall` instruction is fully implemented with
  proper 64-bit return value handling (#221, #274 complete).
- Be conservative with path lengths and buffer sizes.  Exceeding the documented
  limits results in `-ENAMETOOLONG`, `-EFAULT`, or `-ERANGE`.

This document will evolve as the GCC milestone lands and new system calls are
added.

## Signal dispositions across exec

A successful `proc_exec_image()` resets caught signal actions to `SIG_DFL` and
clears their obsolete handler/restorer metadata. Ignored dispositions, blocked
signals and pending signals survive exec. Fork still inherits dispositions;
failed exec attempts do not call the reset helper. This prevents Ctrl+C/Ctrl+Z
from jumping to Mosh handler addresses inside a newly executed program (#429).

SIGCONT resumes a stopped process when the signal is generated, including when
blocked or ignored. Its handler delivery can remain pending. Stop and continue
signals discard the opposite pending action so resumption cannot immediately
reapply an obsolete stop.

On x86-64, signal return validates the saved instruction and stack pointers
against the user address range before restoring the signal mask. The kernel
supplies the user code and data selectors, enables interrupts, and restores
the arithmetic flags and direction flag from the saved context.

## Descriptor readiness

`SYS_POLL` (120) takes a pollfd array in RDI, its entry count in RSI and an int
timeout in milliseconds in RDX. The result is a ready-entry count, zero for
timeout or negative errno. See [poll readiness](poll.md) for the public ABI,
supported descriptor types, bounds and lifetime rules.

## Userspace thread ABI

Syscalls 121 through 132 manage tasks in the calling process. Creation takes
the userspace trampoline, start routine, argument, stack size and detached
flag in RDI, RSI, RDX, R10 and R8. The kernel supplies the stack and enters
the trampoline with the start routine and its argument. A positive return to
the creator is the new TID. Join takes a TID and an optional result pointer.
Exit passes the full pointer-sized result. Detach and directed signals resolve
TIDs only in the caller's thread group.

The runtime registers its context pointer and cancellation trampoline on
startup. Cancellation requests are held in the kernel until enabled and
eligible for delivery. A blocked syscall unwinds before the kernel redirects
execution to the trampoline. Userspace never accesses the kernel task structure.

## Random bytes

`SYS_GETRANDOM` (145) takes the destination in RDI, byte count in RSI and flags
in RDX. The result is a byte count of up to 256 or a negative errno. The SDK
exports `getrandom()` and `GRND_NONBLOCK` in `<sys/random.h>`. Initialization,
short reads and errors follow the [kernel randomness contract](random.md).

### SYS_MAP_IMAGE (157)

Arguments are a readable executable file descriptor, exact base hint (zero
for automatic placement), span, alignment, user segment array and count.
Returns the selected address or a negative errno. The public SDK wrapper is
`menios_map_image`. See [private image reservations](per_process_vm.md#private-image-reservations).
