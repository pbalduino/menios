/* The fixture links one SDK libc into ET_EXEC. Each thread uses the existing
   pthread ABI. Static startup symbols are unused by crt0-dynamic. */
SECTIONS {
  .menios.tcb : ALIGN(16) { KEEP(*(.menios.tcb)) }
  __menios_tls_size = 0;
  __menios_tls_initialized = 0;
  __menios_tls_image = ADDR(.menios.tcb);
  __menios_tls_align = 16;
}
INSERT AFTER .data;
