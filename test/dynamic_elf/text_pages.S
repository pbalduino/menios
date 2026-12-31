.text
.p2align 12
.globl text_pages
.type text_pages,@function
text_pages:
.rept 16
  mov $VERSION,%eax
  ret
  .balign 4096,0x90
.endr
.size text_pages,.-text_pages
.section .note.GNU-stack,"",@progbits
