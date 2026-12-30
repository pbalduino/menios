/* The fixture links one SDK libc into ET_EXEC. Each thread uses the existing
   pthread context. Per-module ELF TLS belongs to the dynamic TLS phase. */
SECTIONS {
  .menios.tcb : ALIGN(16) { KEEP(*(.menios.tcb)) }
  __menios_tls_size = 0;
  __menios_tls_initialized = 0;
  __menios_tls_image = ADDR(.menios.tcb);
  __menios_tls_align = 16;
  ASSERT(SIZEOF(.tdata) + SIZEOF(.tbss) == 0, "fixture requires dynamic TLS")
}
INSERT AFTER .data;
