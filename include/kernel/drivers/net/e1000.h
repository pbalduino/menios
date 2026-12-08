#ifndef MENIOS_INCLUDE_KERNEL_DRIVERS_NET_E1000_H
#define MENIOS_INCLUDE_KERNEL_DRIVERS_NET_E1000_H

#include <kernel/pci.h>
#include <stdbool.h>

bool e1000_supported(uint32_t vendor_device);
// 0 on success, negative errno on failure. Called during boot PCI enumeration.
int e1000_pci_probe(const pci_device_location_t* location, uint32_t vendor_device);

#endif
