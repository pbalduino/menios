#!/usr/bin/env python3
"""Validate persistent boot policy, reload and init-owned network supervision."""
import argparse
import json
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time
from qemu_network_image import network_image
from qemu_root_image import edit

STATIC = ('version=1\n[eth0]\nmethod=static\naddress=10.0.2.40\nnetmask=255.255.255.0\n'
          'gateway=10.0.2.2\ndns=1.1.1.1\n')


def boot(image, out, mode, guest_mode, respawn=False, marker='STACK PASS: network', network_args=None):
    serial = out / 'serial.log'
    with tempfile.TemporaryDirectory(prefix='mnc-', dir='/tmp') as directory:
        command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', '2',
                   '-vga', 'std', '-no-reboot', '-display', 'none', '-monitor', 'none',
                   '-serial', f'file:{serial}', '-qmp', f'unix:{directory}/qmp,server=on,wait=off',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={image},format=raw,if=none,id=hd0', '-rtc', 'base=utc,clock=host']
        peer = None
        if network_args is not None:
            command += network_args
        elif mode == 'none':
            command += ['-nic', 'none']
        else:
            for i in range(2 if mode == 'full' else 1):
                if mode == 'no-server':
                    peer = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
                    peer.bind(f'{directory}/host')
                    backend = (f'dgram,id=net{i},local.type=unix,local.path={directory}/guest,'
                               f'remote.type=unix,remote.path={directory}/host')
                else:
                    backend = (f'user,id=net{i},net=10.0.{i+2}.0/24,host=10.0.{i+2}.2,'
                               f'dhcpstart=10.0.{i+2}.15,dns=10.0.{i+2}.3')
                command += ['-netdev', backend, '-device',
                            f'e1000,id=nic{i},netdev=net{i},mac=52:54:00:12:34:{0x56+i:02x}']
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            monitor = None
            try:
                start = time.monotonic()
                while not Path(f'{directory}/qmp').exists():
                    if process.poll() is not None or time.monotonic()-start > 10:
                        raise RuntimeError('QEMU startup failed')
                    time.sleep(.05)
                monitor = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                monitor.settimeout(5)
                monitor.connect(f'{directory}/qmp')
                stream = monitor.makefile('rwb', buffering=0)
                stream.readline()

                def qmp(name, arguments=None):
                    stream.write((json.dumps({'execute': name, **({'arguments': arguments} if arguments else {})})+'\n').encode())
                    while True:
                        result = json.loads(stream.readline())
                        if 'return' in result:
                            return result['return']
                        if 'error' in result:
                            raise RuntimeError(result['error'])

                qmp('qmp_capabilities')
                if mode == 'link-down':
                    qmp('set_link', {'name': 'nic0', 'up': False})

                def text():
                    result = serial.read_text(errors='replace') if serial.exists() else ''
                    if any(s in result for s in ('STACK FAIL:', 'Page fault caught', 'User page fault', 'General protection')):
                        raise AssertionError('Guest failure; see serial.log')
                    if process.poll() is not None:
                        raise RuntimeError('Guest exited unexpectedly')
                    return result

                def wait_for(predicate, timeout=90):
                    deadline = time.monotonic()+timeout
                    while time.monotonic()<deadline:
                        result = text()
                        if predicate(result):
                            return result
                        time.sleep(.1)
                    raise TimeoutError('Guest timed out; see serial.log')

                def type_line(line):
                    for ch in line:
                        key = {'/': 'slash', '_': 'shift-minus', '-': 'minus', ' ': 'spc',
                               '>': 'shift-dot', 'S': 'shift-s'}.get(ch, ch)
                        qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                        time.sleep(.08)
                    qmp('human-monitor-command', {'command-line': 'sendkey ret 40'})

                wait_for(lambda s: '[mosh] entering main loop' in s or '[mosh] main entry' in s)
                time.sleep(2)
                line = '/bin/net_stack_check '+guest_mode+' > /dev/ttyS0'
                type_line(line)
                if guest_mode == 'devices':
                    wait_for(lambda s: 'DEVICE POLL waiting for key' in s)
                    qmp('human-monitor-command', {'command-line': 'sendkey k 40'})
                result = wait_for(lambda s: marker in s)
                if respawn:
                    applied = len(re.findall(r'network: request \d+ applied', result))
                    services = result.count('[init] network pid=')
                    entries = result.count('[mosh] main entry')
                    type_line('exit')
                    wait_for(lambda s: s.count('[mosh] main entry') > entries)
                    time.sleep(2)
                    type_line(line)
                    result = wait_for(lambda s: s.count('STACK PASS: network') >= 2)
                    assert result.count('[init] network pid=') == services == 1
                    assert len(re.findall(r'network: request \d+ applied', result)) == applied == 1
                qmp('quit')
                process.wait(timeout=10)
            finally:
                if monitor:
                    monitor.close()
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                if peer:
                    peer.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--mode', choices=('full', 'missing', 'malformed', 'none', 'no-server',
                                          'link-down', 'disabled', 'static'), default='full')
    parser.add_argument('--keep-config', action='store_true', help='use the policy already installed by the build')
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-network-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    config = {'malformed': 'version=1\n[eth0]\nmethod=invalid\n',
              'disabled': 'version=1\n[eth0]\nmethod=disabled\n', 'static': STATIC}.get(args.mode)
    image = network_image(args.image, out, None if args.keep_config else config)
    if args.mode == 'missing':
        edit(image, '/etc/network.conf', operation='delete')
    first = out / 'first'
    first.mkdir()
    guest = 'network' if args.mode == 'full' else 'network-none' if args.mode == 'none' else \
            'network-static' if args.mode == 'static' else 'network-idle'
    boot(image, first, args.mode, guest)
    if args.mode == 'full':
        edit(image, '/etc/network.conf', out/'persisted.conf', 'read')
        persisted = (out/'persisted.conf').read_text()
        assert 'method=disabled' in persisted and 'address=10.0.3.42' in persisted and 'dns=8.8.4.4' in persisted
        second = out / 'reboot'
        second.mkdir()
        boot(image, second, 'full', 'network-persist', respawn=True)
        print('PASS network boot, atomic reload, two NICs, DNS, service recovery, persisted reboot and shell respawn')
    else:
        print(f'PASS network {args.mode}: boot remained usable')


if __name__ == '__main__':
    main()
