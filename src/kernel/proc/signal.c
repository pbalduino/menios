#include <kernel/signal.h>
#include <kernel/proc.h>
#include <kernel/serial.h>

#include <menios/signal_frame.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <stddef.h>

_Static_assert(sizeof(menios_signal_context_t) == sizeof(cpu_state_t),
               "signal context size mismatch");
_Static_assert(offsetof(menios_signal_context_t, rip) == offsetof(cpu_state_t, rip),
               "rip offset mismatch");
_Static_assert(offsetof(menios_signal_context_t, rsp) == offsetof(cpu_state_t, rsp),
               "rsp offset mismatch");
_Static_assert(offsetof(menios_signal_context_t, cs) == offsetof(cpu_state_t, cs),
               "cs offset mismatch");
_Static_assert(offsetof(menios_signal_context_t, ss) == offsetof(cpu_state_t, ss),
               "ss offset mismatch");

enum { AMD64_RED_ZONE_SIZE = 128, AMD64_STACK_ALIGNMENT = 16 };

typedef struct {
  uint64_t restorer;
  menios_signal_frame_t saved;
  siginfo_t info;
} signal_stack_frame_t;

// After the handler returns, the restorer takes the saved frame from RSP.
_Static_assert(offsetof(signal_stack_frame_t, saved) == sizeof(uint64_t),
               "saved frame must follow the handler return address");

static inline uint32_t unblockable_mask(void) {
  return sigbit(SIGKILL) | sigbit(SIGSTOP);
}

static inline void proc_signal_fill_siginfo(siginfo_t* info,
                                            int signo,
                                            proc_info_p proc) {
  if(info == NULL) {
    return;
  }
  memset(info, 0, sizeof(*info));
  info->si_signo = signo;
  info->si_errno = 0;
  info->si_code = 0;
  info->si_value.sival_ptr = NULL;
  info->si_addr = NULL;
  info->si_pid = proc ? (pid_t)proc->pid : 0;
  info->si_uid = 0;
}

int proc_signal_take_pending(proc_info_p proc,
                             uint32_t mask,
                             siginfo_t* info) {
  if(proc == NULL) {
    return -EINVAL;
  }

  mask &= SIGNAL_ALLOWED_MASK;
  mask &= ~unblockable_mask();

  if(mask == 0) {
    return 0;
  }

  for(int signo = 1; signo < SIG_MAX; signo++) {
    uint32_t bit = sigbit(signo);
    if((mask & bit) == 0) {
      continue;
    }
    if((proc->signal_pending & bit) == 0) {
      continue;
    }
    proc->signal_pending &= ~bit;
    proc_signal_fill_siginfo(info, signo, proc);
    return signo;
  }

  return 0;
}

void proc_signal_state_initialize(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  proc->signal_pending = 0;
  proc->signal_blocked = 0;
  proc->stopped = false;
  proc->stop_status_pending = false;
  proc->stop_status = 0;
  proc->continue_status = 0;
  proc->continued_pending = false;
  proc->signal_wait_active = false;
  proc->signal_wait_consume = false;
  proc->signal_wait_capture_info = false;
  proc->signal_wait_result_ready = false;
  proc->signal_wait_mask = 0;
  memset(&proc->signal_wait_info, 0, sizeof(proc->signal_wait_info));
  proc->signal_wait_result = 0;
  proc->masked_wait_interrupted = false;
  proc->signal_sigsuspend_active = false;
  proc->signal_sigsuspend_oldmask = 0;
  for(int signo = 0; signo < SIG_MAX; signo++) {
    proc->signal_actions[signo].sa_handler = SIG_DFL;
    proc->signal_actions[signo].sa_mask = 0;
    proc->signal_actions[signo].sa_flags = 0;
    proc->signal_actions[signo].sa_restorer = NULL;
  }
}

void proc_signal_state_copy(proc_info_p dst, proc_info_p src) {
  if(dst == NULL || src == NULL) {
    return;
  }

  dst->signal_pending = 0;
  dst->signal_blocked = src->signal_blocked & ~unblockable_mask();
  memcpy(dst->signal_actions, src->signal_actions, sizeof(dst->signal_actions));
  dst->stopped = false;
  dst->stop_status_pending = false;
  dst->stop_status = 0;
  dst->continue_status = 0;
  dst->continued_pending = false;
  dst->signal_wait_active = false;
  dst->signal_wait_consume = false;
  dst->signal_wait_capture_info = false;
  dst->signal_wait_result_ready = false;
  dst->signal_wait_mask = 0;
  memset(&dst->signal_wait_info, 0, sizeof(dst->signal_wait_info));
  dst->signal_wait_result = 0;
  dst->signal_sigsuspend_active = false;
  dst->signal_sigsuspend_oldmask = 0;
}

void proc_signal_reset_on_exec(proc_info_p proc) {
  if(proc == NULL) {
    return;
  }

  for(int signo = 0; signo < SIG_MAX; signo++) {
    struct sigaction* action = &proc_group(proc)->signal_actions[signo];
    sighandler_t handler = action->sa_handler == SIG_IGN ? SIG_IGN : SIG_DFL;
    memset(action, 0, sizeof(*action));
    action->sa_handler = handler;
  }
}

void proc_signal_set_blocked(proc_info_p proc, uint32_t mask) {
  if(proc == NULL) {
    return;
  }
  proc->signal_blocked = (mask & SIGNAL_ALLOWED_MASK) & ~unblockable_mask();
}

void proc_signal_enqueue(proc_info_p proc, int signo) {
  if(proc == NULL) {
    return;
  }
  uint32_t bit = sigbit(signo);
  if(bit == 0) {
    return;
  }
  proc->signal_pending |= bit;
}

bool proc_signal_pending(proc_info_p proc) {
  if(proc == NULL) {
    return false;
  }
  return proc->signal_pending != 0;
}

int proc_signal_dequeue(proc_info_p proc) {
  if(proc == NULL) {
    return -1;
  }

  for(int signo = 1; signo < SIG_MAX; signo++) {
    uint32_t bit = sigbit(signo);
    if((proc->signal_pending & bit) == 0) {
      continue;
    }
    if(proc->signal_blocked & bit) {
      continue;
    }
    proc->signal_pending &= ~bit;
    return signo;
  }

  return -1;
}

bool proc_signal_has_unblocked(proc_info_p proc) {
  if(proc && proc->exit_for_exec) { return true; }
  if(proc_cancel_requested(proc)) { return true; }
  if(proc == NULL) {
    return false;
  }

  for(int signo = 1; signo < SIG_MAX; signo++) {
    uint32_t bit = sigbit(signo);
    if((proc->signal_pending & bit) == 0) {
      continue;
    }
    if((proc->signal_blocked & bit) != 0) {
      continue;
    }
    return true;
  }

  return false;
}

int proc_signal_configure_action(proc_info_p proc,
                                 int signo,
                                 const struct sigaction* new_action,
                                 struct sigaction* old_action) {
  if(proc == NULL) {
    return -EINVAL;
  }

  uint32_t bit = sigbit(signo);
  if(bit == 0) {
    return -EINVAL;
  }

  struct sigaction* slot = &proc_group(proc)->signal_actions[signo];

  if(old_action != NULL) {
    *old_action = *slot;
  }

  if(new_action != NULL) {
    if(signo == SIGKILL || signo == SIGSTOP) {
      return -EINVAL;
    }

    struct sigaction prepared = *new_action;
    prepared.sa_mask &= SIGNAL_ALLOWED_MASK;
    slot->sa_handler = prepared.sa_handler;
    slot->sa_mask = prepared.sa_mask;
    slot->sa_flags = prepared.sa_flags;
    slot->sa_restorer = prepared.sa_restorer;
  }

  return 0;
}

int proc_signal_modify_mask(proc_info_p proc,
                            int how,
                            uint32_t mask,
                            uint32_t* old_mask) {
  if(proc == NULL) {
    return -EINVAL;
  }

  if(old_mask != NULL) {
    *old_mask = proc->signal_blocked;
  }

  mask &= SIGNAL_ALLOWED_MASK;

  switch(how) {
    case SIG_BLOCK:
      proc->signal_blocked |= mask;
      break;
    case SIG_UNBLOCK:
      proc->signal_blocked &= ~mask;
      break;
    case SIG_SETMASK:
      proc->signal_blocked = mask;
      break;
    default:
      return -EINVAL;
  }

  proc->signal_blocked &= ~unblockable_mask();

  return 0;
}

int proc_signal_send(proc_info_p proc, int signo) {
  if(proc == NULL) {
    return -ESRCH;
  }

  uint32_t bit = sigbit(signo);
  if(bit == 0) {
    return -EINVAL;
  }

  // A stopped process cannot run pending handlers. Continue it when the signal
  // is generated, even when SIGCONT is blocked or ignored.
  if(signo == SIGCONT) {
    proc->signal_pending &= ~(sigbit(SIGSTOP) | sigbit(SIGTSTP));
    if(proc->state == PROC_STATE_STOPPED) {
      proc_mark_continued(proc);
    }
  } else if(signo == SIGSTOP || signo == SIGTSTP) {
    proc->signal_pending &= ~sigbit(SIGCONT);
  }

  if(signo == SIGKILL && proc->state == PROC_STATE_STOPPED) {
    proc->stopped = false;
    proc_mark_ready(proc);
  }
  if((bit & unblockable_mask()) != 0) {
    proc_signal_enqueue(proc, signo);
    if((proc->signal_blocked & bit) == 0) {
      if(proc->state == PROC_STATE_SLEEPING || proc->state == PROC_STATE_WAITING) {
        proc_mark_ready(proc);
      }
    }
    return 0;
  }

  if(proc->signal_wait_active &&
     (proc->signal_wait_mask & bit) != 0) {
    proc->signal_wait_active = false;
    proc->signal_wait_result_ready = true;
    proc->signal_wait_result = signo;
    if(proc->signal_wait_capture_info) {
      proc_signal_fill_siginfo(&proc->signal_wait_info, signo, proc);
    }
    if(!proc->signal_wait_consume) {
      proc_signal_enqueue(proc, signo);
    }
    if(proc->state == PROC_STATE_SLEEPING || proc->state == PROC_STATE_WAITING) {
      proc_mark_ready(proc);
    }
    return 0;
  }

  proc_signal_enqueue(proc, signo);
  if((proc->signal_blocked & bit) == 0) {
    if(proc->state == PROC_STATE_SLEEPING || proc->state == PROC_STATE_WAITING) {
      proc_mark_ready(proc);
    }
  }
  return 0;
}

proc_signal_delivery_t proc_signal_handle_pending(proc_info_p proc,
                                                  struct cpu_state_t* frame) {
  if(proc == NULL || frame == NULL) {
    return PROC_SIGNAL_DELIVERY_NONE;
  }

  if(!proc->user_mode || proc == &kernel_process_info || proc->thread_finished) {
    return PROC_SIGNAL_DELIVERY_NONE;
  }

  if(proc->exit_for_exec) {
    proc_thread_exit(0);
    return PROC_SIGNAL_DELIVERY_TERMINATED;
  }
  // A newly created worker installs its thread pointer before running user handlers.
  if(proc->group_leader && !proc->thread_context && !(proc->signal_pending & sigbit(SIGKILL))) {
    return PROC_SIGNAL_DELIVERY_NONE;
  }
  if(!proc_signal_pending(proc)) {
    return PROC_SIGNAL_DELIVERY_NONE;
  }

  while(true) {
    int signo = proc_signal_dequeue(proc);
    if(signo <= 0) {
      return PROC_SIGNAL_DELIVERY_NONE;
    }

    struct sigaction action = proc_group(proc)->signal_actions[signo];
    if(action.sa_handler == SIG_IGN) {
      if(signo == SIGSTOP) {
        proc_mark_stopped(proc, signo);
        return PROC_SIGNAL_DELIVERY_STOPPED;
      }
      continue;
    }

    if(action.sa_handler == SIG_DFL || action.sa_handler == SIG_ERR) {
      if(signo == SIGSTOP || signo == SIGTSTP) {
        proc_mark_stopped(proc, signo);
        return PROC_SIGNAL_DELIVERY_STOPPED;
      }

      if(signo == SIGCONT) {
        if(proc->state == PROC_STATE_STOPPED) {
          proc_mark_continued(proc);
        }
        return PROC_SIGNAL_DELIVERY_HANDLED;
      }

      proc_exit_signal(signo);
      return PROC_SIGNAL_DELIVERY_TERMINATED;
    }

    if(action.sa_restorer == NULL) {
      proc_exit_signal(signo);
      return PROC_SIGNAL_DELIVERY_TERMINATED;
    }

    bool use_siginfo = (action.sa_flags & SA_SIGINFO) != 0;

    signal_stack_frame_t delivery;
    memset(&delivery, 0, sizeof(delivery));
    delivery.restorer = (uint64_t)action.sa_restorer;
    memcpy(&delivery.saved.context, frame, sizeof(delivery.saved.context));
    if(!proc->preserve_wait_result) { delivery.saved.context.rax = (uint64_t)(-EINTR); }
    delivery.saved.signal_mask = proc->masked_wait_interrupted ? proc->masked_wait_oldmask : proc->signal_blocked;
    delivery.saved.signo = signo;

    size_t delivery_size = offsetof(signal_stack_frame_t, info);
    if(use_siginfo) {
      delivery.info.si_signo = signo;
      delivery.info.si_pid = proc->pid;
      delivery_size = sizeof(delivery);
    }
    size_t payload_size = delivery_size - sizeof(delivery.restorer);
    if(frame->rsp < AMD64_RED_ZONE_SIZE + payload_size + AMD64_STACK_ALIGNMENT) {
      proc_exit_signal(signo);
      return PROC_SIGNAL_DELIVERY_TERMINATED;
    }
    virt_addr_t frame_base = (frame->rsp - AMD64_RED_ZONE_SIZE - payload_size) &
                             ~(virt_addr_t)(AMD64_STACK_ALIGNMENT - 1);
    virt_addr_t restorer_slot = frame_base - sizeof(delivery.restorer);
    if(!proc_user_copy_out(proc, restorer_slot, &delivery, delivery_size)) {
      proc_exit_signal(signo);
      return PROC_SIGNAL_DELIVERY_TERMINATED;
    }

    serial_printf("deliver signal %d: rip=%lx rsp=%lx cs=%x ss=%x rax=%lx size=%lu frame_base=%lx restorer_slot=%lx frame_size=%lu\n",
                  signo,
                  delivery.saved.context.rip,
                  delivery.saved.context.rsp,
                  (unsigned int)delivery.saved.context.cs,
                  (unsigned int)delivery.saved.context.ss,
                  delivery.saved.context.rax,
                  (unsigned long)sizeof(menios_signal_context_t),
                  (unsigned long)frame_base,
                  (unsigned long)restorer_slot,
                  (unsigned long)sizeof(delivery.saved));

    if(proc->masked_wait_interrupted) {
      uint32_t handler_mask = proc->signal_blocked | action.sa_mask;
      if(!(action.sa_flags & SA_NODEFER)) { handler_mask |= sigbit(signo); }
      proc_signal_set_blocked(proc, handler_mask);
      proc->masked_wait_interrupted = false;
    }
    frame->rsp = restorer_slot;
    frame->rip = use_siginfo
                   ? (uint64_t)action.sa_sigaction
                   : (uint64_t)action.sa_handler;
    frame->rdi = (uint64_t)signo;
    frame->rsi = use_siginfo ? restorer_slot + offsetof(signal_stack_frame_t, info) : 0;
    frame->rdx = use_siginfo ? (uint64_t)frame_base : 0;
    frame->rcx = 0;
    frame->r8 = 0;
    frame->r9 = 0;
    frame->rax = (uint64_t)(-EINTR);
    current->err_no = EINTR;

    return PROC_SIGNAL_DELIVERY_HANDLED;
  }
}
