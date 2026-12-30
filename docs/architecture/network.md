# Network subsystem

For guest commands, boot configuration and troubleshooting, see
[Network usage](../userspace/network.md). This reference describes the driver,
protocols, descriptor ABI, policy lifecycle and validation limits. The current
stack includes Ethernet II/ARP, host IPv4/ICMP/loopback, UDP/TCP sockets, DHCPv4
and libc DNS resolution. [Issue #431](https://github.com/pbalduino/menios/issues/431)
tracks remaining diagnostics and extensions.

## Ethernet device layer

meniOS supports the QEMU **e1000 / Intel 82540EM** PCI device (`8086:100e`) on
x86-64. PCI enumeration detects the device; no fixed PCI slot is assumed. Other
network controllers, including e1000e (`8086:10d3`) and virtio-net, are reported
in the serial log as having no compatible driver. A missing or failed NIC does
not prevent boot.

`make run` selects `-nic user,model=e1000` explicitly. Q35's implicit default
NIC is e1000e, which this driver does not support. Override the configuration
with, for example, `make run QEMU_NET='-nic none'`.

## Presence and status

The serial log reports the interface name, model, PCI address, IRQ, MAC, and
initial link state, followed by the number of successfully initialized
interfaces. From Mosh, run:

```sh
cat /proc/netdev
```

The file contains one header and one row per interface (`eth0` through `eth3`),
with MAC, running/link state, TX/RX packet and byte counts, errors, drops,
backpressure events, overruns, interrupt count, link changes, and resets. With
no initialized NIC, only the header appears. Each row is a consistent snapshot
under its device lock; opening the file again refreshes the data.

Ethernet II, ARP, host IPv4, static routing, loopback and ICMP are implemented.
DHCPv4, IPv4 UDP/TCP sockets and DNS A/PTR resolution are available to userspace.
A link marked `up` does not mean that the guest has an IP address or Internet access.

## Raw Ethernet devices

Each registered interface also publishes `/dev/ethN` through devfs. Nodes exist
only for successfully initialized supported devices; disconnecting the link
keeps the node present. Registration failure rolls back the network registration
and the driver's IRQ/DMA allocations. Device storage remains resident until
shutdown, including while descriptors are open.

Open with `O_RDONLY`, `O_WRONLY`, or `O_RDWR`. All operations are nonblocking,
regardless of `O_NONBLOCK`:

- `read` returns one complete Ethernet frame without FCS. An empty queue returns
  `EAGAIN`; an insufficient buffer returns `EMSGSIZE` without consuming the frame.
- `write` accepts one 14–1514-byte frame without FCS and returns the original
  length when queued, never a partial frame. Short frames are padded by the
  driver. Full queues return `EAGAIN`, disconnected interfaces `ENETDOWN`, and
  stalled transmission `ETIMEDOUT`.
- Zero-length operations return zero. Invalid/unwritable user buffers return
  `EFAULT`; destinations are validated before dequeueing. Packet file operations
  use a single bounded bounce buffer instead of the generic stream chunk loop.
- Multiple opens share the interface RX queue: a frame is delivered to one reader
  only. Closing a descriptor does not shut down the NIC.
- `stat`/`fstat` report a character device and its dynamically allocated device
  number. Seeking returns `ESPIPE`; no network-specific ioctls are introduced.

This is binary packet I/O, not a text status endpoint. Use `/proc/netdev` for
status. The protocol stack uses a separate bounded receive queue; raw readers cannot
consume its frames. Raw readers still share their own queue. No hotplug or
multiuser authorization is provided.

To validate actual userspace syscalls with the local Ethernet peer:

```sh
make build
python3 scripts/qemu_net_validation.py --userspace --cpus 2
python3 scripts/qemu_net_validation.py --userspace --mode absent
python3 scripts/qemu_net_validation.py --userspace --mode unsupported
```

The runner launches `/bin/net_check` from Mosh, exchanges 192 frames, checks
metadata and rejected TX requests, and verifies invalid, read-only, and short
RX buffers do not consume packets. This mode uses the normal kernel image
(`NET_SELFTEST=0`); the diagnostic program expects the runner's fixed guest MAC
and Ethernet peer. Absent/unsupported modes require `open` to return `ENOENT`.

## Ethernet II and ARP

A protocol worker drains a separate 32-frame queue per configured NIC every
5 ms. The IRQ path copies ARP/IPv4 frames into that queue before attempting the
raw queue, so a full raw queue cannot block the stack. Protocol queue overflow
is bounded and counted separately in `netdev_t.protocol_dropped`. Protocol
callbacks run in process context under the stack lock; lock order is stack then
netdev, and callbacks may not sleep or reenter public stack APIs.

Interfaces begin unconfigured at the driver layer; the boot policy service
configures managed interfaces (DHCP on eth0 by default). Unmanaged interfaces
can be configured explicitly through `/dev/netctl`
using the fixed-size ioctl structures in `include/menios/net.h`, or from Mosh:

```sh
netctl config 0 10.0.2.15 255.255.255.0
netctl show 0
netctl arp 0
```

Addresses in this control ABI are host-order integers. Setting address and mask
to zero disables protocol reception. Changes clear queued protocol frames and
the interface's neighbor cache. These direct ioctl/CLI changes are temporary;
use `/etc/network.conf` for persistent policy. Stop/relinquish managed DHCP
before trying to change its address manually.
Only contiguous nonzero masks and valid unicast interface addresses are accepted.
The control device validates all input/output user pages before changing state.

ARP accepts Ethernet/IPv4 packets addressed to the local interface, validates
hardware/protocol types and lengths and cross-checks the sender Ethernet MAC.
Requests for the configured address are answered, including probes with sender
IP zero (which are not cached). Replies are accepted only for an existing
neighbor entry and the local target MAC/IP. Gratuitous ARP and general learning
from unrelated traffic are intentionally excluded. This validation does not
provide cryptographic authentication of neighbors on the local network.

Each interface has 16 entries. Reachable entries expire after 60 seconds.
Resolution sends at most three requests one second apart, followed by a
five-second failed-entry cooldown. Unresolved sends return `EAGAIN`; failures
return `EHOSTUNREACH`, and full caches return `ENOBUFS`. No outgoing payloads are
retained while waiting for ARP: callers own their data and retry within their
own timeout. Thus pending traffic storage is zero and pending neighbor state
is bounded. `NET_ARP_GET` exposes state and remaining lifetime by index.

Tests exercise independent interfaces, malformed packets, expiration, retries,
queue pressure and raw-reader coexistence:

```sh
make test-net
make build
python3 scripts/qemu_stack_validation.py --age
```

The QEMU runner uses two e1000 NICs and isolated local Ethernet peers. It starts
`/bin/net_stack_check`, validates ARP requests and replies and requires exactly
three unanswered requests per interface. `--age` also verifies the real
60-second cache lifetime. Raw Ethernet regression remains available through
`qemu_net_validation.py --userspace`.

## Host IPv4, routes and ICMP

IPv4 currently accepts only the 20-byte header (no options), valid header and
ICMP checksums, nonzero TTL and unfragmented packets up to the 1500-byte MTU.
Malformed lengths, fragments (including first fragments with MF), reserved
flags, unsupported options and foreign destinations are dropped. Packets are
never forwarded between NICs. The sender uses DF and reports `EMSGSIZE` above
1480 bytes of IP payload; fragmentation/reassembly is tracked in #438 and
router mode in #439. This is an intentionally limited host IPv4 subset.

Connected routes derive from interface configuration. Sixteen explicit routes
support prefixes, gateways and metrics; lookup selects the longest prefix and
then the lowest metric, with stable first-match ties. Gateways must be reachable
on the selected interface. Reconfiguration removes that interface's explicit
routes and cancels in-flight diagnostics. Loopback (`127.0.0.1`) and locally
configured addresses are delivered without Ethernet/ARP. Loopback works even
with `-nic none`.

`NET_ROUTE_SET/GET/DELETE/LOOKUP` expose fixed-size route records through netctl.
`NET_CONFIG_GET` supplies connected-route information. For the usual QEMU user
network, Mosh can run:

```sh
netctl config 0 10.0.2.15 255.255.255.0
netctl gateway 0 10.0.2.2
netctl routes 0
netctl ping 10.0.2.2
netctl ping 127.0.0.1
```

ICMP echo requests are answered and unknown IP protocols generate protocol-
unreachable errors, limited to ten errors per second per interface. Errors and
echo replies are suppressed for Ethernet broadcasts; ICMP errors do not trigger
further ICMP errors. No general raw-IP socket API is introduced.

`NET_PING_START/GET` is a minimal nonblocking diagnostic ABI. Each open netctl
file owns one of sixteen slots; dup shares that slot, final close/exit releases
it. Start accepts up to 1472 payload bytes and a 1–10000 ms timeout. Get returns
`EAGAIN` while pending, then a result and RTT in microseconds. Pending neighbor
resolution is retried within that timeout. Replies must match the peer, unique
identifier/sequence, length and diagnostic payload; ICMP unreachable/time-exceeded
errors are matched using the quoted request. No indefinitely sleeping syscall
or per-ping heap allocation is required.

The `netctl ping` client reuses one diagnostic handle for sequential probes.
It accepts `-c 1..1000` and `-s 0..1472`, retaining the defaults of one probe
and 32 payload bytes. It aggregates loss and successful RTTs in userspace,
pauses one second between completed probes, and prints a summary on Ctrl+C
before releasing the handle. The ABI and kernel packet format are unchanged.
See [ping usage](../userspace/network.md#ping-options-and-statistics) for
argument ordering, timing and exit status.

`make test-netctl` (also included in `make test`) covers argument validation,
size/count bounds, partial/total loss, RTT aggregation, hostname resolution,
I/O errors, interrupted polling/sleep and cleanup. The native runner uses a
copied disk and isolated Ethernet peer to verify payload lengths/checksums,
controlled partial/total loss, Ctrl+C and a subsequent successful probe:

```sh
python3 scripts/qemu_ping_validation.py
python3 scripts/qemu_ping_validation.py --loopback --cpus 1
```

The second invocation exercises loopback and cancellation without a NIC.

The kernel IPv4 transport interface registers UDP and TCP handlers at boot.
Callbacks execute under the stack lock and must not reenter public network APIs; asynchronous outbound work must occur after returning.

```sh
make test-net
python3 scripts/qemu_stack_validation.py --ipv4
python3 scripts/qemu_stack_validation.py --loopback
```

The two-NIC peer checks ICMP in both directions, full-MTU messages, default and
more-specific routes, and missing-reply timeouts. Host regressions cover malformed
headers/checksums, fragments/options, rate limiting, diagnostic lifetime and route
reconfiguration. The no-NIC mode validates native loopback independently.

## Driver and ownership

- `src/kernel/drivers/net/e1000.c` validates BAR0, checks its size and existing
  HHDM mapping, enables PCI memory decoding/bus mastering, resets the device,
  reads its MAC, and registers an INTx handler before enabling packet I/O.
- Only the 82540EM's 32-bit MMIO BAR layout is accepted. Mapping follows the
  existing PCI/AHCI Limine HHDM model. The implementation has been validated on
  QEMU q35, not physical hardware; general PCI interrupt routing, MSI/MSI-X,
  other NIC models, and other CPU architectures remain future work.
- Four DMA allocations per NIC provide two 32-entry legacy descriptor rings
  and separate RX/TX pools of 32 buffers, each 2048 bytes. Allocations are
  physically contiguous, aligned, and constrained below 4 GiB. The x86 coherent
  DMA path uses acquire/release fences at ownership transitions.
- TX copies caller data before publishing a descriptor, pads short frames to
  60 bytes with zeros, and asks hardware to append the FCS. One ring slot stays
  unused to distinguish full from empty. `-EAGAIN` means retry after completion;
  descriptors are reclaimed in the IRQ handler or a subsequent transmit call.
- RX strips FCS in hardware, validates descriptor completion, length, errors,
  and EOP, then copies accepted frames into a bounded software queue before
  returning the DMA buffer to hardware. Frames spanning descriptors are
  discarded through EOP. Queue exhaustion increments drops and still recycles
  the descriptor, so a slow consumer cannot stop reception permanently.
- Frames exposed through the API are 14–1514 bytes, excluding FCS. Normal
  Ethernet frames on the wire are padded to at least 64 bytes including FCS.
  Jumbo frames, VLAN extensions, checksum offload, and multicast subscriptions
  are not implemented. Unicast MAC filtering and broadcast reception are enabled.
- The IRQ handler drains at most one ring per invocation. It performs no
  allocations, sleeps, or protocol callbacks. IRQ moderation limits interrupt
  frequency; the protocol worker dequeues frames in process context.
- Locks shared with IRQ handlers disable/restore local interrupts. Lock order
  is per-interface only. The generic workqueue is not used on this IRQ path,
  avoiding its allocation and sleeping synchronization requirements.

## Kernel API

`include/kernel/netdev.h` provides:

| API | Contract |
| --- | --- |
| `netdev_register`, `netdev_count`, `netdev_get` | Boot-time registration and lookup; at most four interfaces, stable lifetime |
| `netdev_transmit` | Nonblocking copy into the device TX ring; negative errno on failure |
| `netdev_receive` | Nonblocking dequeue; `-EAGAIN` when empty; short buffers return `-EMSGSIZE` and required size without consuming the frame |
| `netdev_set_mac` | Validate/program a nonzero unicast address |
| `netdev_get_stats` | Copy counters under the device lock |
| `netdev_reset` | Explicit bounded recovery; reinitialize rings and restore the configured MAC |

Driver callbacks execute with the interface lock held and interrupts disabled.
Initial probe happens during boot before interrupts are enabled. Registered
interfaces and DMA storage remain resident until shutdown; hot-unplug is not
supported.

An outstanding TX descriptor older than five seconds makes transmit return
`-ETIMEDOUT`. The caller can request `netdev_reset` from process context. Reset
masks interrupts and stops the device before reusing DMA storage, discards
pending traffic with counters, and restores queues, MAC, and interrupt masks.
If reset times out, the interface stays stopped and its buffers are retained
rather than recycled while hardware ownership is uncertain. RX overruns are
counted and the handler continues reclaiming completed descriptors.

## Shared interrupt integration

On the tested q35 configuration, AHCI and e1000 share GSI 11. AHCI now subscribes
through `irq_register`, as e1000 does, instead of reprogramming that GSI to a
private IDT vector. Each subscriber checks and clears only its device's causes;
the common dispatcher acknowledges PIC/APIC once. This prevents interrupt
routing changes from breaking disk or network I/O when both devices are present.

## Validation

Host regression tests:

```sh
make test-net test-ahci-dma
make test
```

Real packet validation uses a diagnostic kernel thread and a local Unix datagram
Ethernet peer. No TAP interface, privileges, or external network is required:

```sh
make build NET_SELFTEST=1
python3 scripts/qemu_net_validation.py
python3 scripts/qemu_net_validation.py --cpus 2
python3 scripts/qemu_net_validation.py --mode absent
python3 scripts/qemu_net_validation.py --mode unsupported
python3 scripts/qemu_net_validation.py --mode no-reply
make build
python3 scripts/qemu_shell_validation.py --interactive-only --cpus 2
```

`NET_SELFTEST=1` applies only to the diagnostic translation unit; a configuration
stamp recompiles it when the setting changes. The final plain `make build`
removes the diagnostic thread from the normal image.

The peer verifies all bytes of 192 round trips at 60, 512, and 1514 bytes,
exercises multiple ring wraparounds, injects foreign-unicast frames to verify
MAC filtering, and toggles link state through QMP. The guest changes its MAC,
resets midway, and requires matching counters with no losses or errors. A
negative control withholds replies and must produce an RX timeout. Separate
boots verify absent and unsupported NICs still reach the shell. Every VM uses
a disposable disk snapshot; logs and the exact QEMU command are saved in the
reported artifact directory. The shell runner also checks `/proc/netdev` and
a write/read on the HDD root with the NIC present.

## References

- [Intel 8254x Software Developer's Manual](https://pdos.csail.mit.edu/6.1810/2024/readings/8254x_GBe_SDM.pdf): chapters 3, 13, and 14.
- [QEMU network options](https://www.qemu.org/docs/master/system/invocation.html#network-options): explicit NIC selection and datagram backends.

## Common socket infrastructure (#432)

`<sys/socket.h>`, `<netinet/in.h>` and `<arpa/inet.h>` define the shared ABI.
AF_INET addresses are 16-byte `sockaddr_in` values: 16-bit family and port,
32-bit IPv4 address, and eight zero padding bytes. Ports and addresses are in
network byte order (unlike the host-order `/dev/netctl` ABI). `socklen_t` is
32 bits. `inet_pton` accepts exactly four decimal octets without leading zeroes;
`inet_ntop` needs up to `INET_ADDRSTRLEN` (16) bytes. IPv6 returns EAFNOSUPPORT.

The libc wrappers cover socket, bind, connect, listen, accept, shutdown,
getsockname/getpeername, getsockopt/setsockopt and send[to]/recv[from]. Syscalls
107–117 are reserved for these operations; getsockopt retains number 69.
Socket shutdown has its own syscall and does not invoke system shutdown (105).
UDP and TCP providers are registered at boot: AF_INET/SOCK_DGRAM and
AF_INET/SOCK_STREAM are available. Their protocol-specific behavior is described
below. Local endpoints use the Unix domain transport.
Invalid families return EAFNOSUPPORT; invalid types return ESOCKTNOSUPPORT.

Endpoints use `file_t` and the normal process descriptor table. `dup`/fork share
the endpoint, flags, queues and options; final close invokes transport destruction
once. FD_CLOEXEC remains a descriptor flag, while O_NONBLOCK is an endpoint flag
shared by duplicates. SOCK_CLOEXEC/SOCK_NONBLOCK are accepted at creation;
F_GETFL/F_SETFL support O_NONBLOCK on sockets. Unsupported status flags are
rejected, and this does not introduce nonblocking behavior for other file types.

The boot-time registry holds at most eight permanent protocol providers. Up to
64 endpoints can exist, each owning eight bounded 1536-byte message slots.
Queue insertion returns ENOBUFS when full; it never allocates in receive/IRQ
context. Payloads exceeding the common limit return EMSGSIZE; transports impose
their own smaller MTU or stream limits. The optional message queue preserves a
packet on a short receive (EMSGSIZE), supports MSG_PEEK, and handles empty
messages. Transport integrations must explicitly choose/document datagram
truncation or stream buffering semantics rather than treating this helper as a
complete BSD transport implementation. UDP overrides this helper with truncation
and integrates file read/write (#433). TCP supplies accept and stream state
through the implementation delivered in #435.

Binding is exclusive per provider/interface/local address/port. Two explicitly
selected, distinct interfaces can bind the same port; automatic interface selection
conflicts with either. Within overlapping interfaces, a wildcard address conflicts
with every specific address on that port. Changing SO_BINDTOIFINDEX after binding
checks collisions and preserves the previous selection on failure. Port zero allocates from
49152–65535; final close releases the reservation. There is no privileged-port
policy or SO_REUSEADDR yet. The provider validates specific local addresses;
without that hook only wildcard binds are allowed. Automatic binding, route
selection and connection transitions are transport responsibilities. Address
helpers serialize shared local/peer snapshots. Protocol callbacks receive only
kernel buffers and run outside common locks. Malformed sockaddr lengths,
unsupported families, bad descriptors and non-socket descriptors return EINVAL,
EAFNOSUPPORT, EBADF and ENOTSOCK respectively. User input/output mappings are
validated before transmission, queue consumption or clearing SO_ERROR.

send/receive callbacks are nonblocking attempts. EAGAIN is returned directly for
O_NONBLOCK or MSG_DONTWAIT. Otherwise the common layer checks pending signals
(EINTR) and the monotonic timeout (EAGAIN), then invokes the provider's wait hook.
SO_RCVTIMEO/SO_SNDTIMEO accept timeval values from zero (infinite) through one day;
SO_TYPE and SO_ERROR are read-only. Unknown options return ENOPROTOOPT. Unsupported
operations/flags return EOPNOTSUPP. No polling loop or scheduler busy wait is
installed as a substitute for a transport wait implementation.

The wait hook receives the generation sampled **before** the attempt, the event
mask and an absolute deadline. Under its waiter lock it must compare generation
again and atomically enroll the waiter, returning immediately if it changed.
`socket_notify` increments generation before invoking the paired wake hook.
Wait/wake must synchronize with scheduler signal and timer wakeups; the hook
returns EINTR or EAGAIN as appropriate. A provider without wait/wake hooks cannot
block and returns EOPNOTSUPP after a would-block attempt. The mock tests exercise
this contract; UDP and TCP use the scheduler integration described below.

A receive producer must hold a file reference or a transport lifetime guarantee
that `destroy` synchronously revokes before freeing the endpoint. Destruction
also handles partially initialized create failures. Providers never retain
syscall buffers after returning. Allocation/descriptor exhaustion unwinds all
ownership; the common queue is freed with the endpoint. Protocol implementations
must bound any additional retransmission, receive or accept queues separately.

Validation: `make test-socket` exercises mock transport lifecycle, descriptor
exhaustion, allocation failure, binding, queue bounds, memory permissions,
nonblocking/signal/timeout behavior, libc conversion and wrapper ABI. Run
`python3 scripts/qemu_stack_validation.py --sockets` for the real userspace ABI
without a NIC. This complements the ARP/IPv4 modes of the same runner.

## Bounded UDP transport (#70)

UDP is registered as IPv4 protocol 17. The internal `udp_protocol` provider uses
shared socket endpoints, exclusive binds and ephemeral ports 49152–65535. Its
nonblocking kernel-buffer callbacks are the transport contract used by #433.
`net_udp_initialize` attaches packet/error handlers and enables bounded protocol
RX before address assignment. `udp_interface` selects an interface and explicit
broadcast permission; `NET_LOOPBACK` in this selector means automatic routing.

Each operation represents one datagram, including empty payloads. Maximum payload
is 1472 bytes (1500-byte IPv4 MTU without fragmentation); larger sends fail with
EMSGSIZE. Every generated packet has an IPv4 pseudo-header checksum (computed zero
is encoded as 0xffff); input checksum zero is explicitly accepted per IPv4 UDP.
Length must equal the IPv4 payload length. Ethernet padding is not UDP data.

The common eight-message endpoint queue bounds memory. Overflow drops the newest
packet and exposes ENOBUFS through the endpoint error slot. Local-port delivery
also checks a bound local address, selected interface and connected remote peer.
A wildcard bind can receive on both NICs. Route selection chooses the source
before calculating the checksum. Explicit source/interface conflicts fail rather
than transmitting with an unrelated interface's address. Unresolved ARP returns
EAGAIN without retaining caller buffers; retries belong to the caller.

Limited/directed broadcast requires permission and an explicit interface. Before
configuration, limited broadcast uses source 0.0.0.0 and destination MAC ff:ff:ff:ff:ff:ff;
replies to 255.255.255.255 can reach a wildcard-bound client. No ARP identity is
advertised until configured. IPv4 still rejects fragments and never forwards.
Unbound unicast ports generate rate-limited ICMP port-unreachable responses;
broadcast never generates such errors. Incoming ICMP errors must quote a valid
local IPv4 header and one of four exact recent UDP headers/destination tuples
per endpoint, within 30 seconds. Matching reports an error once; final close
synchronously removes the endpoint under the stack lock before freeing it.

Validation:

```sh
make test-net test-socket
make UDP_SELFTEST=1 build
python3 scripts/qemu_stack_validation.py --udp-kernel
make UDP_SELFTEST=0 build
```

The opt-in internal kernel harness exchanges bootstrap broadcast, empty and
1472-byte datagrams through two real e1000 NICs with isolated QEMU Ethernet
peers. Production builds contain no test ioctl or self-test endpoints.


## Userspace UDP sockets (#433)

`socket(AF_INET, SOCK_DGRAM, 0)` (or IPPROTO_UDP) creates a usable descriptor.
Bind accepts wildcard, loopback or configured local addresses. Send, receive and
connect automatically bind an ephemeral port when necessary. `connect` selects
a default destination and filters incoming datagrams by peer; no handshake is
performed. `connect` with AF_UNSPEC disconnects, retaining the bound port.
Changing the connection discards queued data and pending errors from the prior
peer. `getsockname` reports the routed source address for a connected wildcard
socket; the underlying bind stays wildcard so the source follows routing changes.
`getpeername` reports ENOTCONN after disconnection. An explicit sendto destination
overrides the connected default for that send without changing the receive filter.

send/sendto, recv/recvfrom, read/write and sendmsg/recvmsg each transfer exactly
one datagram, including a zero-length operation. A short receive copies what fits
and discards the tail; MSG_PEEK leaves the datagram queued. MSG_TRUNC on input
returns the original datagram length while copying only the available capacity.
recvmsg always reports MSG_TRUNC in msg_flags when the capacity was insufficient.
Send payloads over 1472 bytes return EMSGSIZE. A missing destination returns
EDESTADDRREQ. Unsupported flags, ancillary data, listen/accept and UDP shutdown
return EOPNOTSUPP. Multicast, SO_REUSEADDR and general readiness APIs are deferred.

msghdr/iovec are in sys/socket.h and sys/uio.h. sendmsg/recvmsg use syscall numbers
118/119. Up to IOV_MAX (16) vectors are accepted; their combined advertised
capacity is bounded to 64 KiB, while kernel packet allocation stays at most
1536 bytes. All vector metadata, payload mappings, address output and message
output are validated before transmitting or consuming a queued datagram.
Unsupported ancillary data is rejected before effects; recvmsg clears
msg_controllen and returns the source-address size even if its output was short.

SOL_SOCKET supports SO_TYPE, SO_ERROR, SO_RCVTIMEO/SO_SNDTIMEO and UDP-specific
integer options SO_BROADCAST and SO_BINDTOIFINDEX. Interface indices are 1-based
(eth0 = 1, eth1 = 2); zero restores automatic routing. Broadcast sends require
SO_BROADCAST plus an explicit interface, including DHCP bootstrap from source
0.0.0.0. Unknown options return ENOPROTOOPT. Packet loss due to a full local RX
queue is reported as ENOBUFS through SO_ERROR or the next transport operation;
UDP does not promise delivery to the sender.

Blocking receives enroll a stack-owned waiter under a lock shared with wakeup,
rechecking the pre-attempt generation before marking the process WAITING.
Data arrival wakes it immediately. The network worker also services monotonic
deadlines and unblocked signals every 5 ms; pending ARP/TX sends retry on those
ticks without retaining an unbounded transmit queue. O_NONBLOCK/MSG_DONTWAIT
return EAGAIN immediately. Timeouts return EAGAIN, unblocked signals EINTR.
Blocked signals do not interrupt a wait. A socket syscall holds its file reference
until the waiter is unlinked and all bounce buffers have been freed.

The scheduler defers user signal delivery while an interruptible socket syscall
is suspended. This
lets a blocked receive return EINTR and release its resources before signal
handlers, job-control stops or termination run. Legacy SYS_PROC_KILL similarly
defers termination of these socket waits while preserving its requested exit
status. Final descriptor cleanup removes the UDP endpoint and releases its port.

Validation adds real syscall tests for bounded vectors, truncation, malformed
pointers, options, waiter registration/generation, timeout/signal wakeups and
socket file I/O. Native QEMU tests cover fork/dup ownership, delayed loopback
receive, real alarm interruption, SIGKILL and legacy-kill cleanup, and two-NIC
UDP echo including bootstrap broadcast and maximum-size payloads:

```sh
make build
make test
python3 scripts/qemu_stack_validation.py --udp
python3 scripts/qemu_stack_validation.py --sockets  # loopback, no NIC
```


### User-facing UDP echo diagnostics (#72)

`netctl udp client HOST PORT [MESSAGE ...]` sends one bounded datagram through
a connected UDP socket and verifies the exact reply. `netctl udp server ADDRESS
PORT [COUNT]` binds an explicit IPv4 address and echoes complete datagrams,
including empty and binary payloads, up to the 1472-byte transport bound.
Optional count bounds successful echoes; otherwise the server runs until a
signal. Both close their descriptor on exit and handle SIGINT/SIGTERM without
retaining the bound port. The server uses a short receive timeout to cover
signals arriving just before blocking; send and client-receive timeouts are
three seconds. There are no new syscalls, protocol changes or init services.
See [UDP usage](../userspace/network.md#udp-echo-tools) for commands and limits.

`make test-netctl` includes real local host-socket tests of the unmodified UDP
command implementation: CLI bounds, DNS, word joining, empty/binary/maximum
payloads, truncation, incorrect/source-mismatched replies, timeouts, port
conflicts, signals and cleanup. Native validation runs the installed commands
with both QEMU user networking and no NIC:

```sh
python3 scripts/qemu_udp_tools_validation.py
python3 scripts/qemu_udp_tools_validation.py --loopback
```

The first run also exchanges empty/binary/MTU datagrams with a host client via
UDP forwarding, and connects the guest client to controlled host echo and
silent sockets. Both runs verify Ctrl+C, exit status and rebinding the port.
The existing `/bin/net_stack_check udp` protocol regression harness remains
available independently.

## DHCPv4 client (#436)

Boot configuration now starts DHCP on eth0 by default (see #444 below).
For an interface left unmanaged by the file, start a manual client from Mosh:

```sh
netctl dhcp 0 &
netctl dhcp 0 status
netctl ping 10.0.2.2
netctl dhcp 0 stop
```

`netctl dhcp 0 start` is equivalent to `netctl dhcp 0`. The client runs in the
foreground unless the shell's `&` is used. Keep it running: it owns renewal and
rebinding. Ctrl+C/SIGTERM requests a best-effort DHCPRELEASE and clean exit;
`stop` requests the same operation and waits at most three seconds. RELEASE
allows up to 500 ms for a pending ARP resolution before cleaning up. A stopped
(SIGSTOP/job-control) client must be resumed to process that request, or killed.
Final close, including SIGKILL, removes its effective configuration. No orphan
process/daemon support is required. The #444 service reuses this engine directly
for each managed interface; manual clients remain independently usable.

Existing static configuration is not replaced silently. To switch to DHCP:

```sh
netctl config 0 0.0.0.0 0.0.0.0
netctl dhcp 0 &
```

The default QEMU user network normally supplies address `10.0.2.15/24`, gateway
`10.0.2.2`, and DNS `10.0.2.3`. `status` reports state, link, effective address,
mask, gateway, server, up to three DNS addresses and remaining lease time.
DNS addresses feed the libc resolver implemented by #437. `/etc/network.conf` supplies automatic startup through #444, described below.
Leases themselves are not persisted; each boot negotiates a new lease.

The portable client engine in `app/netctl/dhcp_client.c` performs
DISCOVER/OFFER/REQUEST/ACK/NAK, unicast renewal at T1, broadcast rebinding at T2,
and acquisition again after lease expiry or link changes. Correlated ICMP network
errors leave retry/rebinding policy with the client instead of terminating it. It binds UDP port 68
on the selected NIC, accepts only replies from UDP port 67, and checks BOOTP
identity, transaction ID, client MAC, server identity and message/state match.
Bootstrap broadcasts use source 0.0.0.0. Separate clients can run on eth0–eth3;
use distinct QEMU subnets/MACs for independent NICs. Explicit-interface unicast
routing selects that interface's routes, including its DHCP default route.

Packets are bounded to 576 DHCP bytes. Option parsing checks every length,
requires END, supports file/sname option overload, ignores unknown options,
and rejects duplicate supported options. ACKs must include a valid address,
mask, server and lease of at least four seconds. Missing T1/T2 default to half
and seven-eighths of the lease; invalid ordering is rejected. Infinite leases
are supported. Option concatenation, retained leases/INIT-REBOOT, DHCPDECLINE
and ARP duplicate-address detection are outside this initial client.

Acquisition/request phases send at most four attempts, with 4/8/16/32-second
backoff plus up to one second of jitter, then wait 60 seconds before retrying.
NAK clears the configuration and waits at least ten seconds before restarting.
Renewal/rebinding retries use half the remaining phase time, clamped to 1–60
seconds. There are no unbounded packet queues or blocking network waits. The
client polls at 100 ms and processes at most eight datagrams per iteration.

The `/dev/netctl` DHCP ABI in `<menios/net.h>` separates negotiation from
configuration lifetime. CLAIM grants exclusive ownership to an open file
(description shared by dup/fork), reserves a route slot and rejects duplicate
clients or static addresses. APPLY validates the complete lease and atomically
installs address/mask, a default route (metric `100 + interface index`) and DNS.
The lowest index wins among DHCP defaults; existing static route metrics are
preserved. STATE/GET expose progress and effective configuration, STOP requests
shutdown, and CLEAR removes a lease while retaining the claim for retries.
Static configuration/route edits cannot overwrite a claimed interface or its
reserved route. Invalid APPLY leaves the previous configuration intact.

The network worker enforces the effective lease deadline and link generation,
independently of client scheduling. Expiry or down/up clears address, route,
ARP state and DNS even if the client is suspended; final file close also releases
the claim and route reservation. Another NIC's lease and static routes survive.
Renewing an unchanged address/mask keeps the ARP cache and in-flight traffic.

Validation:

```sh
make test-socket       # DHCP parser/timers and kernel configuration lifetime
make build
python3 scripts/qemu_dhcp_validation.py --usernet
python3 scripts/qemu_dhcp_validation.py
```

The usernet run verifies acquisition against QEMU's DHCP server, gateway ping,
duplicate-client rejection, stop/restart and SIGKILL cleanup. The two-server
run verifies independent NICs, malformed replies, a missing server followed by
retry, renewal, forced rebinding, expiry/route failover, link down/up, release
and process cleanup. All native runs use a disposable disk snapshot.

Protocol references: [RFC 2131](https://www.rfc-editor.org/rfc/rfc2131) and
[RFC 2132](https://www.rfc-editor.org/rfc/rfc2132).


## Persistent boot policy (#444)

`config/network.conf` is the versioned image template. Its default selects DHCP
for eth0. `make build` creates `/etc` and installs it as `/etc/network.conf`.
Override the template with a readable path inside the checkout:

```sh
make build NETWORK_CONFIG=test/fixtures/network-static.conf
```

The override is passed through to Docker on non-Linux hosts. A missing override
fails before the existing image is removed. A fresh `make build` recreates the
entire disk and takes the template/override; it does not preserve guest files.
Guest edits survive shutdown/reboot of the **same writable image**. There is no
incremental configuration installer that overwrites guest edits. `make run`
starts the existing disk and does not build it. Back up a disk containing useful
guest files before rebuilding it.

### File format

```ini
version=1

[eth0]
method=dhcp
# Optional override of DHCP-provided DNS; omit to accept the lease's servers.
# dns=1.1.1.1,8.8.8.8
metric=100

[eth1]
method=static
address=10.0.3.15
netmask=255.255.255.0
gateway=10.0.3.2
dns=10.0.3.3
metric=101

[eth2]
method=disabled
```

Only regular files are accepted, so a device cannot block the loader waiting for
terminal input. The complete file is bounded to 4096 bytes, each line to 256 bytes, and sections
to eth0–eth3. Names follow driver enumeration; there is no stable MAC matching
or hotplug in this version. Syntax is ASCII. Blank lines, spaces/tabs around
keys/values, CRLF, and full-line/inline `#` or `;` comments are accepted.
`version=1` must occur exactly once before any section. Sections and keys cannot
repeat; unknown sections/keys, control bytes, unknown methods, incomplete static
addresses, invalid masks, off-subnet gateways and malformed DNS lists are errors.
Diagnostics include the file, line and interface when applicable.

- `method=dhcp`: no address/netmask/gateway fields; optional `dns` and `metric`.
- `method=static`: address and contiguous netmask required; gateway, DNS and
  metric optional. A gateway must be another unicast host on that subnet.
- `method=disabled`: accepts no other keys; removes effective address, owned
  default route and DNS, while the physical device remains present.
- `dns`: one to three comma-separated unicast IPv4 addresses. Omit it for no
  static DNS or to accept DHCP servers. There is no implicit public fallback.
- `metric`: 0–65535, default `100 + interface index`. Lower metrics win among
  equally specific routes, ties select the first interface. Connected routes
  remain more specific than default routes. Other interfaces' manual routes
  survive; a changed managed interface loses its previous routes as part of
  address reconfiguration.

An absent interface is reported and skipped; the file is still validated in
full, including that section. An unmentioned interface is left unmanaged on
first apply. Removing a previously managed section disables that interface and
then relinquishes management. Invalid files are rejected as a
whole and do not partially apply their valid sections.

### Boot, reload and recovery

Init has a fixed entry for `/bin/netctl network serve`; it contains no IP,
interface list, method or DNS settings. This child reads `/etc/network.conf`
after filesystems/devices are available. It hosts at most four independent DHCP
engines and never forks lease children. Init starts the shell independently and
checks the service with nonblocking waitpid. A shell exit/respawn does not
restart the network service or reapply the file. No `.moshrc` hook is used.

Missing/malformed files leave the service available for a later valid reload.
No NIC, link down, or no DHCP server does not block the shell or select an
arbitrary static address. DHCP acquisition/retries/renewal remain with the
bounded client. A service failure clears its effective managed configuration;
init waits about five seconds and restarts it, with at most three launches per
boot. Recovery reapplies the last successfully accepted policy held in memory,
not a potentially stale/invalid file. The shell remains available if that
restart budget is exhausted.

```sh
netctl network validate                  # parse /etc/network.conf, no changes
netctl network apply                     # submit the default file
netctl network reload                    # same operation, useful after editing with moe
netctl network validate /tmp/test.conf
netctl network apply /tmp/test.conf       # temporary policy, does not rewrite /etc
netctl network status                    # effective address/DNS and request state
netctl dhcp 0 status                      # DHCP lease and advertised DNS
```

`apply`/`reload` parse the entire file before submitting a bounded request to the
running service. It prepares newly needed UDP sockets before COMMIT. The kernel
then checks ownership, all values and route capacity under one network lock;
on success the address/default-route/DNS update is atomic. Parse, socket or
commit failures preserve the previous policy and effective configuration.
Repeated application of an unchanged file preserves active leases and ARP state;
it does not duplicate clients or routes. Requests are serialized (one pending),
and the CLI waits at most five seconds for a result. A pending result should be
inspected with `status` before retrying; completion does not wait for a DHCP offer.

A manually started DHCP client is not taken over. Stop it before applying a
section that manages its interface. `netctl dhcp INDEX stop` also stops a managed
lease; it remains stopped until the next apply/reload or boot. Changed/removed
DHCP sections revoke the old local lease during the atomic transition; a RELEASE
is not promised on reload or process failure. Explicit stop retains the bounded
best-effort RELEASE behavior. Static and DHCP settings can be mixed on distinct
NICs; use distinct QEMU subnets and MACs when testing them.

`NET_POLICY_CLAIM/GET/REQUEST/COMMIT` in `<menios/net.h>` expose the bounded service
ownership/request contract. The claim belongs to an open file description;
final close releases ownership and effective managed configuration. The applied
policy stays available for service recovery until reboot. `NET_DNS_GET` returns
up to three effective servers per interface and their source: none, static,
DHCP or file override. A DHCP `dns=` override wins over leased servers while that
lease has an effective address; lease loss removes effective DNS. The DHCP lease
query still reports the server's advertised addresses. Static DNS is removed
when the interface is cleared/reconfigured. This supplies configuration to the libc resolver (#437), which performs
hostname resolution above the policy layer.

### Validation

```sh
make test-socket
make build
python3 scripts/qemu_network_validation.py
python3 scripts/qemu_network_validation.py --mode missing
python3 scripts/qemu_network_validation.py --mode malformed
python3 scripts/qemu_network_validation.py --mode none
python3 scripts/qemu_network_validation.py --mode no-server
python3 scripts/qemu_network_validation.py --mode link-down
python3 scripts/qemu_network_validation.py --mode disabled
python3 scripts/qemu_network_validation.py --mode static
# After building with NETWORK_CONFIG=test/fixtures/network-static.conf:
python3 scripts/qemu_network_validation.py --mode static --keep-config
```

The fixture editor uses `debugfs` for the ext2 root and mtools for a FAT-only image. Native runners copy
the source image before installing test policies. The full network run tests
boot DHCP, mixed static/DHCP, DNS precedence, route preference, invalid/identical
reloads and init recovery after killing the service. It edits the guest's real
`/etc/network.conf`, closes QEMU, boots the same copy, and verifies persistence
and shell respawn without duplicate network initialization. Negative modes
verify a usable shell in missing-file, malformed-file, absent-NIC, no-server,
link-down and disabled scenarios. Existing controlled Ethernet/UDP/DHCP runners
install an empty policy in their disposable copy so automatic DHCP does not
interfere with protocol fixtures. The source image is never modified by tests.

## TCP transport

The kernel integrates the unmodified TCP core of lwIP 2.2.1 (BSD license), pinned
in `lib/lwip/README.menios`. Only its TCP engine, packet storage and checksums are
built. Existing meniOS Ethernet, ARP, IPv4 validation, route selection, ICMP, UDP,
DHCP and policy remain responsible for their respective layers. The port supplies
routing/output and sets validated IP metadata before `tcp_input`; lwIP's IP input,
socket API and other protocols are not compiled.

`include/kernel/tcp.h` exposes opaque endpoints using host-order IPv4 addresses
and ports. All endpoint calls and callbacks run under `net_lock`; none sleeps.
The network worker advances TCP timers every 250 ms and retries queued output
when ARP resolves. Local packets use a bounded deferred queue to prevent recursive
ACK delivery while the sender is updating its lists. Reconfiguration invalidates
connections whose source address disappeared. No user-visible ABI is exposed by
this transport layer alone.

Bounds: 64 endpoint handles, 64 TCP PCBs including active/TIME-WAIT connections,
16 listeners, at most 8 completed accepts per listener, 8 KiB receive/send windows,
512 segment descriptors, 128 receive packet buffers, and a 512 KiB fixed heap.
The upstream pool may reclaim older closing or lower-priority connections under
pressure; the port propagates this as a connection error. Receive and out-of-order
storage are bounded; a full receive window applies backpressure. All payloads are
copied, so user buffer lifetime is independent of retransmission.

TCP provides active/passive open, checksum/header/sequence validation, negotiated
MSS (at most MTU minus 40), ordered delivery, duplicate handling, out-of-order
queues, zero-window probing, RTT/RTO estimation and exponential retransmission,
slow start/congestion avoidance, half-close, FIN/RST and TIME-WAIT cleanup.
Window scaling, timestamps, SACK, keepalive options and IP fragmentation remain
outside this initial interface. Nagle is disabled; advertised windows are unscaled.
Initial sequence jitter uses monotonic timing and a PRNG, not a cryptographic RNG.

Run `make test-tcp` for deterministic peer tests covering lost SYN, retransmission,
invalid ACK/reset, sequence wraparound, reordering/duplication, MSS, receive-window
exhaustion/reopening, 128 KiB integrity, limits, timeouts and reconfiguration.
`make TCP_SELFTEST=1 build` followed by
`python3 scripts/qemu_stack_validation.py --tcp-kernel --cpus 2` runs an opt-in
kernel stream/half-close test in a disposable QEMU instance. Rebuild with
`TCP_SELFTEST=0` for normal use. The test never opens a production test device.

## TCP stream socket ABI

`socket(AF_INET, SOCK_STREAM, 0)` (or `IPPROTO_TCP`) creates a stream socket.
`bind`, `listen`, `accept`, `connect`, `send`/`recv`, `sendmsg`/`recvmsg`, descriptor
`read`/`write`, `shutdown`, `getsockname` and `getpeername` are implemented. IPv4
sockaddr fields use network byte order. Listeners accept wildcard or local
addresses; automatically bound clients use ephemeral ports. `accept` creates a
blocking descriptor without CLOEXEC, inherits receive/send timeouts, and reserves
resources/validates output pointers before consuming the pending connection.

Streams preserve bytes, not write boundaries. I/O may return a positive partial
count (at most 8192 bytes per operation); callers must loop when a complete record
is needed. Scatter/gather validates at most 16 vectors and 64 KiB total before
transferring a bounded prefix. Ancillary data, stream `MSG_TRUNC`, `MSG_WAITALL`,
addressed stream sends and unsupported options are rejected. `MSG_PEEK`,
`MSG_DONTWAIT`, and send-side `MSG_NOSIGNAL` are supported.

`SHUT_WR` queues FIN after accepted bytes; the peer reads buffered data before EOF
and can still send its reply. `SHUT_RD` discards and acknowledges received data;
`SHUT_RDWR` combines both. Writing after local write shutdown reports `EPIPE` and
queues `SIGPIPE`, unless `MSG_NOSIGNAL` is supplied. Reset and refused connection
errors propagate to I/O and `SO_ERROR`; a successful full-size `SO_ERROR` read
clears that pending diagnostic (the failed transport itself is not reusable).

`O_NONBLOCK` is shared through dup/fork. Connect returns `EINPROGRESS` while the
handshake runs and `EALREADY` on another attempt during it; getpeername succeeds
once established, and SO_ERROR reports asynchronous failure. Readiness is available
through [poll()](poll.md) for sockets, pipes and regular files; select/epoll are not
implemented. Blocking I/O/accept honor SO_RCVTIMEO/SO_SNDTIMEO, returning
EAGAIN on expiry and EINTR on a signal. Blocking connect uses SO_SNDTIMEO; its wait
expiry returns EINPROGRESS and the handshake continues, as does a connect wait
interrupted by a signal. Close the socket to cancel it. The transport's SYN retry
limit eventually reports ETIMEDOUT independently of a caller waiting.

Supported SOL_SOCKET options: SO_TYPE, SO_ERROR, SO_ACCEPTCONN (read only),
SO_RCVTIMEO and SO_SNDTIMEO. TCP tuning options, SO_REUSEADDR, SO_LINGER and explicit
SO_BINDTOIFINDEX are not exposed in this version; bind a local IP to select a
source/interface. Final descriptor close detaches callbacks before releasing the
socket; protocol-owned FIN/TIME-WAIT state can outlive that file within fixed pools.

`make test-tcp` includes syscall, pointer/allocation failure, accept-queue, partial
I/O, scatter/peek, signal, timeout and fork/dup lifetime tests. Build normally and
run `python3 scripts/qemu_tcp_validation.py` for native loopback plus an independent
host echo server through QEMU/e1000, each transferring and checking 128 KiB.

## TCP diagnostics and user tools

`NET_TCP_SNAPSHOT` on `/dev/netctl` accepts a version-1 `net_tcp_snapshot_t` from
`<menios/net.h>`. Read-only opens are sufficient. It returns at most 80 rows,
covering the configured 64 stream and 16 listener protocol slots. Each row contains
local/peer IPv4 addresses and ports in host order, a stable public state number,
application receive bytes, queued/unacknowledged send bytes and pending accepts.
Unused fields/rows are zeroed. Invalid versions return EINVAL; invalid or read-only
output mappings return EFAULT. The full result is validated before copying.

The snapshot enumerates bound, active, TIME_WAIT and listener lists while holding
the network lock, then releases the lock before copying to userspace. Listener
structures are traversed with their own type; no stream-only fields or kernel
pointers are exposed. It includes transport state surviving final descriptor close,
but excludes sockets without a bound/active protocol entry. Receive counts cover
application-buffered bytes, not out-of-order packets retained inside the transport.
Pending accepts count completed handshakes, not SYN backlog. PID ownership is not
reported because descriptors may be shared through fork/dup.

`netctl tcp show` formats that snapshot. `netctl tcp client` verifies bounded echo
messages; `server` handles sequential binary echo sessions; `connect` pumps files
or pipes in both directions with fixed buffers, partial I/O and write-half-close.
See [network usage](../userspace/network.md) for syntax, exit statuses and timeouts.
The pump uses nonblocking sockets and pipes with a five-millisecond retry interval;
[poll()](poll.md) is also available to new clients; this tool retains its bounded
retry loop. Pipe F_GETFL/F_SETFL supports O_NONBLOCK shared
by duplicated/inherited descriptors. Empty reads and full writes return EAGAIN;
EOF and EPIPE retain their normal meaning. Nonblocking writes up to the 4096-byte
pipe capacity are all-or-nothing; larger writes can return a partial count. The
tool restores inherited pipe flags before exiting. Regular file I/O stays blocking.

Validation:

```sh
make test-tcp test-netctl
python3 scripts/qemu_tcp_tools_validation.py
python3 scripts/qemu_tcp_tools_validation.py --loopback
```

Host tests cover snapshot states, queue counts, full tables, stream integrity,
fragmented replies, 256 KiB file/pipe transfers, refusal, timeouts, signals, listener
conflicts and broken output. Native runs use disposable disk copies and local peers:
128 KiB loopback transfers, file/pipe redirection, snapshot ioctl validation,
Ctrl+C/port reuse, and (with e1000) transfers in both directions through QEMU user
networking. Received files are compared byte-for-byte after QEMU stops.
`/bin/net_stack_check tcp-diagnostics` also checks nonblocking pipe syscall semantics,
shared flags, snapshot output permissions, listener queues and nonconsuming reads.

## DNS resolver

The libc stub resolver implements `getaddrinfo`, `freeaddrinfo`, `getnameinfo` and
`gai_strerror` in `<netdb.h>`. It resolves IPv4 A and reverse PTR records through a
recursive server; CNAME chains are bounded. `AF_UNSPEC` returns IPv4 results.
Numeric addresses/services and `localhost` need no network. Supported hints are
AI_PASSIVE, AI_CANONNAME, AI_NUMERICHOST and AI_NUMERICSERV, with TCP/UDP socket types.
Named services (such as `http`) are not implemented: pass a numeric port such as
`"80"`. getnameinfo returns a numeric service and supports NI_NUMERICHOST,
NI_NUMERICSERV, NI_NAMEREQD, NI_NOFQDN and NI_DGRAM. IPv6, search domains, hosts-file
lookup, mDNS, DNSSEC and a recursive DNS server are not part of this delivery.

Persistent servers belong to **`/etc/network.conf`**, using the existing policy:

```ini
version=1
[eth0]
method=dhcp
dns=1.1.1.1,8.8.8.8
```

With `dns`, these servers override the DHCP-provided list. Without `dns`, DHCP
servers are used. `method=static` accepts the same key. Apply guest edits with
`netctl network reload`. The resolver reads NET_DNS_GET and the interface address
on each lookup; configuration/source changes invalidate its cache. Interface
DNS queries bind the source address and, for UDP, its interface. TCP source-bound
routing also honors that NIC's routes. No `/etc/resolv.conf` is created or needed.

For standalone applications without DHCP or the network service,
`<menios/resolver.h>` provides `menios_resolver_configure(servers, count)` with up
to three `sockaddr_in` recursive servers in network byte order (port zero means
53). This override is process-local and does not modify network.conf. Count zero
restores automatic policy. `menios_resolver_flush()` clears the process-local cache.

Examples in Mosh:

```sh
netctl resolve example.com
netctl reverse 1.1.1.1
netctl ping example.com
```

The protocol follows RFC 1035 query/compression formats and RFC 7766 TCP framing.
UDP responses are limited to 512 bytes (no EDNS); a matching TC response is retried
over TCP with a two-byte network-order length and a 4096-byte response ceiling.
The parser validates source/transaction/question, header flags, every record's
bounds, and compression chains without recursion. It only uses matching answer
records; unrelated additional addresses do not enter the cache. TCP length-prefix
and payload reads tolerate partial transfers. Transaction IDs mix timing/PID and
PRNG state; this is not a cryptographic randomness guarantee.

Bounds: 64 records per response, eight IPv4 addresses per result, eight in-message
CNAME steps, four query-chain steps, 16 cache entries, two attempts per server,
one second per exchange and six seconds for an entire resolution including CNAME
and TCP fallback. Up to twelve effective per-interface servers can be considered
within that total deadline. Malformed/negative replies are not cached. Positive
TTL expiry uses the shortest participating TTL, capped at 24 hours; zero-TTL data
is never cached. The cache is per process and follows monotonic time.

EAI_NONAME means NXDOMAIN/no requested data or an invalid/non-numeric name when
numeric-only was requested. EAI_AGAIN means unavailable servers or timeout;
EAI_FAIL means malformed/unsupported DNS response. EAI_SYSTEM preserves errno for
system-call interruption/failure; EAI_MEMORY, EAI_FAMILY, EAI_SOCKTYPE, EAI_SERVICE,
EAI_BADFLAGS and EAI_OVERFLOW cover their respective API errors. Use gai_strerror
for display. A signal interrupts waiting; all temporary sockets are closed.

`make test-dns` covers packet mutations, compressed-name loops, TTL/cache changes,
source/ID matching, fragmented TCP reads, allocation failure, configuration,
CNAME, PTR, negative replies and timeouts. The wire parser also passes ASan/UBSan.
`python3 scripts/qemu_dns_validation.py` runs a controlled Ethernet/DNS peer,
checks native A/PTR and TCP fallback, counts cache/retry traffic, validates
two-NIC source routing with competing default routes, and reloads a changed `/etc/network.conf` while the same client process remains alive.

## TLS client

Mbed TLS runs in the application process. The SDK adapter borrows a connected TCP descriptor, maps nonblocking send/receive to Mbed TLS callbacks and bounds poll waits using monotonic deadlines. X.509 verification uses the original DNS hostname, the locally provisioned trust anchors and UTC confirmed from the QEMU host at boot or manually by the operator. The kernel supplies entropy through getrandom and carries the encrypted TCP stream. libcurl uses its own nonblocking connection filters with Mbed TLS. Its handshake and cryptographic random callbacks use the SDK’s PSA external RNG, which requests fresh bytes from the kernel. [Deployment and SDK contract](../userspace/tls.md)

## Unix domain sockets

Use `socket(AF_UNIX, SOCK_STREAM, 0)` for a connected byte stream or
`SOCK_DGRAM` for individually addressed messages. Both use `sockaddr_un`
from `<sys/un.h>`. Pathnames resolve through the VFS. Bind a pathname on
tmpfs, for example `/tmp/menios-compositor`. Its socket inode survives the
last close until the application unlinks it. Unlink and rebind leave existing
connections intact. Connecting to a pathname requires the owner write bit.
For an abstract address, start `sun_path` with a zero byte and pass the exact
address length. All following bytes, including embedded zeros, identify the
endpoint. Its name is released on final close.

Streams support listen/accept, partial reads and writes, shutdown and EOF.
When a connected peer calls `shutdown(SHUT_RD)`, a sender waiting for
`POLLOUT` receives `POLLERR`. Sending to that peer fails with `EPIPE`.
The peer can still send data back over the connection.
Datagrams preserve message boundaries, including empty messages. A short
datagram read consumes one message. `MSG_PEEK` preserves the message and
`MSG_TRUNC` returns the original length. Both types support `poll`,
`O_NONBLOCK` and per-operation `MSG_DONTWAIT`. The transport admits 64 live
endpoints and eight queued messages per endpoint. A stream operation transfers
up to 8192 bytes and a datagram holds up to 1536 bytes.

Use `sendmsg` and `recvmsg` with `SOL_SOCKET/SCM_RIGHTS` to share up to 16
open file descriptions per message. Include a payload byte on streams. The
queue retains the files until receipt or disposal. The receiver gets its own
descriptor numbers and can request `MSG_CMSG_CLOEXEC`. Check `MSG_CTRUNC`
before using received metadata. A transfer that would create an ownership
cycle through queued sockets returns `ELOOP`.

Enable `SO_PASSCRED` to receive `SCM_CREDENTIALS` with the sending process
group leader's PID. UID and GID are zero in the current single-user kernel.
`SO_PEERCRED` on a connected stream reports the peer credentials recorded
at connection establishment. See the [guest IPC check](../../test/user_ipc_check.c).
