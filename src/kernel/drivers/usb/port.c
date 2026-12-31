#include <kernel/dma.h>
#include <kernel/heap.h>
#include <kernel/tsc.h>
#include <usb_port.h>

/* Keep the original allocation when the controller needs an aligned subrange. */
typedef struct {
  dma_buffer_t dma;
} usb_allocation_t;

void* usb_dma_alloc(size_t align, size_t bytes) {
  dma_buffer_t dma;
  if (align < sizeof(usb_allocation_t))
    align = sizeof(usb_allocation_t);
  if (!bytes || (align & (align - 1)) || bytes > SIZE_MAX - PAGE_SIZE - align ||
      !dma_buffer_alloc(&dma, bytes + align, align, DMA_DEFAULT_MAX_PHYS, true))
    return NULL;
  usb_allocation_t* header = (void*)((char*)dma.virt + align - sizeof(*header));
  header->dma = dma;
  return header + 1;
}

void* usb_heap_alloc(size_t count, size_t size) {
  if (!size || count > (SIZE_MAX - sizeof(usb_allocation_t)) / size)
    return NULL;
  usb_allocation_t* header = kcalloc(1, sizeof(*header) + size * count);
  return header ? header + 1 : NULL;
}

void usb_alloc_free(void* p) {
  if (!p)
    return;
  usb_allocation_t* header = (usb_allocation_t*)p - 1;
  dma_buffer_t dma = header->dma;
  if (dma.page_count)
    dma_buffer_free(&dma);
  else
    kfree(header);
}

void usb_delay_us(unsigned us) {
  uint64_t start = ns_from_boot();
  while ((uint64_t)ns_from_boot() - start < (uint64_t)us * 1000)
    __asm__ volatile("pause");
}
