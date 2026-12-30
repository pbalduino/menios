.text
.global _start
_start:
  mov %rsp,%rdi
  call ld_start
  xor %edx,%edx
  jmp *%rax
.section .note.GNU-stack,"",@progbits
