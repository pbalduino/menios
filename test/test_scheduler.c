#include <unity.h>
#include <stdlib.h>
#include <string.h>

// Exercise the real scheduler, including its private queue operations.
#include "../src/kernel/proc/proc.c"
#include "../src/kernel/proc/kcondvar.c"
#include "../src/kernel/proc/kmutex.c"
#include "../src/kernel/proc/ksemaphore.c"
#include "../src/kernel/block/block_cache.c"

static uint64_t programmed_delay;
void lapic_timer_deadline_us(uint64_t us) { programmed_delay = us; }

static unsigned second_signal_deliveries;
static proc_info_p signaled_process;
static int signaled_number;
static bool irq_enabled;
static unsigned irq_saves;
static unsigned irq_restores;
static proc_info_p expected_ready;
static proc_info_t first;
static proc_info_t second;
static unsigned live_allocations;
static bool fail_allocations;
static unsigned closed_files;
static unsigned unmapped_pages;
static unsigned freed_roots;
static unsigned freed_frames;
static unsigned released_framebuffer;
static uint32_t framebuffer_owner;
static phys_addr_t active_root;
static void* active_stack;
static proc_info_p switching_from;
static bool switched;
static bool mapped[2];
static void (*restore_hook)(void);

#define TEST_ROOT 0x2000
#define TEST_BASE 0x400000
#define TEST_FRAME 0x10000

void* kmalloc(size_t size) {
  if(fail_allocations) {
    return NULL;
  }
  void* ptr = malloc(size);
  TEST_ASSERT_NOT_NULL(ptr);
  live_allocations++;
  return ptr;
}

void kfree(void* ptr) {
  if(ptr == NULL) {
    return;
  }
  TEST_ASSERT_NOT_EQUAL(active_stack, ptr);
  TEST_ASSERT_GREATER_THAN_UINT(0, live_allocations);
  live_allocations--;
  free(ptr);
}

phys_addr_t pmm_get_kernel_cr3(void) { return 0x1000; }
phys_addr_t read_cr3(void) { return active_root; }
void write_cr3(phys_addr_t root) { active_root = root; }

void pmm_free_pages(phys_addr_t phys, size_t pages) {
  TEST_ASSERT_NOT_EQUAL(pmm_get_kernel_cr3(), phys);
  if(phys == TEST_ROOT) {
    TEST_ASSERT_EQUAL_UINT(1, pages);
    TEST_ASSERT_NOT_EQUAL(active_root, phys);
    TEST_ASSERT_FALSE(mapped[0]);
    TEST_ASSERT_FALSE(mapped[1]);
    freed_roots++;
  } else {
    TEST_ASSERT_TRUE(phys == TEST_FRAME || phys == TEST_FRAME + PAGE_SIZE);
    freed_frames += pages;
  }
}

bool pmm_get_mapping(phys_addr_t root, virt_addr_t addr, phys_addr_t* phys,
                     bool* writable, bool* user) {
  (void)writable;
  (void)user;
  TEST_ASSERT_EQUAL_HEX64(TEST_ROOT, root);
  size_t page = (addr - TEST_BASE) / PAGE_SIZE;
  if(page >= 2 || !mapped[page]) {
    return false;
  }
  *phys = TEST_FRAME + page * PAGE_SIZE;
  return true;
}

bool pmm_remove_mapping_in_root(phys_addr_t root, virt_addr_t addr) {
  TEST_ASSERT_EQUAL_HEX64(TEST_ROOT, root);
  size_t page = (addr - TEST_BASE) / PAGE_SIZE;
  TEST_ASSERT_LESS_THAN_UINT(2, page);
  TEST_ASSERT_TRUE(mapped[page]);
  mapped[page] = false;
  unmapped_pages++;
  return true;
}

bool pmm_unmap_page_in_root(phys_addr_t root, virt_addr_t addr) {
  pmm_remove_mapping_in_root(root, addr);
  size_t page = (addr - TEST_BASE) / PAGE_SIZE;
  // Model PMM ownership: unmapping releases the frame, not the scheduler.
  pmm_free_pages(TEST_FRAME + page * PAGE_SIZE, 1);
  return true;
}

bool fb_is_owner(uint32_t pid) { return framebuffer_owner == pid; }
bool fb_release_owner(uint32_t pid) {
  TEST_ASSERT_EQUAL_UINT(framebuffer_owner, pid);
  framebuffer_owner = 0;
  released_framebuffer++;
  return true;
}

void shm_region_decrement_attachments(shm_region_t* region) { (void)region; }
void shm_region_unref(shm_region_t* region) { (void)region; }
static unsigned clock_reads;
static useconds_t test_us;
useconds_t unix_time_us(void) { ++clock_reads; return 10000 + test_us; }
bool proc_signal_has_unblocked(proc_info_p p) { return p->signal_pending != 0; }
int proc_signal_send(proc_info_p proc, int signo) { signaled_process=proc; signaled_number=signo; return 0; }
proc_signal_delivery_t proc_signal_handle_pending(proc_info_p proc, cpu_state_p frame, bool fp_live) {
  if(proc == &second) { second_signal_deliveries++; }
  (void)frame;
  return PROC_SIGNAL_DELIVERY_NONE;
}
void tss_update_kernel_stack(uint64_t stack) { (void)stack; }
void syscall_set_kernel_stack(uint64_t stack) { (void)stack; }
void halt(void) { abort(); }
void enable_interrupts(void) { irq_enabled = true; }
void proc_enter_userspace(syscall_frame_t* frame) { (void)frame; abort(); }

void context_switch(uint64_t* prev_rsp, uint64_t next_rsp) {
  TEST_ASSERT_NOT_NULL(switching_from);
  TEST_ASSERT_EQUAL_PTR(&switching_from->kernel_rsp, prev_rsp);
  TEST_ASSERT_EQUAL_UINT(0, freed_roots);
  TEST_ASSERT_EQUAL_UINT(0, closed_files);
  if(switching_from->state == PROC_STATE_TERMINATED) {
    TEST_ASSERT_NOT_NULL(active_stack);
  }
  TEST_ASSERT_EQUAL_HEX64(current->kernel_rsp, next_rsp);
  TEST_ASSERT_EQUAL_HEX64(pmm_get_kernel_cr3(), active_root);
  *prev_rsp = 0x1234;
  active_stack = NULL;
  switched = true;
  if(switching_from->state != PROC_STATE_TERMINATED) {
    // Model returning only after the original process is scheduled again.
    current = switching_from;
  }
}

static int close_file(file_t* file) {
  (void)file;
  closed_files++;
  return 0;
}

static const file_ops_t test_file_ops = { .close = close_file };

static proc_info_p make_process(bool user_memory) {
  proc_info_p proc = kmalloc(sizeof(*proc));
  memset(proc, 0, sizeof(*proc));
  proc->pid = 42;
  proc->priority = PROC_PRIO_NORMAL;
  proc->stack_pointer = kmalloc(PROC_STACK_SIZE);
  proc->stack_base = proc->stack_pointer;
  proc->address_space_root = user_memory ? TEST_ROOT : pmm_get_kernel_cr3();
  proc->files[0].file = file_create(&test_file_ops, NULL, FILE_MODE_WRITE);
  proc_table_insert(proc);
  if(user_memory) {
    TEST_ASSERT_TRUE(vm_region_add(proc, TEST_BASE, 3 * PAGE_SIZE, VM_REGION_MMAP, VM_REGION_FLAG_USER));
    TEST_ASSERT_TRUE(proc_register_user_segment(proc, TEST_FRAME, 2));
    mapped[0] = mapped[1] = true;
  }
  return proc;
}

uint64_t interrupts_save_disable(void) {
  uint64_t flags = irq_enabled ? (1ull << 9) : 0;
  irq_enabled = false;
  irq_saves++;
  return flags;
}

void interrupts_restore(uint64_t flags) {
  TEST_ASSERT_FALSE(irq_enabled);
  if(expected_ready) {
    TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, expected_ready->state);
    TEST_ASSERT_EQUAL_PTR(expected_ready, ready_queues[PROC_PRIO_NORMAL].tail);
    TEST_ASSERT_NULL(expected_ready->next);
    TEST_ASSERT_EQUAL_UINT64(expected_ready->quantum_us, expected_ready->time_slice_remaining_us);
  }
  irq_restores++;
  irq_enabled = (flags & (1ull << 9)) != 0;
  if(irq_enabled && restore_hook && (first.state == PROC_STATE_WAITING || first.state == PROC_STATE_SLEEPING)) {
    void (*hook)(void) = restore_hook;
    restore_hook = NULL;
    hook();
  }
}

void futex_release_owned(proc_info_p task) { TEST_ASSERT_NULL(task->owned_futexes); }

static void test_transitive_priority_donation_restores_ready_queue(void) {
  proc_info_t waiter = {0};
  procs[1] = &first;
  procs[2] = &second;
  procs[3] = &waiter;
  proc_set_priority(&first, PROC_PRIO_LOW);
  proc_set_priority(&second, PROC_PRIO_NORMAL);
  proc_set_priority(&waiter, PROC_PRIO_HIGH);
  proc_execute(&first);
  second.wait_owner = &first;
  waiter.wait_owner = &second;
  second.donate_priority = waiter.donate_priority = true;
  proc_update_donations();
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_HIGH].head);
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_HIGH, second.priority);
  waiter.wait_owner = NULL;
  proc_update_donations();
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  second.wait_owner = NULL;
  proc_update_donations();
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_LOW].head);
}

void setUp(void) {
  test_us = 0;
  second_signal_deliveries=0; signaled_process=NULL; signaled_number=0;
  memset(ready_queues, 0, sizeof(bootstrap_queues));
  sleep_queue_head = NULL;
  scheduler_actions = 0;
  memset(&first, 0, sizeof(first));
  memset(&second, 0, sizeof(second));
  first.priority = second.priority = PROC_PRIO_NORMAL;
  first.quantum_us = second.quantum_us = 8000;
  irq_enabled = true;
  irq_saves = irq_restores = 0;
  expected_ready = NULL;
  retired_processes = NULL;
  memset(procs, 0, sizeof(procs));
  procs[0] = &kernel_process_info;
  current = &kernel_process_info;
  fail_allocations = false;
  live_allocations = closed_files = unmapped_pages = 0;
  freed_roots = freed_frames = released_framebuffer = 0;
  framebuffer_owner = 0;
  active_root = pmm_get_kernel_cr3();
  active_stack = NULL;
  switching_from = NULL;
  switched = false;
  restore_hook = NULL;
  mapped[0] = mapped[1] = false;
}

void tearDown(void) {
  TEST_ASSERT_EQUAL_UINT(irq_saves, irq_restores);
  TEST_ASSERT_EQUAL_UINT(0, live_allocations);
}

static void enqueue_pair(bool enabled) {
  irq_enabled = enabled;
  expected_ready = &first;
  proc_execute(&first);
  expected_ready = &second;
  proc_execute(&second);
  TEST_ASSERT_EQUAL_UINT(2, irq_saves);
  TEST_ASSERT_EQUAL_INT(enabled, irq_enabled);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  TEST_ASSERT_EQUAL_PTR(&second, first.next);
}

void test_execute_restores_enabled_interrupts(void) {
  enqueue_pair(true);
}

void test_execute_preserves_disabled_interrupts(void) {
  enqueue_pair(false);
}

void test_wakeup_removes_sleeping_task_and_does_not_enqueue_twice(void) {
  first.state = PROC_STATE_SLEEPING;
  first.sleep_until = 100;
  sleep_queue_head = &first;
  expected_ready = &first;
  irq_enabled = false;
  proc_mark_ready(&first);
  proc_mark_ready(&first);
  TEST_ASSERT_EQUAL_UINT(2, irq_saves);
  TEST_ASSERT_FALSE(irq_enabled);
  TEST_ASSERT_NULL(sleep_queue_head);
  TEST_ASSERT_EQUAL_UINT64(0, first.sleep_until);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  TEST_ASSERT_BITS_HIGH(SCHED_ACTION_FORCE, scheduler_actions);
}

void test_terminated_task_is_not_woken(void) {
  first.state = PROC_STATE_TERMINATED;
  proc_mark_ready(&first);
  TEST_ASSERT_TRUE(irq_enabled);
  TEST_ASSERT_NULL(ready_queues[PROC_PRIO_NORMAL].head);
}

void test_waitpid_releases_files_mappings_and_framebuffer(void) {
  proc_info_p child = make_process(true);
  framebuffer_owner = child->pid;
  proc_link_child(&first, child);
  child->state = PROC_STATE_ZOMBIE;
  child->exit_code = 7 << 8;
  int status = 0;
  TEST_ASSERT_EQUAL_INT(42, proc_waitpid(&first, -1, 0, &status));
  TEST_ASSERT_EQUAL_INT(7 << 8, status);
  TEST_ASSERT_NULL(first.first_child);
  TEST_ASSERT_EQUAL_UINT(0, first.children_count);
  TEST_ASSERT_NULL(proc_find_by_pid(42));
  TEST_ASSERT_EQUAL_UINT(1, closed_files);
  TEST_ASSERT_EQUAL_UINT(2, unmapped_pages);
  TEST_ASSERT_EQUAL_UINT(2, freed_frames);
  TEST_ASSERT_EQUAL_UINT(1, freed_roots);
  TEST_ASSERT_EQUAL_UINT(1, released_framebuffer);
  TEST_ASSERT_EQUAL_INT(-ECHILD, proc_waitpid(&first, -1, 0, &status));
}

void test_init_adopts_live_and_zombie_children_before_parent_is_reaped(void) {
  first.pid = PROC_INIT_PID;
  proc_table_insert(&first);
  proc_info_p parent = make_process(false);
  proc_info_p live = make_process(false);
  proc_info_p zombie = make_process(false);
  live->pid = 43;
  zombie->pid = 44;
  proc_link_child(&first, parent);
  proc_link_child(parent, live);
  proc_link_child(parent, zombie);
  TEST_ASSERT_EQUAL_INT(0, proc_kill_pid(44, 9 << 8));
  current = parent;
  proc_exit(7);
  current = &first;
  TEST_ASSERT_EQUAL_PTR(&first, live->parent);
  TEST_ASSERT_EQUAL_PTR(&first, zombie->parent);
  TEST_ASSERT_EQUAL_UINT(3, first.children_count);
  int status;
  TEST_ASSERT_EQUAL_INT(42, proc_waitpid(&first, 42, 0, &status));
  TEST_ASSERT_EQUAL_INT(7 << 8, status);
  TEST_ASSERT_EQUAL_INT(44, proc_waitpid(&first, -1, 0, &status));
  TEST_ASSERT_EQUAL_INT(9 << 8, status);
  TEST_ASSERT_EQUAL_INT(-ECHILD, proc_waitpid(&first, 44, 0, NULL));
  TEST_ASSERT_EQUAL_INT(0, proc_kill_pid(43, 3 << 8));
  TEST_ASSERT_EQUAL_INT(43, proc_waitpid(&first, -1, 0, &status));
  TEST_ASSERT_EQUAL_INT(3 << 8, status);
  TEST_ASSERT_EQUAL_INT(-ECHILD, proc_waitpid(&first, -1, 0, NULL));
  TEST_ASSERT_NULL(proc_find_by_pid(43));
  current = &kernel_process_info;
}

void test_cleanup_preserves_shared_files_and_kernel_page_table(void) {
  proc_info_p proc = make_process(false);
  file_t* shared = proc->files[0].file;
  file_ref(shared); // descriptor held by another process
  proc->files[1].file = shared;
  file_ref(shared); // dup in the dying process
  scheduler_cleanup_process(proc);
  TEST_ASSERT_EQUAL_UINT(0, closed_files);
  TEST_ASSERT_EQUAL_INT64(1, shared->refcount);
  TEST_ASSERT_EQUAL_UINT(0, freed_roots);
  file_unref(shared);
  TEST_ASSERT_EQUAL_UINT(1, closed_files);
  scheduler_cleanup_process(&kernel_process_info);
  TEST_ASSERT_EQUAL_PTR(&kernel_process_info, procs[0]);
}

void test_cleanup_unlinks_ready_and_sleeping_processes(void) {
  proc_info_p proc = make_process(false);
  ready_queue_push(proc);
  ready_queue_push(&first);
  scheduler_cleanup_process(proc);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].head);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queues[PROC_PRIO_NORMAL].tail);
  proc = make_process(false);
  scheduler_sleep_enqueue(proc);
  scheduler_cleanup_process(proc);
  TEST_ASSERT_NULL(sleep_queue_head);
}

void test_switch_keeps_active_stack_and_address_space_until_switched(void) {
  proc_info_p proc = make_process(true);
  proc->state = PROC_STATE_TERMINATED;
  current = proc;
  switching_from = proc;
  active_stack = proc->stack_pointer;
  active_root = proc->address_space_root;
  first.address_space_root = pmm_get_kernel_cr3();
  cpu_state_t frame = {0};
  uint64_t return_slot = 0;
  first.cpu_state = &frame;
  first.kernel_rsp = (uint64_t)&return_slot;
  first.state = PROC_STATE_READY;
  ready_queue_push(&first);
  proc_switch(NULL);
  TEST_ASSERT_TRUE(switched);
  TEST_ASSERT_NULL(retired_processes);
  TEST_ASSERT_EQUAL_UINT(1, closed_files);
  TEST_ASSERT_EQUAL_UINT(1, freed_roots);
  TEST_ASSERT_EQUAL_UINT(2, unmapped_pages);
}

void test_repeated_reaping_does_not_accumulate_resources(void) {
  for(unsigned i = 0; i < 32; i++) {
    proc_info_p child = make_process(true);
    proc_link_child(&first, child);
    child->state = PROC_STATE_ZOMBIE;
    TEST_ASSERT_EQUAL_INT(42, proc_waitpid(&first, -1, 0, NULL));
    TEST_ASSERT_EQUAL_UINT(0, live_allocations);
  }
  TEST_ASSERT_EQUAL_UINT(32, closed_files);
  TEST_ASSERT_EQUAL_UINT(32, freed_roots);
  TEST_ASSERT_EQUAL_UINT(64, freed_frames);
}

void test_switch_to_same_process_preserves_kernel_interrupt_and_user_frame(void) {
  cpu_state_t saved_user = { .cs = USER_CODE_SEGMENT, .ss = USER_DATA_SEGMENT, .rax = 0x1234 };
  cpu_state_t original = saved_user;
  cpu_state_t kernel_irq = { .cs = KERNEL_CODE_SEGMENT, .ss = KERNEL_DATA_SEGMENT, .rax = 0x5678 };
  first.cpu_state = &saved_user;
  first.state = PROC_STATE_RUNNING;
  first.address_space_root = pmm_get_kernel_cr3();
  // A self-switch must never try to resume this stale saved stack.
  first.kernel_rsp = 1;
  current = &first;
  scheduler_actions = SCHED_ACTION_FORCE;
  TEST_ASSERT_EQUAL_PTR(&kernel_irq, proc_switch(&kernel_irq));
  TEST_ASSERT_EQUAL_MEMORY(&original, &saved_user, sizeof(original));
  TEST_ASSERT_FALSE(switched);
  TEST_ASSERT_EQUAL_PTR(&first, current);
}

void test_resumed_switch_returns_its_callers_frame_without_repairing_saved_registers(void) {
  cpu_state_t user_frame = { .cs = USER_CODE_SEGMENT, .ss = USER_DATA_SEGMENT, .rax = 0x1234 };
  cpu_state_t other_frame = { .cs = KERNEL_CODE_SEGMENT };
  cpu_state_t irq_frame = { .cs = KERNEL_CODE_SEGMENT, .rax = 0x5678 };
  uint64_t saved_r15 = 0x12345678;
  first.cpu_state = &user_frame;
  first.state = PROC_STATE_WAITING;
  first.address_space_root = pmm_get_kernel_cr3();
  second.cpu_state = &other_frame;
  second.kernel_rsp = (uint64_t)&saved_r15;
  second.state = PROC_STATE_READY;
  second.address_space_root = pmm_get_kernel_cr3();
  current = switching_from = &first;
  ready_queue_push(&second);
  scheduler_actions = SCHED_ACTION_FORCE;
  TEST_ASSERT_EQUAL_PTR(&irq_frame, proc_switch(&irq_frame));
  TEST_ASSERT_TRUE(switched);
  TEST_ASSERT_EQUAL_PTR(&first, current);
  TEST_ASSERT_EQUAL_HEX64(0x1234, user_frame.rax);
  TEST_ASSERT_EQUAL_HEX64(0x12345678, saved_r15);
}

void test_suspended_syscall_defers_user_signals_until_unwound(void) {
  cpu_state_t user_frame = {.cs=USER_CODE_SEGMENT}, other_frame = {.cs=USER_CODE_SEGMENT};
  cpu_state_t irq_frame = {.cs=KERNEL_CODE_SEGMENT};
  uint64_t saved_r15=0;
  first.cpu_state=&user_frame; first.state=PROC_STATE_WAITING;
  first.address_space_root=pmm_get_kernel_cr3();
  second.cpu_state=&other_frame; second.kernel_rsp=(uint64_t)&saved_r15;
  second.state=PROC_STATE_READY; second.address_space_root=pmm_get_kernel_cr3();
  second.syscall_gs_active=true; second.syscall_defer_signals=true;
  current=switching_from=&first;
  ready_queue_push(&second); scheduler_actions=SCHED_ACTION_FORCE;
  proc_switch(&irq_frame);
  TEST_ASSERT_EQUAL_UINT(0,second_signal_deliveries);
  second.syscall_gs_active=false; second.syscall_defer_signals=false;
  second.state=PROC_STATE_READY;
  ready_queue_push(&second); scheduler_actions=SCHED_ACTION_FORCE;
  proc_switch(&irq_frame);
  TEST_ASSERT_EQUAL_UINT(1,second_signal_deliveries);
}

void test_initial_switch_frame_matches_assembly_and_c_stack_alignment(void) {
  proc_info_p proc = make_process(false);
  proc_prepare_switch_frame(proc);
  uint64_t* slots = (uint64_t*)proc->kernel_rsp;
  for(unsigned i = 0; i < 6; ++i) {
    TEST_ASSERT_EQUAL_UINT64(0, slots[i]);
  }
  TEST_ASSERT_EQUAL_HEX64((uint64_t)proc_first_entry, slots[6]);
  TEST_ASSERT_EQUAL_UINT64(8, ((uintptr_t)&slots[7]) % 16);
  TEST_ASSERT_TRUE((uintptr_t)&slots[8] <= (uintptr_t)proc->cpu_state);
  scheduler_cleanup_process(proc);
}

void test_condvar_broadcast_enqueues_all_waiters_once(void) {
  kcondvar_t cv;
  kcondvar_init(&cv);
  first.state = second.state = PROC_STATE_WAITING;
  kcondvar_wait_node_t first_node, second_node;
  kcondvar_wait_node_t* one = &first_node;
  kcondvar_wait_node_t* two = &second_node;
  one->proc = &first;
  two->proc = &second;
  kcondvar_enqueue(&cv, one);
  kcondvar_enqueue(&cv, two);
  kcondvar_broadcast(&cv);
  TEST_ASSERT_NULL(cv.waiters_head);
  TEST_ASSERT_NULL(cv.waiters_tail);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_EQUAL_PTR(&second, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, first.state);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_READY, second.state);
  kcondvar_broadcast(&cv);
  TEST_ASSERT_NULL(ready_queue_pop_highest());
}

static kmutex_t handoff_mutex;
static kcondvar_t handoff_cv;
static bool handoff_broadcast;

static void signal_during_wait_handoff(void) {
  TEST_ASSERT_EQUAL_INT(PROC_STATE_WAITING, first.state);
  TEST_ASSERT_NULL(handoff_mutex.owner);
  TEST_ASSERT_NOT_NULL(handoff_cv.waiters_head);
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&handoff_mutex));
  if(handoff_broadcast) {
    kcondvar_broadcast(&handoff_cv);
  } else {
    kcondvar_signal(&handoff_cv);
  }
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&handoff_mutex));
  // Model the scheduler selecting the awakened task exactly once.
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  first.state = PROC_STATE_RUNNING;
  current = &first;
}

static void run_condvar_handoff(bool broadcast) {
  kmutex_init(&handoff_mutex);
  kcondvar_init(&handoff_cv);
  handoff_broadcast = broadcast;
  current = &first;
  first.state = PROC_STATE_RUNNING;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&handoff_mutex));
  restore_hook = signal_during_wait_handoff;
  kcondvar_wait(&handoff_cv, &handoff_mutex);
  TEST_ASSERT_NULL(restore_hook);
  TEST_ASSERT_EQUAL_PTR(&first, handoff_mutex.owner);
  TEST_ASSERT_NULL(handoff_cv.waiters_head);
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  TEST_ASSERT_EQUAL_INT(PROC_STATE_RUNNING, first.state);
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&handoff_mutex));
}

void test_condvar_signal_at_first_preemption_after_unlock(void) {
  run_condvar_handoff(false);
}

void test_condvar_broadcast_at_first_preemption_after_unlock(void) {
  run_condvar_handoff(true);
}

static ksem_t oom_sem;

static void post_under_memory_pressure(void) {
  TEST_ASSERT_NULL(oom_sem.lock.owner);
  current = &second;
  ksem_post(&oom_sem);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  current = &first;
  first.state = PROC_STATE_RUNNING;
}

void test_semaphore_wait_progresses_when_heap_allocation_fails(void) {
  ksem_initialize(&oom_sem, 0);
  current = &first;
  first.state = PROC_STATE_RUNNING;
  fail_allocations = true;
  restore_hook = post_under_memory_pressure;
  ksem_wait(&oom_sem);
  TEST_ASSERT_NULL(restore_hook);
  TEST_ASSERT_EQUAL_INT64(0, oom_sem.count);
  TEST_ASSERT_NULL(oom_sem.lock.owner);
  TEST_ASSERT_NULL(oom_sem.cond.waiters_head);
  TEST_ASSERT_NULL(oom_sem.cond.waiters_tail);
}

void test_condition_wait_preserves_mutex_contract_without_heap(void) {
  fail_allocations = true;
  run_condvar_handoff(false);
  run_condvar_handoff(true);
}

static void spurious_wake(void) {
  first.state = PROC_STATE_RUNNING;
}

void test_spurious_wakeup_unlinks_stack_waiter(void) {
  kmutex_init(&handoff_mutex);
  kcondvar_init(&handoff_cv);
  current = &first;
  first.state = PROC_STATE_RUNNING;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&handoff_mutex));
  restore_hook = spurious_wake;
  kcondvar_wait(&handoff_cv, &handoff_mutex);
  TEST_ASSERT_NULL(handoff_cv.waiters_head);
  TEST_ASSERT_NULL(handoff_cv.waiters_tail);
  TEST_ASSERT_EQUAL_PTR(&first, handoff_mutex.owner);
  kcondvar_signal(&handoff_cv);
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  kmutex_unlock(&handoff_mutex);
}

static buffer_head_t* oom_buffer;

static bool unexpected_backend_read(block_device_t* device, uint64_t lba, void* data, size_t count) {
  (void)device;
  (void)lba;
  (void)data;
  (void)count;
  TEST_FAIL_MESSAGE("The existing cache reservation must be reused");
  return false;
}

static void release_buffer_under_memory_pressure(void) {
  TEST_ASSERT_NULL(bcache_lock.owner);
  current = &second;
  brelse(oom_buffer);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  current = &first;
  first.state = PROC_STATE_RUNNING;
}

void test_cache_wait_progresses_without_heap_or_stale_waiters(void) {
  const block_device_ops_t ops = {.read_blocks = unexpected_backend_read};
  block_device_t device = {.block_size = 512, .ops = &ops};
  block_cache_initialize();
  current = &second;
  oom_buffer = bget(&device, 1);
  TEST_ASSERT_NOT_NULL(oom_buffer);
  memset(oom_buffer->data, 0x77, 512);
  current = &first;
  first.state = PROC_STATE_RUNNING;
  fail_allocations = true;
  restore_hook = release_buffer_under_memory_pressure;
  buffer_head_t* read = bread(&device, 1);
  TEST_ASSERT_EQUAL_PTR(oom_buffer, read);
  TEST_ASSERT_EQUAL_HEX8(0x77, read->data[511]);
  TEST_ASSERT_NULL(restore_hook);
  TEST_ASSERT_NULL(bcache_cv.waiters_head);
  TEST_ASSERT_NULL(bcache_cv.waiters_tail);
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  brelse(read);
  block_cache_shutdown();
}

static kmutex_t contended_mutex;

static void unlock_at_mutex_handoff(void) {
  TEST_ASSERT_EQUAL_INT(PROC_STATE_WAITING, first.state);
  TEST_ASSERT_FALSE(spinlock_is_locked(&contended_mutex.lock));
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&contended_mutex));
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  current = &first;
  first.state = PROC_STATE_RUNNING;
}

void test_mutex_contention_parks_only_after_releasing_internal_lock(void) {
  kmutex_init(&contended_mutex);
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&contended_mutex));
  current = &first;
  first.state = PROC_STATE_RUNNING;
  restore_hook = unlock_at_mutex_handoff;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&contended_mutex));
  TEST_ASSERT_NULL(restore_hook);
  TEST_ASSERT_EQUAL_PTR(&first, contended_mutex.owner);
  TEST_ASSERT_NULL(contended_mutex.waiters_head);
  TEST_ASSERT_TRUE(irq_enabled);
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&contended_mutex));
}

void test_mutex_unlock_schedules_waiter_once_and_allows_acquisition(void) {
  kmutex_t mutex;
  kmutex_init(&mutex);
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&mutex));
  first.state = PROC_STATE_WAITING;
  kmutex_wait_node_t node = {.proc = &first};
  enqueue(&mutex, &node);
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&mutex));
  proc_mark_ready(&first); // A repeated wake must not duplicate queue links.
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  TEST_ASSERT_NULL(ready_queue_pop_highest());
  current = &first;
  first.state = PROC_STATE_RUNNING;
  TEST_ASSERT_EQUAL_INT(1, node.result);
  TEST_ASSERT_EQUAL_PTR(&first, mutex.owner);
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&mutex));
  TEST_ASSERT_NULL(mutex.waiters_head);
}

void test_mutex_unlock_does_not_revive_terminated_waiter(void) {
  kmutex_t mutex;
  kmutex_init(&mutex);
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&mutex));
  first.state = PROC_STATE_TERMINATED;
  kmutex_wait_node_t node = {.proc = &first};
  enqueue(&mutex, &node);
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&mutex));
  TEST_ASSERT_EQUAL_INT(PROC_STATE_TERMINATED, first.state);
  TEST_ASSERT_NULL(ready_queue_pop_highest());
}

void test_legacy_kill_preserves_status_after_blocked_syscall_unwinds(void) {
  first.pid=42; first.state=PROC_STATE_WAITING; first.syscall_gs_active=true; first.syscall_defer_signals=true;
  procs[1]=&first;
  TEST_ASSERT_EQUAL_INT(0,proc_kill_pid(42,7<<8));
  TEST_ASSERT_EQUAL_PTR(&first,signaled_process); TEST_ASSERT_EQUAL_INT(SIGKILL,signaled_number);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_WAITING,first.state); TEST_ASSERT_TRUE(first.exit_pending);
  current=&first; proc_exit_signal(SIGKILL);
  TEST_ASSERT_EQUAL_INT(PROC_STATE_ZOMBIE,first.state); TEST_ASSERT_FALSE(first.exit_pending);
  TEST_ASSERT_EQUAL_INT(7<<8,first.exit_code);
  current=&kernel_process_info;
}

void test_task_table_full_preserves_registered_tasks(void) {
  for(unsigned i = 1; i < PROC_MAX; i++) { procs[i] = &first; }
  TEST_ASSERT_FALSE(proc_table_insert(&second));
  for(unsigned i = 1; i < PROC_MAX; i++) { TEST_ASSERT_EQUAL_PTR(&first, procs[i]); }
  procs[3] = NULL;
  TEST_ASSERT_TRUE(proc_table_insert(&second));
  TEST_ASSERT_EQUAL_PTR(&second, procs[3]);
}

void test_thread_lookup_is_scoped_to_the_callers_process(void) {
  first.pid = first.tid = 5;
  second.pid = 5;
  second.tid = 8;
  second.group_leader = &first;
  procs[1] = &first;
  procs[2] = &second;
  TEST_ASSERT_NULL(proc_thread_lookup(8));
  current = &second;
  TEST_ASSERT_EQUAL_PTR(&second, proc_thread_lookup(8));
  TEST_ASSERT_EQUAL_PTR(&first, proc_thread_lookup(5));
  TEST_ASSERT_NULL(proc_find_by_pid(8));
}

static void test_uncontended_mutex_only_samples_hold_time_when_requested(void) {
  kmutex_t m;
  kmutex_init(&m);
  current = &first;
  unsigned before = clock_reads;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&m));
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&m));
  TEST_ASSERT_EQUAL_UINT(before, clock_reads);
  kmutex_profile_hold_time(&m);
  TEST_ASSERT_TRUE(kmutex_trylock(&m));
  test_us += 37;
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&m));
  kmutex_stats_t stats;
  TEST_ASSERT_EQUAL_INT(0, kmutex_get_stats(&m,&stats));
  TEST_ASSERT_EQUAL_UINT64(37, stats.total_hold_us);
  TEST_ASSERT_EQUAL_UINT64(37, stats.max_hold_us);
  TEST_ASSERT_EQUAL_UINT64(2, stats.acquisitions);
}

static void test_mutex_handoff_prefers_effective_priority_then_fifo(void) {
  kmutex_t mutex;
  kmutex_init(&mutex);
  proc_info_t tasks[3] = {0};
  kmutex_wait_node_t waiters[3] = {0};
  current = &first;
  procs[1] = current;
  proc_set_priority(current, PROC_PRIO_LOW);
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&mutex));
  for(unsigned i = 0; i < 3; ++i) {
    procs[i + 2] = &tasks[i];
    proc_set_priority(&tasks[i], i ? PROC_PRIO_HIGH : PROC_PRIO_NORMAL);
    tasks[i].state = PROC_STATE_WAITING;
    waiters[i].proc = &tasks[i];
    enqueue(&mutex, &waiters[i]);
  }
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_HIGH, current->priority);
  const unsigned expected[] = {1, 2, 0};
  for(unsigned i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&mutex));
    TEST_ASSERT_EQUAL_UINT(current->base_priority, current->priority);
    TEST_ASSERT_EQUAL_PTR(&tasks[expected[i]], mutex.owner);
    current = ready_queue_pop_highest();
    TEST_ASSERT_EQUAL_PTR(mutex.owner, current);
    current->state = PROC_STATE_RUNNING;
  }
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&mutex));
  TEST_ASSERT_NULL(mutex.owner);
}

static void test_equal_priority_mutex_edge_propagates_later_boost(void) {
  proc_info_t high = {0};
  procs[1] = &first;
  procs[2] = &second;
  procs[3] = &high;
  proc_set_priority(&first, PROC_PRIO_NORMAL);
  proc_set_priority(&second, PROC_PRIO_NORMAL);
  proc_set_priority(&high, PROC_PRIO_HIGH);
  kmutex_t outer = {.owner = &first}, inner = {.owner = &second};
  kmutex_wait_node_t middle_wait = {.proc = &second}, high_wait = {.proc = &high};
  enqueue(&outer, &middle_wait);
  enqueue(&inner, &high_wait);
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_HIGH, first.priority);
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_HIGH, second.priority);

  high.sleep_until = 2000;
  scheduler_sleep_enqueue(&high);
  scheduler_wake_sleepers(2000);
  TEST_ASSERT_NULL(high.wait_owner);
  TEST_ASSERT_EQUAL_PTR(&first, second.wait_owner);
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_NORMAL, first.priority);
  TEST_ASSERT_EQUAL_UINT(PROC_PRIO_NORMAL, second.priority);
}

static void expire_mutex(void) {
  TEST_ASSERT_EQUAL_UINT64(2000, programmed_delay);
  test_us += 2000;
  scheduler_wake_sleepers(unix_time_us());
  TEST_ASSERT_NULL(first.wait_owner);
  TEST_ASSERT_FALSE(first.donate_priority);
  TEST_ASSERT_TRUE(scheduler_actions & SCHED_ACTION_FORCE);
  TEST_ASSERT_EQUAL_PTR(&first, ready_queue_pop_highest());
  first.state = PROC_STATE_RUNNING;
}

static void test_mutex_deadline_recursion_and_signal_cleanup(void) {
  kmutex_t m;
  kmutex_init_recursive(&m);
  kmutex_profile_hold_time(&m);
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&m));
  TEST_ASSERT_EQUAL_INT(0, kmutex_lock(&m));
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&m));
  current = &first;
  irq_enabled = false;
  restore_hook = expire_mutex;
  TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, kmutex_lock_timeout(&m, 2));
  TEST_ASSERT_FALSE(irq_enabled);
  first.signal_pending = 1;
  TEST_ASSERT_EQUAL_INT(-EINTR, kmutex_lock_interruptible(&m));
  TEST_ASSERT_NULL(first.wait_owner);
  TEST_ASSERT_NULL(m.waiters_head);
  TEST_ASSERT_EQUAL_INT(-EPERM, kmutex_unlock(&m));
  current = &second;
  TEST_ASSERT_EQUAL_INT(0, kmutex_unlock(&m));
  kmutex_stats_t stats;
  TEST_ASSERT_EQUAL_INT(0, kmutex_get_stats(&m,&stats));
  TEST_ASSERT_EQUAL_UINT(1, stats.timeouts);
  TEST_ASSERT_EQUAL_UINT(1, stats.interruptions);
  TEST_ASSERT_EQUAL_UINT(2000, stats.max_hold_us);
}

static unsigned destroyed_tls;
static void destroy_tls(void* value) { destroyed_tls += *(unsigned*)value; }

static void test_kernel_tls_isolation_generation_and_cleanup(void) {
  unsigned one = 1, two = 2;
  ktls_key_t key, replacement;
  TEST_ASSERT_EQUAL_INT(0, ktls_alloc(&key, destroy_tls));
  current = &first;
  TEST_ASSERT_EQUAL_INT(0, ktls_set(key,&one));
  current = &second;
  TEST_ASSERT_NULL(ktls_get(key));
  TEST_ASSERT_EQUAL_INT(0, ktls_set(key,&two));
  TEST_ASSERT_EQUAL_INT(-EBUSY, ktls_free(key));
  ktls_cleanup(&first);
  TEST_ASSERT_EQUAL_PTR(&two, ktls_get(key));
  ktls_cleanup(&second);
  ktls_cleanup(&first);
  TEST_ASSERT_EQUAL_UINT(3,destroyed_tls);
  TEST_ASSERT_EQUAL_INT(0, ktls_free(key));
  TEST_ASSERT_EQUAL_INT(0, ktls_alloc(&replacement,NULL));
  TEST_ASSERT_NOT_EQUAL(key,replacement);
  TEST_ASSERT_EQUAL_INT(-EINVAL, ktls_free(key));
  TEST_ASSERT_EQUAL_INT(0, ktls_free(replacement));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_kernel_tls_isolation_generation_and_cleanup);
  RUN_TEST(test_mutex_handoff_prefers_effective_priority_then_fifo);
  RUN_TEST(test_uncontended_mutex_only_samples_hold_time_when_requested);
  RUN_TEST(test_mutex_deadline_recursion_and_signal_cleanup);
  RUN_TEST(test_equal_priority_mutex_edge_propagates_later_boost);
  RUN_TEST(test_transitive_priority_donation_restores_ready_queue);
  RUN_TEST(test_task_table_full_preserves_registered_tasks);
  RUN_TEST(test_thread_lookup_is_scoped_to_the_callers_process);
  RUN_TEST(test_cache_wait_progresses_without_heap_or_stale_waiters);
  RUN_TEST(test_mutex_contention_parks_only_after_releasing_internal_lock);
  RUN_TEST(test_semaphore_wait_progresses_when_heap_allocation_fails);
  RUN_TEST(test_condition_wait_preserves_mutex_contract_without_heap);
  RUN_TEST(test_spurious_wakeup_unlinks_stack_waiter);
  RUN_TEST(test_condvar_signal_at_first_preemption_after_unlock);
  RUN_TEST(test_condvar_broadcast_at_first_preemption_after_unlock);
  RUN_TEST(test_mutex_unlock_schedules_waiter_once_and_allows_acquisition);
  RUN_TEST(test_mutex_unlock_does_not_revive_terminated_waiter);
  RUN_TEST(test_legacy_kill_preserves_status_after_blocked_syscall_unwinds);
  RUN_TEST(test_suspended_syscall_defers_user_signals_until_unwound);
  RUN_TEST(test_condvar_broadcast_enqueues_all_waiters_once);
  RUN_TEST(test_initial_switch_frame_matches_assembly_and_c_stack_alignment);
  RUN_TEST(test_switch_to_same_process_preserves_kernel_interrupt_and_user_frame);
  RUN_TEST(test_resumed_switch_returns_its_callers_frame_without_repairing_saved_registers);
  RUN_TEST(test_execute_restores_enabled_interrupts);
  RUN_TEST(test_execute_preserves_disabled_interrupts);
  RUN_TEST(test_wakeup_removes_sleeping_task_and_does_not_enqueue_twice);
  RUN_TEST(test_terminated_task_is_not_woken);
  RUN_TEST(test_waitpid_releases_files_mappings_and_framebuffer);
  RUN_TEST(test_init_adopts_live_and_zombie_children_before_parent_is_reaped);
  RUN_TEST(test_cleanup_preserves_shared_files_and_kernel_page_table);
  RUN_TEST(test_cleanup_unlinks_ready_and_sleeping_processes);
  RUN_TEST(test_switch_keeps_active_stack_and_address_space_until_switched);
  RUN_TEST(test_repeated_reaping_does_not_accumulate_resources);
  return UNITY_END();
}

#ifndef MENIOS_TEST_REAL_POLL
void poll_file_notify(file_t* file, short events) { (void)file; (void)events; }
void poll_file_final(file_t* file) { (void)file; }
void poll_fd_closed(proc_info_p group, int fd, file_t* file) { (void)group; (void)fd; (void)file; }
#endif
