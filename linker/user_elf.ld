ENTRY(_start)
SECTIONS
{
  . = 0x0000000000400000;

  .text : {
    *(.text*)
  }

  .rodata : {
    *(.rodata*)
    *(.rodata.str*)
  }

  .data : {
    *(.data*)
  }

  /* x86-64 local-exec TLS uses negative offsets from the thread pointer. */
  . = ALIGN(MAX(16, MAX(ALIGNOF(.tdata), ALIGNOF(.tbss))));
  .tdata : { __menios_tls_image = .; *(.tdata .tdata.*) }
  .tbss : { *(.tbss .tbss.* .tcommon) }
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
  }
}
