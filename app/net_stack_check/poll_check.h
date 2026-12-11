#include <sys/epoll.h>
#include <poll.h>
#include <sys/select.h>
#include <pthread.h>
#include <stdatomic.h>
#include <threads.h>

struct poll_worker_args { int fd; atomic_int entered, done; };
static void* poll_worker(void* arg) {
  struct poll_worker_args* a = arg;
  struct pollfd fd = {a->fd,POLLIN,0};
  atomic_store(&a->entered,1);
  int ok = poll(&fd,1,5000) == 1 && fd.revents == POLLIN;
  atomic_store(&a->done,1);
  return (void*)(intptr_t)ok;
}
static int poll_multi_waiter(void) {
  int a[2], b[2];
  if(pipe(a) || pipe(b)) { return 0; }
  struct poll_worker_args args[3] = {{.fd=a[0]}, {.fd=a[0]}, {.fd=b[0]}};
  pthread_t t[3];
  for(int i=0; i<3; ++i) {
    if(pthread_create(&t[i],NULL,poll_worker,&args[i])) { return 0; }
    while(!atomic_load(&args[i].entered)) { thrd_yield(); }
  }
  if(write(a[1],"a",1) != 1) { return 0; }
  int ok = 1;
  for(int i=0; i<2; ++i) {
    void* result;
    if(pthread_join(t[i],&result) || !result) { ok=0; }
  }
  if(atomic_load(&args[2].done) || write(b[1],"b",1) != 1) { ok=0; }
  void* result;
  if(pthread_join(t[2],&result) || !result) { ok=0; }
  close(a[0]); close(a[1]); close(b[0]); close(b[1]);
  return ok;
}
static int poll_one(int fd, short events) {
  struct pollfd p={fd,events,0};
  int rc=poll(&p,1,5000);
  return rc==1 && (p.revents&(events|POLLHUP|POLLERR)) ? p.revents : -1;
}
static void* send_wait_signal(void* target) {
  delay(40);
  return (void*)(intptr_t)pthread_kill(*(pthread_t*)target, SIGALRM);
}

struct signal_pipe_args { pthread_t target; int writer; };
static void* signal_then_write(void* arg) {
  struct signal_pipe_args* args = arg;
  delay(40);
  if(pthread_kill(args->target, SIGALRM)) { return NULL; }
  return (void*)(intptr_t)(write(args->writer, "s", 1) == 1);
}

static void* cancellable_ppoll(void* arg) {
  struct pollfd fd = {*(int*)arg, POLLIN, 0};
  sigset_t mask = 0;
  ppoll(&fd, 1, NULL, &mask);
  return NULL;
}

static int masked_wait_native(void) {
  sigset_t block = 0, previous, active, empty = 0;
  sigaddset(&block, SIGALRM);
  CHECK(signal(SIGALRM, udp_alarm_handler) != SIG_ERR, "masked wait handler");
  CHECK(!pthread_sigmask(SIG_BLOCK, &block, &previous), "masked wait initial mask");
  udp_alarm = 0;
  pthread_t self = pthread_self(), worker;
  CHECK(!pthread_kill(self, SIGALRM) && !udp_alarm, "masked wait queues signal");
  struct timespec limit = {2, 0};
  CHECK(pselect(0, NULL, NULL, NULL, &limit, &empty) == -1 && errno == EINTR && udp_alarm,
        "pselect pending signal");
  CHECK(!pthread_sigmask(SIG_SETMASK, NULL, &active) && sigismember(&active, SIGALRM) == 1,
        "pselect restores signal mask");
  CHECK(limit.tv_sec == 2 && !limit.tv_nsec, "pselect preserves timeout");
  udp_alarm = 0;
  CHECK(!pthread_create(&worker, NULL, send_wait_signal, &self), "ppoll signal thread");
  CHECK(ppoll(NULL, 0, &limit, &empty) == -1 && errno == EINTR && udp_alarm, "ppoll concurrent signal");
  void* result;
  CHECK(!pthread_join(worker, &result) && !result, "ppoll signal thread joined");
  udp_alarm = 0;
  CHECK(!pthread_kill(self, SIGALRM), "queue signal for blocked timeout");
  const struct timespec brief = {0, 10000000};
  CHECK(ppoll(NULL, 0, &brief, &block) == 0 && !udp_alarm, "ppoll blocked signal timeout");
  CHECK(!sigpending(&active) && sigismember(&active, SIGALRM) == 1, "blocked signal stays pending");
  CHECK(pselect(0, NULL, NULL, NULL, &limit, &empty) == -1 && errno == EINTR && udp_alarm,
        "pselect consumes pending signal after timeout");
  CHECK(!pthread_sigmask(SIG_SETMASK, &previous, NULL), "restore initial mask");
  int pipefd[2];
  CHECK(!pipe(pipefd), "ppoll masked signal pipe");
  udp_alarm = 0;
  struct signal_pipe_args sender = {self, pipefd[1]};
  CHECK(!pthread_create(&worker, NULL, signal_then_write, &sender), "ppoll blocked signal thread");
  struct pollfd ready = {pipefd[0], POLLIN, 0};
  CHECK(ppoll(&ready, 1, NULL, &block) == 1 && (ready.revents & POLLIN) && udp_alarm,
        "ppoll readiness restores and delivers signal");
  CHECK(!pthread_join(worker, &result) && result, "ppoll blocked signal thread joined");
  char byte;
  CHECK(read(pipefd[0], &byte, 1) == 1 && byte == 's', "ppoll keeps pipe data");
  CHECK(!pthread_create(&worker, NULL, cancellable_ppoll, &pipefd[0]), "ppoll cancellation thread");
  delay(40);
  CHECK(!pthread_cancel(worker) && !pthread_join(worker, &result) && result == PTHREAD_CANCELED,
        "ppoll cancellation cleanup");
  CHECK(write(pipefd[1], "x", 1) == 1, "ppoll detached waiter");
  close(pipefd[0]); close(pipefd[1]);
  return 0;
}
static void* epoll_worker(void* arg) {
  struct poll_worker_args* a = arg;
  struct epoll_event event;
  atomic_store(&a->entered, 1);
  int n = epoll_wait(a->fd, &event, 1, 3000);
  return (void*)(intptr_t)(n == 1 && event.events == EPOLLIN && event.data.u64 == 77);
}

static int epoll_native(void) {
  int ep = epoll_create1(EPOLL_CLOEXEC), p[2];
  CHECK(ep >= 0 && !pipe(p), "epoll instance");
  struct epoll_event event = {.events=EPOLLIN, .data.u64=77};
  CHECK(!epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &event), "epoll add");
  pthread_t threads[2];
  struct poll_worker_args args[2] = {{.fd=ep}, {.fd=ep}};
  for(int i=0; i<2; ++i) {
    CHECK(!pthread_create(&threads[i], NULL, epoll_worker, &args[i]), "epoll waiter");
    while(!atomic_load(&args[i].entered)) { thrd_yield(); }
  }
  CHECK(write(p[1], "x", 1) == 1, "epoll publish");
  for(int i=0; i<2; ++i) {
    void* result;
    CHECK(!pthread_join(threads[i], &result) && result, "epoll shared instance wake");
  }
  int alias = dup(p[0]);
  CHECK(alias >= 0 && !close(p[0]), "epoll close registered descriptor");
  CHECK(epoll_wait(ep, &event, 1, 0) == 1, "epoll alias lifetime");
  close(alias); close(p[1]);
  CHECK(epoll_wait(ep, &event, 1, 0) == 0, "epoll final close");
  close(ep);
  return 0;
}

static int device_poll_native(void) {
  int nullfd = open("/dev/null", O_RDONLY), zero = open("/dev/zero", O_RDWR);
  int tty = open("/dev/tty0", O_RDWR);
  CHECK(nullfd >= 0 && zero >= 0 && tty >= 0, "device poll opens");
  char byte = 1;
  struct pollfd fds[] = {{nullfd,POLLIN|POLLOUT,0}, {zero,POLLIN|POLLOUT,0}, {tty,POLLIN|POLLOUT,0}};
  CHECK(poll(fds,3,0) == 3 && fds[0].revents == POLLIN &&
        fds[1].revents == (POLLIN|POLLOUT) && fds[2].revents == POLLOUT, "initial device readiness");
  CHECK(!read(nullfd,&byte,1) && read(zero,&byte,1)==1 && byte==0, "EOF and zero semantics");
  int alias = dup(tty);
  CHECK(alias >= 0 && !close(tty), "tty alias");
  struct pollfd input = {alias,POLLIN,0};
  CHECK(!ioctl(alias, MENIOS_TTY_CLAIM, NULL), "tty input owner");
  puts("DEVICE POLL waiting for key");
  fflush(stdout);
  CHECK(poll(&input,1,5000)==1 && input.revents==POLLIN, "delayed tty wake");
  pid_t child = fork();
  CHECK(child >= 0, "tty owner fork");
  if(!child) { _exit(poll(&input,1,0) == 0 ? 0 : 1); }
  int status;
  CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status), "tty input ownership");
  CHECK(poll(&input,1,0)==1 && read(alias,&byte,1)==1 && byte=='k' &&
        !poll(&input,1,0), "nonconsuming TTY input");
  CHECK(!ioctl(alias,MENIOS_TTY_RELEASE,NULL), "tty release");
  close(alias); close(zero); close(nullfd);
  puts("STACK PASS: device readiness");
  return 0;
}

struct select_replacement { int original, alias; };

static void* replace_selected_fd(void* arg) {
  struct select_replacement* fds = arg;
  delay(40);
  return (void*)(intptr_t)(dup2(fds->alias, fds->original) == fds->original);
}

static int select_native(void) {
  struct timeval zero = {0}, limit = {0, 10000};
  struct timespec start, end;
  CHECK(!select(0, NULL, NULL, NULL, &zero), "empty immediate select");
  clock_gettime(CLOCK_MONOTONIC, &start);
  CHECK(!select(0, NULL, NULL, NULL, &limit), "empty finite select");
  clock_gettime(CLOCK_MONOTONIC, &end);
  CHECK((end.tv_sec-start.tv_sec)*1000000000LL + end.tv_nsec-start.tv_nsec >= 10000000 &&
        limit.tv_usec == 10000, "select monotonic deadline and preserved timeval");
  CHECK(select(-1, NULL, NULL, NULL, &zero) == -1 && errno == EINVAL, "select negative nfds");
  CHECK(select(FD_SETSIZE+1, NULL, NULL, NULL, &zero) == -1 && errno == EINVAL, "select oversized nfds");
  limit.tv_usec = 1000000;
  CHECK(select(0, NULL, NULL, NULL, &limit) == -1 && errno == EINVAL, "select invalid timeval");
  fd_set readset;
  FD_ZERO(&readset);
  FD_SET(-1, &readset);
  FD_SET(FD_SETSIZE, &readset);
  CHECK(!FD_ISSET(-1, &readset) && !FD_ISSET(FD_SETSIZE, &readset), "select bounds");
  void* ro = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
  CHECK(ro != MAP_FAILED && select(0, NULL, NULL, ro, &zero) == -1 && errno == EFAULT,
        "select validates writable exception set");
  munmap(ro, 4096);
  CHECK(select(0, NULL, NULL, NULL, (void*)UINTPTR_MAX) == -1 && errno == EFAULT, "select invalid timeout pointer");
  int p[2];
  CHECK(!pipe(p), "select replacement pipe");
  struct select_replacement fds = {p[0], dup(p[0])};
  pthread_t worker;
  CHECK(fds.alias >= 0 && !pthread_create(&worker, NULL, replace_selected_fd, &fds), "select replacement worker");
  FD_SET(p[0], &readset);
  limit = (struct timeval){2, 0};
  CHECK(select(p[0]+1, &readset, NULL, NULL, &limit) == -1 && errno == EBADF &&
        FD_ISSET(p[0], &readset), "select same-file descriptor replacement");
  void* result;
  CHECK(!pthread_join(worker, &result) && result, "select replacement joined");
  close(p[1]);
  CHECK(select(p[0]+1, &readset, NULL, NULL, &zero) == 1 && FD_ISSET(p[0], &readset), "select pipe EOF");
  close(fds.alias);
  close(p[0]);
  CHECK(select(p[0]+1, &readset, NULL, NULL, &zero) == -1 && errno == EBADF, "select closed descriptor");
  pthread_t self = pthread_self();
  CHECK(signal(SIGALRM, udp_alarm_handler) != SIG_ERR, "select signal handler");
  udp_alarm = 0;
  CHECK(!pthread_create(&worker, NULL, send_wait_signal, &self), "select sender");
  CHECK(select(0, NULL, NULL, NULL, NULL) == -1 && errno == EINTR && udp_alarm, "select indefinite EINTR");
  CHECK(!pthread_join(worker, &result) && !result, "select sender joined");
  return 0;
}

static int poll_native(unsigned host_port) {
  CHECK(!select_native(), "native select");
  CHECK(!epoll_native(), "native epoll");
  CHECK(!masked_wait_native(),"native masked waits");
  CHECK(poll_multi_waiter(),"distinct and shared poll subscriptions");
  CHECK(poll(NULL,0,0)==0,"poll empty immediate");
  struct timespec before,after; clock_gettime(CLOCK_MONOTONIC,&before);
  CHECK(poll(NULL,0,30)==0,"poll sleep"); clock_gettime(CLOCK_MONOTONIC,&after);
  uint64_t elapsed=(after.tv_sec-before.tv_sec)*1000000000ull+after.tv_nsec-before.tv_nsec;
  CHECK(elapsed>=30000000 && elapsed<1000000000,"poll monotonic deadline");
  struct pollfd invalid[2]={{-1,POLLIN,123},{999,0,0}};
  CHECK(poll(invalid,2,0)==1 && !invalid[0].revents && invalid[1].revents==POLLNVAL,"poll invalid/ignored fd");
  CHECK(poll(NULL,257,0)==-1 && errno==EINVAL,"poll count limit");
  CHECK(poll(NULL,1,0)==-1 && errno==EFAULT,"poll null array");
  void* ro=mmap(NULL,4096,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
  CHECK(ro!=MAP_FAILED,"poll readonly map"); (void)*(volatile char*)ro;
  CHECK(poll(ro,1,0)==-1 && errno==EFAULT,"poll readonly output"); munmap(ro,4096);
  int fd=open("/home/poll-check.bin",O_RDWR|O_CREAT|O_TRUNC,0600); CHECK(fd>=0,"poll regular open");
  fd_set reads, writes; FD_ZERO(&reads); FD_SET(fd,&reads); writes=reads;
  struct timeval zero={0};
  CHECK(select(fd+1,&reads,&writes,NULL,&zero)==2 && FD_ISSET(fd,&reads) && FD_ISSET(fd,&writes),"select counts bits");
  struct pollfd f={fd,POLLIN|POLLOUT,0};
  CHECK(poll(&f,1,0)==1 && f.revents==(POLLIN|POLLOUT),"poll regular ready at EOF"); close(fd);
  int pipes[2]; CHECK(!pipe(pipes),"poll pipe");
  pid_t child=fork(); CHECK(child>=0,"poll pipe fork");
  if(!child) { close(pipes[0]); delay(50); int rc=write(pipes[1],"ok",2); close(pipes[1]); _exit(rc==2?0:1); }
  close(pipes[1]); f=(struct pollfd){pipes[0],POLLIN,0};
  FD_ZERO(&reads); FD_SET(pipes[0],&reads);
  CHECK(pselect(pipes[0]+1,&reads,NULL,NULL,NULL,NULL)==1 && FD_ISSET(pipes[0],&reads),"pselect delayed pipe");
  CHECK(poll(&f,1,-1)==1 && (f.revents&POLLIN),"poll delayed pipe data");
  char bytes[4096]; CHECK(read(pipes[0],bytes,2)==2 && !memcmp(bytes,"ok",2),"poll nonconsuming pipe");
  f.events=0; CHECK(poll(&f,1,1000)==1 && f.revents==POLLHUP,"poll pipe HUP unrequested");
  CHECK(!read(pipes[0],bytes,1),"poll pipe EOF"); close(pipes[0]);
  int status; CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status),"poll pipe child");
  CHECK(!pipe(pipes),"poll full pipe"); CHECK(!fcntl(pipes[1],F_SETFL,O_NONBLOCK),"poll nonblock pipe");
  CHECK(write(pipes[1],bytes,sizeof(bytes))==sizeof(bytes),"poll fill pipe");
  f=(struct pollfd){pipes[1],POLLOUT,0}; CHECK(poll(&f,1,0)==0,"poll full pipe not writable");
  CHECK(read(pipes[0],bytes,1)==1 && poll(&f,1,0)==1 && (f.revents&POLLOUT),"poll freed pipe writable");
  close(pipes[0]); f.events=0; CHECK(poll(&f,1,0)==1 && f.revents==POLLERR,"poll pipe broken"); close(pipes[1]);
  CHECK(signal(SIGALRM,udp_alarm_handler)!=SIG_ERR,"poll signal handler"); udp_alarm=0; alarm(1);
  CHECK(poll(NULL,0,-1)==-1 && errno==EINTR && udp_alarm,"poll EINTR"); alarm(0);
  int udp=socket(AF_INET,SOCK_DGRAM,0); CHECK(udp>=0,"poll UDP socket");
  struct sockaddr_in address=udp_address(0x7f000001,19101);
  CHECK(!bind(udp,(void*)&address,sizeof(address)),"poll UDP bind");
  f=(struct pollfd){udp,POLLIN|POLLOUT,0}; CHECK(poll(&f,1,0)==1 && f.revents==POLLOUT,"poll UDP writable");
  CHECK(sendto(udp,"",0,0,(void*)&address,sizeof(address))==0,"poll empty UDP send");
  f.events=POLLIN; CHECK(poll(&f,1,1000)==1 && f.revents==POLLIN,"poll empty UDP readable");
  CHECK(recv(udp,bytes,sizeof(bytes),0)==0 && poll(&f,1,0)==0,"poll UDP consumed"); close(udp);
  int listener=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0); CHECK(listener>=0,"poll TCP listener");
  address=udp_address(0x7f000001,19102);
  CHECK(!bind(listener,(void*)&address,sizeof(address)) && !listen(listener,2),"poll TCP listen");
  int client=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0); CHECK(client>=0,"poll TCP client");
  CHECK(connect(client,(void*)&address,sizeof(address))==-1 && errno==EINPROGRESS,"poll TCP connect");
  int ep = epoll_create(1);
  struct epoll_event connected = {.events=EPOLLOUT|EPOLLET, .data.fd=client};
  CHECK(ep >= 0 && !epoll_ctl(ep,EPOLL_CTL_ADD,client,&connected) &&
        epoll_wait(ep,&connected,1,5000)==1 && connected.events==EPOLLOUT &&
        connected.data.fd==client, "epoll TCP completion");
  close(ep);
  CHECK(poll_one(client,POLLOUT)==POLLOUT,"poll TCP completion");
  int error=-1; socklen_t length=sizeof(error);
  CHECK(!getsockopt(client,SOL_SOCKET,SO_ERROR,&error,&length) && !error,"poll connect SO_ERROR");
  FD_ZERO(&reads); FD_SET(listener,&reads);
  CHECK(pselect(listener+1,&reads,NULL,NULL,NULL,NULL)==1 && FD_ISSET(listener,&reads),"pselect TCP accept");
  CHECK(select(listener+1,&reads,NULL,NULL,&zero)==1 && FD_ISSET(listener,&reads),"select TCP listener");
  CHECK(poll_one(listener,POLLIN)==POLLIN,"poll accept readiness");
  int peer=accept(listener,NULL,NULL); CHECK(peer>=0,"poll accept"); close(listener);
  CHECK(!fcntl(peer,F_SETFL,O_NONBLOCK),"poll peer nonblock");
  child=fork(); CHECK(child>=0,"poll stream fork");
  if(!child) {
    close(peer); unsigned sent=0;
    while(sent<131072) {
      unsigned count=131072-sent; if(count>sizeof(bytes)) { count=sizeof(bytes); }
      for(unsigned i=0;i<count;i++) { bytes[i]=(sent+i)*19; }
      if(poll_one(client,POLLOUT)<0) { _exit(1); }
      ssize_t n=send(client,bytes,count,MSG_NOSIGNAL);
      if(n<0 && errno==EAGAIN) { continue; } if(n<=0) { _exit(2); } sent+=n;
    }
    if(shutdown(client,SHUT_WR)) { _exit(3); }
    if(poll_one(client,POLLIN)<0 || recv(client,bytes,2,0)!=2 || memcmp(bytes,"ok",2)) { _exit(4); }
    close(client); _exit(0);
  }
  close(client); unsigned received=0;
  for(;;) {
    FD_ZERO(&reads); FD_SET(peer,&reads);
    CHECK(pselect(peer+1,&reads,NULL,NULL,NULL,NULL)==1 && FD_ISSET(peer,&reads),"pselect stream readable");
    CHECK(poll_one(peer,POLLIN)>0,"poll stream readable");
    ssize_t n=recv(peer,bytes,sizeof(bytes),0);
    if(n<0 && errno==EAGAIN) { continue; } CHECK(n>=0,"poll stream recv"); if(!n) { break; }
    for(ssize_t i=0;i<n;i++) { CHECK((uint8_t)bytes[i]==(uint8_t)((received+i)*19),"poll stream bytes"); }
    received+=n;
  }
  CHECK(received==131072,"poll stream size");
  f=(struct pollfd){peer,POLLIN|POLLRDHUP,0};
  CHECK(poll(&f,1,0)==1 && f.revents==(POLLIN|POLLRDHUP),"poll half close");
  CHECK(send(peer,"ok",2,MSG_NOSIGNAL)==2 && !shutdown(peer,SHUT_WR),"poll reply after FIN");
  f.events=0; CHECK(poll(&f,1,0)==1 && f.revents==POLLHUP,"poll full close"); close(peer);
  CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status),"poll stream child");
  fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0); CHECK(fd>=0,"poll refusal socket");
  CHECK(connect(fd,(void*)&address,sizeof(address))==-1 && errno==EINPROGRESS,"poll refusal start");
  CHECK(poll_one(fd,POLLOUT)&POLLERR,"poll refusal ready"); error=0; length=sizeof(error);
  CHECK(!getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length) && error==ECONNREFUSED,"poll refusal error"); close(fd);
  // A killed poll waiter must leave no stack links or retained file references.
  child=fork(); CHECK(child>=0,"poll cancellation fork");
  if(!child) { int p[2]; if(pipe(p)) { _exit(1); } struct pollfd wait={p[0],POLLIN,0}; poll(&wait,1,-1); _exit(2); }
  delay(50); CHECK(!kill(child,SIGTERM),"poll cancellation signal");
  CHECK(waitpid(child,&status,0)==child && WIFSIGNALED(status),"poll cancellation cleanup");
  CHECK(poll(NULL,0,10)==0,"poll after cancelled waiter");
  if(host_port) {
    int control=open("/dev/netctl",O_RDWR); CHECK(control>=0,"poll host config open");
    net_config_t config={.interface=0,.address=0x0a00020f,.netmask=0xffffff00};
    CHECK(!ioctl(control,NET_CONFIG_SET,&config),"poll host config"); close(control);
    fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0); CHECK(fd>=0,"poll host socket");
    address=udp_address(0x0a000202,host_port);
    CHECK(connect(fd,(void*)&address,sizeof(address))==-1 && errno==EINPROGRESS,"poll host connect");
    CHECK(poll_one(fd,POLLOUT)==POLLOUT,"poll host connected");
    CHECK(send(fd,"poll",4,MSG_NOSIGNAL)==4,"poll host request");
    received=0;
    for(;;) {
      FD_ZERO(&reads);
      FD_SET(fd, &reads);
      struct timeval limit = {5, 0};
      CHECK(select(fd+1, &reads, NULL, NULL, &limit) == 1 && FD_ISSET(fd, &reads), "select NIC data or FIN");
      CHECK(poll_one(fd,POLLIN)>0,"poll host read readiness");
      ssize_t n=recv(fd,bytes,sizeof(bytes),0);
      if(n<0 && errno==EAGAIN) { continue; } CHECK(n>=0,"poll host recv"); if(!n) { break; }
      for(ssize_t i=0;i<n;i++) { CHECK((uint8_t)bytes[i]==(uint8_t)((received+i)*23),"poll host bytes"); }
      received+=n;
    }
    CHECK(received==131072,"poll host size"); close(fd);
  }
  puts("STACK PASS: poll readiness"); return 0;
}
