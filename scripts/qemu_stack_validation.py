#!/usr/bin/env python3
"""Validate the protocol stack with two isolated Ethernet peers and a disposable QEMU disk."""
import argparse
import json
from pathlib import Path
import select
import socket
import struct
import subprocess
import tempfile
import time
from qemu_network_image import network_image


def checksum(data):
    data = bytes(data)  # Padding for the checksum must not extend the packet itself.
    if len(data) % 2:
        data += b'\x00'
    value = sum(struct.unpack('!' + 'H' * (len(data) // 2), data))
    while value >> 16:
        value = (value & 65535) + (value >> 16)
    return (~value) & 65535


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--cpus', type=int, choices=(1, 2), default=2)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--tcp-kernel', action='store_true')
    mode.add_argument('--udp-kernel', action='store_true')
    mode.add_argument('--udp', action='store_true')
    mode.add_argument('--ipv4', action='store_true')
    mode.add_argument('--loopback', action='store_true')
    mode.add_argument('--sockets', action='store_true')
    mode.add_argument('--age', action='store_true', help='also wait for the real 60-second ARP expiry')
    parser.add_argument('--timeout', type=float, default=150)
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-stack-')).resolve()
    serial = out / 'serial.log'
    print(f'Artifacts: {out}', flush=True)
    with tempfile.TemporaryDirectory(prefix='mst-', dir='/tmp') as directory:
        peers = []
        guest_paths = []
        command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', str(args.cpus),
                   '-vga', 'std', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                   '-serial', f'file:{serial}', '-qmp', f'unix:{directory}/qmp,server=on,wait=off',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={network_image(args.image, directory)},format=raw,if=none,id=hd0',
                   '-rtc', 'base=utc,clock=host']
        if args.loopback or args.sockets or args.tcp_kernel:
            command += ['-nic', 'none']
        for i in range(0 if args.loopback or args.sockets or args.tcp_kernel else 2):
            peer = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
            peer.bind(f'{directory}/host{i}')
            peers.append(peer)
            guest_paths.append(f'{directory}/guest{i}')
            command += ['-netdev', f'dgram,id=net{i},local.type=unix,local.path={guest_paths[i]},'
                        f'remote.type=unix,remote.path={directory}/host{i}',
                        '-device', f'e1000,id=nic{i},netdev=net{i},mac=52:54:00:12:34:{0x56+i:02x}']
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            monitor = None
            try:
                start = time.monotonic()
                while not Path(f'{directory}/qmp').exists():
                    if process.poll() is not None or time.monotonic() - start > 10:
                        raise RuntimeError('QEMU startup failed')
                    time.sleep(.05)
                monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                monitor.settimeout(5)
                monitor.connect(f'{directory}/qmp')
                stream = monitor.makefile('rwb', buffering=0)
                stream.readline()

                def qmp(name, arguments=None):
                    request = {'execute': name}
                    if arguments is not None:
                        request['arguments'] = arguments
                    stream.write((json.dumps(request) + '\n').encode())
                    while True:
                        response = json.loads(stream.readline())
                        if 'return' in response:
                            return response['return']
                        if 'error' in response:
                            raise RuntimeError(response['error'])

                qmp('qmp_capabilities')
                sent_command = False
                requests, missing, replies = [0, 0], [0, 0], [0, 0]
                aging = False
                echo_sent, echo_replies = [0, 0], [0, 0]
                while time.monotonic() - start < args.timeout:
                    text = serial.read_text(errors='replace') if serial.exists() else ''
                    if any(word in text for word in ('STACK FAIL:', 'Page fault caught', 'User page fault',
                                                     'General protection', 'System halted', 'UDP KERNEL FAIL', 'TCP KERNEL FAIL')):
                        raise AssertionError('Guest failure; see serial.log')
                    if process.poll() is not None:
                        raise RuntimeError('QEMU exited unexpectedly')
                    if args.tcp_kernel and 'TCP KERNEL PASS' in text:
                        print('PASS native TCP kernel: 128 KiB and half-close', flush=True)
                        return
                    if 'UDP KERNEL PASS' in text:
                        assert echo_sent == [3, 3], echo_sent
                        print('PASS native UDP endpoints: two NICs, bootstrap broadcast, zero and MTU', flush=True)
                        return
                    if not args.udp_kernel and not args.tcp_kernel and not sent_command and ('[mosh] entering main loop' in text or '[mosh] main entry' in text):
                        time.sleep(2)
                        mode = 'udp' if args.udp else 'sockets' if args.sockets else 'loopback' if args.loopback else 'ip' if args.ipv4 else 'age' if args.age else ''
                        line = '/bin/net_stack_check ' + mode + ' > /dev/ttyS0'
                        for ch in line:
                            key = {'/': 'slash', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot',
                                   'S': 'shift-s'}.get(ch, ch)
                            qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                            time.sleep(.08)
                        qmp('human-monitor-command', {'command-line': 'sendkey ret 40'})
                        sent_command = True
                    if 'STACK aging neighbors' in text and not aging:
                        print('Waiting for real ARP cache expiry', flush=True)
                        aging = True
                    if 'STACK PASS:' in text:
                        if args.udp:
                            assert all(n >= 3 for n in echo_sent), echo_sent
                            print('PASS native UDP sockets: loopback and two NICs', flush=True)
                            return
                        if args.loopback or args.sockets or args.tcp_kernel:
                            print('PASS native socket ABI/libc' if args.sockets else 'PASS native loopback without NIC', flush=True)
                            return
                        if args.ipv4:
                            assert 'STACK IPv4 PASS' in text
                            if echo_replies != [1, 1]:
                                time.sleep(.05)
                            else:
                                assert echo_sent == [3, 2], echo_sent
                        assert requests == ([3, 3] if args.age else [2, 2]), requests
                        assert missing == [3, 3], missing
                        assert replies == [1, 1], replies
                        print('PASS two NICs: ARP requests/replies, malformed frames, raw coexistence, '
                              'bounded no-reply retries, reconfiguration' + (' and expiry' if args.age else ''), flush=True)
                        if not args.ipv4 or echo_replies == [1, 1]:
                            if args.ipv4:
                                print('PASS ICMP, MTU, longest-prefix/default routes and timeouts', flush=True)
                            return
                    if not peers:
                        time.sleep(.1)
                        continue
                    readable, _, _ = select.select(peers, [], [], .1)
                    for peer in readable:
                        i = peers.index(peer)
                        frame = peer.recv(65536)
                        assert len(frame) >= 42, frame.hex()
                        guest_mac = bytes.fromhex(f'5254001234{0x56+i:02x}')
                        peer_mac = bytes([2, 0, 0, 0, 0, i + 1])
                        guest_ip = bytes([10, 0, i + 2, 15])
                        peer_ip = bytes([10, 0, i + 2, 2])
                        if frame[12:14] == b'\x08\x00':
                            if args.udp_kernel or args.udp:
                                ip = frame[14:]
                                total = int.from_bytes(ip[2:4], 'big')
                                assert ip[0] == 0x45 and checksum(ip[:20]) == 0
                                if ip[9] == 1:
                                    continue
                                assert ip[9] == 17
                                udp = ip[20:total]
                                assert len(udp) == int.from_bytes(udp[4:6], 'big')
                                pseudo = ip[12:20] + b'\x00\x11' + udp[4:6]
                                assert udp[6:8] != b'\x00\x00' and checksum(pseudo + udp) == 0
                                echo_sent[i] += 1
                                reply = bytearray(udp)
                                reply[:2], reply[2:4] = udp[2:4], udp[:2]
                                reply[6:8] = b'\x00\x00'
                                destination = b'\xff' * 4 if ip[12:16] == b'\x00' * 4 else ip[12:16]
                                pseudo = peer_ip + destination + b'\x00\x11' + reply[4:6]
                                reply[6:8] = struct.pack('!H', checksum(pseudo + reply) or 65535)
                                header = bytearray(ip[:20])
                                header[12:16], header[16:20] = peer_ip, destination
                                header[10:12] = b'\x00\x00'
                                header[10:12] = struct.pack('!H', checksum(header))
                                peer.sendto(guest_mac + peer_mac + b'\x08\x00' + header + reply, guest_paths[i])
                                continue
                            assert args.ipv4
                            ip = frame[14:]
                            total = int.from_bytes(ip[2:4], 'big')
                            assert ip[0] == 0x45 and checksum(ip[:20]) == 0 and ip[9] == 1
                            assert ip[12:16] == guest_ip and frame[:6] == peer_mac
                            icmp = ip[20:total]
                            assert checksum(icmp) == 0
                            if icmp[0] == 0:
                                assert icmp[4:] == b'\x12\x34\x00\x09peer'
                                echo_replies[i] += 1
                                continue
                            assert icmp[0] == 8
                            echo_sent[i] += 1
                            print(f"ICMP TX nic={i} destination={list(ip[16:20])} payload={len(icmp)}", flush=True)
                            if ip[16:20] == bytes([198, 51, 100, 250]):
                                continue
                            expected_dest = (peer_ip, bytes([192, 0, 2, 99]) if i else bytes([198, 51, 100, 1]))
                            assert ip[16:20] in expected_dest

                            def send_ip(message, source):
                                header = bytearray(ip[:20])
                                header[12:16], header[16:20] = source, guest_ip
                                header[2:4] = struct.pack('!H', 20 + len(message))
                                header[10:12] = b'\x00\x00'
                                header[10:12] = struct.pack('!H', checksum(header))
                                peer.sendto(guest_mac + peer_mac + b'\x08\x00' + header + message, guest_paths[i])

                            reply = bytearray(icmp)
                            reply[0] = 0
                            reply[2:4] = b'\x00\x00'
                            reply[2:4] = struct.pack('!H', checksum(reply))
                            send_ip(reply, ip[16:20])
                            if echo_sent[i] == 1:
                                request = bytearray(b'\x08\x00\x00\x00\x12\x34\x00\x09peer')
                                request[2:4] = struct.pack('!H', checksum(request))
                                send_ip(request, peer_ip)
                            continue
                        assert frame[12:14] == b'\x08\x06'
                        assert frame[6:12] == frame[22:28] == guest_mac
                        assert frame[28:32] == guest_ip
                        op = int.from_bytes(frame[20:22], 'big')
                        if op == 2:
                            assert frame[:6] == frame[32:38] == peer_mac
                            assert frame[38:42] == peer_ip
                            replies[i] += 1
                            continue
                        assert op == 1 and frame[:6] == b'\xff' * 6
                        if frame[38:42] == bytes([10, 0, i + 2, 250]):
                            missing[i] += 1
                            continue
                        assert frame[38:42] == peer_ip
                        requests[i] += 1
                        header = guest_mac + peer_mac + b'\x08\x06'
                        payload = struct.pack('!HHBBH', 1, 0x800, 6, 4, 2)
                        reply = header + payload + peer_mac + peer_ip + guest_mac + guest_ip
                        malformed = bytearray(reply)
                        malformed[18] = 5
                        peer.sendto(malformed, guest_paths[i])
                        peer.sendto(reply[:30], guest_paths[i])
                        peer.sendto(reply, guest_paths[i])
                        if requests[i] == 1 and not (args.udp_kernel or args.udp):
                            request = bytearray(reply)
                            request[:6] = b'\xff' * 6
                            request[20:22] = b'\x00\x01'
                            request[32:38] = b'\x00' * 6
                            peer.sendto(request, guest_paths[i])
                raise TimeoutError('Protocol validation timed out; see serial.log')
            finally:
                if monitor is not None:
                    monitor.close()
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
                for peer in peers:
                    peer.close()


if __name__ == '__main__':
    main()
