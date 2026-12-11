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
`-icount shift=3,align=off,sleep=off`. Each guest takes five uncontended-CPU
samples and five with a runnable CPU-bound kernel thread. The runner checks
ETIMEDOUT and requires the load thread to execute during every loaded wait.
The serial records contain deadline, interrupt entry, wake and return-observation
timestamps in microseconds. A zero IRQ timestamp identifies a scheduler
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
