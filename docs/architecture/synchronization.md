# Synchronization Primitives

meniOS provides several synchronization building blocks inside the kernel. They
cover both busy-waiting primitives that are useful in low level contexts as well
as blocking primitives that integrate with the scheduler.

## Spinlocks

Spinlocks are used in short critical sections where sleeping is not permitted,
for instance while manipulating interrupt controller state or per-CPU data. The
implementation lives in `include/kernel/spinlock.h` and simply loops with pause
instructions until the lock becomes available. A plain spinlock does not mask
interrupts. When the same lock is used from an IRQ, thread-side callers must
also disable interrupts while holding it; otherwise an interrupt can spin on a
lock held by the code it interrupted. Use the IRQ-save helpers or an explicit
`interrupts_save_disable()` / `interrupts_restore()` pair.

## Mutexes

`kmutex_t` offers a blocking mutual exclusion primitive. If the lock is not
available, `kmutex_lock()` parks the current process and the scheduler will wake
it up when the mutex is released. This keeps the system from busy looping while
waiting for longer operations to finish. Internal spinlock operations and wait
registration mask timer preemption. Unlock delegates the ready-state transition
and queue insertion to `proc_mark_ready()`; it does not assign `READY` first.

Mutex operations require thread context. `kmutex_lock()` returns zero on success
and a negative errno on failure, including recursive acquisition (`-EDEADLK`)
and failure to allocate a contended wait node (`-ENOMEM`). Masking the internal
spinlock does not make the blocking mutex suitable for IRQ handlers.

## Condition Variables

Condition variables (`kcondvar_t`) allow threads to wait until another party
signals that a predicate changed. Callers hold an associated mutex, drop it
inside `kcondvar_wait()`, and resume once `kcondvar_signal()` or
`kcondvar_broadcast()` fires. Registration, publishing `WAITING`, releasing the
predicate mutex and requesting a yield happen before preemption is restored.
Notifications during that handoff are retained.

Wait nodes live on the blocked caller's stack, so condition registration needs
no heap allocation. Signal/broadcast dequeue before waking; unrelated wakeups
unlink the node before return. A valid wait returns with the mutex reacquired.
Callers must recheck their predicate in a loop because wakeups can be spurious.
The caller must be a current process that owns the supplied mutex.

## Semaphores

`ksem_t` is a counting semaphore built on top of a mutex and condition
variable. Key operations include:

- `ksem_initialize()` – set the initial counter value.
- `ksem_wait()` – decrement the counter, sleeping while it is zero.
- `ksem_trywait()` – decrement only if the counter is positive.
- `ksem_post()` – increment the counter and wake a waiter.

Semaphores make it easy to model producer/consumer queues and fixed pools of
resources without reinventing the blocking logic each time. Wait/post operations
take the internal mutex, including `ksem_trywait()` and `ksem_post()`, so they require
thread context. `trywait` skips waiting for a token but may wait for that mutex.
IRQ producers use the dedicated [workqueue submission path](hardware.md#acpi-runtime-integration).

## Read-Write Locks

`krwlock_t` provides shared (reader) and exclusive (writer) access guards. The
implementation prioritises writers to avoid starving threads waiting for
exclusive access.

- `krwlock_rdlock()` / `krwlock_rdunlock()` – acquire and release shared access;
  multiple readers may hold the lock simultaneously.
- `krwlock_wrlock()` / `krwlock_wrunlock()` – acquire and release exclusive
  access; writers wait until all readers exit and no writer is active.
- `krwlock_tryrdlock()` and `krwlock_trywrlock()` – non-blocking attempts that
  report whether the lock could be acquired immediately.

Read-write locks are a good fit for data structures that see frequent reads and
infrequent writes, minimising contention while still permitting safe
modification.

## Validation

`make test-scheduler` exercises the real scheduler and blocking primitives:
contended mutex handoffs, duplicate/terminated wakeups, signal and broadcast,
spurious-wake cleanup, and semaphore/cache progress under allocation failure.
`make test-workqueue` checks the separate IRQ-safe submission contract.
Native shell and SCI checks are described in [shell validation](../shell_validation.md).
These guarantees apply to the current scheduler; SMP synchronization remains
separate work.
