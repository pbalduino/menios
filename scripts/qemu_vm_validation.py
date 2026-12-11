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
    parser.add_argument('--cpus', type=int, choices=(1, 2, 4, 8, 16), default=2)
    parser.add_argument('--mutex-timing', action='store_true', help='check the 1 ms error budget with TIMER_SELFTEST=1')
    parser.add_argument('--icount', action='store_true', help='advance virtual time by the guest instruction count')
    parser.add_argument('--no-hpet', action='store_true', help='exercise PIT calibration without an HPET')
    parser.add_argument('--timeout', type=float, default=180)
    parser.add_argument('--gdb-check', action='store_true', help='inspect a blocked pthread through QEMU and GDB')
    parser.add_argument('--kernel', type=Path, default=Path('build/bin/kernel.elf'))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-vm-')).resolve()
    serial = out / 'serial.log'
    print(f'Artifacts: {out}', flush=True)
    with tempfile.TemporaryDirectory(prefix='mvm-', dir='/tmp') as temporary:
        disk = network_image(args.image, temporary)
        subprocess.run(['mcopy', '-o', '-i', f'{disk}@@2M', str(args.payload), '::/bin/vm_check'], check=True)
        qmp_path = Path(temporary) / 'qmp'
        command = ['qemu-system-x86_64', '-smp', str(args.cpus), '-M', 'q35,hpet=off' if args.no_hpet else 'q35,hpet=on', '-m', '2G',
                   '-vga', 'std', '-nic', 'none', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={disk},format=raw,if=none,id=hd0', '-serial', f'file:{serial}',
                   '-qmp', f'unix:{qmp_path},server=on,wait=off', '-rtc', 'base=utc,clock=host']
        if args.icount:
            command.extend(['-icount', 'shift=3,align=off,sleep=off'])
        if args.gdb_check:
            gdb_socket = Path(temporary) / 'gdb'
            command.extend(['-gdb', f'unix:{gdb_socket},server=on,wait=off'])
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            debugger = None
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
                boot = wait_for(r'\[mosh\] entering main loop|\[mosh\] main entry')
                reference = 'PIT' if args.no_hpet else 'HPET'
                if not re.search(rf'timer: LAPIC [1-9]\d* Hz reference={reference} reload=[1-9]', boot):
                    raise AssertionError(f'Missing calibrated LAPIC using {reference}')
                if not re.search(r'timer: clock=(TSC|HPET|LAPIC) TSC=[1-9]\d* Hz', boot):
                    raise AssertionError('Missing calibrated clock source')
                if not re.search(r'timer: interrupts=(LAPIC|PIT|HPET) heartbeat_us=4000 one_shot=yes', boot):
                    raise AssertionError('Missing calibrated interrupt source')
                time.sleep(2)
                if args.gdb_check:
                    # Break at function entry where the ABI still holds the target TID in RDI.
                    ready = Path(temporary) / 'ready'
                    commands = [
                        'set pagination off', 'set architecture i386:x86-64',
                        f'file "{args.kernel.resolve()}"', f'target remote {gdb_socket}',
                        'source tools/gdb/menios-threads.py', f'add-symbol-file "{args.payload.resolve()}" -o 0',
                        'hbreak *menios_thread_trace if current->name[0] == 118 && current->name[1] == 109',
                        f'python open("{ready}", "w").close()', 'continue', 'menios-threads',
                        'menios-bt $rdi', 'detach'
                    ]
                    debugger_script = Path(temporary) / 'check.gdb'
                    debugger_script.write_text('\n'.join(commands) + '\n')
                    with (out / 'gdb.log').open('w') as log:
                        debugger = subprocess.Popen(['gdb', '-q', '-nx', '-batch', '-x', str(debugger_script)],
                                                    stdout=log, stderr=subprocess.STDOUT)
                    until = time.monotonic() + 15
                    while not ready.exists():
                        if debugger.poll() is not None or time.monotonic() >= until:
                            raise RuntimeError(f'GDB startup failed; see {out / "gdb.log"}')
                        time.sleep(.1)
                keys = {'/': 'slash', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot'}
                for char in '/bin/vm_check > /dev/ttyS0\n':
                    key = 'ret' if char == '\n' else keys.get(char, 'shift-' + char.lower() if char.isupper() else char)
                    qmp('human-monitor-command', {'command-line': 'sendkey ' + key + ' 40'})
                    time.sleep(.09)
                text = wait_for(r'VM_CHECK (?:PASS|FAIL) failures=\d+')
                if f'VM_CPUS online={args.cpus}\n' not in text:
                    raise AssertionError('Unexpected online CPU count in /proc/cpus')
                placement = re.search(r'VM_USER_CPU leader=(\d+) worker=(\d+) wake=1 joined=1', text)
                if not placement or ((placement[1] != placement[2]) != (args.cpus > 1)):
                    raise AssertionError(f'User CPU placement or futex handoff failed: {serial}')
                cases = re.findall(r'VM_CASE (PASS|FAIL) ([a-z0-9-]+)', text)
                for result, name in cases:
                    print(result, name, flush=True)
                for line in text.splitlines():
                    if line.startswith(('VM_PAGES ', 'VM_BENCH ', 'VM_USER_CPU ')):
                        print(line, flush=True)
                if any(result != 'PASS' for result, _ in cases) or 'VM_CHECK PASS failures=0' not in text:
                    raise AssertionError('VM regression failed; inspect serial.log')
                names = [name for _, name in cases]
                for required in ('user-cpu-migration', 'user-shared-remap', 'futex-cancel-fork-unmap', 'extended-clocks', 'pthread-debug-profile', 'pthread-sync-phases', 'pthread-sync-condition', 'pthread-robust-shared',
                                 'canonical-image-and-stack', 'image-guard-sigsegv', 'elf-rodata-write-sigsegv',
                                 'init-reaps-orphans', 'futex-wait-requeue', 'libc-threads', 'pthread-lifecycle', 'stack-overflow-sigsegv', 'kernel-text-isolated', 'rapid-heap-growth-and-exit'):
                    if required not in names:
                        raise AssertionError(f'Missing VM regression: {required}')
                if names.count('free-pages-after-waitpid') != 3 or names.count('concurrent-resident-heaps') != 3:
                    raise AssertionError('Expected three measured heap batches')
                faults = re.findall(r'User page fault at .*terminating pid=(\d+)', text)
                if len(faults) != 9 or len(set(faults)) != 9:
                    raise AssertionError('Expected one diagnostic for each of nine fatal user faults')
                if not re.search(r'User page fault at 0xffffffff80000000 \(present=yes write=no\)', text):
                    raise AssertionError('Expected a supervisor-page protection fault')
                if args.mutex_timing:
                    text = wait_for(r'TIMER_MUTEX within_budget=\d/5 status=(?:PASS|FAIL)')
                    samples = re.findall(r'TIMER_MUTEX elapsed_us=(\d+) result=(-?\d+)(?: elapsed_ns=(\d+))?', text)
                    if len(samples) != 5:
                        raise AssertionError('Expected five kernel mutex samples from TIMER_SELFTEST=1')
                    elapsed = [int(ns) if ns else int(us) * 1000 for us, rc, ns in samples if rc == '-110']
                    print(f'Mutex timeout requested 2000 us, observed {elapsed} ns', flush=True)
                    passed = sum(2000000 <= ns <= 3000000 for ns in elapsed)
                    status = 'PASS' if passed == 5 else 'FAIL'
                    if (f'TIMER_MUTEX within_budget={passed}/5 status={status}' not in text or
                            'TIMER_MUTEX requested_us=2000 tolerance_us=1000 samples=5' not in text):
                        raise AssertionError('Guest timing summary disagrees with samples')
                    if len(elapsed) != 5 or passed != 5:
                        raise AssertionError('Kernel mutex timeout outside the 1 ms error budget')
                if debugger:
                    if debugger.wait(timeout=10):
                        raise AssertionError(f'GDB failed; see {out / "gdb.log"}')
                    report = (out / 'gdb.log').read_text()
                    if 'profile-worker' not in report or not re.search(r'#\d+ .*debug_worker', report):
                        raise AssertionError(f'GDB did not identify the blocked worker; see {out / "gdb.log"}')
                    print('PASS GDB thread listing and symbolized suspended worker stack', flush=True)
                qmp('screendump', {'filename': str(out / 'screen.ppm')})
                print(f'PASS native VM validation ({len(cases)} checks)', flush=True)
            finally:
                if debugger and debugger.poll() is None:
                    debugger.kill()
                    debugger.wait()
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
