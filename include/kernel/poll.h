#ifndef MENIOS_KERNEL_POLL_H
#define MENIOS_KERNEL_POLL_H
#include <kernel/syscall.h>
#include <kernel/file.h>
#include <poll.h>

typedef struct poll_subscription {
  struct poll_subscription* next;
  file_t* file;
  struct proc_info_t* group;
  int fd;
  short events;
  void (*changed)(void*);
  void* context;
  void (*final)(struct poll_subscription*);
} poll_subscription_t;

// Caller holds the file reference through detach. Notification callbacks may
// only mark/wake a waiter; they run under poll_lock and must not enter a backend.
void poll_subscribe(poll_subscription_t* sub);
void poll_unsubscribe(poll_subscription_t* sub);
void poll_file_notify(file_t* file, short events);
void poll_fd_closed(struct proc_info_t* group, int fd, file_t* file);
void poll_file_final(file_t* file);
void poll_tick(void);
uint64_t epoll_syscall(syscall_frame_t* frame);
uint64_t poll_syscall(syscall_frame_t* frame);
#endif
