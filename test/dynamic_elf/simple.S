.section .interp,"a"
.asciz "/lib/ld-menios-x86-64.so.1"
.text
.global _start
_start:
  mov $60,%eax
  xor %edi,%edi
  syscall
.section .note.GNU-stack,"",@progbits
