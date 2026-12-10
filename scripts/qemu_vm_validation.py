#!/usr/bin/env python3
"""Run the VM regression payload on a disposable QEMU image."""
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
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--payload', type=Path, default=Path('build/bin/vm_check.elf'))
    parser.add_argument('--cpus', type=int, choices=(1, 2), default=2)
    parser.add_argument('--timeout', type=float, default=180)
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-vm-')).resolve()
    serial = out / 'serial.log'
    print(f'Artifacts: {out}', flush=True)
    with tempfile.TemporaryDirectory(prefix='mvm-', dir='/tmp') as temporary:
        disk = network_image(args.image, temporary)
        subprocess.run(['mcopy', '-o', '-i', f'{disk}@@2M', str(args.payload), '::/bin/vm_check'], check=True)
        qmp_path = Path(temporary) / 'qmp'
        command = ['qemu-system-x86_64', '-smp', str(args.cpus), '-M', 'q35,hpet=on', '-m', '2G',
                   '-vga', 'std', '-nic', 'none', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={disk},format=raw,if=none,id=hd0', '-serial', f'file:{serial}',
                   '-qmp', f'unix:{qmp_path},server=on,wait=off', '-rtc', 'base=utc,clock=host']
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            connection = None
            try:
                deadline = time.monotonic() + 10
                while not qmp_path.exists():
                    if process.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError('QEMU did not start')
                    time.sleep(.1)
                connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                connection.settimeout(10)
                connection.connect(str(qmp_path))
                stream = connection.makefile('rwb', buffering=0)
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

                def wait_for(pattern):
                    deadline = time.monotonic() + args.timeout
                    while time.monotonic() < deadline:
                        text = serial.read_text(errors='replace') if serial.exists() else ''
                        if re.search(r'= Page fault caught =|General protection|System halted|panic', text, re.I):
                            raise AssertionError('Kernel exception; inspect serial.log')
                        if re.search(pattern, text):
                            return text
                        if process.poll() is not None:
                            raise RuntimeError('QEMU exited')
                        time.sleep(.2)
                    raise TimeoutError(pattern)

                qmp('qmp_capabilities')
                wait_for(r'\[mosh\] entering main loop|\[mosh\] main entry')
                time.sleep(2)
                keys = {'/': 'slash', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot'}
                for char in '/bin/vm_check > /dev/ttyS0\n':
                    key = 'ret' if char == '\n' else keys.get(char, 'shift-' + char.lower() if char.isupper() else char)
                    qmp('human-monitor-command', {'command-line': 'sendkey ' + key + ' 40'})
                    time.sleep(.09)
                text = wait_for(r'VM_CHECK (?:PASS|FAIL) failures=\d+')
                cases = re.findall(r'VM_CASE (PASS|FAIL) ([a-z0-9-]+)', text)
                for result, name in cases:
                    print(result, name, flush=True)
                for line in text.splitlines():
                    if line.startswith(('VM_PAGES ', 'VM_BENCH ')):
                        print(line, flush=True)
                if any(result != 'PASS' for result, _ in cases) or 'VM_CHECK PASS failures=0' not in text:
                    raise AssertionError('VM regression failed; inspect serial.log')
                names = [name for _, name in cases]
                for required in ('pthread-sync-phases', 'pthread-sync-condition', 'pthread-robust-shared',
                                 'futex-wait-requeue', 'libc-threads', 'pthread-lifecycle', 'stack-overflow-sigsegv', 'kernel-text-isolated', 'rapid-heap-growth-and-exit'):
                    if required not in names:
                        raise AssertionError(f'Missing VM regression: {required}')
                if names.count('free-pages-after-waitpid') != 3 or names.count('concurrent-resident-heaps') != 3:
                    raise AssertionError('Expected three measured heap batches')
                faults = re.findall(r'User page fault at .*terminating pid=(\d+)', text)
                if len(faults) != 7 or len(set(faults)) != 7:
                    raise AssertionError('Expected one diagnostic for each of seven fatal user faults')
                if not re.search(r'User page fault at 0xffffffff80000000 \(present=yes write=no\)', text):
                    raise AssertionError('Expected a supervisor-page protection fault')
                qmp('screendump', {'filename': str(out / 'screen.ppm')})
                print(f'PASS native VM validation ({len(cases)} checks)', flush=True)
            finally:
                if connection is not None:
                    connection.close()
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)


if __name__ == '__main__':
    main()
