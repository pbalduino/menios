#!/usr/bin/env python3
"""Validate real e1000 DMA/IRQ packet I/O against a local Ethernet peer.

Build with NET_SELFTEST=1 first, or use a normal build with --userspace.
Uses a disposable disk
snapshot and Unix datagram sockets, without root, TAP, or external networking.
"""
import argparse
import json
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time
from qemu_network_image import network_image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--userspace', action='store_true')
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--qemu', default='qemu-system-x86_64')
    parser.add_argument('--cpus', type=int, choices=(1, 2), default=1)
    parser.add_argument('--mode', choices=('frames', 'absent', 'unsupported', 'no-reply'), default='frames')
    parser.add_argument('--timeout', type=float, default=90)
    parser.add_argument('--artifacts', type=Path)
    args = parser.parse_args()
    if args.userspace and args.mode == 'no-reply':
        parser.error('--mode no-reply requires the kernel self-test')
    out = (args.artifacts or Path(tempfile.mkdtemp(prefix='menios-net-'))).resolve()
    out.mkdir(parents=True, exist_ok=True)
    serial = out / 'serial.log'
    print(f'Artifacts: {out}', flush=True)
    with tempfile.TemporaryDirectory(prefix='mnet-', dir='/tmp') as directory:
        host_path, guest_path, monitor_path = (str(Path(directory) / n) for n in ('host', 'guest', 'qmp'))
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as peer:
            peer.bind(host_path)
            peer.settimeout(.1)
            command = [args.qemu, '-M', 'q35,hpet=on', '-m', '2G', '-smp', str(args.cpus),
                       '-vga', 'std', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                       '-serial', f'file:{serial}', '-qmp', f'unix:{monitor_path},server=on,wait=off',
                       '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                       '-drive', f'file={network_image(args.image, directory)},format=raw,if=none,id=hd0',
                       '-rtc', 'base=utc,clock=host']
            if args.mode == 'absent':
                command += ['-nic', 'none']
            else:
                model = 'e1000e' if args.mode == 'unsupported' else 'e1000'
                command += ['-netdev', f'dgram,id=net0,local.type=unix,local.path={guest_path},'
                            f'remote.type=unix,remote.path={host_path}',
                            '-device', f'{model},id=nic0,netdev=net0,mac=52:54:00:12:34:56']
            (out / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
            with (out / 'qemu.stderr').open('w') as errors:
                process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
                monitor = None
                try:
                    start = time.monotonic()
                    while not Path(monitor_path).exists():
                        if process.poll() is not None or time.monotonic() - start > 10:
                            raise RuntimeError('QEMU startup failed; see qemu.stderr')
                        time.sleep(.05)
                    monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    monitor.settimeout(5)
                    monitor.connect(monitor_path)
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
                    user_started = False
                    packets = 0
                    link_changed = False
                    while time.monotonic() - start < args.timeout:
                        if process.poll() is not None:
                            raise RuntimeError('QEMU exited unexpectedly')
                        text = serial.read_text(errors='replace') if serial.exists() else ''
                        if re.search(r'Page fault caught|User page fault|General protection|panic|System halted', text, re.I):
                            raise AssertionError('Guest fault; see serial.log')
                        booted = '[mosh] entering main loop' in text or '[mosh] main entry' in text
                        if args.userspace and booted and not user_started:
                            time.sleep(2)
                            command = '/bin/net_check' + (' absent' if args.mode in ('absent', 'unsupported') else '')
                            for ch in command + ' > /dev/ttyS0':
                                key = {'/':'slash','_':'shift-minus',' ':'spc','>':'shift-dot','S':'shift-s'}.get(ch,ch)
                                qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                                time.sleep(.08)
                            qmp('human-monitor-command', {'command-line':'sendkey ret 40'})
                            user_started = True
                        if args.userspace and 'NETUSER FAIL:' in text:
                            raise AssertionError('Userspace packet test failed; see serial.log')
                        if args.userspace and 'NETUSER PASS:' in text:
                            assert packets == 192
                            print('PASS 192 userspace round trips including EFAULT/EMSGSIZE preservation', flush=True)
                            return
                        if args.mode in ('absent', 'unsupported') and booted and (not args.userspace or 'NETUSER ABSENT PASS' in text):
                            assert 'net: 0 interface(s) initialized' in text
                            if not args.userspace:
                                assert 'NETTEST FAIL: no interface' in text
                            if args.mode == 'unsupported':
                                assert '(8086:10d3) network controller: no compatible driver' in text
                            else:
                                assert 'network controller:' not in text
                            print(f'PASS {args.mode}: zero interfaces, shell booted', flush=True)
                            return
                        if args.mode == 'no-reply' and 'NETTEST FAIL: RX timeout seq=0' in text and booted:
                            assert packets == 1
                            print('PASS negative control: missing Ethernet reply detected', flush=True)
                            return
                        if 'NETTEST FAIL:' in text and args.mode == 'frames':
                            raise AssertionError('Guest network validation failed; see serial.log')
                        if 'NETTEST PASS:' in text and booted:
                            assert packets == 192 and link_changed
                            match = re.search(r'NETTEST stats .*link=(\d+)', text)
                            assert match and int(match[1]) >= 2, 'Missing link-change IRQs'
                            print('PASS 192 Ethernet round trips (60/512/1514 bytes), MAC filter, ring wrap, reset, link IRQs',
                                  flush=True)
                            return
                        try:
                            data, address = peer.recvfrom(65536)
                        except socket.timeout:
                            continue
                        assert data[:6] == bytes.fromhex('020000000001')
                        assert data[6:12] == bytes.fromhex('525400123456' if args.userspace else '020000000002')
                        assert data[12:14] == b'\x88\xb5'
                        assert data[14] == packets
                        expected_length = (60, 512, 1514)[packets % 3]
                        assert len(data) == expected_length, (len(data), expected_length)
                        assert data[15:] == bytes((packets + i) & 255 for i in range(15, len(data)))
                        packets += 1
                        if args.mode == 'no-reply':
                            continue
                        response = data[6:12] + data[:6] + data[12:]
                        if packets % 19 == 0:
                            # A foreign unicast destination must not reach the receive queue.
                            peer.sendto(bytes.fromhex('020000000099') + response[6:], guest_path)
                        if args.userspace and packets == 1:
                            time.sleep(.05)  # Guest parks on the initially empty raw RX queue.
                        peer.sendto(response, guest_path)
                        if packets == 64:
                            qmp('set_link', {'name': 'nic0', 'up': False})
                            time.sleep(.1)
                            qmp('set_link', {'name': 'nic0', 'up': True})
                            link_changed = True
                    raise TimeoutError('Network validation timed out; see serial.log')
                finally:
                    if monitor is not None:
                        monitor.close()
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)


if __name__ == '__main__':
    main()
