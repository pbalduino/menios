# Descriptor readiness

The kernel shares descriptor subscriptions and a monotonic wait engine across
`poll`, `ppoll`, `select` and `pselect`. Persistent epoll registrations (#461)
and console/raw-device readiness (#462) are separate follow-ups.

## Userspace ABI

```c
#include <poll.h>
int poll(struct pollfd *fds, nfds_t nfds, int timeout);
```

`struct pollfd` has an `int fd`, `short events` and `short revents` (eight bytes).
`nfds_t` is unsigned long on the x86-64 ABI. `SYS_POLL` is syscall 120. The call
returns the number of array entries with nonzero `revents`, zero on timeout or
-1 with errno on failure. Duplicate entries are counted individually. Each call
clears revents before scanning; negative descriptors are ignored. Invalid or
replaced descriptors report POLLNVAL even when events is zero.

Timeouts are milliseconds: zero performs an immediate check, any negative value
waits indefinitely, and a positive value uses a monotonic deadline. Spurious
notifications do not restart that deadline. Expiration is serviced by the timer
interrupt before scheduling, including without a NIC. Actual return can be later
than the deadline due to timer granularity and scheduling. Unblocked signals
interrupt a wait with EINTR, after releasing kernel references and wait nodes.

At most 256 entries (PROC_MAX_FILES) are accepted per call. Larger arrays return
EINVAL, invalid/read-only arrays return EFAULT and allocation failure returns
ENOMEM. `poll(NULL, 0, timeout)` provides a signal-interruptible timed wait without
accessing a descriptor array. The entire output mapping is validated before wait
and again before copying results. Readiness does not consume data or clear errors.

### Signal-aware waits and descriptor sets

```c
#include <poll.h>
int ppoll(struct pollfd *fds, nfds_t n, const struct timespec *timeout,
          const sigset_t *mask);
#include <sys/select.h>
int select(int nfds, fd_set *read, fd_set *write, fd_set *except,
           struct timeval *timeout);
int pselect(int nfds, fd_set *read, fd_set *write, fd_set *except,
            const struct timespec *timeout, const sigset_t *mask);
```

The syscall numbers are 139 (ppoll), 140 (pselect) and 141 (select).
A NULL timeout waits indefinitely. A zero interval checks immediately.
Timespecs accept nanoseconds, timevals accept microseconds, and the timer and
scheduler determine actual wakeup precision. The interval remains unchanged.
A NULL mask preserves the calling thread's mask. A supplied mask is installed
before the readiness scan and wait registration. Signals pending before or
during that transition can interrupt the call. The original mask is restored
on return, including after an interrupting handler. SIGKILL and SIGSTOP remain
unblockable. Invalid signal bits and invalid time intervals return EINVAL.

Each optional fd_set covers descriptors 0 through 255. Initialize it with
FD_ZERO, then use FD_SET, FD_CLR and FD_ISSET. The nfds argument is the
highest descriptor of interest plus one, bounded by FD_SETSIZE (256).
On success the kernel writes only ready bits and counts each bit across
the three sets. Read interests include EOF/hangup, read and write interests
include errors, and exceptional interests request priority data. An invalid
selected descriptor returns EBADF. Invalid user buffers return EFAULT.

## Supported descriptors

| Descriptor | Readiness |
| --- | --- |
| Regular files and directories | POLLIN/POLLOUT immediately, including EOF; access permissions and actual I/O errors still apply |
| Pipe reader | POLLIN when bytes are buffered; POLLHUP when the final writer closes, including while buffered bytes remain |
| Pipe writer | POLLOUT when buffer space exists; POLLERR when the final reader closes |
| UDP socket | POLLIN for a queued datagram, including an empty one; POLLOUT for the datagram send path; pending errors report POLLERR |
| TCP listener | POLLIN for a completed connection waiting for accept |
| TCP connecting | No readiness until completion/error; successful connect reports POLLOUT; inspect SO_ERROR for failure |
| TCP stream | POLLIN for bytes or receive EOF, POLLOUT for send capacity or a locally closed write side, POLLRDHUP for receive shutdown/FIN |
| TCP terminal state | POLLHUP on both directions closed or terminal error; errors also report POLLERR |
| Standard input and /dev/tty0 | POLLIN for a buffered byte available to the current input owner. The tty output side reports POLLOUT. |
| /dev/console and /dev/ttyS0 | Write-only sinks report POLLOUT. |
| /dev/null and /dev/zero | Readable EOF or zero-filled reads, and writable sinks, subject to the descriptor access mode. |
| /dev/ethN (e1000) | Raw RX data reports POLLIN without dequeueing. TX ring capacity reports POLLOUT. Link down, stopped hardware and a timed-out TX report POLLERR. |
| Framebuffer /dev/fb0, audio and ioctl-only control devices | POLLERR until a backend defines readiness. |
| Other devices without a poll callback | POLLERR; no speculative readiness for a potentially blocking read |

POLLERR, POLLHUP and POLLNVAL are returned without being requested. POLLRDNORM and
POLLWRNORM request ordinary read/write readiness aliases. POLLPRI and band flags
are defined for source compatibility but no backend generates priority/band events.
POLLRDHUP is an explicitly requested extension. No readiness API promises that a
later I/O cannot race with another consumer; use nonblocking descriptors and handle
EAGAIN. A small amount of pipe capacity does not guarantee that an entire atomic
write fits. UDP POLLOUT does not guarantee route/ARP/NIC availability or allocation
success. TCP output can still encounter transient allocation pressure.

A minimal nonblocking-connect sequence is connect/EINPROGRESS, poll/POLLOUT, then
getsockopt/SO_ERROR. POLLOUT alone is not proof of a successful connection. Read
queued bytes before treating POLLHUP as complete EOF.

## Kernel design and lifetime

`file_ops_t.poll` returns a nonconsuming readiness mask under its backend's lock.
Socket protocols can supply their own callback; TCP queries its transport under
net_lock, while UDP checks the datagram queue and pending error. Pipes query their
buffer and endpoint counts under the pipe mutex. Regular-file fallback uses stat.
Callbacks run without the global poll lock held.

Each call takes references to its original file objects and uses a bounded heap
snapshot of the descriptor array. References are released on every return path.
The descriptor number is rechecked on each scan; closing/reusing it does not redirect
an in-progress call to a different object. Fork and dup retain file descriptions; threads share the descriptor table.

Each nonnegative descriptor has a subscription on its pinned file before the
first scan. Producers publish readiness and notify matching event interests.
A close or replacement notifies the original process table and descriptor.
A per-call generation catches changes during a scan. Notifications hold the
poll lock and can mark a waiter runnable; scans call backends outside that
lock. Cleanup unlinks every subscription before dropping references. The timer
list handles only deadlines and signals. Initial allocation failure leaves no
subscriptions. Unsupported devices retain the documented POLLERR fallback.

In the four-waiter/four-pipe host experiment, writing one byte to one pipe
woke four waiters with the old global notification and one with file
subscriptions. The other three need no rescan. Each awakened caller still
checks its bounded array (at most 256 descriptors).

A host microbenchmark issued 500,000 notifications to the same pipe with
four registered waiters and ran each awakened waiter’s backend readiness
check. The global implementation performed 2,000,000 rescans versus 500,000
with subscriptions. Median process CPU time over five runs of the Linux
x86-64 test binary was 25.6 ms and 17.2 ms respectively. This measures the
notification and rescan loop with mocked scheduling and backend locks.

## Validation

```sh
make test-poll test-socket test-tcp test-scheduler
make build
python3 scripts/qemu_poll_validation.py
python3 scripts/qemu_poll_validation.py --loopback
```

Host tests exercise masks/counts, ignored and invalid descriptors, files, pipes,
UDP empty datagrams/errors, TCP connect/accept/half-close/refusal, allocation and
mapping failures, deadlines/signals, registration races and descriptor lifetime.
The libc wrapper is included in test-socket's ABI tests. Native tests use disposable
disks and cover forked pipe wakeups, buffer pressure, interrupted indefinite waits,
killed-waiter cleanup and 128 KiB TCP streams. The e1000 run also checks a delayed
independent host peer; the NIC-free run verifies loopback and timer wakeups.

### Persistent interest sets

`epoll_create1(EPOLL_CLOEXEC)` creates a descriptor with up to 64 watches.
`epoll_create(size)` accepts a positive size hint. ADD keys a watch by the
numeric descriptor and its open file description. Dup and fork retain the open
file description. Final destruction detaches every associated interest before
the backend releases its storage. Reusing a descriptor number starts a separate
identity. Duplicating the epoll descriptor shares the instance and ready FIFO.

ADD and MOD schedule an initial readiness check. Backend notifications enqueue
affected watches and coalesce pending notifications. Wait queries only queued
candidates, outside the subscription lock. Level-triggered watches return to
the tail while ready. EPOLLET requires the caller to drain a nonblocking
descriptor to EAGAIN and wait for the next notification. A new socket arrival
can generate another notification while earlier data is still buffered.
ERR and HUP are reported automatically. RDHUP requires explicit interest.

The ABI supports IN, OUT, PRI, RDHUP and ET. Unsupported bits and nested epoll
instances return EINVAL. DEL ignores its event pointer. Closing the descriptor
used by a blocked waiter wakes it with EBADF. Signals interrupt the wait with
EINTR. The maximum returned batch is 64 events, regardless of buffer capacity.


Use `python3 scripts/qemu_poll_validation.py --devices` for a delayed QEMU
keyboard event, and `python3 scripts/qemu_net_validation.py --userspace`
for 192 raw e1000 round trips including delayed delivery and short-buffer checks.

### SDK select regression

A close or dup2 replacement invalidates a temporary subscription to that
descriptor even if the replacement refers to the same open file description.
Pinning the file and attaching the subscription form one BSP registration.
A blocked select returns EBADF and leaves its input sets intact. Other aliases
of the file remain usable. A descriptor present in both the read and write
sets contributes two when both interests are ready.

Run `make test-poll` for the deterministic close/reinstall interleaving.
Build the guest with `make build` and run both commands below. The first
uses loopback with no NIC. The second also waits for TCP data and FIN from
a host peer through an emulated e1000. The SDK checks NULL sets, bounds,
overlapping interests, output permissions, invalid intervals, EINTR,
descriptor replacement, pipe EOF, listener readiness and a 128 KiB stream.

```sh
python3 scripts/qemu_poll_validation.py --loopback
python3 scripts/qemu_poll_validation.py
```
