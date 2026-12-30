#ifndef MENIOS_KERNEL
#include <menios/image.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <stdint.h>
#include <sys/errno.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef MENIOS_HOST_TEST
#if defined(__linux__)
#define MENIOS_HOST_MAP_ANONYMOUS 0x20
#elif defined(__APPLE__)
#define MENIOS_HOST_MAP_ANONYMOUS 0x1000
#else
#define MENIOS_HOST_MAP_ANONYMOUS MAP_ANONYMOUS
#endif
#endif

void* mmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset) {
#ifdef MENIOS_HOST_TEST
  if((flags & MAP_ANONYMOUS) != 0) {
    flags &= ~MAP_ANONYMOUS;
    flags |= MENIOS_HOST_MAP_ANONYMOUS;
  }
#endif

  long rc = __menios_syscall6(SYS_MMAP,
                              (long)addr,
                              (long)length,
                              (long)prot,
                              (long)flags,
                              (long)fd,
                              (long)offset);

  if(rc < 0) {
    errno = (int)(-rc);
    return MAP_FAILED;
  }

  errno = 0;

  return (void*)(uintptr_t)rc;
}

#ifndef MENIOS_HOST_TEST
int getpagesize(void) {
  long rc = __menios_syscall0(SYS_GETPAGESIZE);
  if(rc < 0) { errno = (int)-rc; return -1; }
  return (int)rc;
}

#endif

int mprotect(void* addr, size_t length, int prot) {
  long rc = __menios_syscall3(SYS_MPROTECT, (long)addr, length, prot);
  if(rc < 0) { errno = (int)-rc; return -1; }
  return 0;
}

void* menios_map_image(int fd, void* hint, size_t span, size_t alignment,
                       const menios_image_segment_t* segments, size_t count) {
  long rc = __menios_syscall6(SYS_MAP_IMAGE, fd, (long)hint, span, alignment, (long)segments, count);
  if(rc < 0) { errno = (int)-rc; return MAP_FAILED; }
  return (void*)rc;
}

int munmap(void* addr, size_t length) {
  long rc = __menios_syscall2(SYS_MUNMAP, (long)addr, (long)length);

  if(rc < 0) {
    errno = (int)(-rc);
    return -1;
  }

  errno = 0;
  return 0;
}
#endif
