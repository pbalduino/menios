# Descriptor readiness (`poll`)

The completed [#348](https://github.com/pbalduino/menios/issues/348) delivers
`poll()` for the curl HTTP port (#457) and other event-driven clients. Its scope
is limited to the readiness infrastructure and supported descriptors below.

The former broader scope is preserved in independent follow-ups:

- [#458](https://github.com/pbalduino/menios/issues/458): select().
- [#459](https://github.com/pbalduino/menios/issues/459): pselect()/ppoll() with atomic signal-mask waits; pselect requires #458.
- [#460](https://github.com/pbalduino/menios/issues/460): targeted readiness subscriptions.
- [#461](https://github.com/pbalduino/menios/issues/461): epoll, using #460's subscription infrastructure.
- [#462](https://github.com/pbalduino/menios/issues/462): console/TTY and raw-device readiness.

These follow-ups do not block the initial curl HTTP port. They are not claimed
as implemented by the completed poll delivery.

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
