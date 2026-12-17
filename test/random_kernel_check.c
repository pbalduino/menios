// Exercise kernel readiness and the real poll waiter with controlled scheduling.
#include "../src/kernel/fs/core/random.c"
#include "../src/kernel/drivers/random/virtio_rng.c"
#include "host_sync.h"
#include <kernel/kernel.h>
#include <kernel/tsc.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if(!(expr)) { printf("random check failed at line %d\n", __LINE__); abort(); } } while(0)

static proc_info_t process;
proc_info_p current = &process;
static uint8_t second_seed[RANDOM_SEED_BYTES];
static unsigned wakes;
static bool interrupt_next_wait, signal_pending;
void disable_interrupts(void) {}
void enable_interrupts(void) {}
uint64_t interrupts_save_disable(void) { return 0; }
void interrupts_restore(uint64_t flags) { (void)flags; }
void proc_request_yield(void) {}
void proc_mark_ready(proc_info_p p) { p->state = PROC_STATE_READY; }
bool proc_signal_has_unblocked(proc_info_p p) { (void)p; return signal_pending; }
static useconds_t now;
useconds_t ns_from_boot(void) { return now; }
int workqueue_submit(workqueue_class_t cls, workqueue_handler_t task, void* ctx) {
  CHECK(cls == WORKQUEUE_CLASS_GENERIC);
  task(ctx);
  return 0;
}
void poll_test_cycle(void) {
  CHECK(current->state == PROC_STATE_WAITING && ready_event.subscriptions);
  if(interrupt_next_wait) {
    interrupt_next_wait = false;
    signal_pending = true;
    return;
  }
  CHECK(wakes++ == 0);
  CHECK(random_seed(second_seed, random_generation()));
}

static void check_bytes(const uint8_t* bytes, const char* hex) {
  static const char digits[] = "0123456789abcdef";
  for(unsigned i = 0; i < 32; ++i) {
    CHECK(hex[2*i] == digits[bytes[i] >> 4] && hex[2*i+1] == digits[bytes[i] & 15]);
  }
}

void outw(uint16_t address, uint16_t value) { CHECK(address == port + QUEUE_NOTIFY && value == 0); }
void outb(uint16_t address, uint8_t value) { (void)address; (void)value; abort(); }
#ifndef serial_printf
int serial_printf(const char* format, ...) { (void)format; return 0; }
#endif

static void check_partial_seed(uint64_t* guid, file_t* file) {
  // One descriptor with the same split-ring layout as the driver. Complete
  // 31 bytes before a restore and the remaining 49 after it.
  _Alignas(16) uint8_t dma[128] = {0};
  memory.virt = dma;
  memory.phys = 0x1000;
  descriptor = (void*)dma;
  available = (void*)(dma + 16);
  used = (void*)(dma + 24);
  seed = dma + 48;
  slots = 1;
  request_bytes();
  memset(seed, 'X', 31);
  used->entries[0] = (struct used_entry){.length=31};
  used->index = 1;
  collect(NULL);
  CHECK(filled == 31 && descriptor->length == 49);

  ++guid[1];
  memset(seed + 31, 'Y', 49);
  used->entries[0].length = 49;
  used->index = 2;
  collect(NULL);
  CHECK(!random_poll(file) && !filled && descriptor->length == RANDOM_SEED_BYTES);
  for(unsigned i = 0; i < RANDOM_SEED_BYTES; ++i) { CHECK(seed[i] == 0); }
  memset(seed, 'A', RANDOM_SEED_BYTES);
  used->entries[0].length = RANDOM_SEED_BYTES;
  used->index = 3;
  collect(NULL);
  uint8_t output[32];
  CHECK(random_read(file, output, sizeof(output)) == sizeof(output));
  check_bytes(output, "dbe85212140f07be9e656c3c738fb2b5906625c7e6400b9fb0658b65af14e3ef");

  now = 60000000000ull - 1;
  service_queue(NULL);
  CHECK(!pending);
  ++now;
  service_queue(NULL);
  CHECK(pending && descriptor->length == RANDOM_SEED_BYTES);
  memset(seed, 'B', RANDOM_SEED_BYTES);
  used->index = 4;
  service_queue(NULL);
  CHECK(!pending && random_read(file, output, sizeof(output)) == sizeof(output));
  check_bytes(output, "02c0623f099d1f4c28eb3152c366a8a439edf7184e985f674ab8e1cba8a98012");
}

// Release two readers and a reseeder together. Their outputs, including the
// next read after all three finish, must agree with one serial execution.
struct reader {
  file_t* file;
  uint8_t output[32];
};
static void* gate_mutex;
static void* gate_cond;
static unsigned arrivals;

static void start_together(void) {
  host_lock(gate_mutex);
  ++arrivals;
  host_broadcast(gate_cond);
  while(arrivals < 3) { host_wait(gate_cond, gate_mutex); }
  host_unlock(gate_mutex);
}

static void* read_once(void* arg) {
  struct reader* r = arg;
  start_together();
  CHECK(random_read(r->file, r->output, sizeof(r->output)) == sizeof(r->output));
  return NULL;
}

static bool matches_serial(struct tc_hmac_prng_struct state, const struct reader readers[2],
                           const uint8_t* reseed, unsigned position, const uint8_t next[32]) {
  uint8_t expected[3][32];
  for(unsigned i = 0; i < 3; ++i) {
    if(i == position) {
      CHECK(tc_hmac_prng_reseed(&state, reseed, RANDOM_SEED_BYTES, NULL, 0) == TC_CRYPTO_SUCCESS);
    }
    CHECK(tc_hmac_prng_generate(expected[i], sizeof(expected[i]), &state) == TC_CRYPTO_SUCCESS);
  }
  for(unsigned first = 0; first < 2; ++first) {
    if(!memcmp(expected[0], readers[first].output, 32) &&
       !memcmp(expected[1], readers[1-first].output, 32) && !memcmp(expected[2], next, 32)) {
      return true;
    }
  }
  return false;
}

static void check_concurrent_reseed(file_t* file) {
  gate_mutex = host_mutex_create();
  gate_cond = host_cond_create();
  for(unsigned round = 0; round < 32; ++round) {
    struct tc_hmac_prng_struct initial = generator;
    uint8_t reseed[RANDOM_SEED_BYTES], next[32];
    memset(reseed, round, sizeof(reseed));
    struct reader readers[2] = {{.file=file}, {.file=file}};
    arrivals = 0;
    void* a = host_start(read_once, &readers[0]);
    void* b = host_start(read_once, &readers[1]);
    uint64_t epoch = random_generation();
    start_together();
    CHECK(random_seed(reseed, epoch));
    host_join(a);
    host_join(b);
    CHECK(random_read(file, next, sizeof(next)) == sizeof(next));
    CHECK(matches_serial(initial, readers, reseed, 0, next) ||
          matches_serial(initial, readers, reseed, 1, next) ||
          matches_serial(initial, readers, reseed, 2, next));
  }
  host_cond_destroy(gate_cond);
  host_mutex_destroy(gate_mutex);
}

void check_random_allocations(void);
void check_interrupted_random_allocation(void);

int main(void) {
  uint8_t first_seed[RANDOM_SEED_BYTES], output[32];
  uint64_t guid[2] = {1, 2};
  struct random_handle handle = {0};
  file_t file = {.private_data=&handle};
  random_bind_generation(guid);
  for(unsigned i = 0; i < sizeof(first_seed); ++i) { first_seed[i] = i; }
  // Independent SHA-256 HMAC_DRBG vectors. Both streams have one 32-byte
  // Generate between instantiation and the second 80-byte seed.
  const char* after_reseed[] = {
    "f1b53ba89a5a63401c58fb8c1e04fa143b115021eff1a33b528640358378e3c2", "2a625c7dbea4b2ee85693b477c0b4ab9e1eb14a16485563f4cb83d700930e959"
  };
  for(unsigned run = 0; run < 2; ++run) {
    ++guid[0];
    uint64_t epoch = random_generation();
    CHECK(!random_poll(&file) && !random_seed(first_seed, epoch-1));
    CHECK(random_seed(first_seed, epoch));
    generator.countdown = 1;
    CHECK(random_read(&file, output, sizeof(output)) == sizeof(output));
    check_bytes(output, "2f5885f1f6888c790867877238ab404a97e24087c72cacb79ed282029ead973c");
    CHECK(!random_poll(&file));
    handle.flags = O_NONBLOCK;
    CHECK(random_read(&file, output, sizeof(output)) == -EAGAIN);
    handle.flags = 0;
    wakes = 0;
    memset(second_seed, 'A'+run, sizeof(second_seed));
    CHECK(random_read(&file, output, sizeof(output)) == sizeof(output));
    CHECK(wakes == 1 && !ready_event.subscriptions && (random_poll(&file) & POLLIN));
    check_bytes(output, after_reseed[run]);
  }
  check_partial_seed(guid, &file);
  check_concurrent_reseed(&file);
  check_random_allocations();
  CHECK(!open_files && !ready_event.subscriptions);
  ++guid[0];
  interrupt_next_wait = true;
  check_interrupted_random_allocation();
  CHECK(signal_pending && !interrupt_next_wait && !ready_event.subscriptions);
  signal_pending = false;
  random_bind_generation(NULL);
  CHECK(!random_seed(first_seed, random_generation()) && !random_poll(&file));
  puts("PASS kernel reseed vectors, concurrent reads and reseed, allocation cleanup, exhaustion wakeup and stale DMA discard");
  return 0;
}
