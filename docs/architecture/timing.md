# Clocks and timer interrupts

The boot processor calibrates the counter that measures elapsed time and the
timer that interrupts the CPU to deliver deadlines.
The boot log reports the LAPIC frequency and calibration reference, the selected
clock source, the measured TSC frequency and the active interrupt source. For monotonic, raw and boot
clocks, `clock_getres` reports the active counter's period rounded up to
nanoseconds. Realtime and CPU accounting expose microsecond units.

## Calibration and clock selection

The kernel reads the TSC frequency from CPUID leaves 0x15 and 0x16 when
available. It takes three nominal 10 ms measurements of the divided LAPIC
and TSC against an independent counter and selects the median sample. It uses
the 64-bit HPET main counter when its ACPI table, MMIO mapping, counter period
and progression are valid. On machines without a usable HPET it times a
one-shot on PIT channel 2. A CPUID-calibrated invariant TSC can also calibrate
the LAPIC if the reference measurement fails.

An invariant TSC supplies monotonic time if its reported and measured
frequencies agree within 2%. An independent HPET supplies elapsed time when
the TSC is unreliable. Without an HPET the kernel can use a continuously
counting LAPIC and deliver clock interrupts separately through PIT channel 0
and the firmware's ISA interrupt override. If the LAPIC cannot deliver
calibrated events, the kernel tries HPET comparator 0 on the legacy timer
route, then PIT channel 0. It checks comparator ownership before taking
the route and retries a missed comparator write with a longer lead. PIT
channel 2 provides a last-resort counter when the other sources have no usable calibration. The interrupt
handler samples narrow counters to extend them across wraparound.

While both TSC and HPET are available, the timer handler compares their
elapsed intervals every 256 interrupts. Three consecutive out-of-tolerance
samples trigger a switch away from a drifting TSC. A stopped HPET is retired
when the TSC continues to advance. A source switch starts from the time
already reported by the kernel. Suspend/resume and application-processor
timers require the corresponding power-management and SMP support.

The HPET registers and period units follow the [Intel HPET specification](https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf).

## Deadline delivery

The normal heartbeat is 4 ms. The head of the scheduler sleep queue can arm
an earlier one-shot interrupt. A later request preserves an already earlier
interrupt, and the interrupt handler restores the periodic heartbeat. The
scheduler rechecks absolute deadlines after every wakeup. Expiring a mutex
wait withdraws its priority donation and requests rescheduling.

Kernel thread sleeps enter the scheduler's sleep queue before halting. Early
firmware delays can run before scheduling has started. Per-switch serial
tracing is available with `EXTRA_CFLAGS=-DCONFIG_DEBUG_SCHEDULER=1`. Timer
expiry, dispatch latency and the time at which a caller observes its return
value are distinct measurements.

## Decision on timing under QEMU

Keep the current timer implementation and scheduler policy. Defer further
precision tuning for #101 and the mutex timing target in #100 until meniOS
runs on physical x86 hardware. A deadline makes an expired waiter eligible
to run. Interrupt delivery and the selection of other runnable tasks can
delay its return. Code with a periodic deadline must allow for that delay.

Keep the functional regressions for mutex ownership, handoff, interruption
and priority inheritance. Use the host-paced and instruction-counted QEMU
timings to track regressions. In the recorded 2 ms control waits, 33 of 40
host-paced returns and 40 of 40 instruction-counted returns met the 2–3 ms
mutex target. These are observations for the tested configurations. Physical
clock accuracy and worst-case return latency remain unverified.
[Measurements and samples](#dispatch-and-mutex-return-latency).

When meniOS runs on physical x86 hardware, boot the timer selftest and capture
its serial output. Record the CPU, clock source, interrupt source and CPU
count. Repeat the idle and loaded waits, including cross-CPU mutex handoff
where available. Use the control waits to assess return time and the traced
waits to locate delays in IRQ delivery, ready-queue selection or resumption.
Evaluate the 1% accuracy target, the 10 µs IRQ jitter target and the 2–3 ms
mutex return window separately. Use the stage that misses its target on
hardware to decide which timer or scheduler change to pursue.

## Validation

```sh
make test-timer-hardware test-scheduler
make build vm-check-payload
python3 scripts/qemu_vm_validation.py --cpus 1
python3 scripts/qemu_vm_validation.py --cpus 1 --no-hpet
```

To measure the #100 error budget, build with `TIMER_SELFTEST=1` and pass
`--mutex-timing` to the VM validation script. A kernel thread holds a mutex
while a second thread requests five 2 ms waits. The runner checks ETIMEDOUT
and reports all five observed times. The serial log includes the requested
duration, tolerance and a final `TIMER_MUTEX within_budget=N/5 status=…` line. The stated budget allows a return
between 2 ms and 3 ms. The same self-test prints results on a physical
machine's serial console. The `--icount` option measures virtual instruction
time and separates guest scheduling from host descheduling. Run the default
host-paced configuration separately to measure the latency observed there.

On QEMU q35 with one vCPU, the five HPET samples returned in 2.027–2.029 ms
under instruction-counted time. With HPET disabled, the five LAPIC samples
returned in 2.032–2.033 ms. With QEMU using the host clock, the observed ranges
were 2.766–5.774 ms and 2.160–3.339 ms respectively. The strict regression
passed in both instruction-counted configurations and failed in both
host-paced configurations. The 1 ms mutex error budget and the tighter #101
latency targets remain open for host-paced execution.

A contended kernel mutex publishes its deadline with interrupts masked,
releases its internal spinlock and hands control directly to the scheduler.
The scheduler saves its kernel stack and resumes it after handoff, timeout or
interruption. A short timeout programs the LAPIC once for the deadline and
avoids an additional virtual interrupt just to switch off the waiting stack.
The serial measurement includes interrupt delivery and scheduler dispatch.

Earlier images logged `TIMER_WAKE late_us=... resume_us=...`. The first
interval runs from the deadline to removal from the sleep queue. The second
runs from that removal to the resumed waiter observing the clock. On a
host-paced one-vCPU QEMU run the two intervals reached 898 µs and 402 µs
respectively, with one of five waits exceeding 3 ms.

#### QEMU measurements with the SMP scheduler

At kernel revision `3813c7e4`, the one-vCPU guest passed all 53 functional VM
checks in each configuration. The strict timeout check produced these results.

| Calibration reference and QEMU mode | Five observed waits (µs) | Within 2–3 ms |
| --- | --- | --- |
| HPET, host clock | 3274, 3573, 3299, 2897, 2641 | 2/5 |
| PIT, host clock | 4617, 3191, 2760, 2308, 3183 | 2/5 |
| HPET, instruction-counted | 2038, 2038, 2041, 2038, 2039 | 5/5 |
| PIT, instruction-counted | 2042, 2043, 2045, 2043, 2043 | 5/5 |

### Interrupt, wake and return under load

Build with `make TIMER_SELFTEST=1 build` and run
`python3 -B scripts/qemu_timer_validation.py`. The runner boots four q35
guests sequentially with one vCPU, 512 MiB, no NIC and a disposable disk
snapshot. It measures the default host-paced clock and
`-icount shift=3,align=off,sleep=off`. Each guest measures idle waits and waits with a runnable CPU-bound kernel
thread. The runner checks
ETIMEDOUT and requires the load thread to execute during every loaded wait.
Detailed serial records include the deadline, IRQ entry, ready-queue insertion,
selection, stack resumption and return observation in microseconds. A zero IRQ timestamp identifies a scheduler
observation outside the timer callback.

The scheduler now reads the clock again before programming its next deadline
after donation processing. An empty poll wait list avoids a second clock read
on the IRQ path. The following QEMU samples use the same 2000 µs request
throughout. A 1% return-time error permits at most 20 µs of absolute error.
Jitter here is the peak-to-peak spread of return times within a five-sample
run. Neither measure substitutes for the separate 2000–3000 µs mutex budget.

| Reference | QEMU clock | Load | Five returns (µs) | Deadline to IRQ (µs) | IRQ to wake (µs) | Wake to observed return (µs) | Within 1% | Jitter (µs) | Within mutex budget |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| HPET | host | idle | 3960, 3524, 3524, 3355, 2566 | 449–1351 | 30–39 | 80–713 | 0/5 | 1394 | 1/5 |
| HPET | host | loaded | 3778, 3180, 3149, 5296, 3408 | 1020–1691 | 10–22 | 40–1821 | 0/5 | 2147 | 0/5 |
| HPET | icount | idle | 2040, 2040, 2040, 2040, 2039 | 2–2 | 3–3 | 33–34 | 0/5 | 1 | 5/5 |
| HPET | icount | loaded | 2082, 2041, 2041, 2082, 2041 | 2–2 | 3–3 | 34–75 | 0/5 | 41 | 5/5 |
| PIT | host | idle | 3743, 2959, 3317, 2566, 3425 | 481–1348 | 17–50 | 50–506 | 0/5 | 1177 | 2/5 |
| PIT | host | loaded | 3348, 5508, 3435, 3103, 3117 | 1056–1144 | 6–29 | 30–2445 | 0/5 | 2405 | 0/5 |
| PIT | icount | idle | 2045, 2045, 2045, 2045, 2044 | 2–3 | 4–5 | 35–36 | 0/5 | 1 | 5/5 |
| PIT | icount | loaded | 2091, 2046, 2046, 2090, 2046 | 2–3 | 4–5 | 37–81 | 0/5 | 45 | 5/5 |

Only the two idle instruction-counted runs met the <10 µs jitter target.
The IRQ arrived within 1% in every instruction-counted sample. End-to-end
return missed 1% in all configurations. The host-paced runs show lateness at
interrupt entry and additional delay before resumption. These measurements
cover QEMU on this host. Physical timer accuracy is still unverified.

### SMP integration rerun

After the LAPIC heartbeat rearm change in #42, the same four guest
configurations produced the following two-millisecond timeout samples.
Every wait returned ETIMEDOUT. The last three latency columns give the
minimum and maximum observed across each five-wait series.

| Reference | Clock | Load | Five returns (µs) | Within 2–3 ms | Jitter (µs) | Deadline to IRQ (µs) | IRQ to wake (µs) | Wake to return (µs) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| HPET | host | idle | 4373, 2586, 2458, 2529, 3361 | 3/5 | 1915 | 313–1654 | 16–49 | 77–464 |
| HPET | host | loaded | 2968, 3249, 4245, 3144, 2135 | 2/5 | 2110 | 91–1108 | 4–35 | 29–2122 |
| HPET | icount | idle | 2040, 2040, 2039, 2040, 2039 | 5/5 | 1 | 2–2 | 3–4 | 32–33 |
| HPET | icount | loaded | 2082, 2042, 2041, 2083, 2042 | 5/5 | 42 | 2–2 | 3–4 | 33–75 |
| PIT | host | idle | 4436, 3313, 3321, 3393, 3346 | 0/5 | 1123 | 1121–1340 | 26–66 | 74–823 |
| PIT | host | loaded | 3209, 5720, 3848, 2462, 2636 | 2/5 | 3258 | 369–1432 | 5–24 | 59–2655 |
| PIT | icount | idle | 2043, 2045, 2044, 2045, 2044 | 5/5 | 2 | 2–3 | 4–5 | 34–36 |
| PIT | icount | loaded | 2090, 2045, 2047, 2090, 2045 | 5/5 | 45 | 2–4 | 4–5 | 36–81 |

Seven of twenty host-paced waits and all twenty instruction-counted waits
returned within 2–3 ms. All forty missed the 1% end-to-end target. Only the
idle instruction-counted runs stayed below 10 µs peak-to-peak jitter.

### Dispatch and mutex return latency

Run `make TIMER_SELFTEST=1 build` followed by
`python3 -B scripts/qemu_timer_validation.py`. Each guest takes five control
waits followed by five traced waits at each load. The control records use
only the caller's start and end clock reads for measurement. They retain
the normal kernel clock reads required for scheduling and timeout handling.
The runner reports elapsed nanoseconds for both series. The 1% interval is
1,980,000–2,020,000 ns and the mutex interval is 2,000,000–3,000,000 ns.

The trace belongs to the measured BSP waiter. The scheduler timestamps it
immediately after insertion into the ready queue, on selection and on the
resumed kernel stack after the context switch. It counts other selections
between insertion and selection of the waiter. These clock reads add work
to the traced interval. Use the control series to judge end-to-end accuracy.

Before the dispatch changes, the instruction-counted HPET guest spent
14–15 µs between ready and selected at idle, 6–7 µs preparing and switching
stacks, and 10–11 µs completing the mutex call and observing its return.
Under load the ready-to-selected interval reached 57 µs. The BSP now reuses
the outgoing and selected task pointers during dispatch. Mutex expiry skips
priority recomputation when the owner has no inherited boost, and unwinding
the wait skips a second pass when the scheduler already removed the donation.
An equal-priority waiter retains its dependency so that a later higher-priority
waiter still boosts the entire chain. Scheduler and mutex code use compiler
optimization with frame pointers for kernel stack inspection.

Two consecutive four-guest runs used QEMU 11.1.4 on an arm64 macOS host.
HPET calibrated the LAPIC and supplied the first clock. With HPET disabled,
PIT calibrated the LAPIC, the LAPIC supplied elapsed time, and PIT delivered
the interrupts. Each row below covers ten control waits and ten traced waits.
Return jitter is the peak-to-peak spread within each five-wait control series.
IRQ jitter is the spread of deadline-to-IRQ delay among the traced expiries
observed in a timer callback. Each pair lists runs 1 and 2 in order.

| Reference | Mode | Load | Control waits within 1% | Control waits within 2–3 ms | Return jitter (µs) | IRQ jitter (µs) | Traced ready to selected (µs) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| HPET | host | idle | 0/10 | 7/10 | 657.000, 817.000 | 239, 653 | 19–504 |
| HPET | host | loaded | 0/10 | 9/10 | 672.000, 735.000 | 78, 77 | 10–61 |
| HPET | icount | idle | 10/10 | 10/10 | 1.290, 1.300 | 0, 0 | 4–5 |
| HPET | icount | loaded | 6/10 | 10/10 | 30.720, 30.720 | 0, 0 | 5–35 |
| PIT | host | idle | 0/10 | 7/10 | 1950.834, 768.857 | 107, 108 | 9–111 |
| PIT | host | loaded | 0/10 | 10/10 | 625.947, 62.988 | 270, 496 | 6–161 |
| PIT | icount | idle | 0/10 | 10/10 | 2.167, 1.416 | 1, 1 | 6–6 |
| PIT | icount | loaded | 0/10 | 10/10 | 33.892, 33.939 | 1, 1 | 6–40 |

In the instruction-counted HPET guest, idle ready-to-selected latency fell
to 4–5 µs. Under load it was 5 µs when the waiter was selected first and
35 µs in all four samples with an intervening selection. IRQ delivery jitter
stayed at 0–1 µs in both instruction-counted configurations. The loaded
return jitter reached 30–34 µs. Sixteen of forty instruction-counted control
waits met 1% accuracy. All forty met the mutex budget. In the host-paced
guests, zero of forty met 1% accuracy and 33 of forty met the mutex budget.

The sample file contains all 80 control waits and 80 traced waits, including
the elapsed nanoseconds, stage timings and intervening dispatch counts.
Blank stage fields identify controls or an unobserved IRQ.
[Download the two runs](timer-dispatch-samples.csv).
