# USB host and class drivers

PCI discovery probes class 0c, subclass 03. The xHCI and EHCI drivers take ownership from firmware, check BAR0 against the kernel mapping and use physically contiguous DMA below 4 GiB. Controller rings and schedules use physical addresses. Caller buffers can span unrelated pages and transfers use a bounce buffer. The imported host-controller code and its revision are identified in the [vendor manifest](../../vendor/libpayload-usb/README.md).

The interrupt handler acknowledges controller status on a routed INTx line. A kernel thread starts after boot-volume selection and services all controllers, including machines without a routed interrupt. A controller interrupt wakes the thread, with an 8 ms fallback deadline for polling. Control and bulk commands execute serially under the bus mutex, so a slow device can increase input latency. Interrupt endpoints use periodic hardware queues. Class code may submit contiguous buffers or scatter/gather segments, queue URBs, specify deadlines, cancel queued work and receive completion callbacks. Disconnect completes outstanding requests before releasing driver state.

![USB discovery, class drivers and guest interfaces](../diagrams/usb_stack.png)

## Discovery and input

The core reads configuration descriptors, binds each active interface independently and publishes its controller, address, interface number, vendor/product IDs, parent port and available strings. Run `lsh | less` to inspect the current inventory. Hubs report port changes through interrupt endpoints. Removing a hub recursively disconnects its children. Configuration selection uses the first valid configuration and prefers alternate setting zero. If that setting has no endpoints, the core can activate a usable HID, hub or storage alternate with SET_INTERFACE.

HID keyboards feed the same Set 1 and UTF-8 translation path as the PS/2 keyboard. HID mice publish whole `menios_pointer_event_t` records on `/dev/mouse0`. The record contains boot-relative nanoseconds, X/Y, vertical and horizontal wheel movement, buttons and absolute-axis flags. Relative axes contain counts and absolute axes use the device's logical units. The shared queue holds 64 events and discards the oldest on overflow. Empty reads return `EAGAIN`. A reader can wait for `POLLIN` and set a per-descriptor threshold and gain with `MENIOS_POINTER_SET_ACCEL`. The default gain is one. [Pointer ioctl](../../include/menios/pointer.h) See [the input ABI](../../include/menios/input.h).

## Removable disks

Bulk-Only Transport binds SCSI interfaces and probes up to 16 logical units. Each usable LUN receives a new `usbN` identity. The worker scans its partition table, so, for example, the third GPT partition on the first LUN is `/dev/usb0p3`. The block cache and filesystems retain the media identity across unplug. An existing mount cannot start using a different drive inserted into the same port. Unmount writable media before removing it to flush pending changes. If the disk is removed while ext2 is mounted for writing, the first unmount reports `EIO`. A second unmount releases that disconnected volume and its cache. Any unwritten data on that volume is lost.

## Validation

Build the standard image before running the guest checks.

```sh
make test-usb
make build DISK_SIZE_MIB=288
python3 scripts/qemu_shell_validation.py --usb xhci --timeout 120
python3 scripts/qemu_shell_validation.py --usb ehci --timeout 120
```

The guest writes to ext2, unmounts, removes a two-LUN BOT device, reconnects it and reads the saved file. On both controllers it checks the live `lsh` inventory, then removes the disk again while ext2 is mounted for writing. The first `umount` must fail and the retry must succeed. The xHCI test also creates two levels of external hub, checks a pointer event and removes the subtree. Host tests cover composite configuration parsing, URB completion and cancellation, HID report IDs and BOT recovery after a stalled status transfer or an incorrect tag.

Physical controller handoff, interrupt routing and device-specific behavior require tests on a machine. Directly attached low/full-speed devices on EHCI can be routed to UHCI/OHCI companion controllers, which still need drivers. Other outstanding paths include isochronous I/O, changing alternate settings on a live interface and system suspend/resume.
