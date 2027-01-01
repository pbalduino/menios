# USB host and class drivers

PCI discovery probes class 0c, subclass 03. The xHCI and EHCI drivers take ownership from firmware, check BAR0 against the kernel mapping and use physically contiguous DMA below 4 GiB. Controller rings and schedules use physical addresses. Caller buffers can span unrelated pages and transfers use a bounce buffer. The imported host-controller code and its revision are identified in the [vendor manifest](../../vendor/libpayload-usb/README.md).

The interrupt handler acknowledges controller status on a routed INTx line. A kernel thread starts after boot-volume selection and services all controllers, including machines without a routed interrupt. A controller interrupt wakes the thread, with an 8 ms fallback deadline for polling. Control and bulk commands execute serially under the bus mutex, so a slow device can increase input latency. Interrupt endpoints use periodic hardware queues. Class code may submit contiguous buffers or scatter/gather segments, queue URBs, specify deadlines, cancel queued work and receive completion callbacks. Disconnect completes outstanding requests before releasing driver state.

![USB discovery, class drivers and guest interfaces](../diagrams/usb_stack.png)

## Discovery and input

The core reads configuration descriptors, binds each active interface independently and publishes its controller, address, interface number, vendor/product IDs, parent port and available strings. Run `lsh | less` to inspect the current inventory. Hubs report port changes through interrupt endpoints. Removing a hub recursively disconnects its children. Configuration selection uses the first valid configuration and prefers alternate setting zero. If that setting has no endpoints, the core can activate a usable HID, hub or storage alternate with SET_INTERFACE.

HID keyboards feed the same Set 1 and UTF-8 translation path as the PS/2 keyboard. Each HID pointer interface registers its product name (or vendor/product IDs), transport and absolute axis bounds. Its lifetime ends on USB disconnect. The HID driver reads and updates advertised Resolution Multiplier feature fields while preserving the other bits in the report. Wheel and horizontal pan values are raw device counts. [HID Usage Tables, §4.3.1](https://www.usb.org/sites/default/files/hut1_5.pdf#page=41)

## Pointer devices

Both USB HID and the 8042 auxiliary port feed `/dev/mouse0`. At boot the PS/2 driver negotiates the standard, wheel or five-button Explorer packet format and routes IRQ12 through the I/O APIC. Each attachment receives a new ID. The console command `mouse` displays the transport, ID and name of the selected mouse. Moving another mouse changes the label. The status line shows terminal-cell X/Y, raw absolute axes or relative deltas and the held button mask. The recent history shows presses, releases, clicks, drags, signed wheel/pan counts and topology changes with boot-relative timestamps. Gestures are tracked separately for each button on each device. Unplugging a mouse or resynchronizing an overrun abandons incomplete gestures. Press `q` or Escape to return to the shell. Starting the command without a connected mouse preserves the screen and prints a diagnostic.

Existing readers get whole `menios_pointer_event_t` records from the shared motion stream. A record contains boot-relative nanoseconds, X/Y, vertical and horizontal wheel movement, buttons and absolute-axis flags. Relative axes are counts and absolute axes use the device's logical units. Empty reads return `EAGAIN`. A reader can wait for `POLLIN` and set per-open acceleration with `MENIOS_POINTER_SET_ACCEL`. The default gain is one.

For source-aware input, open the same device and call `MENIOS_POINTER_SUBSCRIBE` before enumeration. Use `MENIOS_POINTER_NEXT` starting at ID zero, then pass back each returned ID until `ENOENT`. The enumeration includes stationary devices. Each subscribed open description reads its own sequence of `menios_pointer_record_t` records for motion, attachment and removal. Readers share a 64-record history. A subscriber that falls behind receives `MENIOS_POINTER_RESYNC` and can enumerate again. [Pointer ioctl and record formats](../../include/menios/pointer.h)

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
