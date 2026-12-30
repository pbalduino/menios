# Shared memory

## POSIX objects

Include `<sys/mman.h>` and `<fcntl.h>`. Create an object with
`shm_open("/name", O_CREAT | O_EXCL | O_RDWR, 0600)`, size it with
`ftruncate` and map it with `mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset)`.
Offsets are page-aligned. Each name is one component after the leading slash
and fits in 256 bytes including the slash and terminating NUL. New objects
have length zero and each new descriptor has `FD_CLOEXEC` set.

Opening the name again or receiving its descriptor through `SCM_RIGHTS` gives
access to the same pages. An `O_RDONLY` descriptor permits read-only mappings.
Mappings survive `close` and `fork`. Removing a name with `shm_unlink` lets a
client immediately create a new object at that name. The old pages remain live
through open descriptors and mappings. Exec and process exit release mappings.

Each POSIX object owns a vector of individually allocated physical frames.
A mapping installs those frames at consecutive virtual addresses and retains
the vector plus its page-aligned byte offset. A fork installs the same slice
with the original permissions. Every shared view is non-executable. Exact-view
unmap detaches its PTEs before dropping the reference. The last owner frees
each frame once.

An unmapped resize reuses the common prefix of frames. It prepares replacement
metadata and allocates and zeroes any extra frames before transferring ownership.
If allocation fails, the old size and contents survive. The kernel clears the
tail of the last retained page on a partial-page boundary, including bytes
written through mapping padding. Shrinking to zero releases the vector. Changing
the size while any mapping exists returns `EBUSY`. Allocate a second object
to resize a live window, hand its descriptor to the compositor and retire
the old mapping after the compositor acknowledges the switch. Unmap a whole
view with its original address and length. The SDK accepts readable or
read/write data mappings. System V segments supply the process-shared futex
keys used by pthread synchronization.

The host VM suite forces alternating occupied and free frames, injects allocation
and page-table failures, and checks read-only and writable subviews across fork.
Two 1920 × 1080 buffers at four bytes per pixel occupy 4,050 frames of 4 KiB.
The guest sends replacement surfaces with `SCM_RIGHTS` after unlink, checks both
ends of every page and samples free pages after process teardown. It also checks
that exec releases the old image's mapping. The guest alternates 16-page runs
with one-page allocations, frees the runs and keeps the intervening allocations
live while replacing surfaces. In a QEMU run, the two buffers and mapping overhead
used 4,064 additional pages at the sampled peak. The slowest measured allocation
in the first cycle took 8 ms. After warm-up, three cycles each returned to
519,085 free pages. The guest checks for a loss of free pages between cycles.
Other boot jobs can return pages to the global counter. The fragmented host
fixture requires exact allocation/free equality. Timing depends on guest load.

Run `make test-vm-region`. Build with `make build ipc-check-payload` and run
`python3 scripts/qemu_iso_validation.py --ipc`.

## System V segments

The SDK exports `shmget`, `shmat`, `shmdt` and `shmctl` in `<sys/shm.h>`.
A segment owns page frames and has a stable ID. The kernel manager indexes
live segments in a mutex-protected list. Each process group tracks its own
attachment addresses, lengths and flags.

A fork inherits attachments at the same virtual addresses. Exec and address
space teardown detach them. `IPC_STAT` reports segment metadata and
`IPC_RMID` marks a segment for removal. Existing attachments keep their
frames until detached. A shared futex identifies a word by segment ID and
offset, so processes can synchronize across different attachment addresses.
See the [futex ABI](../userspace/pthreads.md#kernel-synchronization-abi).

The host suites in `test/test_shm_manager.c`, `test/test_syscall_shm.c` and
`test/test_shm_cleanup.c` exercise allocation, syscall behavior and teardown.
The guest SDK suite exercises mapping replacement and process-shared mutexes.

### 1. Parent/Child Message Ring

```c
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  volatile int write_index;
  char payload[4][64];
} ring_buffer_t;

int main(void) {
  int shmid = shmget(IPC_PRIVATE, sizeof(ring_buffer_t), IPC_CREAT | 0600);
  if(shmid < 0) {
    perror("shmget");
    return 1;
  }

  ring_buffer_t* ring = shmat(shmid, NULL, 0);
  if(ring == (void*)-1) {
    perror("shmat");
    return 1;
  }
  memset(ring, 0, sizeof(*ring));

  pid_t child = fork();
  if(child == 0) {
    for(int i = 0; i < 4; ++i) {
      while(__atomic_load_n(&ring->write_index, __ATOMIC_ACQUIRE) <= i) { /* busy wait */ }
      printf("child saw: %s\n", ring->payload[i]);
    }
    _exit(0);
  }

  const char* messages[] = {"hello", "shared", "memory", "world"};
  for(int i = 0; i < 4; ++i) {
    strcpy(ring->payload[i], messages[i]);
    __atomic_store_n(&ring->write_index, i + 1, __ATOMIC_RELEASE);
  }

  waitpid(child, NULL, 0);
  shmdt(ring);
  shmctl(shmid, IPC_RMID, NULL);
  return 0;
}
```
