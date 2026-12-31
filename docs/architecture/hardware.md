# Hardware Probing & Driver Registry

Boot enumerators publish devices into a common inventory before userspace starts. Each open of `/proc/hardware` returns a read-only snapshot. `/bin/lsh` streams it to standard output. [User guide and sample output](../userspace/lsh.md)

- ACPI walks device objects and checks firmware presence or functioning status when available. Entries retain their namespace path, HID, UID, compatible IDs, class and address when supplied. A missing HID still permits an inventory entry. The registry matches a driver by HID or compatible ID.
- The PCI root driver scans the configured segments once. Each detected function has a segment/bus/device/function address, vendor/device IDs, class tuple and revision. Controllers with a matching driver include its name and any reported probe error. Unclaimed functions retain their identifiers and display `Unknown`. A registered e1000 interface adds its network interface name. AHCI registers attached SATA disks with their parent PCI address, port, sector count and logical sector size.
- For a direct ACPI child of a PCI root bridge, the kernel combines the bridge's segment and base bus with the child's `_ADR`. It reports the association when that function exists in the PCI inventory. Other ACPI entries retain their firmware identity.
- A future boot enumerator can call `hardware_publish()` with a source, address, optional binding and source-specific details. The kernel copies the address and details. Source and binding names must remain valid for the life of the kernel. USB hotplug can publish and remove entries while userspace is running. Each open sees a consistent snapshot. [Kernel interface](../../include/kernel/hw.h)

The ISO runner's `--hardware` check exercises two Ethernet controllers of the same class, one supported and one unclaimed, as well as ACPI devices and a SATA disk. The Mosh runner's `--listings-only` check drives the keyboard through `lsh | less` and verifies forward paging, backward paging and return to the shell.

## VirtIO entropy device

PCI enumeration probes the transitional VirtIO entropy device. Its driver owns
the DMA queue and passes complete seeds to the kernel generator. ACPI
enumeration binds the QEMU generation-ID device through its `ADDR` method
so the generator can detect a restored VM. Userspace
consumes the generator through devfs or a syscall. The hardware interface and
seed policy are documented in [kernel randomness](random.md).

## USB devices

PCI discovers xHCI and EHCI host controllers. Each enumerated USB interface has a live inventory entry that includes its parent port and driver binding. [USB discovery and input](usb.md)

## QEMU firmware configuration

On x86 the ACPI device `QEMU0002` identifies the firmware configuration ports. The kernel checks the QEMU signature and reads the decimal UTC launch sample from `opt/org.menios/tls-utc`. Init can confirm this sample when the VM generation-ID device is available. A generation change withdraws the boot sample and invalidates the prior TLS confirmation. [TLS time and trust policy](../userspace/tls.md)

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

_Last updated: 2026-12-18_
