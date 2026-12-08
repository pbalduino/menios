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
network and upstream services. `netctl ping` sends one echo request and prints
RTT in microseconds; count/size options and aggregate loss statistics are not
implemented yet. There is no separate `ping` executable in this delivery.

`netctl ping 127.0.0.1` works without a NIC, but only verifies local loopback.
Successful gateway/external pings additionally exercise configuration and
routing. Name resolution requires effective DNS servers; a numeric ping does not.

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

Changes saved on FAT32 survive reboot of **the same disk**. `make build`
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
IPv6, forwarding, fragmentation/reassembly, TLS, DNS search domains/DNSSEC and
general-purpose UDP/TCP command-line clients remain outside this delivery.
