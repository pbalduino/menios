# Hardware inventory

In Mosh, run:

```sh
lsh | less
```

Space advances one screen, Enter advances one screen row, `b` goes back one screen, and `q` returns to Mosh. The meniOS pager wraps long rows to the console width and keeps visited rows so you can go back. To save the full report, run `lsh > /home/hardware.txt`. You can reopen it with `less /home/hardware.txt`.

Each entry starts with the discovery source, its address or namespace path, and a hardware name. A device with no matching driver appears as `Unknown`. The next line gives the driver and available identifiers. For example, QEMU with two Ethernet controllers can produce:

```text
PCI 0000:00:05.0  Intel 82540EM Ethernet controller
  driver=e1000 id=8086:100e class=02/00/00 (Ethernet controller) rev=03 interface=eth0
PCI 0000:00:06.0  Unknown
  driver=none id=10ec:8139 class=02/00/00 (Ethernet controller) rev=20
```

For an unsupported PCI device on a physical machine, keep the entire entry. The address identifies this particular function, the vendor/device pair identifies the model, and the class/subclass/programming-interface tuple describes its function. A matched driver that reports an initialization error includes a negative errno in `probe_error`.

ACPI records include the namespace path and firmware identifiers when available. A `pci=` field connects an ACPI entry or attached SATA disk to its PCI controller or function. Addresses and device names depend on the machine. USB entries include the bus, device address, interface number, parent hub and port. Opening the report again after insertion or removal shows the current inventory. [Kernel hardware inventory](../architecture/hardware.md)
