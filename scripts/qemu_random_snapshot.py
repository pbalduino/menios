#!/usr/bin/env python3
"""Restore one seeded meniOS snapshot twice and deliver independent test seeds."""
import argparse
from contextlib import ExitStack, contextmanager
import json
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

from qemu_network_image import network_image


class Guest:
    def __init__(self, process, log):
        self.process = process
        self.log = log
        assert 'QMP' in json.loads(process.stdout.readline())
        self.qmp('qmp_capabilities')

    def qmp(self, command, **arguments):
        p = self.process
        p.stdin.write(json.dumps({'execute': command, 'arguments': arguments}) + '\n')
        p.stdin.flush()
        while True:
            response = json.loads(p.stdout.readline())
            if 'error' in response:
                raise RuntimeError(response['error'])
            if 'return' in response:
                return response['return']

    def monitor(self, command):
        return self.qmp('human-monitor-command', **{'command-line': command})

    def run_check(self, mode):
        keys = {'/': 'slash', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot', '\n': 'ret'}
        for char in f'/bin/vm_check {mode} > /dev/ttyS0\n':
            self.monitor('sendkey ' + keys.get(char, 'shift-s' if char == 'S' else char) + ' 40')
            time.sleep(.09)

    def wait(self, marker):
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            output = self.log.read_text(errors='replace') if self.log.exists() else ''
            if self.process.poll() is not None or 'RNG_CHECK FAIL' in output or '= Page fault caught =' in output:
                raise AssertionError(output[-3200:])
            if marker in output:
                return
            time.sleep(.1)
        raise TimeoutError(f'{marker}: {output[-1600:]}')


@contextmanager
def boot(disk, name, feed=None):
    log = disk.parent / f'{name}.log'
    command = ['qemu-system-x86_64', '-M', 'q35', '-smp', '2', '-m', '512M',
               '-nic', 'none', '-display', 'none', '-monitor', 'none', '-qmp', 'stdio',
               '-serial', f'file:{log}', '-device', 'ahci,id=ahci', '-no-reboot',
               '-drive', f'file={disk},format=qcow2,if=none,id=hd0',
               '-device', 'ide-hd,drive=hd0,bus=ahci.0', '-device', 'vmgenid,guid=auto',
               '-device', 'virtio-rng-pci,rng=entropy,disable-modern=on,disable-legacy=off']
    if feed is None:
        command.extend(['-object', 'rng-builtin,id=entropy'])
    else:
        command.extend(['-chardev', f'socket,id=feed,path={feed.getsockname()}',
                        '-object', 'rng-egd,id=entropy,chardev=feed', '-loadvm', 'seeded'])
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    try:
        yield Guest(process, log)
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        process.stdin.close()
        process.stdout.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--payload', type=Path, default=Path('build/bin/vm_check.elf'))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='mrng-', dir='/tmp') as tmp, ExitStack() as stack:
        root = Path(tmp)
        raw = network_image(args.image, root)
        subprocess.run(['mcopy', '-o', '-i', f'{raw}@@2M', args.payload, '::/bin/vm_check'], check=True)
        disk = root / 'seeded.qcow2'
        subprocess.run(['qemu-img', 'convert', '-O', 'qcow2', raw, disk], check=True)
        with boot(disk, 'source') as source:
            source.wait('[mosh] main entry')
            source.wait('random: VM generation ID online')
            time.sleep(2)
            source.run_check('host')
            source.wait('RNG_CHECK PASS')
            time.sleep(.5)
            source.qmp('stop')
            error = source.monitor('savevm seeded')
            if error:
                raise RuntimeError(error)
            ids = {source.qmp('query-vm-generation-id')['guid']}
        guests = []
        for mode in ('clonea', 'cloneb'):
            copy = root / f'{mode}.qcow2'
            shutil.copyfile(disk, copy)
            listener = stack.enter_context(socket.socket(socket.AF_UNIX))
            listener.bind(str(root / mode))
            listener.listen()
            listener.settimeout(20)
            guest = stack.enter_context(boot(copy, mode, listener))
            feed = stack.enter_context(listener.accept()[0])
            feed.settimeout(10)
            ids.add(guest.qmp('query-vm-generation-id')['guid'])
            guest.run_check(mode)
            guest.wait('RNG_CLONE_WAITING')
            guests.append((guest, feed))
        assert len(ids) == 3, 'expected a fresh VM generation for each restore'
        for i, (guest, feed) in enumerate(guests):
            assert 'RNG_CLONE_PASS' not in guest.log.read_text(errors='replace')
            request = feed.recv(2, socket.MSG_WAITALL)
            assert request == bytes([2, 80]), request
            feed.sendall(bytes([ord('A') + i]) * 80)
            guest.wait('RNG_CLONE_PASS')
        print('PASS two snapshot restores waited for independent seeds and matched both vectors')


if __name__ == '__main__':
    main()
