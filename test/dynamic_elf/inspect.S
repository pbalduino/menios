.text
.global _start
_start:
  mov %rsp,%rdi
  call inspect_stack
  test %rax,%rax
  jz 1f
  jmp *%rax
1:
  mov $60,%eax
  mov $99,%edi
  syscall
.section .note.GNU-stack,"",@progbits
