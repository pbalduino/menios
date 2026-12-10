#ifndef MENIOS_KERNEL_FUTEX_H
#define MENIOS_KERNEL_FUTEX_H
#include <kernel/proc.h>
#include <kernel/syscall.h>

uint64_t futex_syscall(syscall_frame_t* frame);
void futex_release_owned(proc_info_p task);
void proc_update_donations(void);
#endif
