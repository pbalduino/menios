#include <kernel/percpu.h>
#include <kernel/proc.h>

#undef current
// Retain the linked BSP symbol for early boot and debugger inspection.
DEFINE_PERCPU(proc_info_p, current) = &kernel_process_info;

proc_info_p* proc_current_slot(void) {
  return &this_cpu(current);
}
