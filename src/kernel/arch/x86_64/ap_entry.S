    .text
    .globl smp_enter_stack
    .type smp_enter_stack, @function
smp_enter_stack:
    movq %rdi, %rsp
    movq %rsi, %rdi
    xorq %rbp, %rbp
    call smp_ap_idle
    ud2
    .section .note.GNU-stack,"",@progbits
