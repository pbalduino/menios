; Exercise the production entry saves/restores in userspace. Only IRET is
; replaced: hardware frame restoration is validated by native QEMU boots.
%define iretq ret
%include "src/kernel/arch/x86_64/lidt.s"
%undef iretq

section .data
global handler_alignment, handler_flags
handler_alignment: dq 0
handler_flags: dq 0

section .text
global exercise_keyboard_entry
exercise_keyboard_entry:
  sub rsp, 8
  mov rax, 1
  mov rcx, 2
  mov rdx, 3
  mov rsi, 4
  mov rdi, 5
  mov r8, 6
  mov r9, 7
  mov r10, 8
  mov r11, 9
  pushfq
  or qword [rsp], (1 << 18) | (1 << 10)
  popfq
  call ps2kb_isr_handler
  cld
  cmp rax, 1
  jne .failed
  cmp rcx, 2
  jne .failed
  cmp rdx, 3
  jne .failed
  cmp rsi, 4
  jne .failed
  cmp rdi, 5
  jne .failed
  cmp r8, 6
  jne .failed
  cmp r9, 7
  jne .failed
  cmp r10, 8
  jne .failed
  cmp r11, 9
  jne .failed
  xor eax, eax
  add rsp, 8
  ret
.failed:
  mov eax, 1
  add rsp, 8
  ret

ps2kb_handler:
  mov rax, rsp
  and eax, 15
  mov [rel handler_alignment], rax
  pushfq
  pop qword [rel handler_flags]
  xor rax, rax
  xor rcx, rcx
  xor rdx, rdx
  xor rsi, rsi
  xor rdi, rdi
  xor r8, r8
  xor r9, r9
  xor r10, r10
  xor r11, r11
  ret
