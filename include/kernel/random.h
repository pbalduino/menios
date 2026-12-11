#ifndef MENIOS_KERNEL_RANDOM_H
#define MENIOS_KERNEL_RANDOM_H

#include <kernel/file.h>
#include <kernel/pci.h>
#include <kernel/syscall.h>

#define RANDOM_SEED_BYTES 80
void virtio_rng_probe(const pci_device_location_t* loc, uint32_t vendor_device);
void random_initialize(void);
void random_bind_generation(const volatile uint64_t* id);
uint64_t random_generation(void);
bool random_seed(const uint8_t seed[RANDOM_SEED_BYTES], uint64_t generation);
uint64_t random_syscall(syscall_frame_t* frame);
int random_file_flags(file_t* file, int cmd, unsigned flags);
#endif
