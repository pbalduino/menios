# Network usage

meniOS provides an e1000 driver, Ethernet/ARP, host IPv4, routing, ICMP,
UDP/TCP sockets, DHCPv4 and DNS resolution. `netctl` is the guest command for
configuration and diagnostics. The default image configures eth0 through DHCP
at boot, using `/etc/network.conf` and an init-supervised service.

For API contracts, limits and protocol tests, see
[Network subsystem](../architecture/network.md). Remaining tools and extensions
are tracked in [issue #431](https://github.com/pbalduino/menios/issues/431).

## Quick start

Build and start QEMU on the host:

```sh
make build
make run
```

`make run` adds an Intel e1000 (82540EM). In Mosh, inspect the interface and wait
for DHCP to report `bound` before testing an external destination:

```sh
cat /proc/netdev
netctl network status
netctl dhcp 0 status
netctl show 0
netctl routes 0
netctl ping 10.0.2.2
netctl resolve example.com
netctl ping example.com
netctl reverse 1.1.1.1
```

On QEMU's default user network, the lease normally supplies `10.0.2.15/24`,
gateway `10.0.2.2` and DNS `10.0.2.3`. Internet access still depends on the host
network and upstream services. There is no separate `ping` executable; use
`netctl ping`.

`netctl ping 127.0.0.1` works without a NIC, but only verifies local loopback.
Successful gateway/external pings additionally exercise configuration and
routing. Name resolution requires effective DNS servers; a numeric ping does not.

## Ping options and statistics

```sh
netctl ping 10.0.2.2 -c 4
netctl ping example.com -c 3 -s 56
netctl ping -c 2 -s 1472 127.0.0.1
```

`netctl ping HOST [-c COUNT] [-s BYTES]` accepts an IPv4 address or hostname.
Options may appear before or after the host. `-c` selects 1–1000 probes
(default 1); `-s` selects 0–1472 ICMP payload bytes (default 32), excluding
IP and ICMP headers. The maximum fits a 1500-byte MTU without fragmentation.
Unknown, repeated or malformed options are rejected before any probes start.

Probes run sequentially with a three-second timeout and a one-second pause
between completed probes. Each reply reports RTT in microseconds, probe
sequence and payload size. Failures report the sequence and error; a timeout
does not prevent subsequent probes. Hostnames are resolved once per invocation.

The final summary reports transmitted/received counts, packet loss to one
decimal place, and minimum/average/maximum RTT for successful replies. RTT
values use integer microseconds; the average and loss percentage are truncated.
No RTT summary is printed when there are no replies. Transmitted counts are
requests accepted by the kernel; a request can still fail during routing or ARP
resolution before reaching the wire.

Ctrl+C stops probing, closes the diagnostic handle and prints the statistics
collected so far. An interrupted outstanding request counts as unanswered.
Exit status is `0` when every requested probe received a reply, `1` on loss or
an operational error, `2` for invalid arguments, and `130` after Ctrl+C during
probing. Check it with `echo $?` in [Mosh](mosh.md).

## UDP echo tools

Start a local echo server in the background:

```sh
netctl udp server 127.0.0.1 9000 &
```

Wait for `udp echo server: 127.0.0.1:9000 ready`, then send a message:

```sh
netctl udp client 127.0.0.1 9000 hello meniOS
```

The client sends one datagram, verifies the reply byte for byte, and prints
its size and contents. Words after the port are joined with single spaces.
Omitting the message sends an empty datagram:

```sh
netctl udp client 127.0.0.1 9000
```

The complete syntax is:

```text
netctl udp client HOST PORT [MESSAGE ...]
netctl udp server ADDRESS PORT [COUNT]
```

The client accepts an IPv4 address or hostname. The server requires a numeric
local IPv4 address: `127.0.0.1` for loopback, a configured interface address,
or `0.0.0.0` for all local IPv4 addresses. Ports range from 1 to 65535.
For example, `netctl udp server 0.0.0.0 9000 3` exits after echoing three
datagrams. Optional `COUNT` ranges from 1 to 1000; without it the server
continues until interrupted. An idle finite-count server waits for traffic.

Payloads are limited to 1472 bytes. The server preserves empty and binary
datagrams and discards truncated/oversized input. The client reads its message
from arguments; file input and stream forwarding are not implemented.
[Mosh's input-line limit](mosh.md#limits-and-validation) still applies to
interactive commands.

The client resolves the host once, connects its UDP socket to that peer, and
accepts replies only from that address/port. A truncated or different reply
fails validation. Sending and waiting for a reply each have a three-second
timeout; the client does not retransmit. UDP does not guarantee delivery.

Ctrl+C stops a foreground command. For a background server, use `jobs` and
`fg %N` to bring that job forward before Ctrl+C, or send SIGTERM to its PID.
The server prints its successful echo count and releases the socket/port.
Exit status is `0` on success, `1` on an operational error or invalid echo,
`2` for invalid arguments, `130` after SIGINT, or `143` after SIGTERM while
serving/probing. Run `echo $?` immediately after a foreground command to inspect it.

On QEMU user networking, inbound host tests need UDP port forwarding. For a
guest at `10.0.2.15`, launch on the host with:

```sh
make run QEMU_NET='-netdev user,id=n0,hostfwd=udp:127.0.0.1:19000-10.0.2.15:9000 -device e1000,netdev=n0'
```

Then start `netctl udp server 0.0.0.0 9000` inside meniOS. A host UDP client can
send to `127.0.0.1:19000` and receive the same datagram back. Adjust the guest
address in `hostfwd` when using a different static address or DHCP lease.

## TCP echo and stream tools

Start a sequential echo server in Mosh, then test it and inspect its listener:

```sh
netctl tcp server 0.0.0.0 9100 &
netctl tcp client 127.0.0.1 9100 hello TCP
netctl tcp show
```

`client HOST PORT [MESSAGE ...]` resolves IPv4 names, joins message arguments with
spaces, sends up to 4096 bytes and verifies the complete echo. Omitting the message
checks an empty stream and EOF. This command expects an echo service; use `connect`
for other stream protocols. Ports must be 1–65535.

`server ADDRESS PORT [COUNT]` binds a numeric IPv4 address, with `0.0.0.0` meaning
all local addresses. It echoes binary data, accepts one connection at a time and
keeps listening after a client fails. An optional count (1–1000) limits accepted
connections, including failed ones; without it, the server runs until interrupted.
The final summary reports handled and failed connections. An idle client expires
after five seconds, releasing the server for the next client.

`connect` copies standard input to TCP and the reply to standard output without
adding text. Input and output must be regular files or pipes. For example:

```sh
netctl tcp connect 127.0.0.1 9100 < /home/input.bin > /home/reply.bin
cat /home/input.bin | netctl tcp connect 127.0.0.1 9100 > /home/reply.bin
```

This mode uses fixed buffers and supports streams larger than the TCP window. It
sends and receives concurrently, preserves binary bytes and handles partial I/O.
Input EOF closes the sending direction; the command continues receiving until
peer EOF. The connection wait and transfer idle timeout are five seconds; progress
resets the transfer deadline. Interactive terminal input, TLS and a general-purpose
netcat listener are not included. The supplied listener is an echo service.

Ctrl+C stops a foreground command with status 130; SIGTERM returns 143. Both close
the sockets. Usage errors return 2, operational errors return 1, and successful
completion returns 0. A finite server returns 1 if any accepted connection failed.
Diagnostics go to stderr in `connect` mode, leaving stdout suitable for files.

`netctl tcp show` displays `STATE LOCAL PEER RECV-Q SEND-Q PENDING`. Receive queues
count bytes waiting for the application; send queues count queued/unacknowledged
bytes. `PENDING` is the listener's completed connections waiting for accept.
`BOUND`, handshake, connected, closing and `TIME_WAIT` entries can appear. A
`TIME_WAIT` entry may remain after the command exits. This is a system-wide
snapshot with no PID ownership column; a socket can be shared through fork/dup.

To reach the guest server from a local host client, start QEMU with TCP forwarding:

```sh
make run QEMU_NET='-netdev user,id=n0,hostfwd=tcp:127.0.0.1:19100-10.0.2.15:9100 -device e1000,netdev=n0'
```

Run the server above inside meniOS, then connect the host client to
`127.0.0.1:19100`. Adjust the guest address if its configuration differs. To reach
a host echo service from the guest, use `netctl tcp client 10.0.2.2 PORT MESSAGE`.

## Persistent configuration

Open the policy with [moe](moe.md):

```sh
moe /etc/network.conf
```

The minimal default is:

```ini
version=1
[eth0]
method=dhcp
```

Use Ctrl+S to save and Ctrl+Q to exit, then validate and apply:

```sh
netctl network validate
netctl network reload
netctl network status
```

Init starts `/bin/netctl network serve` and supervises its lifetime. Interface
settings come from the file; they are not hardcoded into init or `.moshrc`.
Starting another DHCP process for a managed NIC is unnecessary and is rejected.
Reload validates the complete file before changing effective state. An invalid
file keeps the previous working configuration. Unchanged reloads retain leases.

To override DHCP-provided DNS, add a comma-separated list (up to three servers):

```ini
version=1
[eth0]
method=dhcp
dns=1.1.1.1,8.8.8.8
```

Omitting `dns` accepts the DHCP list. There is no implicit public fallback and
no `/etc/resolv.conf`. `netctl network status` shows effective DNS; DHCP status
also shows the servers advertised by the lease. DNS resolution supports IPv4
A/PTR and bounded CNAME chains, with TCP fallback for truncated UDP replies.

A static QEMU user-network configuration is:

```ini
version=1
[eth0]
method=static
address=10.0.2.15
netmask=255.255.255.0
gateway=10.0.2.2
dns=10.0.2.3
metric=100
```

Use `method=disabled` with no other keys to clear the interface's managed
address, default route and DNS. This does not remove its physical device node.
The parser accepts eth0–eth3, a 4 KiB file, 256-byte lines and full-line/inline
`#` or `;` comments. It accepts CRLF, but moe's initial editor supports LF only;
keep guest-edited configuration in ASCII/LF. See the architecture reference for
complete validation and ownership rules.

The default image stores `/etc/network.conf` on ext2. Saved changes survive reboot of **the same disk**. `make build`
creates a new image from `config/network.conf`, replacing guest edits. To
choose a different image template, use a file inside the checkout:

```sh
make build NETWORK_CONFIG=test/fixtures/network-static.conf
```

## Temporary/manual configuration

For an unmanaged interface, direct commands set a temporary address and route:

```sh
netctl config 0 10.0.2.15 255.255.255.0
netctl gateway 0 10.0.2.2
netctl arp 0
netctl ping 10.0.2.2
```

Managed DHCP owns its address/routes. Change the file and reload to switch a
managed NIC between DHCP and static configuration. For a completely manual
workflow, remove its section and reload first. After relinquishing policy
ownership, clear any static address and start a manual client:

```sh
netctl config 0 0.0.0.0 0.0.0.0
netctl dhcp 0 &
netctl dhcp 0 status
netctl dhcp 0 stop
```

The client must keep running for renewal/rebinding. `netctl dhcp 0 start` is an
alias for `netctl dhcp 0`; `&` returns the Mosh prompt. The syntax is
`netctl dhcp 0 status`, not `netctl 0 status`. Stopping releases the effective
lease; a stopped managed client stays stopped until apply/reload or the next boot.

## Multiple NICs

Override `QEMU_NET` on the host with distinct e1000 MACs and subnets:

```sh
make run QEMU_NET='-netdev user,id=n0,net=10.0.2.0/24 -device e1000,netdev=n0,mac=52:54:00:12:34:56 -netdev user,id=n1,net=10.0.3.0/24 -device e1000,netdev=n1,mac=52:54:00:12:34:57'
```

Add `[eth1]` and `method=dhcp` to the policy, then reload. Interface indices in
`netctl` are zero-based. Names follow driver enumeration; stable MAC matching
and hotplug are not implemented. Up to four NICs are supported. Lower route
metrics win among equally specific routes; connected routes beat default routes.
`make run QEMU_NET='-nic none'` tests absence. Unsupported NICs do not block boot.

## HTTP transfers

Use `curl` for IPv4 HTTP/1.1 transfers, including authenticated HTTPS, redirects and binary uploads. The native tests use local HTTP and DNS servers, compare 1 MiB transfers and check cancellation, timeouts and downloads across a reboot. [curl and libcurl](native_tools.md#curl-and-libcurl)

## Troubleshooting and limits

| Observation | Check |
| --- | --- |
| `/proc/netdev` has only a header | QEMU must supply a supported `e1000`; e1000e/virtio-net are not supported |
| Link is up but ping fails | Check address, mask and route; link presence alone is not IP configuration |
| Loopback works, gateway fails | Check `netctl show 0`, `netctl routes 0` and `netctl dhcp 0 status` |
| Numeric ping works, hostname fails | Check effective DNS in `netctl network status`, then `netctl resolve NAME` |
| Manual DHCP reports busy | A client or the boot policy service already owns the NIC |
| Reload fails | Run `netctl network validate`; fix the reported line before reloading |
| Configuration disappears after a build | Rebuilds replace the disk; update the build template or reboot the existing disk instead |

UDP payloads are limited to 1472 bytes without IPv4 fragmentation. TCP provides
bounded active/passive streams, partial reads/writes and half-close. DNS is a
libc stub resolver using a recursive server, not a local recursive DNS service.
IPv6, forwarding, fragmentation/reassembly, DNS search domains/DNSSEC and
interactive terminal TCP sessions remain outside this delivery.

SDK applications can authenticate TCP peers and exchange encrypted data with the TLS 1.2 client with a seeded RNG, confirmed UTC and a trusted CA. The default QEMU launch supplies entropy and host UTC, and the standard disk includes Amazon Root CA 1. [TLS setup and socket API](tls.md)
