.text
.global _start
.type _start,@function
_start:
  xor %ebp,%ebp
  mov %r8,%r10
  mov %rdx,%r9                      # loader initialize
  mov %rcx,%r8                      # loader finalize
  mov (%rsp),%r12                   # argc
  lea 8(%rsp),%r13                  # argv
  lea 8(%r13,%r12,8),%r14           # envp
  mov %r12,%rdi
  mov %r13,%rsi
  mov %r14,%rdx
  mov %r9,%rcx
  mov %r10,%r9
  call __menios_init_dynamic_libc
  mov %r12,%rdi
  mov %r13,%rsi
  mov %r14,%rdx
  call main
  mov %eax,%edi
  call exit
  ud2
.size _start,.-_start
.section .note.GNU-stack,"",@progbits
