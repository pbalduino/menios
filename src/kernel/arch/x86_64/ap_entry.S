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
    .macro smp_handler name, handler
    .globl \name
    .type \name, @function
\name:
    # Clear live AC and DF while preserving the hardware interrupt frame.
    pushfq
    andq $~((1 << 18) | (1 << 10)), (%rsp)
    popfq
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    movq %rsp, %rbp
    andq $-16, %rsp
    call \handler
    movq %rbp, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    iretq

    .endm
    smp_handler smp_ipi_entry, smp_ipi_received
    smp_handler smp_timer_entry, smp_timer_tick
    smp_handler smp_tlb_entry, smp_tlb_interrupt

    .globl smp_spurious_entry
smp_spurious_entry:
    iretq
