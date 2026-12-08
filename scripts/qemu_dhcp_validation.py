#!/usr/bin/env python3
"""Validate DHCP with QEMU usernet or two controlled Ethernet/DHCP servers."""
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
from qemu_stack_validation import checksum


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--usernet', action='store_true')
    parser.add_argument('--timeout', type=float, default=180)
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-dhcp-'))
    print(f'Artifacts: {out}', flush=True)
    serial = out / 'serial.log'
    with tempfile.TemporaryDirectory(prefix='mdh-', dir='/tmp') as directory:
        peers, paths = [], []
        command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', '2',
                   '-vga', 'std', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                   '-serial', f'file:{serial}', '-qmp', f'unix:{directory}/qmp,server=on,wait=off',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={network_image(args.image, directory)},format=raw,if=none,id=hd0',
                   '-rtc', 'base=utc,clock=host']
        if args.usernet:
            command += ['-nic', 'user,model=e1000']
        else:
            for i in range(2):
                peer = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
                peer.bind(f'{directory}/host{i}')
                peers.append(peer)
                paths.append(f'{directory}/guest{i}')
                command += ['-netdev', f'dgram,id=net{i},local.type=unix,local.path={paths[i]},'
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
                sent_command = link_down = link_up = False
                renewals, rebindings, releases, discoveries = [0, 0], [0, 0], [0, 0], [0, 0]
                malformed = icmp_error = False
                initial_time = None
                last_phase = ''
                while time.monotonic() - start < args.timeout:
                    text = serial.read_text(errors='replace') if serial.exists() else ''
                    if any(word in text for word in ('STACK FAIL:', 'Page fault caught', 'User page fault',
                                                     'General protection', 'System halted')):
                        raise AssertionError('Guest failure; see serial.log')
                    if process.poll() is not None:
                        raise RuntimeError('QEMU exited unexpectedly')
                    if not sent_command and ('[mosh] entering main loop' in text or '[mosh] main entry' in text):
                        time.sleep(2)
                        line = '/bin/net_stack_check dhcp' + ('-user' if args.usernet else '') + ' > /dev/ttyS0'
                        for ch in line:
                            key = {'/': 'slash', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot',
                                   'S': 'shift-s', '-': 'minus'}.get(ch, ch)
                            qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                            time.sleep(.08)
                        qmp('human-monitor-command', {'command-line': 'sendkey ret 40'})
                        sent_command = True
                        initial_time = time.monotonic()
                    phase = text.rsplit('DHCP PHASE ', 1)[-1].splitlines()[0] if 'DHCP PHASE ' in text else 'initial'
                    if phase != last_phase:
                        print(f'Phase: {phase}', flush=True)
                        last_phase = phase
                    if not args.usernet and phase == 'link' and not link_down:
                        qmp('set_link', {'name': 'nic0', 'up': False})
                        link_down = True
                    if link_down and not link_up and 'DHCP LINK DOWN' in text:
                        qmp('set_link', {'name': 'nic0', 'up': True})
                        link_up = True
                    if 'STACK PASS: DHCP lifecycle' in text:
                        if not args.usernet:
                            assert all(renewals) and rebindings[0] and all(releases), (renewals, rebindings, releases)
                            assert malformed and icmp_error and link_down and link_up
                            (out / 'counts.json').write_text(json.dumps(dict(renewals=renewals,
                                rebindings=rebindings, releases=releases, discoveries=discoveries), indent=2))
                        print('PASS DHCP ' + ('QEMU usernet acquisition/gateway/stop/kill' if args.usernet else
                              'two NICs, malformed replies, renew/rebind/expiry/link recovery/stop/kill'), flush=True)
                        return
                    if not peers:
                        time.sleep(.1)
                        continue
                    readable, _, _ = select.select(peers, [], [], .05)
                    for peer in readable:
                        i = peers.index(peer)
                        frame = peer.recv(65536)
                        guest_mac = bytes.fromhex(f'5254001234{0x56+i:02x}')
                        server_mac = bytes([2, 0, 0, 0, 0, i + 1])
                        guest_ip, server_ip = bytes([10, 0, i+2, 15]), bytes([10, 0, i+2, 2])
                        if len(frame) < 42:
                            continue
                        if frame[12:14] == b'\x08\x06':
                            if frame[20:22] == b'\x00\x01' and frame[38:42] == server_ip:
                                arp = struct.pack('!HHBBH', 1, 0x0800, 6, 4, 2)
                                arp += server_mac + server_ip + guest_mac + frame[28:32]
                                peer.sendto(guest_mac + server_mac + b'\x08\x06' + arp, paths[i])
                            continue
                        if frame[12:14] != b'\x08\x00':
                            continue
                        ip = frame[14:]
                        if ip[9] != 17:
                            continue
                        assert ip[0] == 0x45 and checksum(ip[:20]) == 0
                        udp = ip[20:int.from_bytes(ip[2:4], 'big')]
                        assert udp[:4] == struct.pack('!HH', 68, 67)
                        assert checksum(ip[12:20] + b'\x00\x11' + udp[4:6] + udp) == 0
                        request = udp[8:]
                        assert request[:3] == b'\x01\x01\x06' and request[28:34] == guest_mac
                        options, pos = {}, 240
                        while request[pos] != 255:
                            code = request[pos]
                            if code == 0:
                                pos += 1
                                continue
                            size = request[pos+1]
                            options[code] = request[pos+2:pos+2+size]
                            pos += size+2
                        kind = options[53][0]
                        if kind == 7:
                            releases[i] += 1
                            continue
                        if kind == 1:
                            discoveries[i] += 1
                            assert ip[12:16] == b'\x00'*4 and request[10:12] == b'\x80\x00'
                        else:
                            assert kind == 3
                            if request[12:16] == b'\x00'*4:
                                assert options[50] == guest_ip and options[54] == server_ip
                            else:
                                assert request[12:16] == guest_ip and 50 not in options and 54 not in options
                                if ip[16:20] == b'\xff'*4:
                                    rebindings[i] += 1
                                else:
                                    renewals[i] += 1
                        if i == 1 and time.monotonic() - initial_time < 3:
                            continue  # Real no-server retry before the second NIC acquires.
                        if i == 0 and (phase == 'expire' or
                                       (phase == 'rebind' and ip[16:20] != b'\xff'*4)):
                            if phase == 'rebind' and not icmp_error:
                                # A correlated ICMP host-unreachable must not kill the lease client.
                                error = bytearray(b'\x03\x01' + b'\x00'*6 + ip[:28])
                                error[2:4] = struct.pack('!H', checksum(error))
                                header = bytearray(struct.pack('!BBHHHBBH4s4s', 0x45, 0, len(error)+20,
                                                              1, 0, 64, 1, 0, server_ip, guest_ip))
                                header[10:12] = struct.pack('!H', checksum(header))
                                peer.sendto(guest_mac + server_mac + b'\x08\x00' + header + error, paths[i])
                                icmp_error = True
                            continue
                        response = bytearray(240)
                        response[:3] = b'\x02\x01\x06'
                        response[4:8] = request[4:8]
                        response[16:20] = guest_ip
                        response[28:34] = guest_mac
                        response[236:240] = bytes.fromhex('63825363')
                        response += bytes([53, 1, 2 if kind == 1 else 5])
                        for code, value in ((54, server_ip), (1, b'\xff\xff\xff\x00'), (3, server_ip),
                                            (6, bytes([8, 8, 8, 8])), (51, struct.pack('!I', 8)),
                                            (58, struct.pack('!I', 2)), (59, struct.pack('!I', 4))):
                            response += bytes([code, len(value)]) + value
                        response += b'\xff'

                        def send_reply(payload):
                            dest = b'\xff'*4 if request[12:16] == b'\x00'*4 else guest_ip
                            datagram = bytearray(struct.pack('!HHHH', 67, 68, len(payload)+8, 0)) + payload
                            pseudo = server_ip + dest + b'\x00\x11' + datagram[4:6]
                            datagram[6:8] = struct.pack('!H', checksum(pseudo+datagram) or 65535)
                            header = bytearray(struct.pack('!BBHHHBBH4s4s', 0x45, 0, len(datagram)+20,
                                                          1, 0, 64, 17, 0, server_ip, dest))
                            header[10:12] = struct.pack('!H', checksum(header))
                            peer.sendto(guest_mac + server_mac + b'\x08\x00' + header + datagram, paths[i])

                        if not malformed and kind == 1:
                            bad = bytearray(response)
                            bad[4] ^= 1
                            send_reply(bad)
                            bad = bytearray(response)
                            bad[241] = 255
                            send_reply(bad)
                            malformed = True
                        send_reply(response)
                raise TimeoutError('DHCP validation timed out; see serial.log')
            finally:
                if monitor:
                    monitor.close()
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                for peer in peers:
                    peer.close()


if __name__ == '__main__':
    main()
