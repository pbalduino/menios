# System V shared memory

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
