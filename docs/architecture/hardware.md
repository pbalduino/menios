# Hardware Probing & Driver Registry

Issue #22 tracks hardware discovery in meniOS. The registry now works as follows:

* `driver_registry_init()` seeds the driver list (PS/2 keyboard, PCI root bridge, etc.), and `driver_register()` keeps a copy in kernel memory.
* ACPI enumeration (`hardware_initialize() -> acpi_enumerate()`) walks the namespace, logging every device with a Hardware ID (HID) and calling `driver_load()`.
* `driver_load()` now returns the matched driver descriptor and invokes its `start()` hook.
* `hardware_device_register()` records every detected device, storing its ACPI path, HID, and matched driver. `hardware_log_devices()` prints a summary for diagnostics at the end of hardware discovery.

This lays the groundwork for plugging in PCI and other bus enumerators while keeping all detected devices visible from the kernel side.

## VirtIO entropy device

PCI enumeration probes the transitional VirtIO entropy device. Its driver owns
the DMA queue and passes complete seeds to the kernel generator. ACPI
enumeration binds the QEMU generation-ID device through its `ADDR` method
so the generator can detect a restored VM. Userspace
consumes the generator through devfs or a syscall. The hardware interface and
seed policy are documented in [kernel randomness](random.md).

## ACPI Runtime Integration

Runtime services are handled through uACPI. The glue layer in
`src/kernel/acpi/uacpi_menios.c` now relies on the kernel's multitasking
primitives so AML methods can block without stalling the system:

- Events use `ksem_t`, allowing `Signal()/Wait()` pairs to coordinate work across
  AML thread contexts. These semaphore operations are not IRQ-safe.
- `Sleep()` delegates to `ksleep()`, so AML delays respect the scheduler.
- Tick queries call `ns_from_boot()` and return 100 ns units, providing the
  monotonic clock required for AML timeouts.

Deferred GPE and notification callbacks use the `workqueue` kernel thread.
Submission is IRQ-safe: the queue lock masks interrupts, a pool of 128 slots
avoids heap allocation, and scheduler wakeups do not acquire a sleeping mutex.
A full pool returns `-ENOMEM` (`UACPI_STATUS_OUT_OF_MEMORY` through the uACPI
adapter); accepted callbacks execute once. Slots include callbacks currently
executing and are returned to the pool only on completion.

Work queued before the scheduler starts is drained on the boot thread by
`workqueue_wait_idle()`. After startup, idle waits include both queued and active
callbacks. The SCI power-button handler also defers its AML shutdown operation
to this worker.

`make test-workqueue` covers IRQ submission, pool exhaustion/reuse, startup
handoffs and completion waits. `python3 scripts/qemu_shell_validation.py
--powerdown-only` boots a disposable snapshot, checks disk/network access and
uses QMP to inject a real ACPI power-button event.

_Last updated: 2026-12-09_
