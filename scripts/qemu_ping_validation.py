#!/usr/bin/env python3
"""Validate netctl ping options, statistics and Ctrl+C on disposable local QEMU networks."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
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
    parser.add_argument('--loopback', action='store_true', help='run without a NIC')
    parser.add_argument('--cpus', type=int, choices=(1, 2), default=2)
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-ping-'))
    print(f'Artifacts: {out}', flush=True)
    cases = [
        ('default', '127.0.0.1', 0, (1, 1, '0.0')),
        ('empty', '-c 2 127.0.0.1 -s 0', 0, (2, 2, '0.0')),
        ('maximum', '127.0.0.1 -s 1472 -c 2', 0, (2, 2, '0.0')),
        ('invalid', '127.0.0.1 -s 1473', 2, None),
    ]
    if not args.loopback:
        cases += [('partial', '192.0.2.1 -c 3 -s 1472', 1, (3, 2, '33.3')),
                  ('lost', '192.0.2.99 -c 2 -s 0', 1, (2, 0, '100.0'))]
    cases += [('interrupt', '127.0.0.1 -c 1000', 130, None),
              ('after', '127.0.0.1', 0, (1, 1, '0.0'))]
    script = []
    if not args.loopback:
        script.append('netctl config 0 192.0.2.2 255.255.255.0')
    for name, options, _, _ in cases:
        script += [f'/bin/echo BEGIN {name} > /dev/ttyS0',
                   f'netctl ping {options} > /dev/ttyS0 2>&1',
                   f'/bin/echo END {name} status=$? > /dev/ttyS0']
    script.append('/bin/echo PING DONE > /dev/ttyS0')
    startup = out / 'moshrc'
    startup.write_text('\n'.join(script) + '\n')
    image = network_image(args.image, out)
    subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', str(startup), '::/home/.moshrc'], check=True)
    serial = out / 'serial.log'
    with tempfile.TemporaryDirectory(prefix='mpg-', dir='/tmp') as directory:
        peer = None
        command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', str(args.cpus),
                   '-display', 'none', '-vga', 'std', '-monitor', 'none', '-no-reboot',
                   '-serial', f'file:{serial}', '-qmp', f'unix:{directory}/qmp,server=on,wait=off',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={image},format=raw,if=none,id=hd0']
        guest_path = f'{directory}/guest'
        if args.loopback:
            command += ['-nic', 'none']
        else:
            peer = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
            peer.bind(f'{directory}/host')
            command += ['-netdev', f'dgram,id=net0,local.type=unix,local.path={guest_path},'
                        f'remote.type=unix,remote.path={directory}/host',
                        '-device', 'e1000,netdev=net0,mac=52:54:00:12:34:56']
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        counts = Counter()
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            monitor = stream = None
            try:
                deadline = time.monotonic() + 150
                while not Path(f'{directory}/qmp').exists():
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError('QEMU failed to start')
                    time.sleep(.05)
                monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                monitor.settimeout(5)
                monitor.connect(f'{directory}/qmp')
                stream = monitor.makefile('rwb', buffering=0)
                stream.readline()

                def qmp(name, arguments=None):
                    stream.write((json.dumps({'execute': name, 'arguments': arguments or {}})+'\n').encode())
                    while True:
                        result = json.loads(stream.readline())
                        if 'return' in result:
                            return result['return']
                        if 'error' in result:
                            raise RuntimeError(result['error'])

                qmp('qmp_capabilities')
                interrupted = False
                while True:
                    text = serial.read_text(errors='replace').replace('\r', '') if serial.exists() else ''
                    assert not any(s in text for s in ('Page fault caught', 'User page fault', 'General protection'))
                    if not interrupted and re.search(r'^BEGIN interrupt$', text, re.M):
                        section = re.split(r'^BEGIN interrupt$', text, flags=re.M)[-1]
                        if section.count('reply from 127.0.0.1:') >= 2:
                            qmp('human-monitor-command', {'command-line': 'sendkey ctrl-c 80'})
                            interrupted = True
                    if re.search(r'^PING DONE$', text, re.M):
                        break
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise TimeoutError('Ping validation failed to finish; see serial.log')
                    if peer is None or not select.select([peer], [], [], .02)[0]:
                        time.sleep(.02)
                        continue
                    frame = peer.recv(65536)
                    mac = bytes.fromhex('020000000001')
                    if frame[12:14] == b'\x08\x06':
                        arp = frame[14:42]
                        if arp[6:8] == b'\x00\x01':
                            reply = arp[:6] + b'\x00\x02' + mac + arp[24:28] + arp[8:18]
                            peer.sendto(frame[6:12] + mac + b'\x08\x06' + reply, guest_path)
                    elif frame[12:14] == b'\x08\x00':
                        ip = frame[14:]
                        if ip[9] != 1:
                            continue
                        total = int.from_bytes(ip[2:4], 'big')
                        icmp = bytearray(ip[20:total])
                        assert ip[0] == 0x45 and checksum(ip[:20]) == 0 and checksum(icmp) == 0
                        assert icmp[0] == 8
                        destination = ip[16:20]
                        counts[destination[-1]] += 1
                        assert len(icmp) == (1480 if destination[-1] == 1 else 8)
                        if destination[-1] == 99 or counts[destination[-1]] == 2:
                            continue
                        icmp[0] = 0
                        icmp[2:4] = b'\x00\x00'
                        icmp[2:4] = struct.pack('!H', checksum(icmp))
                        header = bytearray(ip[:20])
                        header[12:16], header[16:20] = ip[16:20], ip[12:16]
                        header[10:12] = b'\x00\x00'
                        header[10:12] = struct.pack('!H', checksum(header))
                        peer.sendto(frame[6:12]+mac+b'\x08\x00'+header+icmp, guest_path)
                assert interrupted
                for name, _, status, statistics in cases:
                    match = re.search(rf'^BEGIN {name}\n(.*?)^END {name} status=(\d+)$', text, re.M | re.S)
                    assert match and int(match[2]) == status, (name, match[2] if match else text[-2000:])
                    body = match[1]
                    if statistics:
                        sent, received, loss = statistics
                        assert f'{sent} packets transmitted, {received} received, {loss}% packet loss' in body, body
                        assert ('rtt min/avg/max' in body) == bool(received)
                    if name == 'interrupt':
                        stats = re.search(r'(\d+) packets transmitted, (\d+) received', body)
                        assert stats and 2 <= int(stats[2]) <= int(stats[1]) < 1000, body
                    if name in ('empty', 'maximum'):
                        assert f'bytes={0 if name == "empty" else 1472}' in body
                if peer:
                    assert counts == {1: 3, 99: 2}, counts
                print('PASS ping: options, payload bounds, statistics, Ctrl+C and subsequent probe'
                      + (' without NIC' if args.loopback else ', including controlled partial/total loss'), flush=True)
            finally:
                if stream:
                    stream.close()
                if monitor:
                    monitor.close()
                if peer:
                    peer.close()
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)


if __name__ == '__main__':
    main()
