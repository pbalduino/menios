// Native stream ABI validation; included after the shared CHECK/address helpers.
static int tcp_write_all(int fd, const void* data, size_t length) {
  const uint8_t* p = data;
  while(length) { ssize_t n = write(fd, p, length); if(n <= 0) { return -1; } p += n; length -= n; }
  return 0;
}
static int tcp_read_all(int fd, void* data, size_t length) {
  uint8_t* p = data;
  while(length) { ssize_t n = read(fd, p, length); if(n <= 0) { return -1; } p += n; length -= n; }
  return 0;
}
static int tcp_native(unsigned host_port) {
  int listener = socket(AF_INET, SOCK_STREAM, 0); CHECK(listener >= 0, "TCP listener socket");
  struct sockaddr_in address = udp_address(0x7f000001, 19000);
  CHECK(!bind(listener, (void*)&address, sizeof(address)) && !listen(listener, 2), "TCP listen");
  CHECK(!fcntl(listener, F_SETFL, O_NONBLOCK), "TCP nonblock listener");
  CHECK(accept(listener, NULL, NULL) == -1 && errno == EAGAIN, "TCP empty accept");
  CHECK(!fcntl(listener, F_SETFL, 0), "TCP blocking listener");
  pid_t child = fork(); CHECK(child >= 0, "TCP fork");
  if(!child) {
    close(listener);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if(fd < 0 || connect(fd, (void*)&address, sizeof(address))) { _exit(1); }
    int duplicate = dup(fd); close(fd); fd = duplicate;
    uint8_t data[997];
    for(unsigned offset = 0; offset < 131072;) {
      unsigned count = 131072 - offset; if(count > sizeof(data)) { count = sizeof(data); }
      for(unsigned i = 0; i < count; i++) { data[i] = (offset + i) * 13; }
      if(tcp_write_all(fd, data, count)) { _exit(2); } offset += count;
    }
    if(shutdown(fd, SHUT_WR) || tcp_read_all(fd, data, 2) || memcmp(data, "ok", 2) || read(fd, data, 1)) { _exit(3); }
    close(fd); _exit(0);
  }
  struct sockaddr_in peer; socklen_t length = sizeof(peer);
  int fd = accept(listener, (void*)&peer, &length); CHECK(fd >= 0, "TCP accept blocking");
  CHECK(peer.sin_addr.s_addr == htonl(0x7f000001), "TCP accepted peer");
  uint8_t data[4093]; unsigned received = 0;
  for(;;) {
    ssize_t n = read(fd, data, sizeof(data)); CHECK(n >= 0, "TCP read"); if(!n) { break; }
    for(ssize_t i = 0; i < n; i++) { CHECK(data[i] == (uint8_t)((received + i) * 13), "TCP stream integrity"); }
    received += n;
  }
  CHECK(received == 131072, "TCP transfer size");
  struct iovec vectors[2] = {{"o", 1}, {"k", 1}};
  struct msghdr message = {.msg_iov=vectors,.msg_iovlen=2};
  CHECK(sendmsg(fd, &message, 0) == 2 && !shutdown(fd, SHUT_WR), "TCP scatter/half-close"); close(fd);
  int status; CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status), "TCP child result");
  CHECK(signal(SIGALRM, udp_alarm_handler) != SIG_ERR, "TCP signal handler"); udp_alarm = 0; alarm(1);
  CHECK(accept(listener, NULL, NULL) == -1 && errno == EINTR && udp_alarm, "TCP accept EINTR"); close(listener);
  fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0); CHECK(fd >= 0, "TCP nonblock socket");
  address = udp_address(0x7f000001, 19001);
  CHECK(connect(fd, (void*)&address, sizeof(address)) == -1 && errno == EINPROGRESS, "TCP EINPROGRESS");
  delay(50); int error; length = sizeof(error);
  CHECK(!getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) && error == ECONNREFUSED, "TCP SO_ERROR"); close(fd);
  if(host_port) {
    int control = open("/dev/netctl", O_RDWR); CHECK(control >= 0, "TCP configuration");
    net_config_t config = {.interface=0,.address=0x0a00020f,.netmask=0xffffff00};
    CHECK(!ioctl(control, NET_CONFIG_SET, &config), "TCP static address"); close(control);
    fd = socket(AF_INET, SOCK_STREAM, 0); CHECK(fd >= 0, "TCP NIC socket");
    struct timeval timeout = {.tv_sec=10};
    CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) &&
          !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)), "TCP timeouts");
    address = udp_address(0x0a000202, host_port);
    CHECK(!connect(fd, (void*)&address, sizeof(address)), "TCP NIC connect");
    uint8_t outgoing[1997];
    for(unsigned offset = 0; offset < 131072;) {
      unsigned count = 131072 - offset; if(count > sizeof(outgoing)) { count = sizeof(outgoing); }
      for(unsigned i = 0; i < count; i++) { outgoing[i] = (offset + i) * 17; }
      CHECK(!tcp_write_all(fd, outgoing, count) && !tcp_read_all(fd, data, count), "TCP NIC exchange");
      CHECK(!memcmp(outgoing, data, count), "TCP NIC integrity"); offset += count;
    }
    CHECK(!shutdown(fd, SHUT_WR) && read(fd, data, 1) == 0, "TCP NIC EOF"); close(fd);
  }
  puts("STACK PASS: TCP streams"); return 0;
}

static int tcp_diagnostics(void) {
  int pipes[2]; CHECK(!pipe(pipes), "TCP nonblocking pipe");
  CHECK(!fcntl(pipes[0], F_SETFL, O_NONBLOCK) && !fcntl(pipes[1], F_SETFL, O_NONBLOCK),
        "TCP pipe flags");
  char bytes[4096] = {0};
  CHECK(read(pipes[0], bytes, 1)==-1 && errno==EAGAIN, "TCP empty pipe");
  CHECK(write(pipes[1], bytes, sizeof(bytes))==sizeof(bytes), "TCP fill pipe");
  CHECK(write(pipes[1], bytes, 1)==-1 && errno==EAGAIN, "TCP full pipe");
  CHECK(read(pipes[0], bytes, 1)==1, "TCP pipe capacity");
  CHECK(write(pipes[1], bytes, 2)==-1 && errno==EAGAIN, "TCP atomic pipe write");
  CHECK(read(pipes[0], bytes, sizeof(bytes))==4095, "TCP drain pipe");
  int duplicate=dup(pipes[0]); CHECK(duplicate>=0, "TCP pipe dup");
  CHECK(!fcntl(duplicate,F_SETFL,0) && !(fcntl(pipes[0],F_GETFL)&O_NONBLOCK), "TCP shared pipe flags");
  close(duplicate); close(pipes[1]);
  CHECK(read(pipes[0], bytes, 1)==0, "TCP pipe EOF"); close(pipes[0]);
  int control = open("/dev/netctl", O_RDONLY); CHECK(control >= 0, "TCP diagnostics readonly control");
  struct { uint64_t before; net_tcp_snapshot_t data; uint64_t after; } snapshot = {
    .before=0x1122334455667788ull,.data={.version=NET_TCP_SNAPSHOT_VERSION},.after=0x8877665544332211ull};
  CHECK(ioctl(control, NET_TCP_SNAPSHOT, NULL) == -1 && errno == EFAULT, "TCP snapshot null output");
  CHECK(ioctl(control, NET_TCP_SNAPSHOT, (void*)0xffff800000000000ull) == -1 && errno == EFAULT,
        "TCP snapshot invalid output");
  void* readonly = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  CHECK(readonly != MAP_FAILED, "TCP snapshot readonly map");
  (void)*(volatile char*)readonly;
  CHECK(ioctl(control, NET_TCP_SNAPSHOT, readonly) == -1 && errno == EFAULT,
        "TCP snapshot readonly output");
  munmap(readonly, 4096);
  snapshot.data.version=99;
  CHECK(ioctl(control, NET_TCP_SNAPSHOT, &snapshot.data) == -1 && errno == EINVAL, "TCP snapshot version");
  snapshot.data.version=NET_TCP_SNAPSHOT_VERSION;
  int listener=socket(AF_INET, SOCK_STREAM, 0), client=socket(AF_INET, SOCK_STREAM, 0);
  CHECK(listener >= 0 && client >= 0, "TCP diagnostics sockets");
  struct sockaddr_in local=udp_address(0x7f000001,19010);
  CHECK(!bind(listener,(void*)&local,sizeof(local)) && !listen(listener,2), "TCP diagnostics listen");
  CHECK(!connect(client,(void*)&local,sizeof(local)), "TCP diagnostics connect");
  CHECK(!ioctl(control,NET_TCP_SNAPSHOT,&snapshot.data), "TCP diagnostics snapshot");
  CHECK(snapshot.data.count <= NET_TCP_ROWS, "TCP snapshot bound");
  bool found=false;
  for(unsigned i=0;i<snapshot.data.count;i++) {
    net_tcp_row_t* row=&snapshot.data.rows[i];
    if(row->local_port==19010 && row->state==NET_TCP_STATE_LISTEN) {
      CHECK(row->local_address==0x7f000001 && row->pending==1, "TCP listener snapshot fields"); found=true;
    }
  }
  CHECK(found,"TCP listener listed");
  int peer=accept(listener,NULL,NULL); CHECK(peer>=0,"TCP diagnostics accept");
  CHECK(send(client,"hello",5,0)==5,"TCP diagnostics send"); delay(50);
  CHECK(!ioctl(control,NET_TCP_SNAPSHOT,&snapshot.data),"TCP diagnostics queue snapshot"); found=false;
  for(unsigned i=0;i<snapshot.data.count;i++) {
    net_tcp_row_t* row=&snapshot.data.rows[i];
    if(row->local_port==19010 && row->state==NET_TCP_STATE_ESTABLISHED) {
      CHECK(row->receive_bytes==5 && row->peer_address==0x7f000001 && row->peer_port,
            "TCP established snapshot fields"); found=true;
    }
    CHECK(!row->reserved,"TCP snapshot reserved bytes");
  }
  CHECK(found,"TCP connection listed");
  CHECK(snapshot.before==0x1122334455667788ull && snapshot.after==0x8877665544332211ull,
        "TCP snapshot canaries");
  char buffer[5]; CHECK(recv(peer,buffer,5,0)==5 && !memcmp(buffer,"hello",5),"TCP snapshot preserves receive data");
  close(peer); close(client); close(listener); close(control);
  puts("STACK PASS: tcp-diagnostics"); return 0;
}
