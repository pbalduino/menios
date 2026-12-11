#include <errno.h>
#include <kernel/futex.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/pmm.h>
#include <kernel/shm.h>
#include <kernel/tsc.h>
#include <menios/futex.h>

struct futex_key {
  proc_info_p process;
  int shmid;
  uintptr_t offset;
};

struct futex_wait {
  struct futex_key key;
  bool woken;
};

struct futex_owned {
  struct futex_owned* next;
  struct futex_key key;
  uintptr_t address;
  unsigned flags;
  shm_region_t* region;
};

static struct futex_key key_for(proc_info_p task, uintptr_t address, bool private) {
  proc_info_p group = proc_group(task);
  if(!private) {
    for(size_t i = 0; i < group->shm_attachment_count; ++i) {
      proc_shm_attachment_t* a = &group->shm_attachments[i];
      if(address >= a->base && address - a->base < a->length) {
        return (struct futex_key){NULL, a->shmid, address - a->base};
      }
    }
  }
  return (struct futex_key){group, 0, address};
}

static bool same(struct futex_key a, struct futex_key b) {
  return a.process == b.process && a.shmid == b.shmid && a.offset == b.offset;
}

static unsigned notify(struct futex_key key, unsigned count, struct futex_key* move, unsigned limit) {
  unsigned woke = 0, moved = 0;
  for(size_t i = 0; i < PROC_MAX; ++i) {
    proc_info_p t = procs[i];
    struct futex_wait* wait = t ? t->futex_wait : NULL;
    // A timeout, signal or cancellation can dequeue a task before its
    // suspended syscall has cleared the stack-backed registration.
    if(!wait || wait->woken || !same(wait->key, key) ||
       (t->state != PROC_STATE_SLEEPING && t->state != PROC_STATE_WAITING)) { continue; }
    if(woke < count) {
      wait->woken = true;
      t->wait_owner = NULL;
      proc_mark_ready(t);
      ++woke;
    } else if(move && moved < limit && !t->wait_owner) {
      wait->key = *move;
      ++moved;
    }
  }
  return woke + moved;
}

static struct futex_owned** owned_link(proc_info_p t, struct futex_key key) {
  struct futex_owned** link = &t->owned_futexes;
  while(*link && !same((*link)->key, key)) { link = &(*link)->next; }
  return link;
}

static long acquire(struct futex_key key, uintptr_t addr, unsigned word, unsigned flags) {
  if(flags & ~(MENIOS_FUTEX_INHERIT | MENIOS_FUTEX_ROBUST)) { return -EINVAL; }
  if(word == MENIOS_FUTEX_UNRECOVERABLE) { return -ENOTRECOVERABLE; }
  if(word && word != MENIOS_FUTEX_OWNER_DIED) { return -EBUSY; }
  if(*owned_link(current, key)) { return -EBUSY; }
  struct futex_owned* record = kmalloc(sizeof(*record));
  if(!record) { return -ENOMEM; }
  if(!proc_user_copy_out(current, addr, &current->tid, sizeof(word))) { kfree(record); return -EFAULT; }
  *record = (struct futex_owned){.next = current->owned_futexes, .key = key, .address = addr, .flags = flags};
  if(!key.process && (flags & MENIOS_FUTEX_ROBUST)) {
    proc_info_p group = proc_group(current);
    for(unsigned i = 0; i < group->shm_attachment_count; ++i) {
      if(group->shm_attachments[i].shmid == key.shmid) {
        record->region = group->shm_attachments[i].region;
        shm_region_ref(record->region);
        break;
      }
    }
  }
  current->owned_futexes = record;
  return word == MENIOS_FUTEX_OWNER_DIED ? -EOWNERDEAD : 0;
}

void futex_release_owned(proc_info_p task) {
  uint64_t flags = interrupts_save_disable();
  while(task->owned_futexes) {
    struct futex_owned* r = task->owned_futexes;
    task->owned_futexes = r->next;
    unsigned word;
    if(r->region) {
      // An owner can detach its segment before it terminates.
      phys_addr_t page = shm_region_page(r->region, r->key.offset / PAGE_SIZE);
      unsigned* shared = (unsigned*)(physical_to_virtual(page) + r->key.offset % PAGE_SIZE);
      if(*shared == task->tid) { *shared = MENIOS_FUTEX_OWNER_DIED; }
      shm_region_unref(r->region);
    } else if((r->flags & MENIOS_FUTEX_ROBUST) &&
       same(r->key, key_for(task, r->address, r->key.process != NULL)) &&
       proc_user_copy_in(task, &word, r->address, sizeof(word)) && word == task->tid) {
      word = MENIOS_FUTEX_OWNER_DIED;
      proc_user_copy_out(task, r->address, &word, sizeof(word));
    }
    notify(r->key, ~0u, NULL, 0);
    kfree(r);
  }
  // Includes interrupted waits and process teardown.
  for(unsigned i = 0; i < PROC_MAX; ++i) {
    if(procs[i] && procs[i]->wait_owner == task) { procs[i]->wait_owner = NULL; }
  }
  proc_update_donations();
  interrupts_restore(flags);
}

static long wait_word(struct futex_key key, uint64_t duration, proc_info_p owner, bool inherit,
                      syscall_frame_t* frame) {
  if(!duration) { return -ETIMEDOUT; }
  if(proc_wait_cycle(current, owner)) { return -EDEADLK; }
  if(proc_signal_has_unblocked(current) || proc_cancel_requested(current)) { return -EINTR; }
  struct futex_wait wait = {.key = key};
  current->futex_wait = &wait;
  current->wait_owner = owner;
  current->donate_priority = inherit;
  if(inherit) { proc_update_donations(); }
  current->waiting_address = frame->rdi;
  current->wait_started_ns = ns_from_boot();
  ++current->wait_count;
  uint64_t now = unix_time_us();
  if(duration >= UINT64_MAX - now) { proc_request_block(); }
  else { proc_request_sleep(duration); }
  proc_switch((cpu_state_p)frame);
  uint64_t elapsed = (uint64_t)ns_from_boot() - current->wait_started_ns;
  current->wait_ns += elapsed;
  struct menios_lock_sample* samples = proc_group(current)->lock_samples;
  // Reserve the last slot for overflow so totals still cover every wait.
  unsigned index = 0;
  while(index < MENIOS_THREAD_LOCK_SAMPLES - 1 && samples[index].address &&
        samples[index].address != current->waiting_address) { ++index; }
  struct menios_lock_sample* sample = &samples[index];
  sample->address = index == MENIOS_THREAD_LOCK_SAMPLES - 1 ? UINTPTR_MAX : current->waiting_address;
  ++sample->waits;
  sample->total_ns += elapsed;
  if(elapsed > sample->max_ns) { sample->max_ns = elapsed; }
  current->waiting_address = 0;
  current->futex_wait = NULL;
  current->wait_owner = NULL;
  current->donate_priority = false;
  if(inherit) { proc_update_donations(); }
  if(wait.woken) { return 0; }
  return unix_time_us() - now >= duration ? -ETIMEDOUT : -EINTR;
}

static long dispatch(syscall_frame_t* f) {
  uintptr_t addr = f->rdi;
  bool private = f->rsi & MENIOS_FUTEX_PRIVATE;
  unsigned op = f->rsi & ~MENIOS_FUTEX_PRIVATE;
  unsigned word, value = f->rdx;
  if(addr & 3) { return -EINVAL; }
  if(!proc_user_copy_in(current, &word, addr, sizeof(word))) { return -EFAULT; }
  struct futex_key key = key_for(current, addr, private);
  switch(op) {
    case MENIOS_FUTEX_WAIT:
    case MENIOS_FUTEX_WAIT_CANCEL:
    case MENIOS_FUTEX_WAIT_OWNER: {
      if(op == MENIOS_FUTEX_WAIT_CANCEL) { current->cancel_point = true; }
      if(word != value) { return -EAGAIN; }
      proc_info_p owner = NULL;
      bool inherit = false;
      if(op == MENIOS_FUTEX_WAIT_OWNER) {
        for(unsigned i = 0; i < PROC_MAX; ++i) {
          proc_info_p t = procs[i];
          if(!t || t->tid != word || t->thread_finished) { continue; }
          struct futex_owned* r = *owned_link(t, key);
          if(r) { owner = t; inherit = r->flags & MENIOS_FUTEX_INHERIT; }
          else if(key.process == proc_group(t)) { owner = t; }
          break;
        }
      }
      return wait_word(key, f->r10, owner, inherit, f);
    }
    case MENIOS_FUTEX_WAKE: return notify(key, value, NULL, 0);
    case MENIOS_FUTEX_REQUEUE:
    case MENIOS_FUTEX_CMP_REQUEUE: {
      unsigned dest_word;
      if(f->r8 & 3) { return -EINVAL; }
      if(!proc_user_copy_in(current, &dest_word, f->r8, sizeof(dest_word))) { return -EFAULT; }
      struct futex_key dest = key_for(current, f->r8, private);
      if(same(dest, key)) { return -EINVAL; }
      if(op == MENIOS_FUTEX_CMP_REQUEUE && word != (unsigned)f->r9) { return -EAGAIN; }
      return notify(key, value, &dest, f->r10);
    }
    case MENIOS_FUTEX_TRY_ACQUIRE: return acquire(key, addr, word, value);
    case MENIOS_FUTEX_RELEASE: {
      struct futex_owned** link = owned_link(current, key);
      if(!*link || word != current->tid) { return -EPERM; }
      if(value && value != MENIOS_FUTEX_UNRECOVERABLE) { return -EINVAL; }
      if(!proc_user_copy_out(current, addr, &value, sizeof(value))) { return -EFAULT; }
      struct futex_owned* r = *link;
      *link = r->next;
      if(r->region) { shm_region_unref(r->region); }
      kfree(r);
      notify(key, ~0u, NULL, 0);
      proc_update_donations();
      return 0;
    }
    default: return -ENOSYS;
  }
}

uint64_t futex_syscall(syscall_frame_t* frame) {
  if(!current || !current->user_mode) { return -EPERM; }
  // Comparison, queue registration and the scheduler handoff are atomic on the boot CPU.
  uint64_t flags = interrupts_save_disable();
  long rc = dispatch(frame);
  interrupts_restore(flags);
  return rc;
}
