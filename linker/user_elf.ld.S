#include <kernel/vm_layout.h>
ENTRY(_start)
PHDRS
{
  text PT_LOAD FLAGS(5);
  rodata PT_LOAD FLAGS(4);
  data PT_LOAD FLAGS(6);
  tls PT_TLS FLAGS(4);
  stack PT_GNU_STACK FLAGS(6);
}
SECTIONS
{
  . = VM_TEXT_BASE;

  .text : {
    *(.text* .init .fini)
  } :text
  ASSERT(. <= VM_RODATA_BASE - VM_LAYOUT_GUARD, "text exceeds its VM window")
  . = VM_RODATA_BASE;

  .rodata : {
    *(.rodata*)
    *(.eh_frame* .gcc_except_table*)
  } :rodata
  .note.gnu.build-id : { *(.note.gnu.build-id) } :rodata
  ASSERT(. <= VM_DATA_BASE - VM_LAYOUT_GUARD, "rodata exceeds its VM window")
  . = VM_DATA_BASE;

  .data : {
    *(.data* .got*)
  } :data

  .preinit_array ALIGN(8) : SUBALIGN(8) {
    __preinit_array_start = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.preinit_array.*)))
    KEEP(*(.preinit_array))
    __preinit_array_end = .;
  } :data
  ASSERT(SIZEOF(.preinit_array) % 8 == 0, "invalid .preinit_array pointer array")

  .init_array ALIGN(8) : SUBALIGN(8) {
    __init_array_start = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    __init_array_end = .;
  } :data
  ASSERT(SIZEOF(.init_array) % 8 == 0, "invalid .init_array pointer array")

  .fini_array ALIGN(8) : SUBALIGN(8) {
    __fini_array_start = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
    KEEP(*(.fini_array))
    __fini_array_end = .;
  } :data
  ASSERT(SIZEOF(.fini_array) % 8 == 0, "invalid .fini_array pointer array")

  /* x86-64 local-exec TLS uses negative offsets from the thread pointer. */
  . = ALIGN(MAX(16, MAX(ALIGNOF(.tdata), ALIGNOF(.tbss))));
  .tdata : { __menios_tls_image = .; *(.tdata .tdata.*) } :data :tls
  .tbss : { *(.tbss .tbss.* .tcommon) } :data :tls
  __menios_tls_align = MAX(16, MAX(ALIGNOF(.tdata), ALIGNOF(.tbss)));
  __menios_tls_initialized = SIZEOF(.tdata);
  __menios_tls_size = ALIGN(MAX(SIZEOF(.tdata),
      SIZEOF(.tbss) ? ADDR(.tbss) + SIZEOF(.tbss) - ADDR(.tdata) : 0),
      MAX(1, MAX(ALIGNOF(.tdata), ALIGNOF(.tbss))));

  .bss (NOLOAD) : {
    . = ALIGN(__menios_tls_align);
    . += ALIGN(__menios_tls_size, __menios_tls_align);
    KEEP(*(.menios.tcb))
    *(.bss*)
    *(COMMON)
  } :data
  ASSERT(. <= VM_IMAGE_LIMIT, "data exceeds its VM window")
}
