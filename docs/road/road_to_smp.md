# Road to symmetric multiprocessing

The kernel brings up application processors (APs) and runs preemptible kernel
threads and user pthreads on them. Syscalls enter through a CPU-local stack.
The bootstrap processor (BSP) owns process and wait-queue mutations.

| Area | Implemented | Limits and remaining work |
| --- | --- | --- |
| CPU discovery and startup (#80, #81, #82) | MADT topology, Limine handoff, CPU-local GDT/TSS, stack and storage | CPU hotplug is outside the initial scope |
| Scheduling (#83) | Pinned and movable AP kernel threads, priority queues, work stealing, sleep, yield, join, local timer preemption and user pthread migration | User affinity controls and BSP-owned condition-variable waits |
| Shared state (#85) | IRQ-safe physical frame allocation, CPU-local current task and actual CR3 | BSP owns user VM metadata, signal queues and process lifetime. Console, storage and network wakeups retain BSP affinity. |
| Interrupts (#84) | Directed wakeups, remote callbacks, local scheduler ticks and shared kernel TLB invalidation | Audit each device handler before routing its line to an AP |
| Validation (#86) | QEMU topology, kernel-thread affinity, preemption, concurrent SDK workloads and kernel/user mapping replacement on 1–16 CPUs | User placement is automatic |

Run `make TIMER_SELFTEST=1 build` followed by
`python3 -B scripts/qemu_smp_validation.py --calls --cpus 1 2 4 8 16`.
The runner prints the path to each guest serial log. Match the logical CPU and
hardware APIC ID across discovery, startup and IPI acknowledgement when
diagnosing a missing CPU. The first missing record identifies the bring-up stage.

### MADT discovery on x86-64

The BSP validates MADT record lengths before configuring interrupt controllers.
It records enabled and online-capable Local APIC and x2APIC entries by hardware
ID. Logical CPU zero identifies the running BSP, including when firmware lists
it later. The serial log records the ACPI UID, APIC ID, firmware flags and
initial state of each processor. Run `python3 scripts/qemu_smp_validation.py`
after `make build` to check the topology in guests with 1, 2, 4 and 8 vCPUs.

### AP startup

Limine's SMP request owns the x86 INIT/SIPI trampoline and long-mode entry.
meniOS matches its APIC IDs to MADT records, installs the kernel page table,
switches to a private 16 KiB stack and loads a CPU-local GDT/TSS and the kernel
IDT. Each AP verifies its hardware ID and stack before publishing its online
state. The BSP logs the observed stack pointer and bounds startup to one second
per AP. APs enter their local dispatcher. The QEMU smoke test
checks each AP's acknowledgement and stack range.

APs enable maskable interrupts in their idle loop with the local timer masked until a runnable or sleeping AP thread needs ticks.
Vector 0xf1 receives directed IPIs and acknowledges the local controller. The
boot smoke test requires one acknowledged interrupt per AP. Device drivers using the BSP scheduler retain CPU zero affinity.

### Shared-state audit

Physical frame allocation holds an IRQ-saving spinlock from bitmap search
through reservation. Release and accounting snapshots take the same lock.
Firmware range initialization runs on the BSP before AP handoff. Page-table
lookups use the executing CPU's CR3. Kernel heap growth can acquire the frame
allocator lock while holding the heap lock. Frame bitmap operations must never
allocate from the heap.

Each CPU owns its active task pointer. The process table, BSP sleeping list,
signal delivery and global timer callbacks have BSP ownership. An interrupt mask
only excludes local execution. AP user tasks return to the BSP for these operations.

With `make TIMER_SELFTEST=1 build`, run
`python3 scripts/qemu_smp_validation.py --calls` to dispatch concurrent work
on every CPU. The probe checks local identity, distinct live physical frames,
a lock-protected counter and whether remote TSC readings fall within the BSP
dispatch interval. Each boot prints its CPU count, total increments and result.

### Shared kernel mappings

Updating an existing upper-half translation or detaching a page table publishes
a new TLB generation and sends a dedicated IPI to each online peer. Each CPU
acknowledges after flushing its local translations, including global entries.
A CPU spinning with interrupts masked can service a pending generation without
taking another lock. Frames and detached tables become reusable after all
online CPUs acknowledge. Process roots share upper-half PDPTs for their entire
lifetime. Lower-half invalidations also reach every online CPU while user stacks are reserved on APs.

The native regression primes the same kernel virtual address on every CPU,
remaps it to a second frame with different contents and checks every CPU again.

### CPU activity and performance

Read `/proc/cpus` for a snapshot of each logical CPU, its hardware APIC ID,
online state, received wake IPIs, completed callbacks, dispatch count and
successful work steals. Boot failures remain visible as offline or failed
CPUs. The native VM regression opens the file from user space and compares
the online count with QEMU's configured CPU count.

The SMP runner also compares sequential and concurrent execution of the
same per-CPU integer workload. It checks each result against its sequential
reference and prints the ratio of elapsed guest TSC ticks. An example QEMU
run measured 0.98×, 1.73×, 3.14×, 3.90× and 4.57× at 1, 2, 4, 8 and 16
vCPUs. Host scheduling affects the ratios. The test asserts correct results
and reports timings for comparison across runs.

### Ownership and lock order

| State | Synchronization |
| --- | --- |
| Kernel heap and virtual heap arena | Hold the heap lock with local IRQs masked. Heap growth may take the page-table lock and reserve physical frames. |
| Page tables | Hold the page-table lock across intermediate-table creation, mapping snapshots, detach and TLB acknowledgement. A process root owns its upper-half PML4 copy and shares the descendant tables. A borrowed page walk requires a stable address space. |
| Physical frame bitmap | The bitmap lock is innermost. Its holders do not allocate from the heap or modify mappings. |
| AP tasks | Queue locks protect remote publication and stealing. The dispatcher owns a suspended stack until it publishes the task to a queue or completes its join. IRQ callbacks can receive a TLB IPI without acquiring the page-table lock. |
| Device IRQs | The IRQ registry lock precedes the IOAPIC selector lock. Release the registry lock before invoking a handler. Shared-line registrations must use the same target. |
| BSP processes | The BSP owns the process table, signal queues, futex waits and user VM regions. Local IRQ masking serializes their writers on the BSP. Each executing CPU owns its active entry stack until it hands the task to a dispatcher. |

The host PMM test maps 64 pages from four workers in one address space.
The workers share the intermediate page tables. It verifies every frame and
checks that unmapping returns both leaf frames and empty tables to the pool.

The BSP serializes futex word comparison, waiter publication, wake and exit
with local IRQs masked. Each registration lives on the waiting task's kernel
stack. A wake can claim a sleeping or blocked waiter only once. Cancellation,
signals and timer expiry remove it from contention as soon as it becomes
runnable. Syscall return clears the registration before delivering a handler
or terminating the task. Join reserves its target until the caller releases
the join link. Stack retirement follows the switch to a live stack and CR3.

Run `make vm-check-payload` and `python3 scripts/qemu_vm_validation.py --cpus 2`.
The futex lifetime case cancels a requeued waiter while a forked child checks
and unmaps a private page, joins the waiter, and repeats. The heap cases
compare free-frame counts before allocation and after waitpid. Console/TTY,
keyboard, storage and network completion paths that wake BSP waiters continue
to use BSP interrupt affinity.

### User execution on application processors

A pthread with an installed FS base can leave the BSP at syscall return or
timer return. The BSP reserves one slot on a rotating online AP and switches
off the outgoing stack before publishing it. The AP installs CR3, FS, the
task's FXSAVE image, its TSS ring-0 stack and its fast syscall stack. A syscall,
page fault, directed wakeup or local preemption hands the stack back through
the dispatcher. A faulting instruction retries under the BSP page tables so
a page populated during migration is visible. The BSP collects the saved
stack after the AP has restored kernel CR3. Signal delivery and teardown then
resume. Fork and process stop recall executing siblings before proceeding.

User leaders and system calls execute on the BSP. Each AP can execute one
user slice alongside the BSP. Kernel service latency can therefore limit
syscall-heavy workloads. The cooperative return path leaves a local quantum
between remote slices. Run `make build vm-check-payload` followed by
`python3 scripts/qemu_vm_validation.py --cpus 2`. The SDK probe reads APIC
IDs in user mode, checks TLS and MXCSR through migration and a directed signal,
then blocks in a futex until its peer wakes it and joins.

AP kernel mutex callers now use BSP wait and donation services and return to
their AP with their task identity intact. See the timed handoff, interruption,
priority inversion and expiry probes in [kernel synchronization](../architecture/synchronization.md).

### Integration checks for #42

Build each kernel variant and run its topology and native SDK suites in order.

```sh
make build vm-check-payload
python3 -B scripts/qemu_smp_validation.py --users --cpus 1 2 4 8 16
make TIMER_SELFTEST=1 build
python3 -B scripts/qemu_smp_validation.py --calls --users --cpus 1 2 4 8 16
```

| Issue criterion | Evidence in the guest or host test |
| --- | --- |
| CPU detection and AP initialization | The runner matches MADT logical and hardware IDs, online acknowledgements, private stack bounds and directed IPIs. The SDK independently reads the CPU count from `/proc/cpus`. |
| Per-CPU state | `SMP calls` checks each callback's CPU identity. `user-cpu-migration` checks user APIC IDs, TLS and MXCSR across preemption, signal delivery and a blocking syscall. |
| Synchronization | `SMP calls` checks the exact shared counter. `SMP mutex chain` checks handoff, interruption and expiry under priority inversion. The SDK requeues and cancels a futex waiter while a child checks and unmaps private memory. |
| Scheduling and load balancing | `SMP threads` exercises a pinned spinner, a higher-priority thread on the same CPU and a movable thread. `SMP bench` compares serial and distributed computations on every CPU. The SDK runs six concurrent heap workers. |
| Affinity and interrupt distribution | Two kernel threads created for CPU 1 verify their placement across dispatch. `SMP rtc` directs a hardware IRQ to the last CPU and checks the receiver. User pthread placement is automatic. |
| Shared memory and allocation | `SMP tlb` checks replacement of a cached kernel mapping on every CPU. `user-shared-remap` primes a user mapping on a worker, replaces it at the same address on the leader and checks the new contents after the leader signals completion. `SMP heap` compares PMM free frames before and after simultaneous kernel allocations and checks the heap release counter. The SDK heap batches check frame reclamation after child exit. `make test` includes concurrent PMM and page-table coverage. |
| Single-CPU regression | The same user workload, remap, blocking futex and join run with leader and worker on CPU 0. AP-only probes require at least two CPUs. |

The legacy user interrupt gate at vector `0x80` is reserved during device IRQ
allocation. Both that gate and the fast syscall instruction enter with the
CPU-local kernel GS active and can suspend the caller. The SDK migration
probe waits through the legacy gate and wakes through the fast syscall path.

Both images passed all 56 SDK checks at each of 1, 2, 4, 8 and 16 vCPUs
under QEMU 11.1.4. The leader and worker both reported APIC ID 0 in the
single-CPU guest. In every SMP guest they reported IDs 0 and 1, respectively.
Each futex wake claimed one waiter and its peer joined successfully. The
selftest's serial-to-parallel workload ratios were 0.96×, 1.86×, 1.47×,
3.53× and 3.11× in CPU-count order.

Earlier guests intermittently stopped during init or the user workload.
A host trace showed QEMU repeatedly delivering local APIC timer events.
The BSP now clears the initial count before restoring periodic mode after
a one-shot deadline. This prevents an expired one-tick interval from being
reused as the heartbeat. The timer hardware test checks that register order.
After the change, 45 additional selftest boots with AHCI and 1, 2, 4 or 8
vCPUs reached the shell.
