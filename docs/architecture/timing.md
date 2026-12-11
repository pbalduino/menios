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

Each sample also logs `TIMER_WAKE late_us=... resume_us=...`. The first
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
