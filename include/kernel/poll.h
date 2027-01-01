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
  bool fd_closed;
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
// A backend owns the list and protects membership and notifications with its
// IRQ-safe device lock. A final close removes the file before storage is freed.
static inline void poll_device_add(file_t** head, file_t* file) {
  file->device_next = *head;
  *head = file;
}
static inline void poll_device_remove(file_t** head, file_t* file) {
  while(*head && *head != file) { head = &(*head)->device_next; }
  if(*head) { *head = file->device_next; }
}
static inline void poll_device_notify(file_t* head, short events) {
  for(file_t* f = head; f; f = f->device_next) { poll_file_notify(f, events); }
}
void poll_fd_closed(struct proc_info_t* group, int fd, file_t* file);
void poll_file_final(file_t* file);
void poll_tick(void);
uint64_t epoll_syscall(syscall_frame_t* frame);
uint64_t poll_syscall(syscall_frame_t* frame);
#ifdef MENIOS_UACCESS_SELFTEST
bool poll_copy_out_selftest(void);
#endif
#endif
