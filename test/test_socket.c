#include <unity.h>
#include <sys/un.h>
#include "../src/kernel/fs/core/file.c"
#include "../src/kernel/net/socket.c"

int kmutex_lock(kmutex_t* mutex) { mutex->owner=current; return 0; }
int kmutex_unlock(kmutex_t* mutex) { mutex->owner=NULL; return 0; }
void kcondvar_wait(kcondvar_t* cv,kmutex_t* m) { (void)cv; (void)m; TEST_FAIL_MESSAGE("unexpected blocking I/O"); }
int vfs_mknod(const char* path, mode_t mode, dev_t dev) { (void)path; (void)mode; (void)dev; return -ENOSYS; }
int vfs_walk_path(const char* base, const char* path, char* out, size_t size, bool follow) {
  (void)base; (void)path; (void)out; (void)size; (void)follow; return -ENOENT;
}
bool vfs_path_info(const char* path, fs_path_info_t* info) { (void)path; (void)info; return false; }
uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
void kcondvar_broadcast(kcondvar_t* cv) { (void)cv; }
proc_info_p current;
static proc_info_t process, child;
static page_map_l4_entry_t l4;
static page_directory_pointer_entry_t l3;
static page_directory_entry_t l2;
static page_table_entry_t l1;
static int allocations, fail_at, live, creates, destroys, create_error, waits, wakes, wait_mode;
static bool touch_ok, pending;
static uint64_t now;
static bool race_receive;
static int delivered_signal;
void proc_signal_enqueue(proc_info_p proc, int signo) { (void)proc; delivered_signal = signo; }
void* kmalloc(size_t size) {
  if(++allocations == fail_at) { return NULL; }
  void* ptr = malloc(size); if(ptr) { live++; } return ptr;
}
void kfree(void* ptr) { if(ptr) { live--; free(ptr); } }
bool proc_user_touch_range(proc_info_p proc, virt_addr_t addr, size_t size, bool write) {
  (void)proc;
  return touch_ok && uaccess_range(addr, size) && l4.present && l3.present && l2.present && l1.present &&
         l4.user && l3.user && l2.user && l1.user &&
         (!write || (l4.writable && l3.writable && l2.writable && l1.writable));
}
pml4_walk_result_t pmm_walk_address(phys_addr_t root, virt_addr_t addr) {
  (void)root; (void)addr; return (pml4_walk_result_t){&l4,&l3,&l2,&l1};
}
bool proc_user_copy_in(proc_info_p proc, void* dest, virt_addr_t src, size_t size) {
  if(!proc_user_touch_range(proc, src, size, false)) return false;
  (void)proc; memcpy(dest,(void*)src,size); return true;
}
bool proc_user_copy_out(proc_info_p proc, virt_addr_t dest, const void* src, size_t size) {
  if(!proc_user_touch_range(proc, dest, size, true)) return false;
  (void)proc; memcpy((void*)dest,src,size); return true;
}
bool proc_signal_has_unblocked(proc_info_p proc) { (void)proc; return pending; }
useconds_t ns_from_boot(void) { return now; }
static int mock_create(socket_endpoint_t* socket) { (void)socket; creates++; return create_error; }
static void mock_destroy(socket_endpoint_t* socket) { (void)socket; destroys++; }
static int mock_local(const struct sockaddr_in* address) { return address->sin_addr.s_addr == 42 ? 0 : -EADDRNOTAVAIL; }
static int64_t mock_send(socket_endpoint_t* socket, const void* data, size_t size, const struct sockaddr_in* address) {
  if(!address) { return -EDESTADDRREQ; }
  int rc = socket_queue_push(socket,data,size,address);
  return rc ? rc : (int64_t)size;
}
static void mock_wake(socket_endpoint_t* socket, unsigned events) { (void)socket; (void)events; wakes++; }
static int mock_wait(socket_endpoint_t* socket, unsigned events, uint64_t generation, uint64_t deadline) {
  waits++;
  TEST_ASSERT_EQUAL_UINT(SOCKET_EVENT_READ, events);
  if(socket->generation != generation) {
    TEST_ASSERT_EQUAL_INT(3,wait_mode);
    return 0; // Notification won the race before the backend could enroll us.
  }
  if(wait_mode == 1) { return -EINTR; }
  if(wait_mode == 2) { TEST_ASSERT_TRUE(deadline > now); now = deadline; return -EAGAIN; }
  struct sockaddr_in source = {.sin_family=AF_INET,.sin_port=123};
  return socket_queue_push(socket,"ok",2,&source);
}
static int64_t mock_receive(socket_endpoint_t* socket, void* data, size_t size, int options,
                            struct sockaddr_in* source) {
  int64_t rc=socket_queue_pop(socket,data,size,options,source);
  if(rc == -EAGAIN && race_receive) {
    race_receive=false;
    struct sockaddr_in address={.sin_family=AF_INET};
    socket_queue_push(socket,"race",4,&address);
  }
  return rc;
}
static const socket_protocol_t mock = {.type=SOCK_DGRAM,.protocol=253,.create=mock_create,.destroy=mock_destroy,
  .local_address=mock_local,.send=mock_send,.receive=mock_receive,.wait=mock_wait,.wake=mock_wake};
static int64_t call(unsigned number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
  syscall_frame_t frame = {.rax=number,.rdi=a,.rsi=b,.rdx=c,.r10=d,.r8=e,.r9=f};
  return socket_syscall(&frame);
}
static int open_mock(int flags) { return call(SYS_SOCKET,AF_INET,SOCK_DGRAM|flags,253,0,0,0); }
static socket_endpoint_t* endpoint(int fd) { return current->files[fd].file->private_data; }
void setUp(void) {
  memset(&process,0,sizeof(process)); memset(&child,0,sizeof(child)); current=&process;
  proc_file_table_initialize(current); proc_file_table_initialize(&child);
  current->user_mode=true; current->address_space_root=1;
  l4=(page_map_l4_entry_t){.user=1,.writable=1,.present=1};
  l3=(page_directory_pointer_entry_t){.user=1,.writable=1,.present=1};
  l2=(page_directory_entry_t){.user=1,.writable=1,.present=1};
  l1=(page_table_entry_t){.user=1,.writable=1,.present=1};
  allocations=live=fail_at=creates=destroys=create_error=waits=wakes=wait_mode=0;
  touch_ok=true; pending=false; race_receive=false; now=100;
  memset(protocols,0,sizeof(protocols)); memset(endpoints,0,sizeof(endpoints)); ephemeral=49152;
  TEST_ASSERT_EQUAL_INT(0,socket_protocol_register(&mock));
}
void tearDown(void) {
  proc_file_table_cleanup(&child); proc_file_table_cleanup(current);
  TEST_ASSERT_EQUAL_INT(0,live);
  for(unsigned i=0;i<SOCKET_MAX_ENDPOINTS;i++) { TEST_ASSERT_NULL(endpoints[i]); }
}
static void test_protocol_errors_and_descriptor_namespace(void) {
  TEST_ASSERT_EQUAL_INT(-EEXIST,socket_protocol_register(&mock));
  TEST_ASSERT_EQUAL_INT(-EAFNOSUPPORT,call(SYS_SOCKET,999,SOCK_DGRAM,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(-ESOCKTNOSUPPORT,call(SYS_SOCKET,AF_INET,99,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EPROTONOSUPPORT,call(SYS_SOCKET,AF_INET,SOCK_DGRAM,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EPROTONOSUPPORT,call(SYS_SOCKET,AF_INET,SOCK_STREAM,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EBADF,call(SYS_BIND,200,0,0,0,0,0));
  file_t* regular=file_create(NULL,NULL,0);
  int fd=proc_file_install(current,regular,0); file_unref(regular);
  TEST_ASSERT_EQUAL_INT(-ENOTSOCK,call(SYS_GETSOCKOPT,fd,0,0,0,0,0));
  int socket_fd=open_mock(0); TEST_ASSERT_TRUE(socket_fd != fd);
  TEST_ASSERT_EQUAL_INT(-EOPNOTSUPP,call(SYS_ACCEPT,socket_fd,0,0,0,0,0));
}
static void test_close_dup_clone_exec_and_exit_lifetime(void) {
  int fd=open_mock(SOCK_CLOEXEC|SOCK_NONBLOCK);
  file_t* file=current->files[fd].file;
  TEST_ASSERT_EQUAL_INT(O_RDWR|O_NONBLOCK,socket_file_flags(file,F_GETFL,0));
  int other=proc_file_dup(current,fd,-1,false); TEST_ASSERT_TRUE(other>=0);
  TEST_ASSERT_EQUAL_PTR(file,current->files[other].file);
  TEST_ASSERT_EQUAL_INT(0,socket_file_flags(file,F_SETFL,0));
  TEST_ASSERT_EQUAL_INT(O_RDWR,socket_file_flags(current->files[other].file,F_GETFL,0));
  proc_file_table_clone(&child,current);
  proc_file_table_prepare_exec(current);
  TEST_ASSERT_NULL(current->files[fd].file);
  TEST_ASSERT_EQUAL_INT(0,destroys);
  proc_file_table_cleanup(current); TEST_ASSERT_EQUAL_INT(0,destroys);
  proc_file_table_cleanup(&child); TEST_ASSERT_EQUAL_INT(1,destroys);
}
static void test_failures_and_endpoint_limit(void) {
  fail_at=allocations+1; TEST_ASSERT_EQUAL_INT(-ENOMEM,open_mock(0));
  fail_at=allocations+2; TEST_ASSERT_EQUAL_INT(-ENOMEM,open_mock(0));
  fail_at=0; create_error=-ENOBUFS; TEST_ASSERT_EQUAL_INT(-ENOBUFS,open_mock(0));
  TEST_ASSERT_EQUAL_INT(1,destroys); TEST_ASSERT_EQUAL_INT(0,live); create_error=0;
  for(unsigned i=0;i<SOCKET_MAX_ENDPOINTS;i++) { TEST_ASSERT_TRUE(open_mock(0)>=0); }
  TEST_ASSERT_EQUAL_INT(-ENFILE,open_mock(0));
}
static void test_full_fd_table_unwinds_new_endpoint(void) {
  file_t* regular=file_create(NULL,NULL,0);
  for(unsigned i=0;i<PROC_MAX_FILES;i++) { TEST_ASSERT_TRUE(proc_file_install(current,regular,0)>=0); }
  file_unref(regular);
  TEST_ASSERT_EQUAL_INT(-EMFILE,open_mock(0));
  TEST_ASSERT_EQUAL_INT(1,destroys);
  TEST_ASSERT_EQUAL_INT(1,live);
}
static void test_bind_wildcards_ephemeral_and_release(void) {
  int a=open_mock(0), b=open_mock(0), c=open_mock(0);
  struct sockaddr_in address={.sin_family=AF_INET,.sin_port=123,.sin_addr={42}};
  TEST_ASSERT_EQUAL_INT(0,call(SYS_BIND,a,(uintptr_t)&address,sizeof(address),0,0,0));
  address.sin_addr.s_addr=0;
  TEST_ASSERT_EQUAL_INT(-EADDRINUSE,call(SYS_BIND,b,(uintptr_t)&address,sizeof(address),0,0,0));
  address.sin_port=0;
  TEST_ASSERT_EQUAL_INT(0,call(SYS_BIND,b,(uintptr_t)&address,sizeof(address),0,0,0));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_BIND,c,(uintptr_t)&address,sizeof(address),0,0,0));
  TEST_ASSERT_NOT_EQUAL(endpoint(b)->local.sin_port,endpoint(c)->local.sin_port);
  TEST_ASSERT_EQUAL_INT(-EINVAL,call(SYS_BIND,b,(uintptr_t)&address,sizeof(address),0,0,0));
  proc_file_close(current,a); a=open_mock(0); address.sin_port=123;
  TEST_ASSERT_EQUAL_INT(0,call(SYS_BIND,a,(uintptr_t)&address,sizeof(address),0,0,0));
  socklen_t length=sizeof(address); memset(&address,0,sizeof(address));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETSOCKNAME,a,(uintptr_t)&address,(uintptr_t)&length,0,0,0));
  TEST_ASSERT_EQUAL_UINT(123,address.sin_port);
}
static void test_address_validation_before_binding(void) {
  int fd=open_mock(0);
  struct sockaddr_in address={.sin_family=99};
  TEST_ASSERT_EQUAL_INT(-EINVAL,call(SYS_BIND,fd,(uintptr_t)&address,2,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EAFNOSUPPORT,call(SYS_BIND,fd,(uintptr_t)&address,sizeof(address),0,0,0));
  address.sin_family=AF_INET; address.sin_addr.s_addr=1;
  TEST_ASSERT_EQUAL_INT(-EADDRNOTAVAIL,call(SYS_BIND,fd,(uintptr_t)&address,sizeof(address),0,0,0));
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_BIND,fd,0,sizeof(address),0,0,0));
  l4.user=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_BIND,fd,(uintptr_t)&address,sizeof(address),0,0,0));
  TEST_ASSERT_FALSE(endpoint(fd)->bound);
}
static void test_receive_memory_and_capacity_preserve_packet(void) {
  int fd=open_mock(SOCK_NONBLOCK); char data[4]={0};
  struct sockaddr_in address={.sin_family=AF_INET}; socklen_t size=sizeof(address);
  TEST_ASSERT_EQUAL_INT(0,socket_queue_push(endpoint(fd),"abcd",4,&address));
  l1.writable=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
  l1.writable=1;
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,(uintptr_t)&address,0));
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_RECVFROM,fd,0xffff800000000000ull,4,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,call(SYS_RECVFROM,fd,(uintptr_t)data,3,0,0,0));
  TEST_ASSERT_EQUAL_INT(4,call(SYS_RECVFROM,fd,(uintptr_t)data,4,MSG_PEEK,0,0));
  TEST_ASSERT_EQUAL_INT(1,endpoint(fd)->queue_count);
  TEST_ASSERT_EQUAL_INT(4,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,(uintptr_t)&address,(uintptr_t)&size));
  TEST_ASSERT_EQUAL_MEMORY("abcd",data,4);
  TEST_ASSERT_EQUAL_INT(-EAGAIN,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
}
static void test_send_limits_failures_zero_datagrams_and_queue_bound(void) {
  int fd=open_mock(0); char data[4]={0}; struct sockaddr_in address={.sin_family=AF_INET};
  TEST_ASSERT_EQUAL_INT(-EMSGSIZE,call(SYS_SENDTO,fd,(uintptr_t)data,SOCKET_MESSAGE_MAX+1,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_SENDTO,fd,0,4,0,0,0));
  TEST_ASSERT_EQUAL_INT(-EDESTADDRREQ,call(SYS_SENDTO,fd,(uintptr_t)data,4,0,0,0));
  fail_at=allocations+1;
  TEST_ASSERT_EQUAL_INT(-ENOMEM,call(SYS_SENDTO,fd,(uintptr_t)data,4,0,(uintptr_t)&address,sizeof(address)));
  for(unsigned i=0;i<SOCKET_QUEUE_DEPTH;i++) {
    TEST_ASSERT_EQUAL_INT(0,call(SYS_SENDTO,fd,0,0,0,(uintptr_t)&address,sizeof(address)));
  }
  TEST_ASSERT_EQUAL_INT(-ENOBUFS,call(SYS_SENDTO,fd,0,0,0,(uintptr_t)&address,sizeof(address)));
  TEST_ASSERT_EQUAL_INT(0,call(SYS_RECVFROM,fd,0,0,0,0,0));
  TEST_ASSERT_EQUAL_INT(SOCKET_QUEUE_DEPTH-1,endpoint(fd)->queue_count);
}
static void test_wait_wakeup_nonblock_signal_and_timeout_contract(void) {
  int fd=open_mock(0); char data[4];
  TEST_ASSERT_EQUAL_INT(-EAGAIN,call(SYS_RECVFROM,fd,(uintptr_t)data,4,MSG_DONTWAIT,0,0));
  TEST_ASSERT_EQUAL_INT(0,waits);
  TEST_ASSERT_EQUAL_INT(2,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
  TEST_ASSERT_EQUAL_MEMORY("ok",data,2); TEST_ASSERT_EQUAL_INT(1,waits); TEST_ASSERT_EQUAL_INT(1,wakes);
  pending=true;
  TEST_ASSERT_EQUAL_INT(-EINTR,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
  TEST_ASSERT_EQUAL_INT(1,waits); pending=false; wait_mode=1;
  TEST_ASSERT_EQUAL_INT(-EINTR,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
  struct timeval timeout={.tv_sec=1,.tv_usec=2};
  TEST_ASSERT_EQUAL_INT(0,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,SO_RCVTIMEO,(uintptr_t)&timeout,sizeof(timeout),0));
  wait_mode=2;
  TEST_ASSERT_EQUAL_INT(-EAGAIN,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
}
static void test_notification_between_attempt_and_wait_is_not_lost(void) {
  int fd=open_mock(0); char data[4]; race_receive=true; wait_mode=3;
  TEST_ASSERT_EQUAL_INT(4,call(SYS_RECVFROM,fd,(uintptr_t)data,4,0,0,0));
  TEST_ASSERT_EQUAL_MEMORY("race",data,4);
  TEST_ASSERT_EQUAL_INT(1,waits); TEST_ASSERT_EQUAL_INT(1,wakes);
}
static void test_name_output_padding_and_peer_state(void) {
  int fd=open_mock(0); struct sockaddr_in address; socklen_t size=sizeof(address);
  memset(&address,0xff,sizeof(address));
  TEST_ASSERT_EQUAL_INT(-ENOTCONN,call(SYS_GETPEERNAME,fd,(uintptr_t)&address,(uintptr_t)&size,0,0,0));
  address.sin_family=AF_INET; address.sin_port=123; address.sin_addr.s_addr=42;
  socket_set_peer(endpoint(fd),&address);
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETPEERNAME,fd,(uintptr_t)&address,(uintptr_t)&size,0,0,0));
  const unsigned char zero[8]={0}; TEST_ASSERT_EQUAL_MEMORY(zero,address.sin_zero,8);
  socket_set_peer(endpoint(fd),NULL);
  TEST_ASSERT_EQUAL_INT(-ENOTCONN,call(SYS_GETPEERNAME,fd,(uintptr_t)&address,(uintptr_t)&size,0,0,0));
  socket_get_local(endpoint(fd),&address); TEST_ASSERT_EQUAL_INT(AF_INET,address.sin_family);
  TEST_ASSERT_EQUAL_INT(0,address.sin_port);
  struct stat st; TEST_ASSERT_EQUAL_INT(0,socket_stat(current->files[fd].file,&st));
  TEST_ASSERT_TRUE((st.st_mode & S_IFMT) == S_IFSOCK);
}
static void test_options_validation_and_error_consumption(void) {
  int fd=open_mock(0), value=0; socklen_t size=sizeof(value);
  endpoint(fd)->error=ECONNRESET; l1.writable=0;
  TEST_ASSERT_EQUAL_INT(-EFAULT,call(SYS_GETSOCKOPT,fd,SOL_SOCKET,SO_ERROR,(uintptr_t)&value,(uintptr_t)&size,0));
  TEST_ASSERT_EQUAL_INT(ECONNRESET,endpoint(fd)->error); l1.writable=1;
  TEST_ASSERT_EQUAL_INT(0,call(SYS_GETSOCKOPT,fd,SOL_SOCKET,SO_ERROR,(uintptr_t)&value,(uintptr_t)&size,0));
  TEST_ASSERT_EQUAL_INT(ECONNRESET,value); TEST_ASSERT_EQUAL_INT(0,endpoint(fd)->error);
  TEST_ASSERT_EQUAL_INT(-ENOPROTOOPT,call(SYS_GETSOCKOPT,fd,0,SO_TYPE,(uintptr_t)&value,(uintptr_t)&size,0));
  struct timeval timeout={.tv_sec=-1};
  TEST_ASSERT_EQUAL_INT(-EINVAL,call(SYS_SETSOCKOPT,fd,SOL_SOCKET,SO_RCVTIMEO,(uintptr_t)&timeout,sizeof(timeout),0));
  TEST_ASSERT_EQUAL_INT(-EINVAL,socket_file_flags(current->files[fd].file,F_SETFL,O_APPEND));
}
static void test_unix_listener_backlog_and_pending_close(void) {
  struct sockaddr_un addr = {.sun_family=AF_UNIX, .sun_path={0,'s'}};
  socklen_t size = offsetof(struct sockaddr_un, sun_path) + 2;
  int listener = call(SYS_SOCKET, AF_UNIX, SOCK_STREAM, 0, 0, 0, 0);
  int a = call(SYS_SOCKET, AF_UNIX, SOCK_STREAM, 0, 0, 0, 0);
  int b = call(SYS_SOCKET, AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, 0, 0, 0);
  TEST_ASSERT_TRUE(listener >= 0 && a >= 0 && b >= 0);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_BIND, listener, (uintptr_t)&addr, size, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, call(SYS_LISTEN, listener, 1, 0, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, call(SYS_CONNECT, a, (uintptr_t)&addr, size, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(-EAGAIN, call(SYS_CONNECT, b, (uintptr_t)&addr, size, 0, 0, 0));
  int accepted = call(SYS_ACCEPT, listener, 0, 0, 0, 0, 0);
  TEST_ASSERT_TRUE(accepted >= 0);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_CONNECT, b, (uintptr_t)&addr, size, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(current, listener));
  char byte = 'x';
  TEST_ASSERT_EQUAL_INT(0, call(SYS_RECVFROM, b, (uintptr_t)&byte, 1, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(1, call(SYS_SENDTO, a, (uintptr_t)&byte, 1, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(1, call(SYS_RECVFROM, accepted, (uintptr_t)&byte, 1, 0, 0, 0));
}

static void test_unix_discard_queued_rights(void) {
  struct sockaddr_un addr = {.sun_family=AF_UNIX, .sun_path={0,'d'}};
  socklen_t size = offsetof(struct sockaddr_un, sun_path) + 2;
  int receiver = call(SYS_SOCKET, AF_UNIX, SOCK_DGRAM, 0, 0, 0, 0);
  int sender = call(SYS_SOCKET, AF_UNIX, SOCK_DGRAM, 0, 0, 0, 0);
  TEST_ASSERT_EQUAL_INT(0, call(SYS_BIND, receiver, (uintptr_t)&addr, size, 0, 0, 0));
  int fd = open_mock(0);
  union { struct cmsghdr header; char space[CMSG_SPACE(sizeof(fd))]; } c = {0};
  c.header = (struct cmsghdr){CMSG_LEN(sizeof(fd)), SOL_SOCKET, SCM_RIGHTS};
  memcpy(CMSG_DATA(&c.header), &fd, sizeof(fd));
  struct msghdr send = {.msg_name=&addr, .msg_namelen=size, .msg_control=&c, .msg_controllen=sizeof(c)};
  TEST_ASSERT_EQUAL_INT(0, call(SYS_SENDMSG, sender, (uintptr_t)&send, 0, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, call(SYS_SENDMSG, sender, (uintptr_t)&send, 0, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(current, fd));
  struct msghdr recv = {0};
  TEST_ASSERT_EQUAL_INT(0, call(SYS_RECVMSG, receiver, (uintptr_t)&recv, 0, 0, 0, 0));
  TEST_ASSERT_TRUE(recv.msg_flags & MSG_CTRUNC);
  TEST_ASSERT_EQUAL_INT(0, destroys);
  TEST_ASSERT_EQUAL_INT(0, proc_file_close(current, receiver));
  TEST_ASSERT_EQUAL_INT(1, destroys);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_unix_listener_backlog_and_pending_close);
  RUN_TEST(test_unix_discard_queued_rights);
  RUN_TEST(test_protocol_errors_and_descriptor_namespace);
  RUN_TEST(test_close_dup_clone_exec_and_exit_lifetime);
  RUN_TEST(test_failures_and_endpoint_limit);
  RUN_TEST(test_full_fd_table_unwinds_new_endpoint);
  RUN_TEST(test_bind_wildcards_ephemeral_and_release);
  RUN_TEST(test_address_validation_before_binding);
  RUN_TEST(test_receive_memory_and_capacity_preserve_packet);
  RUN_TEST(test_send_limits_failures_zero_datagrams_and_queue_bound);
  RUN_TEST(test_wait_wakeup_nonblock_signal_and_timeout_contract);
  RUN_TEST(test_notification_between_attempt_and_wait_is_not_lost);
  RUN_TEST(test_name_output_padding_and_peer_state);
  RUN_TEST(test_options_validation_and_error_consumption);
  return UNITY_END();
}

#ifndef MENIOS_TEST_REAL_POLL
void poll_file_notify(file_t* file, short events) { (void)file; (void)events; }
void poll_file_final(file_t* file) { (void)file; }
void poll_fd_closed(proc_info_p group, int fd, file_t* file) { (void)group; (void)fd; (void)file; }
#endif
