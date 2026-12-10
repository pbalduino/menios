# Writing multithreaded programs for Menios

Build with the SDK compiler and include `<pthread.h>`. The default stack is
1 MiB. Worker return values and pthread errors are independent of `errno`.

```c
#include <pthread.h>
#include <stdlib.h>

static void* increment(void* arg) {
  ++*(int*)arg;
  return arg;
}

int main(void) {
  int value = 0;
  pthread_t thread;
  if(pthread_create(&thread, NULL, increment, &value)) { return EXIT_FAILURE; }
  void* result;
  if(pthread_join(thread, &result)) { return EXIT_FAILURE; }
  return result == &value && value == 1 ? EXIT_SUCCESS : EXIT_FAILURE;
}
```

## Shared libc state

- Each thread has its own `errno`, `strtok` cursor and buffers for `gmtime`,
  `localtime`, `ctime` and `asctime`. The corresponding reentrant functions
  accept caller-owned storage. `strerror_r` uses the POSIX integer return value.
- Stream operations serialize access to each `FILE`. Use `flockfile` and
  `funlockfile` to group several calls on one stream. Locks are recursive.
  `ftrylockfile` returns zero when it acquires the stream. Coordinate closing
  a stream with its users.
- `getenv` returns a thread-owned copy. A subsequent successful `getenv` in
  the same thread can overwrite the copy. `setenv`, `putenv`, `unsetenv`
  and `clearenv` serialize updates. Direct access to `environ` and edits to
  strings supplied to `putenv` require application synchronization.
- `newlocale`, `duplocale`, `uselocale` and `freelocale` support the SDK's
  C/POSIX locale. A newly created thread starts in the global locale.
  Time conversions read the current TZ setting into caller-local storage.
- The heap is shared. A thread may free or reallocate a block allocated by
  another thread once the application has handed over ownership. The allocator
  and program-break implementation serialize metadata updates.
- `rand` and `srand` share an atomic sequence. `rand_r` advances the caller's
  seed. The SDK uses the compiler's C11 `<stdatomic.h>`.
- DNS queries can run concurrently. Resolver configuration, cache reads and
  cache updates use one lock. A query that finishes after a flush or server
  change cannot repopulate the new cache with its old result.

## ISO C threads and thread-local objects

The SDK's `<threads.h>` provides thread creation and join, once-only
initialization, mutexes, condition variables and thread-specific keys. Mutex
contention and condition waits yield to the scheduler. Timed operations take
absolute UTC deadlines.

The static SDK linker emits the x86-64 TLS initialization image. The runtime
copies initialized `_Thread_local` objects, clears zero-initialized objects
and respects their alignment for each worker. The original thread has reserved
storage in the executable. Workers reserve additional space for TLS when
allocating their stacks.

The runtime registers the calling thread's control block before entering main
or a worker start routine. On x86-64 the scheduler restores its address in FS.
The guest validation runs two workers concurrently, checks distinct errno
addresses, verifies heap contents after realloc, and reads back every record
written to a shared stream. Run it with `make check-vm`.

## Kernel synchronization ABI

The Menios `SYS_FUTEX` syscall operates on an aligned 32-bit word. Its six
arguments are the word address, operation, value, timeout or requeue count,
destination address and comparison value. The operations are declared in
`<menios/futex.h>`. WAIT compares the value before sleeping and returns
`-EAGAIN` on mismatch. Timeouts are relative microseconds. WAKE returns
the number woken. REQUEUE and CMP_REQUEUE can move remaining waiters onto
a different word after waking the requested number. Repeat the application
predicate after every wake or interruption.

Private waits are keyed by address space and address. System V shared memory
waits use the segment ID and byte offset across different attachment addresses.
The scheduler tracks mutex ownership for robust recovery and priority donation.
Thread lifecycle and signal operations retain the Menios syscall numbers in
`<menios/syscall.h>`.

## POSIX synchronization

Mutexes, condition variables, barriers, reader/writer locks, spinlocks and
`pthread_once` are available through `<pthread.h>`. Timed waits take an
absolute `CLOCK_REALTIME` deadline. A timed barrier waiter withdraws from its
generation on timeout. One participant in each completed generation receives
`PTHREAD_BARRIER_SERIAL_THREAD`. A cancelled condition waiter reacquires its
mutex before application cleanup handlers run.

Use the process-shared attribute and place the entire object in a System V
shared segment when synchronizing across processes. A robust mutex returns
`EOWNERDEAD` with ownership transferred. Repair the protected state and call
`pthread_mutex_consistent` before unlocking. Unlocking without repair causes
subsequent lockers to receive `ENOTRECOVERABLE`. `PTHREAD_PRIO_INHERIT`
donates the waiter's scheduling priority along the chain of mutex owners.

Reader/writer locks permit recursive reads by default. Programs that never
take recursive read locks can select `PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP`
to queue new readers behind a waiting writer. Use spinlocks only for short
critical sections.
