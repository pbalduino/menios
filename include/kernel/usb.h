#pragma once
#include <kernel/pci.h>
int usb_pci_probe(const pci_device_location_t* pci, uint32_t id, uint8_t interface);
void usb_start_worker(void);
