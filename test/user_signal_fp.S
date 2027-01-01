#include <menios/syscall.h>
.text
.globl signal_fp_clobber
.type signal_fp_clobber,@function
signal_fp_clobber:
    fninit
    ldmxcsr .Ldefault_mxcsr(%rip)
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    pxor %xmm\n,%xmm\n
    .endr
    ret

// Hold live register values until a signal is delivered. pid=0 selects
// asynchronous delivery. The handler changes every XMM register and the x87 state.
.globl signal_fp_probe
.type signal_fp_probe,@function
signal_fp_probe:
    pushq %rbp
    movq %rsp,%rbp
    subq $1536,%rsp
    fxsave64 0(%rsp)
    movq %rdi,%r8
    fninit
    fldpi
    fld1
    fldcw .Lround_control(%rip)
    ldmxcsr .Lround_mxcsr(%rip)
    leaq .Lvalues(%rip),%rax
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    movdqa (16*\n)(%rax),%xmm\n
    .endr
    fxsave64 512(%rsp)
    movl $1,signal_fp_armed(%rip)
    testl %esi,%esi
    jz .Lawait
    movl %esi,%edi
    movl %edx,%esi
    movl $SYS_KILL,%eax
    syscall
.Lawait:
    cmpl $0,(%r8)
    jne .Lverify_fp
    pause
    jmp .Lawait
.Lverify_fp:
    fxsave64 1024(%rsp)
    leaq 512(%rsp),%rsi
    leaq 1024(%rsp),%rdi
    movl (%rsi),%eax
    cmpl (%rdi),%eax
    jne .Lfail_fp
    movb 4(%rsi),%al
    cmpb 4(%rdi),%al
    jne .Lfail_fp
    movl 24(%rsi),%eax
    cmpl 24(%rdi),%eax
    jne .Lfail_fp
    .irp off,32,48
    movq \off(%rsi),%rax
    cmpq \off(%rdi),%rax
    jne .Lfail_fp
    movw 8+\off(%rsi),%ax
    cmpw 8+\off(%rdi),%ax
    jne .Lfail_fp
    .endr
    addq $160,%rsi
    addq $160,%rdi
    movl $32,%ecx
    repe cmpsq
    jne .Lfail_fp
    movl $1,%eax
    jmp .Lrestore_fp
.Lfail_fp:
    xorl %eax,%eax
.Lrestore_fp:
    fxrstor64 0(%rsp)
    leave
    ret
.section .rodata
.balign 16
.Lvalues:
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    .quad 0x0123456789abcdef-\n,0xfedcba9876543210+\n
    .endr
.Ldefault_mxcsr: .long 0x1f80
.Lround_mxcsr: .long 0x3f80
.Lround_control: .short 0x077f
.section .note.GNU-stack,"",@progbits
