#ifndef MENIOS_SYS_SELECT_H
#define MENIOS_SYS_SELECT_H
#include <signal.h>
#include <stdint.h>
#include <sys/time.h>
#include <time.h>

#define FD_SETSIZE 256
typedef struct { uint64_t bits[FD_SETSIZE / 64]; } fd_set;
static inline void FD_ZERO(fd_set* set) {
  for(unsigned i = 0; i < FD_SETSIZE / 64; ++i) { set->bits[i] = 0; }
}
static inline void FD_SET(int fd, fd_set* set) {
  if((unsigned)fd < FD_SETSIZE) { set->bits[fd/64] |= UINT64_C(1) << (fd%64); }
}
static inline void FD_CLR(int fd, fd_set* set) {
  if((unsigned)fd < FD_SETSIZE) { set->bits[fd/64] &= ~(UINT64_C(1) << (fd%64)); }
}
static inline int FD_ISSET(int fd, const fd_set* set) {
  return (unsigned)fd < FD_SETSIZE && ((set->bits[fd/64] >> (fd%64)) & 1);
}
#ifdef __cplusplus
extern "C" {
#endif
int select(int nfds, fd_set* read, fd_set* write, fd_set* except, struct timeval* timeout);
int pselect(int nfds, fd_set* read, fd_set* write, fd_set* except, const struct timespec* timeout,
            const sigset_t* mask);
#ifdef __cplusplus
}
#endif
#endif
