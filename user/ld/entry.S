.text
.global _start
_start:
  mov %rsp,%rdi
  call ld_start
  lea ld_initialize(%rip),%rdx
  lea ld_finalize(%rip),%rcx
  jmp *%rax
.section .note.GNU-stack,"",@progbits
