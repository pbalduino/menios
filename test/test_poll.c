#define MENIOS_TEST_REAL_POLL
#include "test_tcp_socket.c"
#include "../src/kernel/fs/core/pipe.c"
#include "../src/kernel/fs/core/poll.c"
#include "../src/kernel/fs/core/epoll.c"

void kcondvar_signal(kcondvar_t* cv) { (void)cv; }
useconds_t unix_time_us(void) { return now/1000; }
void proc_signal_set_blocked(proc_info_p p, uint32_t mask) {
  p->signal_blocked = mask & SIGNAL_ALLOWED_MASK & ~(sigbit(SIGSTOP)|sigbit(SIGKILL));
}
static unsigned cycles, action;
enum { SHUT_PEER_READ = 6, MAKE_OUTPUT_READONLY };
static int event_fd;
void poll_test_cycle(void) {
  cycles++; now+=1000000;
  if(action==1) { file_write(current->files[event_fd].file,"x",1); }
  if(action==2) { pending=true; }
  if(action==4) {
    TEST_ASSERT_EQUAL_UINT(sigbit(SIGTERM),current->signal_blocked);
    pending=true;
  }
  if(action==5) {
    file_t* original = proc_file_get(current, event_fd, NULL);
    proc_file_close(current, event_fd);
    TEST_ASSERT_EQUAL_INT(event_fd, proc_file_install_at(current, event_fd, original, 0));
    file_unref(original);
  }
  if(action==3) { proc_file_close(current,event_fd); }
  if(action == SHUT_PEER_READ) {
    TEST_ASSERT_EQUAL_INT(0, call(SYS_SOCKET_SHUTDOWN, event_fd, SHUT_RD, 0, 0, 0, 0));
  }
  if(action == MAKE_OUTPUT_READONLY) { l1.writable = 0; }
  action=0; net_tcp_poll(); poll_tick();
  TEST_ASSERT_LESS_THAN_UINT(1000,cycles);
}
static int poll_call(struct pollfd* fds, nfds_t count, int timeout) {
  syscall_frame_t frame={.rdi=(uintptr_t)fds,.rsi=count,.rdx=(uint64_t)timeout};
  return (int)poll_syscall(&frame);
}
static void pair(int fds[2]) {
  file_t *r,*w; TEST_ASSERT_EQUAL_INT(0,pipe_create(&r,&w));
  fds[0]=proc_file_install(current,r,0); fds[1]=proc_file_install(current,w,0);
  file_unref(r); file_unref(w);
}
static void test_poll_masks_pipes_and_eof(void) {
  int p[2]; pair(p);
  struct pollfd f[]={{p[0],POLLIN,99},{p[1],POLLOUT,99},{-1,POLLIN,99},{255,0,0}};
  TEST_ASSERT_EQUAL_INT(2,poll_call(f,4,0));
  TEST_ASSERT_EQUAL_INT(0,f[0].revents); TEST_ASSERT_EQUAL_INT(POLLOUT,f[1].revents);
  TEST_ASSERT_EQUAL_INT(0,f[2].revents); TEST_ASSERT_EQUAL_INT(POLLNVAL,f[3].revents);
  char bytes[4096]={0}; TEST_ASSERT_EQUAL_INT(4096,file_write(current->files[p[1]].file,bytes,4096));
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,2,0)); TEST_ASSERT_EQUAL_INT(POLLIN,f[0].revents);
  TEST_ASSERT_EQUAL_INT(0,f[1].revents);
  proc_file_close(current,p[1]);
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,0)); TEST_ASSERT_EQUAL_INT(POLLIN|POLLHUP,f[0].revents);
  TEST_ASSERT_EQUAL_INT(4096,file_read(current->files[p[0]].file,bytes,sizeof(bytes)));
  f[0].events=0; TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,0)); TEST_ASSERT_EQUAL_INT(POLLHUP,f[0].revents);
  proc_file_close(current,p[0]); pair(p); proc_file_close(current,p[0]);
  f[0]=(struct pollfd){p[1],0,0}; TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,0)); TEST_ASSERT_EQUAL_INT(POLLERR,f[0].revents);
}
static void test_poll_wait_deadline_signal_and_validation(void) {
  cycles=action=0;
  TEST_ASSERT_EQUAL_INT(0,poll_call(NULL,0,0));
  TEST_ASSERT_EQUAL_INT(0,poll_call(NULL,0,5)); TEST_ASSERT_EQUAL_INT(5,cycles);
  TEST_ASSERT_NULL(poll_waiters);
  action=2; TEST_ASSERT_EQUAL_INT(-EINTR,poll_call(NULL,0,-1)); pending=false;
  TEST_ASSERT_NULL(poll_waiters);
  int p[2]; pair(p); struct pollfd f={p[0],POLLIN,0};
  event_fd=p[1]; action=1; TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,-1));
  TEST_ASSERT_EQUAL_INT(POLLIN,f.revents); TEST_ASSERT_NULL(poll_waiters);
  int before=live; fail_at=allocations+1;
  TEST_ASSERT_EQUAL_INT(-ENOMEM,poll_call(&f,1,0)); TEST_ASSERT_EQUAL_INT(before,live);
  fail_at=allocations+2;
  TEST_ASSERT_EQUAL_INT(-ENOMEM,poll_call(&f,1,0)); TEST_ASSERT_EQUAL_INT(before,live); fail_at=0;
  TEST_ASSERT_EQUAL_INT(-EINVAL,poll_call(NULL,PROC_MAX_FILES+1,0));
  TEST_ASSERT_EQUAL_INT(-EFAULT,poll_call(NULL,1,0));
  l1.writable=0; TEST_ASSERT_EQUAL_INT(-EFAULT,poll_call(&f,1,0)); l1.writable=1;
}
static void test_poll_copy_out_after_wait(void) {
  int ends[2];
  pair(ends);
  struct pollfd fd = {.fd = ends[0], .events = POLLIN, .revents = -1};
  int live_before = live;
  cycles = 0;
  action = MAKE_OUTPUT_READONLY;
  // The simulated timer advances one tick while the waiter is registered.
  int result = poll_call(&fd, 1, 1);
  l1.writable = 1;
  TEST_ASSERT_EQUAL_INT(-EFAULT, result);
  TEST_ASSERT_EQUAL_UINT(1, cycles);
  TEST_ASSERT_EQUAL_INT(-1, fd.revents);
  TEST_ASSERT_NULL(poll_waiters);
  TEST_ASSERT_EQUAL_INT(live_before, live);
  event_fd = ends[1];
  action = 1;
  TEST_ASSERT_EQUAL_INT(1, poll_call(&fd, 1, 5));
  TEST_ASSERT_EQUAL_INT(POLLIN, fd.revents);
}
static int regular_stat(file_t* file,struct stat* st) { (void)file; st->st_mode=S_IFREG|0600; return 0; }
static const file_ops_t regular_ops={.stat=regular_stat}, unknown_ops={0};
static void test_poll_regular_files_and_unsupported_devices(void) {
  file_t* file=file_create(&regular_ops,NULL,FILE_MODE_READ);
  int fd=proc_file_install(current,file,0); file_unref(file);
  struct pollfd f[2]={{fd,POLLIN|POLLOUT,0},{fd,POLLRDNORM|POLLWRNORM,0}};
  TEST_ASSERT_EQUAL_INT(2,poll_call(f,2,0)); TEST_ASSERT_EQUAL_INT(POLLIN|POLLOUT,f[0].revents);
  TEST_ASSERT_EQUAL_INT(POLLRDNORM|POLLWRNORM,f[1].revents);
  file=file_create(&unknown_ops,NULL,FILE_MODE_READ);
  fd=proc_file_install(current,file,0); file_unref(file);
  f[0]=(struct pollfd){fd,0,0}; TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,0)); TEST_ASSERT_EQUAL_INT(POLLERR,f[0].revents);
}
static bool race_ready;
static short race_poll(file_t* file) {
  (void)file;
  if(race_ready) { return POLLIN; }
  race_ready=true; poll_file_notify(file,POLLIN); return 0;
}
static const file_ops_t race_ops={.poll=race_poll};
static short signal_race_poll(file_t* file) {
  (void)file; pending=true; poll_file_notify(file,POLLIN); return 0;
}
static const file_ops_t signal_race_ops={.poll=signal_race_poll};
static void test_poll_registration_race_and_descriptor_close(void) {
  file_t* file=file_create(&race_ops,NULL,FILE_MODE_READ);
  int fd=proc_file_install(current,file,0); file_unref(file);
  struct pollfd f={fd,POLLRDNORM,0}; cycles=action=0; race_ready=false;
  TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,-1)); TEST_ASSERT_EQUAL_INT(0,cycles);
  TEST_ASSERT_EQUAL_INT(POLLRDNORM,f.revents);
  int p[2]; pair(p); f=(struct pollfd){p[0],POLLIN,0};
  event_fd=p[0]; action=3; TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,-1));
  TEST_ASSERT_EQUAL_INT(POLLNVAL,f.revents); TEST_ASSERT_NULL(poll_waiters);
  file=file_create(&signal_race_ops,NULL,FILE_MODE_READ);
  fd=proc_file_install(current,file,0); file_unref(file); f=(struct pollfd){fd,POLLIN,0};
  TEST_ASSERT_EQUAL_INT(-EINTR,poll_call(&f,1,-1)); pending=false;
  TEST_ASSERT_NULL(poll_waiters);
}
static void test_poll_tcp_connect_accept_halfclose_and_failure(void) {
  int listener=tcp_listener(9010,SOCK_NONBLOCK),client=tcp_connect_to(9010,SOCK_NONBLOCK);
  struct pollfd f[2]={{client,POLLOUT,0},{listener,POLLIN,0}};
  cycles=action=0;
  TEST_ASSERT_TRUE(poll_call(f,2,100)>0); TEST_ASSERT_EQUAL_INT(2,poll_call(f,2,100));
  TEST_ASSERT_EQUAL_INT(POLLOUT,f[0].revents); TEST_ASSERT_EQUAL_INT(POLLIN,f[1].revents);
  int server=call(SYS_ACCEPT,listener,0,0,0,0,0); TEST_ASSERT_TRUE(server>=0);
  f[0]=(struct pollfd){server,POLLIN|POLLRDHUP,0};
  TEST_ASSERT_EQUAL_INT(0,poll_call(f,1,0));
  TEST_ASSERT_EQUAL_INT(2,call(SYS_SENDTO,client,(uintptr_t)"ok",2,0,0,0));
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,100)); TEST_ASSERT_EQUAL_INT(POLLIN,f[0].revents);
  char data[2]; TEST_ASSERT_EQUAL_INT(2,call(SYS_RECVFROM,server,(uintptr_t)data,2,0,0,0));
  TEST_ASSERT_EQUAL_MEMORY("ok",data,2);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SOCKET_SHUTDOWN,client,SHUT_WR,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,100)); TEST_ASSERT_EQUAL_INT(POLLIN|POLLRDHUP,f[0].revents);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SOCKET_SHUTDOWN,server,SHUT_WR,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,0)); TEST_ASSERT_TRUE(f[0].revents&POLLHUP);
  int refused=tcp_connect_to(9011,SOCK_NONBLOCK);
  f[0]=(struct pollfd){refused,POLLOUT,0};
  TEST_ASSERT_EQUAL_INT(1,poll_call(f,1,100)); TEST_ASSERT_TRUE(f[0].revents&POLLERR);
  int error=0; socklen_t size=sizeof(error);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETSOCKOPT,refused,SOL_SOCKET,SO_ERROR,(uintptr_t)&error,(uintptr_t)&size,0));
  TEST_ASSERT_EQUAL_INT(ECONNREFUSED,error);
}
static void check_unix_peer_read_shutdown(int type) {
  struct sockaddr_un addr = {.sun_family=AF_UNIX, .sun_path={0,'s'}};
  socklen_t size = offsetof(struct sockaddr_un, sun_path) + 2;
  int server = call(SYS_SOCKET, AF_UNIX, type, 0, 0, 0, 0);
  int client = call(SYS_SOCKET, AF_UNIX, type, 0, 0, 0, 0);
  TEST_ASSERT_TRUE(server >= 0 && client >= 0);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_BIND, server, (uintptr_t)&addr, size, 0, 0, 0));
  if(type == SOCK_STREAM) {
    TEST_ASSERT_EQUAL_INT(0, call(SYS_LISTEN, server, 1, 0, 0, 0, 0));
  } else {
    struct sockaddr_un client_addr = {.sun_family=AF_UNIX, .sun_path={0,'c'}};
    TEST_ASSERT_EQUAL_INT(0, call(SYS_BIND, client, (uintptr_t)&client_addr, size, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(0, call(SYS_CONNECT, server, (uintptr_t)&client_addr, size, 0, 0, 0));
  }
  TEST_ASSERT_EQUAL_INT(0, call(SYS_CONNECT, client, (uintptr_t)&addr, size, 0, 0, 0));
  if(type == SOCK_STREAM) {
    server = call(SYS_ACCEPT, server, 0, 0, 0, 0, 0);
    TEST_ASSERT_TRUE(server >= 0);
  }

  char byte = 'x';
  for(unsigned i = 0; i < SOCKET_QUEUE_DEPTH; ++i) {
    TEST_ASSERT_EQUAL_INT(1, call(SYS_SENDTO, client, (uintptr_t)&byte, 1, MSG_DONTWAIT, 0, 0));
  }
  TEST_ASSERT_EQUAL_INT(-EAGAIN, call(SYS_SENDTO, client, (uintptr_t)&byte, 1, MSG_DONTWAIT, 0, 0));
  struct pollfd writer = {client, POLLOUT, 0};
  TEST_ASSERT_EQUAL_INT(0, poll_call(&writer, 1, 0));
  event_fd = server;
  action = SHUT_PEER_READ;
  cycles = 0;
  // The timeout bounds a failing test. A notification wakes it on the first cycle.
  TEST_ASSERT_EQUAL_INT(1, poll_call(&writer, 1, 5));
  TEST_ASSERT_EQUAL_UINT(1, cycles);
  TEST_ASSERT_EQUAL_INT(POLLERR, writer.revents);
  TEST_ASSERT_EQUAL_INT(-EPIPE, call(SYS_SENDTO, client, (uintptr_t)&byte, 1, MSG_NOSIGNAL, 0, 0));
  TEST_ASSERT_EQUAL_INT(1, call(SYS_SENDTO, server, (uintptr_t)&byte, 1, MSG_DONTWAIT, 0, 0));
  TEST_ASSERT_EQUAL_INT(1, call(SYS_RECVFROM, client, (uintptr_t)&byte, 1, MSG_DONTWAIT, 0, 0));
}

static void test_poll_unix_stream_peer_read_shutdown(void) { check_unix_peer_read_shutdown(SOCK_STREAM); }
static void test_poll_unix_dgram_peer_read_shutdown(void) { check_unix_peer_read_shutdown(SOCK_DGRAM); }

static void test_poll_udp_empty_datagram_and_error(void) {
  int fd=open_mock(0); struct pollfd f={fd,POLLIN|POLLOUT,0};
  TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,0)); TEST_ASSERT_EQUAL_INT(POLLOUT,f.revents);
  struct sockaddr_in address={.sin_family=AF_INET};
  TEST_ASSERT_EQUAL_INT(0,socket_queue_push(endpoint(fd),NULL,0,&address));
  TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,0)); TEST_ASSERT_EQUAL_INT(POLLIN|POLLOUT,f.revents);
  TEST_ASSERT_EQUAL_INT(1,endpoint(fd)->queue_count);
  endpoint(fd)->error=ENOBUFS; f.events=0;
  TEST_ASSERT_EQUAL_INT(1,poll_call(&f,1,0)); TEST_ASSERT_EQUAL_INT(POLLERR,f.revents);
}
static void count_change(void* value) { ++*(unsigned*)value; }
static void test_targeted_wakes_and_descriptor_aliases(void) {
  int pipes[4][2];
  unsigned counts[5] = {0};
  poll_subscription_t subs[5];
  for(unsigned i=0; i<4; ++i) {
    pair(pipes[i]);
    subs[i] = (poll_subscription_t){.file=current->files[pipes[i][0]].file,.group=current,
      .fd=pipes[i][0],.events=POLLIN,.context=&counts[i],.changed=count_change};
    poll_subscribe(&subs[i]);
  }
  TEST_ASSERT_EQUAL_INT(1,file_write(current->files[pipes[0][1]].file,"x",1));
  TEST_ASSERT_EQUAL_UINT(1,counts[0]);
  TEST_ASSERT_EQUAL_UINT(0,counts[1]+counts[2]+counts[3]);
  int alias = proc_file_dup(current,pipes[0][0],-1,false);
  subs[4] = subs[0]; subs[4].fd=alias; subs[4].context=&counts[4]; poll_subscribe(&subs[4]);
  proc_file_close(current,alias);
  TEST_ASSERT_EQUAL_UINT(1,counts[4]);
  TEST_ASSERT_EQUAL_UINT(1,counts[0]);
  poll_file_notify(subs[0].file,POLLOUT);
  TEST_ASSERT_EQUAL_UINT(1,counts[0]);
  for(unsigned i=0; i<5; ++i) { poll_unsubscribe(&subs[i]); }
}

static void test_masked_waits_and_select_sets(void) {
  int p[2]; pair(p);
  fd_set read, write, except;
  FD_ZERO(&read); FD_ZERO(&write); FD_ZERO(&except);
  FD_SET(p[0],&read); FD_SET(p[1],&write);
  struct timespec ts = {0,1000000};
  sigset_t mask = sigbit(SIGTERM)|sigbit(SIGKILL);
  syscall_frame_t f={.rax=SYS_PSELECT,.rdi=p[1]+1,.rsi=(uintptr_t)&read,.rdx=(uintptr_t)&write,
    .r10=(uintptr_t)&except,.r8=(uintptr_t)&ts,.r9=(uintptr_t)&mask};
  current->signal_blocked=sigbit(SIGALRM);
  TEST_ASSERT_EQUAL_INT(1,poll_syscall(&f));
  TEST_ASSERT_FALSE(FD_ISSET(p[0],&read));
  TEST_ASSERT_TRUE(FD_ISSET(p[1],&write));
  TEST_ASSERT_EQUAL_UINT(sigbit(SIGALRM),current->signal_blocked);
  f=(syscall_frame_t){.rax=SYS_PPOLL,.rdx=(uintptr_t)&ts,.r10=(uintptr_t)&mask};
  action=4; pending=false;
  TEST_ASSERT_EQUAL_INT(-EINTR,(int)poll_syscall(&f));
  TEST_ASSERT_TRUE(current->masked_wait_interrupted);
  TEST_ASSERT_EQUAL_UINT(sigbit(SIGALRM),current->masked_wait_oldmask);
  current->masked_wait_interrupted=false; current->signal_blocked=0; pending=false;
  f.rax=SYS_PPOLL; mask=UINT32_MAX;
  TEST_ASSERT_EQUAL_INT(-EINVAL,(int)poll_syscall(&f));
  f.rax=SYS_PPOLL; ts.tv_nsec=-1;
  TEST_ASSERT_EQUAL_INT(-EINVAL,(int)poll_syscall(&f));
  f=(syscall_frame_t){.rax=SYS_PPOLL,.r10=UINTPTR_MAX};
  TEST_ASSERT_EQUAL_INT(-EFAULT,(int)poll_syscall(&f));
  f=(syscall_frame_t){.rax=SYS_PPOLL,.rdx=UINTPTR_MAX};
  TEST_ASSERT_EQUAL_INT(-EFAULT,(int)poll_syscall(&f));
  f=(syscall_frame_t){.rax=SYS_PSELECT,.rsi=UINTPTR_MAX};
  TEST_ASSERT_EQUAL_INT(-EFAULT,(int)poll_syscall(&f));
  FD_SET(255,&read); f=(syscall_frame_t){.rax=SYS_SELECT,.rdi=256,.rsi=(uintptr_t)&read};
  TEST_ASSERT_EQUAL_INT(-EBADF,(int)poll_syscall(&f));
  TEST_ASSERT_TRUE(FD_ISSET(255,&read));
  f.rax=SYS_SELECT; f.rdi=257;
  TEST_ASSERT_EQUAL_INT(-EINVAL,(int)poll_syscall(&f));
  FD_ZERO(&read);
  FD_SET(p[0], &read);
  event_fd = p[0];
  action = 5;
  f = (syscall_frame_t){.rax=SYS_SELECT, .rdi=event_fd+1, .rsi=(uintptr_t)&read};
  TEST_ASSERT_EQUAL_INT(-EBADF, (int)poll_syscall(&f));
  TEST_ASSERT_TRUE(FD_ISSET(event_fd, &read));
  TEST_ASSERT_NULL(poll_waiters);
}

void* kcalloc(size_t count, size_t size) {
  void* p = kmalloc(count * size);
  if(p) { memset(p, 0, count * size); }
  return p;
}
static int ep_test_wait(int ep, struct epoll_event* out, int ms) {
  syscall_frame_t f = {.rax=SYS_EPOLL_WAIT,.rdi=ep,.rsi=(uintptr_t)out,.rdx=1,.r10=ms};
  return (int)epoll_syscall(&f);
}
static void test_epoll_edges_aliases_and_levels(void) {
  int p[2]; pair(p);
  int ep = ep_create(EPOLL_CLOEXEC);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(0, ep);
  TEST_ASSERT_EQUAL_UINT(FD_FLAG_CLOEXEC, current->files[ep].flags);
  file_t* instance = current->files[ep].file;
  struct epoll_event event = {.events=EPOLLIN|EPOLLET,.data.u64=12345}, out;
  TEST_ASSERT_EQUAL_INT(-EINVAL, ep_ctl(instance, EPOLL_CTL_ADD, ep, &event));
  TEST_ASSERT_EQUAL_INT(0, ep_ctl(instance, EPOLL_CTL_ADD, p[0], &event));
  TEST_ASSERT_EQUAL_INT(-EEXIST, ep_ctl(instance, EPOLL_CTL_ADD, p[0], &event));
  cycles=action=0;
  TEST_ASSERT_EQUAL_INT(0, ep_test_wait(ep, &out, 1));
  action=1; event_fd=p[1];
  TEST_ASSERT_EQUAL_INT(1, ep_test_wait(ep, &out, -1));
  TEST_ASSERT_EQUAL_UINT64(12345, out.data.u64);
  TEST_ASSERT_EQUAL_UINT(EPOLLIN, out.events);
  TEST_ASSERT_EQUAL_INT(1, file_write(current->files[p[1]].file, "y", 1));
  TEST_ASSERT_EQUAL_INT(0, ep_test_wait(ep, &out, 0));
  char bytes[2];
  TEST_ASSERT_EQUAL_INT(2, file_read(current->files[p[0]].file, bytes, 2));
  int alias = proc_file_dup(current, p[0], -1, false);
  proc_file_close(current, p[0]);
  TEST_ASSERT_EQUAL_INT(1, file_write(current->files[p[1]].file, "z", 1));
  TEST_ASSERT_EQUAL_INT(1, ep_test_wait(ep, &out, 0));
  proc_file_close(current, alias);
  pair(p);
  TEST_ASSERT_EQUAL_INT(-ENOENT, ep_ctl(instance, EPOLL_CTL_MOD, p[0], &event));
  event.events = EPOLLOUT;
  TEST_ASSERT_EQUAL_INT(0, ep_ctl(instance, EPOLL_CTL_ADD, p[1], &event));
  TEST_ASSERT_EQUAL_INT(1, ep_test_wait(ep, &out, 0));
  TEST_ASSERT_EQUAL_INT(1, ep_test_wait(ep, &out, 0));
  TEST_ASSERT_EQUAL_INT(0, ep_ctl(instance, EPOLL_CTL_DEL, p[1], NULL));
  action=2;
  TEST_ASSERT_EQUAL_INT(-EINTR, ep_test_wait(ep, &out, -1)); pending=false;
  event_fd=ep; action=3;
  TEST_ASSERT_EQUAL_INT(-EBADF, ep_test_wait(ep, &out, -1));
}

static void test_epoll_bounds_and_allocation_rollback(void) {
  fail_at=allocations+2;
  TEST_ASSERT_EQUAL_INT(-ENOMEM, ep_create(0));
  TEST_ASSERT_EQUAL_INT(0, live);
  int ep=ep_create(0), p[2]; pair(p);
  struct epoll_event event = {.events=EPOLLIN};
  for(unsigned i=0; i<EPOLL_LIMIT; ++i) {
    int fd=proc_file_dup(current,p[0],-1,false);
    TEST_ASSERT_EQUAL_INT(0,ep_ctl(current->files[ep].file,EPOLL_CTL_ADD,fd,&event));
  }
  TEST_ASSERT_EQUAL_INT(-ENOSPC,ep_ctl(current->files[ep].file,EPOLL_CTL_ADD,p[0],&event));
  TEST_ASSERT_EQUAL_INT(0,proc_file_close(current,ep));
  TEST_ASSERT_NULL(current->files[p[0]].file->subscriptions);
}
int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_epoll_edges_aliases_and_levels);
  RUN_TEST(test_epoll_bounds_and_allocation_rollback);
  RUN_TEST(test_masked_waits_and_select_sets);
  RUN_TEST(test_targeted_wakes_and_descriptor_aliases);
  RUN_TEST(test_poll_regular_files_and_unsupported_devices);
  RUN_TEST(test_poll_masks_pipes_and_eof);
  RUN_TEST(test_poll_wait_deadline_signal_and_validation);
  RUN_TEST(test_poll_copy_out_after_wait);
  RUN_TEST(test_poll_registration_race_and_descriptor_close);
  RUN_TEST(test_poll_tcp_connect_accept_halfclose_and_failure);
  RUN_TEST(test_poll_udp_empty_datagram_and_error);
  RUN_TEST(test_poll_unix_stream_peer_read_shutdown);
  RUN_TEST(test_poll_unix_dgram_peer_read_shutdown);
  return UNITY_END();
}
