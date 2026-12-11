#ifndef MENIOS_KERNEL_VM_LAYOUT_H
#define MENIOS_KERNEL_VM_LAYOUT_H

/* Also preprocessed into the static SDK linker script. Limits are exclusive. */
#define VM_USER_LIMIT    0x0000800000000000
#define VM_TEXT_BASE     0x00400000
#define VM_RODATA_BASE   0x08000000
#define VM_DATA_BASE     0x10000000
#define VM_IMAGE_LIMIT   0x30000000
#define VM_STACK_TOP     0x3ffff000
#define VM_STACK_SIZE    0x00100000
#define VM_MMAP_BASE     0x40000000
#define VM_MMAP_LIMIT    0x80000000
#define VM_LAYOUT_GUARD  0x1000

#endif
