// IRQs are masked. Only the annotated REP can return a partial transfer.
// Arguments are destination, source, byte count and SMAP enablement.
.text
.globl x86_copy_user_bytes
.type x86_copy_user_bytes,@function
x86_copy_user_bytes:
    movl %ecx,%r8d
    movq %rdx,%rcx
    testl %r8d,%r8d
    jz .Ltransfer
    stac
.Ltransfer:
    rep movsb
.Lcleanup:
    testl %r8d,%r8d
    jz .Ldone
    clac
.Ldone:
    movq %rcx,%rax
    ret
.size x86_copy_user_bytes,.-x86_copy_user_bytes
.pushsection menios_ex_table,"a",@progbits
.balign 8
    .quad .Ltransfer,.Lcleanup
.popsection
.section .note.GNU-stack,"",@progbits
