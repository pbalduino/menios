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
and interruption of an interruptible wait (`-EINTR`). Masking the internal
spinlock does not make the blocking mutex suitable for IRQ handlers.

A timed mutex wait can return after its deadline while the caller waits for
CPU time. Callers with a fixed processing budget must account for dispatch
latency after expiry. Further tuning of the 2–3 ms return target for a 2 ms
wait is deferred until physical x86 measurements are available.
[Timing decision and hardware validation](timing.md#decision-on-timing-under-qemu).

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


### Kernel mutexes across CPUs

AP kernel threads hand their own stack to the BSP for mutex operations. A
dispatcher publishes a saved stack under the service queue lock and sends a
reschedule IPI. The BSP performs the owner check, registers an interruptible
or timed wait, and updates the donation graph. It sends the task back to its
AP runqueue only after switching off that stack. The mutex owner retains its
task identity across both handoffs. A try operation checks the mutex once in
the service context. Wait timeouts include transfer to the BSP.

The donation graph contains BSP tasks and AP kernel threads that have entered
mutex service. The BSP recomputes effective priorities across the full chain.
It updates a remote runnable owner's queue under its AP queue lock and kicks
the CPU to reconsider the boosted owner. Unlock, interruption and expiry
withdraw the corresponding donation. The service queue lock is released
before scheduling. No mutex spinlock crosses a stack switch. AP threads must
release their locks before exiting. Condition-variable and semaphore wait
queues continue to require BSP task context.

Build with `make TIMER_SELFTEST=1 build` and run
`python3 scripts/qemu_smp_validation.py --calls --cpus 2 4 8 16`. A low-priority
AP owner competes with a higher-priority CPU-bound task. The low owner runs
again when a waiter on a second mutex donates through the middle owner.
Handoff, SIGTERM and expiry check the return value, final ownership, waiter
counts and priority withdrawal. With four vCPUs the low, middle and high tasks
run on CPUs 1, 0 and 2. The boundary test times a second AP waiter as the BSP
owner releases its mutex before, at, and after the 2 ms deadline.

| vCPUs | Five boundary waits in µs, with return codes |
| --- | --- |
| 2 | 184 (0), 1940 (0), 2062 (-110), 2128 (-110), 2132 (-110) |
| 4 | 185 (0), 1932 (0), 2068 (-110), 2131 (-110), 2130 (-110) |
| 8 | 178 (0), 1942 (0), 2061 (-110), 2131 (-110), 2129 (-110) |
| 16 | 214 (0), 1953 (0), 2064 (-110), 2137 (-110), 2132 (-110) |

For the separate 2–3 ms return-time criterion, run
`python3 scripts/qemu_timer_validation.py`. QEMU 11.1.4 used q35, 512 MiB
and one vCPU. The HPET configuration used a LAPIC interrupt. The PIT
calibration configuration used the LAPIC clock with PIT interrupts.
All forty calls returned ETIMEDOUT.

| Reference | Clock | CPU load | Five waits (µs) | Within 2–3 ms |
| --- | --- | --- | --- | --- |
| HPET | host | idle | 3309, 3407, 2439, 3221, 3349 | 1/5 |
| HPET | host | loaded | 3368, 2379, 3238, 3250, 3269 | 1/5 |
| HPET | icount | idle | 2040, 2040, 2040, 2039, 2039 | 5/5 |
| HPET | icount | loaded | 2082, 2041, 2042, 2082, 2041 | 5/5 |
| PIT | host | idle | 3660, 3418, 3337, 3436, 3181 | 0/5 |
| PIT | host | loaded | 2270, 2427, 3235, 3959, 3687 | 2/5 |
| PIT | icount | idle | 2043, 2045, 2044, 2045, 2044 | 5/5 |
| PIT | icount | loaded | 2090, 2047, 2047, 2090, 2045 | 5/5 |

The strict timeout criterion remains open for host-paced execution.

### Strict SMP timeout validation

Build with `make TIMER_SELFTEST=1 build vm-check-payload` and run
`python3 -B scripts/qemu_smp_validation.py --mutex-timing --users --cpus 2 4 8 16`.
The owner releases the mutex before, at and after the deadline. The runner
checks all five guest results, requires both handoff and expiry, and checks
each expired wait against the inclusive 2,000,000–3,000,000 ns interval
using elapsed time on the waiting AP. A successful handoff can return early.

| vCPUs | Five waits in µs (return code) |
| --- | --- |
| 2 | 202.959 (0), 1939.612 (0), 2040.591 (-110), 2128.574 (-110), 2128.574 (-110) |
| 4 | 244.926 (0), 1933.419 (0), 2049.385 (-110), 2131.360 (-110), 2130.360 (-110) |
| 8 | 180.837 (0), 1937.256 (0), 2057.148 (-110), 2126.086 (-110), 2131.082 (-110) |
| 16 | 222.955 (0), 1937.612 (0), 2043.591 (-110), 2127.574 (-110), 2132.573 (-110) |

Each guest also passed the transitive inversion, signal and expiry probes.
The host-paced single-vCPU timing criterion remains tracked separately.
[BSP control and traced waits](timing.md#dispatch-and-mutex-return-latency).
