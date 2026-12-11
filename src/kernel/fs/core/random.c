#include "poll_internal.h"
#include <kernel/fs/devfs/devfs.h>
#include <kernel/heap.h>
#include <kernel/random.h>
#include <kernel/serial.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <tinycrypt/constants.h>
#include <tinycrypt/hmac_prng.h>

#define RANDOM_CHUNK 256

static struct tc_hmac_prng_struct generator;
static bool initialized;
static spinlock_t lock;
static file_t ready_event;
static file_t* open_files;

struct random_handle {
  char_device_t* device;
  unsigned flags;
};

void random_seed(const uint8_t seed[RANDOM_SEED_BYTES]) {
  uint64_t irq = spinlock_lock_irqsave(&lock);
  bool was_ready = generator.countdown != 0;
  if(!initialized) {
    // Instantiate with 256 bits of entropy and a 128-bit nonce, then reseed
    // from the independent remaining 256 bits as required by TinyCrypt.
    initialized = tc_hmac_prng_init(&generator, seed, 48) == TC_CRYPTO_SUCCESS;
    if(initialized) { tc_hmac_prng_reseed(&generator, seed + 48, 32, NULL, 0); }
  } else {
    tc_hmac_prng_reseed(&generator, seed, RANDOM_SEED_BYTES, NULL, 0);
  }
  if(!was_ready && generator.countdown) {
    poll_file_notify(&ready_event, POLLIN);
    poll_device_notify(open_files, POLLIN | POLLRDNORM);
  }
  spinlock_unlock_irqrestore(&lock, irq);
}

static short random_poll(file_t* file) {
  (void)file;
  uint64_t irq = spinlock_lock_irqsave(&lock);
  short events = generator.countdown ? POLLIN | POLLRDNORM : 0;
  spinlock_unlock_irqrestore(&lock, irq);
  return events;
}

static int64_t random_read(file_t* file, void* buf, size_t size) {
  struct random_handle* handle = file->private_data;
  if(!size) { return 0; }
  if(size > RANDOM_CHUNK) { size = RANDOM_CHUNK; }
  poll_waiter_t waiter = {.proc=current};
  poll_subscription_t sub = {.file=&ready_event, .events=POLLIN,
                             .changed=poll_waiter_changed, .context=&waiter};
  int64_t rc;
  bool subscribed = false;
  for(;;) {
    uint64_t gen = poll_sequence(&waiter);
    uint64_t irq = spinlock_lock_irqsave(&lock);
    if(generator.countdown) {
      rc = tc_hmac_prng_generate(buf, size, &generator) == TC_CRYPTO_SUCCESS ? (int64_t)size : -EIO;
      spinlock_unlock_irqrestore(&lock, irq);
      break;
    }
    spinlock_unlock_irqrestore(&lock, irq);
    if(__atomic_load_n(&handle->flags, __ATOMIC_RELAXED) & O_NONBLOCK) { rc = -EAGAIN; break; }
    if(!subscribed) {
      poll_subscribe(&sub);
      subscribed = true;
      continue; // Recheck readiness after enrolling.
    }
    rc = poll_wait(&waiter, gen);
    if(rc < 0) { break; }
  }
  if(subscribed) { poll_unsubscribe(&sub); }
  return rc;
}

static int random_close(file_t* file) {
  uint64_t irq = spinlock_lock_irqsave(&lock);
  poll_device_remove(&open_files, file);
  spinlock_unlock_irqrestore(&lock, irq);
  kfree(file->private_data);
  return 0;
}

static int random_stat(file_t* file, struct stat* st) {
  struct random_handle* handle = file->private_data;
  return devfs_device_stat(handle->device, st);
}

static const file_ops_t random_ops = {
  .read=random_read, .poll=random_poll, .stat=random_stat, .close=random_close, .stream_max=RANDOM_CHUNK
};

int random_file_flags(file_t* file, int cmd, unsigned flags) {
  if(file->ops != &random_ops) { return -EINVAL; }
  struct random_handle* handle = file->private_data;
  if(cmd == F_GETFL) { return O_RDONLY | __atomic_load_n(&handle->flags, __ATOMIC_RELAXED); }
  if(cmd != F_SETFL || (flags & ~O_NONBLOCK)) { return -EINVAL; }
  __atomic_store_n(&handle->flags, flags, __ATOMIC_RELAXED);
  return 0;
}

static int random_open(char_device_t* dev, int flags, file_t** out) {
  struct random_handle* handle = kmalloc(sizeof(*handle));
  if(!handle) { return -ENOMEM; }
  *handle = (struct random_handle){.device=dev, .flags=flags & O_NONBLOCK};
  file_t* file = file_create(&random_ops, handle, FILE_MODE_READ);
  if(!file) { kfree(handle); return -ENOMEM; }
  uint64_t irq = spinlock_lock_irqsave(&lock);
  poll_device_add(&open_files, file);
  spinlock_unlock_irqrestore(&lock, irq);
  *out = file;
  return 0;
}

void random_initialize(void) {
  static char_device_t devices[] = {
    {.name="random", .access_mode=FILE_MODE_READ, .open=random_open, .dev=MKDEV(1,8), .minor_count=1},
    {.name="urandom", .access_mode=FILE_MODE_READ, .open=random_open, .dev=MKDEV(1,9), .minor_count=1}
  };
  for(size_t i = 0; i < sizeof(devices)/sizeof(devices[0]); i++) {
    if(char_device_register(&devices[i])) { serial_printf("random: failed to register /dev/%s\n", devices[i].name); }
  }
}

uint64_t random_syscall(syscall_frame_t* frame) {
  if(frame->rdx & ~(uint64_t)GRND_NONBLOCK) { return -EINVAL; }
  // Use the same bounded copy-out and readiness path without allocating an FD.
  struct random_handle handle = {.flags=frame->rdx & GRND_NONBLOCK ? O_NONBLOCK : 0};
  file_t file = {.ops=&random_ops, .mode=FILE_MODE_READ, .private_data=&handle};
  return file_read(&file, (void*)(uintptr_t)frame->rdi, frame->rsi);
}
