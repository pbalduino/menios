#include <kernel/proc.h>
#include <kernel/serial.h>
#include <types.h>
#include <sys/mman.h>

void *sbrk(intptr_t increment) {
  proc_info_p owner = proc_group(current);
  if(owner->heap == 0 && owner->brk == 0) {
    serial_printf("sbrk: ERROR: Heap was not initialized.\n");
    return MAP_FAILED;
  }

  serial_printf("sbrk: increment: %lx\n", increment);
  serial_printf("sbrk: curr brk: %lx\n", owner->brk);

  uintptr_t new_brk = owner->brk + increment;
  uintptr_t old_brk = owner->brk;

  if(increment > RLIMIT_DATA ||
    new_brk < owner->heap) {
    return MAP_FAILED;
  }

  owner->brk = new_brk;

  serial_printf("sbrk: new brk: %lx\n", new_brk);

  return (void*)old_brk;
}