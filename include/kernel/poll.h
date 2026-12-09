#ifndef MENIOS_KERNEL_POLL_H
#define MENIOS_KERNEL_POLL_H
#include <kernel/syscall.h>
#include <poll.h>
void poll_notify(void);
void poll_tick(void);
uint64_t poll_syscall(syscall_frame_t* frame);
#endif
