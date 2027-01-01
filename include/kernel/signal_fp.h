#ifndef MENIOS_KERNEL_SIGNAL_FP_H
#define MENIOS_KERNEL_SIGNAL_FP_H

#include <kernel/proc.h>
#include <menios/signal_frame.h>
#include <string.h>

/* Kernel C does not use FP. Some delivery paths inspect a ready task before
 * the context switch has installed its registers on this processor. */
typedef struct {
  uint8_t bytes[512];
} __attribute__((aligned(16))) signal_fx_image_t;

static inline void signal_fp_export(proc_info_p task, bool live, menios_signal_fp_t* out) {
  signal_fx_image_t image = {.bytes = {[0]=0x7f,[1]=3,[24]=0x80,[25]=0x1f}};
#ifndef MENIOS_HOST_TEST
  if(live) {
    asm volatile("fxsave64 %0" : "+m"(image));
  } else if(task->fp_saved) {
    const void* saved = (const void*)(((uintptr_t)task->fp_storage + 15) & ~(uintptr_t)15);
    memcpy(&image, saved, sizeof(image));
  }
#else
  (void)task; (void)live;
#endif
  memcpy(out->environment, image.bytes, sizeof(out->environment));
  out->environment[5] = 0; // reserved byte following the abridged tag word
  unsigned top = (image.bytes[3] >> 3) & 7;
  for(unsigned i = 0; i < 8; ++i) {
    if(image.bytes[4] & (1u << ((top + i) & 7))) {
      memcpy(out->st[i], image.bytes + 32 + 16*i, 10);
    }
  }
  memcpy(out->xmm, image.bytes + 160, sizeof(out->xmm));
}

static inline bool signal_fp_restore(const menios_signal_fp_t* in) {
  signal_fx_image_t image = {0};
  uint32_t mask = 0, mxcsr;
#ifndef MENIOS_HOST_TEST
  asm volatile("fxsave64 %0" : "+m"(image));
  memcpy(&mask, image.bytes + 28, sizeof(mask));
#endif
  if(!mask) mask = 0xffbf;
  memcpy(&mxcsr, in->environment + 24, sizeof(mxcsr));
  if(mxcsr & ~mask) return false;
  memcpy(image.bytes, in->environment, sizeof(in->environment));
  for(unsigned i = 0; i < 8; ++i) memcpy(image.bytes + 32 + 16*i, in->st[i], 10);
  memcpy(image.bytes + 160, in->xmm, sizeof(in->xmm));
#ifndef MENIOS_HOST_TEST
  asm volatile("fxrstor64 %0" :: "m"(image) : "memory");
#endif
  return true;
}
#endif
