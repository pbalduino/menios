#include <poll.h>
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
static int poll_native(unsigned host_port) {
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
  struct pollfd f={fd,POLLIN|POLLOUT,0};
  CHECK(poll(&f,1,0)==1 && f.revents==(POLLIN|POLLOUT),"poll regular ready at EOF"); close(fd);
  int pipes[2]; CHECK(!pipe(pipes),"poll pipe");
  pid_t child=fork(); CHECK(child>=0,"poll pipe fork");
  if(!child) { close(pipes[0]); delay(50); int rc=write(pipes[1],"ok",2); close(pipes[1]); _exit(rc==2?0:1); }
  close(pipes[1]); f=(struct pollfd){pipes[0],POLLIN,0};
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
  CHECK(poll_one(client,POLLOUT)==POLLOUT,"poll TCP completion");
  int error=-1; socklen_t length=sizeof(error);
  CHECK(!getsockopt(client,SOL_SOCKET,SO_ERROR,&error,&length) && !error,"poll connect SO_ERROR");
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
