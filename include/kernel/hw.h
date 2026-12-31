#ifndef MENIOS_INCLUDE_KERNEL_HW_H
#define MENIOS_INCLUDE_KERNEL_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Names in a binding have static lifetime. An empty binding denotes an unclaimed device.
typedef struct {
  const char* name;
  const char* driver;
  int probe_error; // zero for a successful match, negative errno on probe failure
} hardware_binding_t;

void hardware_initialize(void);
int fw_cfg_read_boot_utc(uint64_t* utc);
bool hardware_tls_clock_snapshot(char** out, size_t* size);
// Boot and hotplug enumerators publish records. Source names have static lifetime. Addresses and details are copied.
void hardware_publish(const char* source, const char* address, hardware_binding_t binding,
                      const char* details, ...);
void hardware_remove(const char *source, const char *address);
bool hardware_lookup(const char* source, const char* address, hardware_binding_t* binding);
bool hardware_snapshot(char** out, size_t* size);

#endif
