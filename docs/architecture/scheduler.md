# Scheduler Architecture

The meniOS scheduler now preempts userland workloads using a multi-level
priority queue. Each runnable process carries a fixed quantum expressed in
microseconds; the timer interrupt decrements the current process' slice and
dispatches the next runnable task when the slice expires, the task blocks, or a
higher-priority task becomes ready.

## Run Queues & Sleep List

* Ready processes live in per-priority FIFO queues (idle → realtime). The
  scheduler always selects from the highest non-empty queue, providing
  priority-aware round-robin scheduling.
* Sleeping processes are kept in a time-ordered list keyed by wake-up deadline.
  On every tick, expired sleepers are moved back to their respective ready
  queues.
* Terminated processes are drained lazily when encountered, which triggers the
  existing stack and address-space teardown path.

## Orphan adoption and wait

PID 0 belongs to the bootstrap kernel task. PID 1 is reserved for user init
even when boot-time kernel threads start first. A process remains the parent
until its last thread exits. At that point its live and zombie children move
to init, retaining pending wait statuses. A successful wait consumes a zombie
once and releases its process slot, mappings and descriptors.

Init drains `waitpid(-1, ..., WNOHANG)` while supervising the shell and network
service. At boot it also starts crond if a system or root crontab exists. Adopted children need no service-specific restart action. The kernel
rejects external signals with default disposition sent to init and halts if init
itself exits.

## Time Slicing

* Default quanta: idle (1 ms), low (4 ms), normal (6 ms), high (8 ms), realtime
  (12 ms). `scheduler_set_quantum()` allows tuning per priority.
* Each process tracks `quantum_us`, `time_slice_remaining_us`, and
  `last_dispatch_us` for accounting. CPU time is accumulated in
  `exec_time`, while `dispatch_count` records how many times the process has run.

`/proc/loadavg` exports one-, five- and fifteen-minute averages. Every five seconds the scheduler samples runnable tasks and updates three fixed-point exponential averages. Sleeping tasks are excluded. `/bin/uptime` reads this snapshot. `/proc/processes` emits PID, parent PID, state, CPU seconds, allocated user-segment KiB and process name for each process leader. `ps -f` displays those fields in PID order.

## Priorities & Policies

* `proc_set_priority()` clamps and applies new priorities dynamically.
* Preemption occurs immediately if a higher-priority task enters the ready
  queues, ensuring latency-sensitive workloads (e.g., Doom) receive CPU quickly.

## Sleep & Yield Primitives

- New syscalls (`SYS_YIELD`, `SYS_SLEEP`, `SYS_NANOSLEEP`) expose cooperative
  hooks for userland. `SYS_SLEEP` accepts a microsecond duration, while
  `SYS_NANOSLEEP` mirrors POSIX semantics (with microsecond resolution and
  signal interruption support).
- Per-process interval timers (`setitimer` via `SYS_SETITIMER`) run off the
  scheduler tick; when `ITIMER_REAL` expires the kernel enqueues `SIGALRM` and
  optionally reloads the timer using the requested interval.
- Kernel threads use the same helpers; `ksleep()` now blocks via the scheduler
  rather than spinning on the TSC.
- Blocking mutexes and condition variables are wired into the scheduler via
  `proc_mark_ready`, so blocked tasks return to the ready queues when notified
  instead of busy-looping on spinlocks.

## Blocking Primitive Handoffs

`proc_mark_ready()` owns the state transition and ready-queue insertion; mutex
unlock must not preassign `READY`. Internal mutex spinlocks mask interrupts so
preemption cannot park a task while it still holds one.

Condition waits mask interrupts across waiter registration, publishing
`WAITING`, releasing the predicate mutex and requesting a yield. Their nodes
live on the blocked stack, so allocation failure cannot leave a retry loop
holding the predicate mutex. Notifications dequeue before waking; spurious
wakeups unlink the node before return. Every valid wait reacquires the mutex.
`make test-scheduler` covers these handoffs with the real scheduler, including
signal/broadcast, duplicate wakes and allocation failure.

## Kernel Interaction

* The kernel process acts as the idle task with the lowest priority and is never
  enqueued; it simply runs when no other ready task exists.
* Kernel-managed threads inherit normal priority by default but can be boosted
  if necessary.
* `kthread_join()` now blocks on a condition variable rather than polling,
  allowing callers to sleep while the worker thread runs and wake immediately
  on completion.

## Timer Acknowledgement and Stack Ownership

The timer handler sends its LAPIC EOI before invoking callbacks. A scheduling
callback can suspend the interrupt-handler stack until that process runs again;
deferring the EOI until callback return can leave vector 32 in service forever
while the workqueue waits for another scheduling tick (issue #428).

`context_switch()` saves and restores the SysV callee-saved registers: RBP, RBX,
and R12–R15. The initial switch frame reserves those six slots, a return address
and padding so `proc_first_entry()` enters C with RSP congruent to 8 modulo 16.
It continues on that stack without changing RSP inside a C function.

Kernel interrupt frames remain on their suspended kernel stacks. They must not
overwrite a process's saved user/syscall return frame, and condition-variable
waits must not change that frame's segment selectors. Selecting the currently
running process does not perform a stack switch. When a suspended
`proc_switch()` invocation resumes, it returns its own caller's interrupt frame.

Deferred teardown still runs after changing stacks/address spaces, including
the first entry into a new task. The context fixes preserve the resource-release
and interrupt-guard invariants covered by the scheduler cleanup tests.

The keyboard interrupt entry also preserves all general-purpose registers before
calling C and clears DF. Saving only RAX/RCX allowed keyboard input to corrupt
code interrupted while the scheduler and shell were running.

Host regression coverage includes timer EOI ordering, a real assembly stack
switch, initial stack alignment, self-selection, preservation of saved user
state, return-frame ownership, and keyboard interrupt register preservation.
Host tests do not replace a native boot test: verify the Mosh prompt, repeated commands and a pipeline in QEMU, and inspect
the LAPIC when diagnosing a stall. A second configured virtual CPU does not
imply that the kernel supports SMP.

## Statistics & Future Work

* Each user task accumulates CPU time, dispatches, system calls, user page
  faults and futex wait time. The debug syscall snapshots only tasks in the
  caller's process. A mutex or join that would close a wait cycle records the
  immediate owner and returns `EDEADLK`.
* Priority inheritance follows active futex owner edges. When a donation
  changes a ready task's effective priority, the scheduler moves it to the
  corresponding ready queue. Removing the edge restores the priorities still
  required by other waiters.
* Follow-up items include exposing scheduling configuration knobs to userspace
  and introducing deadline-aware policies.

## Demo Harness

The `user_demo_launch()` helper now spawns three user processes (low, normal,
and high priority) that repeatedly write to stdout, sleep for 200 ms, and issue
explicit yields. This provides an out-of-the-box way to observe preemption,
sleep/wake transitions, and priority ordering on the serial console.

## Userspace pthreads

The SDK exports the pthread functions in `<pthread.h>` and `libpthread.a`.
Each created thread uses one scheduler slot and has its own kernel stack,
user stack, TID, signal mask and pending signal set. The PID, working
directory, descriptor table, signal dispositions and VM belong to the process.
Stack size defaults to 1 MiB. The minimum is 16 KiB. `pthread_create`
returns `EAGAIN` if the kernel cannot reserve a task, stack or VM region.

A thread's return value is available to one joiner. Detaching releases the
join record when the thread finishes. Returning from a start routine runs
thread-specific destructors. Explicit exit and cancellation also unwind
registered cleanup handlers in reverse order. Deferred cancellation is
checked at cancellation points. Asynchronous cancellation redirects a user
return frame to the libc cleanup routine.

`make check-vm` runs the pthread lifecycle regression inside the guest.
`make test-scheduler` checks task-table capacity and process-scoped TID lookup.
User pthreads can run on APs. Exec on the BSP prepares the new image and
argument stack before asking sibling tasks to unwind. A worker that calls exec
becomes the new leader and preserves the process PID and parent/child links.

See the [userspace pthread guide](../userspace/pthreads.md) for the SDK API and libc guarantees.

## Kernel mutex turnstiles

A contended kernel mutex can use its existing per-lock queue as a turnstile.
The waiter owns a node on its suspended kernel stack, so acquiring the lock
needs no heap allocation. With the queue lock held and local interrupts masked,
publish the waiter's dependency on the owner, check for cycles and recompute
priority donations through the scheduler's existing wait graph.

On unlock, choose the highest **current effective** priority. Preserve arrival
order for ties. Transfer ownership before making the selected waiter runnable,
then redirect the remaining dependencies to the new owner. A timeout, signal
or withdrawal must unlink the node and withdraw its donation before its stack
can unwind. A spurious scheduler wake alone does not confer ownership.

This design applies to locks with one identifiable owner. Condition variables
and semaphores retain their predicate and counting semantics. The BSP owns the donation graph. A remote
owner changes priority under its AP queue lock and receives a reschedule IPI.
See [kernel mutexes across CPUs](synchronization.md#kernel-mutexes-across-cpus).

`kmutex_lock_timeout` takes relative milliseconds. A zero timeout still
tries an immediate acquisition. Timed waiters use the scheduler sleep queue.
`kmutex_lock_interruptible` and `kmutex_lock_timeout_interruptible` return
`-EINTR` for pending deliverable signals. A granted handoff wins the race
with a later interrupt. `kmutex_init_recursive` enables nested acquisition
by the owner; ordinary self-lock and wait cycles return `-EDEADLK`.
`kmutex_get_stats` snapshots queue depth, contention and time spent waiting.
Enable hold-time sampling with `kmutex_profile_hold_time` after initialization,
before sharing the lock. An uncontended acquire/release otherwise reads no clock.

Timeout expiry is checked by the scheduler on timer interrupts. A single-vCPU
QEMU probe during boot before LAPIC calibration requested a 2 ms mutex
wait five times. All returned ETIMEDOUT, after 171–226 ms measured from the
guest TSC. The [timing guide](timing.md) describes the calibrated timer and
the native regression for the 1 ms accuracy target. In a Linux x86-64 host
microbenchmark (300,000 uncontended acquire/release pairs, median of seven
runs), opt-in hold timing reduced the default path from approximately 81 ms
to 2.7 ms, compared with 2.4 ms before the advanced mutex implementation.

## Kernel thread-local data

`<kernel/tls.h>` provides 32 dynamic pointer keys per task. Allocate a key
with `ktls_alloc`, optionally passing a destructor. Each task starts with
NULL bindings, including a child after fork. `ktls_get` takes no lock and
allocates no memory. `ktls_set` binds or clears a pointer for the current task.
The caller owns replaced values. A key can be freed once all bindings have
been cleared or destroyed. Stale keys cannot access a reused slot.

Use the API from task context. Exit clears each remaining binding and calls
its destructor once. Destructors can run from scheduler cleanup and must be
nonblocking and independent of the current task. The registry uses a spinlock
and each task owns its value array across context switches. Native cross-CPU
validation depends on the SMP scheduler. SDK programs use ELF TLS and pthread
keys independently of this kernel facility.

`CLOCK_THREAD_CPUTIME_ID` includes the caller's live slice.
`CLOCK_PROCESS_CPUTIME_ID` accumulates every thread's executed slices, including
workers already joined or detached. Fork starts fresh accounting; exec preserves
process CPU time. `CLOCK_MONOTONIC_RAW` and `CLOCK_BOOTTIME` currently share
the selected monotonic clock source. The kernel supports neither suspend nor NTP adjustment.

Boot-time CPU-local allocations use `percpu_alloc(size, alignment)` after MADT
discovery. Slots start zeroed on separate cache lines and support larger
power-of-two alignment. Use `per_cpu_ptr` for an explicit logical CPU and
`this_cpu_ptr` while pinned to the current CPU. The owner synchronizes access
and teardown. The scheduler reserves one priority-queue array per discovered
CPU and dispatches through the bootstrap CPU until AP scheduling is enabled.

Secondary CPUs accept pinned, nonblocking kernel callbacks via
`smp_call_submit`. Each AP owns a FIFO, a completed-call counter and a private
stack. Submitting the first pending call sends a directed IPI. The AP runs
callbacks outside the queue lock. Callers retain the request and argument
until `smp_call_done` returns true. These callbacks can use IRQ-safe spinlocks
and the physical frame allocator. The BSP scheduler owns blocking kernel
services and tracks user workers executing on APs.

`DEFINE_PERCPU(type, name)` declares a statically initialized CPU-local symbol.
The linker collects its initial value in a page-aligned template. AP startup
copies that template into disjoint slots before publishing any AP entry point.
`per_cpu(name, index)` and `this_cpu(name)` select a copy. Logical identity
comes from the limit of a CPU-local GDT data descriptor via LSL. This leaves
user FS and syscall GS state available to their existing consumers.

### Kernel threads on secondary CPUs

`kthread_create_on(thread, cpu, priority, name, entry, argument)` creates a
joinable kernel thread with its own kernel stack, task identity and TLS. Use a
logical AP index for affinity or `KTHREAD_CPU_ANY` for placement across online
APs. An unavailable destination returns ENODEV. The existing `kthread_create`
continues to place a task on the BSP and supports the full kernel blocking API.

Each AP dispatches its highest-priority runnable thread and rotates equal
priorities. An idle AP can steal an unbound thread from another AP's ready
queue. A directed IPI wakes the destination. Local LAPIC ticks preempt compute
threads and wake timed sleepers. Idle CPUs mask their periodic timer when
their sleep and ready lists are empty. A retiring task publishes completion
after switching off its stack, so a joiner can reclaim it. Use `kthread_yield`,
`ksleep`, TLS and IRQ-safe locks in AP threads. User pthreads can execute on APs and migrate to the BSP for
operations that use process-wide wait lists.

For a native TLS regression, build with `TIMER_SELFTEST=1` and run
`python3 scripts/qemu_smp_validation.py --calls`. A BSP thread and AP threads
bind different values to the same key. A higher-priority AP task preempts a
busy thread pinned to the same CPU. The tasks check their bindings after
preemption, sleep and yield, and the joiner verifies all three destructors.
The guest prints `SMP threads spinner=0 high=0 mobile=0 destructors=3 status=PASS`.

Device drivers can set `irq_config_t.cpu` to the logical destination when
registering a GSI. Zero selects the BSP. The IOAPIC accepts an online CPU with
a representable physical destination ID. Subscribers sharing a line must
agree on the CPU, polarity and trigger. A handler running on an AP must use
IRQ-safe synchronization and defer any work that needs BSP process services.
The QEMU q35 regression sends an actual periodic RTC interrupt to the last AP,
records the receiving CPU in the handler, restores the RTC and removes the
subscription. Ordinary device handlers retain their configured affinity.

A directed scheduler or function-call IPI interrupts a running AP thread and
returns to the dispatcher on its own stack. TLB invalidations use a separate
vector and can complete while a scheduler queue is locked.
