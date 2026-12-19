    .section .text
    .globl _start
    .type _start, @function

    .extern main
    .extern exit
    .extern __menios_init_libc
    .extern __menios_fini_libc

_start:
    xor    %ebp, %ebp

    // Every call site needs a 16-byte aligned stack. Preserve the entry
    // arguments and main's result in callee-saved registers across libc.
    and    $-16, %rsp
    mov    %rdi, %r12
    mov    %rsi, %r13
    mov    %rdx, %r14
    call   __menios_init_libc
    mov    %r12, %rdi
    mov    %r13, %rsi
    mov    %r14, %rdx
    call   main

    mov    %eax, %r12d
    mov    %eax, %edi
    call   __menios_fini_libc
    mov    %r12d, %edi
    call   exit

1:
    hlt
    jmp 1b

    .size _start, . - _start

    .section .note.GNU-stack,"",@progbits
