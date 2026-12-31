#pragma once
#include <types.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <kernel/pmm.h>
#include <kernel/serial.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uintptr_t pcidev_t;

#define __packed __attribute__((packed))
#define __printf(a,b) __attribute__((format(__printf__,a,b)))
#define CONFIG(option) CONFIG_##option
#define CONFIG_LP_ARCH_X86 1
#define CONFIG_LP_USB_HUB 1
#define CONFIG_LP_USB_HID 1
#define CONFIG_LP_USB_MSC 1
#define CONFIG_LP_USB_PCI 0
#define CONFIG_LP_USB_XHCI_MTK_QUIRK 0
#define CONFIG_LP_USB_EHCI_HOSTPC_ROOT_HUB_TT 0
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define read32(p) (*(volatile uint32_t *)(p))
#define mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define wmb() __atomic_thread_fence(__ATOMIC_RELEASE)

void *usb_dma_alloc(size_t align, size_t bytes);
void *usb_heap_alloc(size_t count, size_t size);
void usb_alloc_free(void *p);
void usb_delay_us(unsigned us);
#define dma_malloc(n) usb_dma_alloc(64,n)
#define dma_memalign(a,n) usb_dma_alloc(a,n)
#define memalign(a,n) usb_dma_alloc(a,n)
#define malloc(n) usb_heap_alloc(1,n)
#define calloc(n,s) usb_heap_alloc(n,s)
#define div_round_up(a,b) (((a)+(b)-1)/(b))
#define xmalloc(n) usb_heap_alloc(1,n)
#define xzalloc(n) usb_heap_alloc(1,n)
#define free(p) usb_alloc_free(p)
#define dma_initialized() true
/* Caller buffers may span non-contiguous kernel pages. Use controller bounce buffers. */
#define dma_coherent(p) false
#define printf serial_printf
#define vprintf serial_vprintf
#define udelay usb_delay_us
#define mdelay(ms) usb_delay_us((ms) * 1000u)

static inline void *phys_to_virt(uintptr_t p) {
  return p ? (void *)physical_to_virtual(p) : NULL;
}
static inline uintptr_t virt_to_phys(const volatile void *p) {
  return p ? virtual_to_physical((uintptr_t)p) : 0;
}
