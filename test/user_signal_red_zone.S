#include <menios/syscall.h>

.text
.globl signal_red_zone_probe
.type signal_red_zone_probe, @function
// Signal this process with the PID and signal supplied by the caller.
// Keep RSP fixed from the first store through the last comparison.
signal_red_zone_probe:
    movq $-128, %rcx
.Lfill:
    movb %cl, (%rsp,%rcx)
    incq %rcx
    jne .Lfill

    movl $SYS_KILL, %eax
    syscall

    movq $-128, %rcx
.Lverify:
    cmpb %cl, (%rsp,%rcx)
    jne .Lchanged
    incq %rcx
    jne .Lverify
    movl $1, %eax
    ret
.Lchanged:
    xorl %eax, %eax
    ret
.size signal_red_zone_probe, .-signal_red_zone_probe
.section .note.GNU-stack,"",@progbits
