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

    .text
    .globl smp_ipi_entry
    .type smp_ipi_entry, @function
smp_ipi_entry:
    cld
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rdi
    pushq %rsi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %rbp
    movq %rsp, %rbp
    andq $-16, %rsp
    call smp_ipi_received
    movq %rbp, %rsp
    popq %rbp
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rsi
    popq %rdi
    popq %rdx
    popq %rcx
    popq %rax
    iretq

    .globl smp_spurious_entry
smp_spurious_entry:
    iretq
