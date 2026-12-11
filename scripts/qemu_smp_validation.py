#!/usr/bin/env python3
"""Verify MADT topology and the boot rendezvous from the guest serial log."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


def check(image, count, out, calls):
    serial = out / f'cpu-{count}.log'
    command = ['qemu-system-x86_64', '-machine', 'q35', '-smp', str(count), '-m', '512M',
               '-drive', f'file={image},format=raw,if=ide', '-snapshot', '-display', 'none',
               '-serial', f'file:{serial}', '-monitor', 'none', '-nic', 'none', '-no-reboot']
    proc = subprocess.Popen(command)
    try:
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            log = serial.read_text(errors='replace') if serial.exists() else ''
            threads_done = not calls or count == 1 or 'SMP mutex chain status=' in log
            if 'Kernel entering idle loop' in log and threads_done:
                break
            if proc.poll() is not None:
                raise RuntimeError(f'Guest exited during boot: {serial}')
            time.sleep(.1)
        else:
            raise TimeoutError(serial)
        rows = re.findall(r'SMP cpu=(\d+) apic=(\d+) uid=(\d+) flags=\w+ role=(\w+) state=(\w+)', log)
        assert len(rows) == count and len({r[1] for r in rows}) == count, rows
        assert rows[0][3:] == ('BSP', 'online'), rows
        assert all(r[3:] == ('AP', 'offline') for r in rows[1:]), rows
        online = re.findall(r'SMP online cpu=(\d+) apic=(\d+) rsp=([a-fA-F0-9]+) top=([a-fA-F0-9]+)', log)
        assert {(r[0], r[1]) for r in online} == {(r[0], r[1]) for r in rows[1:]}, online
        assert len({r[3] for r in online}) == len(online) == count - 1, online
        assert all(0 < int(top, 16) - int(rsp, 16) <= 16384 for _, _, rsp, top in online), online
        ipis = re.findall(r'SMP ipi cpu=(\d+) received=(\d+)', log)
        assert {cpu for cpu, n in ipis if int(n) == 1} == {r[0] for r in rows[1:]}, ipis
        if calls:
            bench = re.search(rf'SMP bench cpus={count} serial_ticks=(\d+) parallel_ticks=(\d+) status=PASS', log)
            assert bench and all(int(t) > 0 for t in bench.groups()), serial
            print(f'{count} vCPU(s), serial/parallel guest ticks: {int(bench[1])/int(bench[2]):.2f}x')
            assert f'SMP tlb cpus={count} status=PASS' in log, serial
            if count > 1:
                assert f'SMP rtc target={count-1} observed={count-1} status=PASS' in log, serial
                assert 'SMP mutex chain status=PASS' in log, serial
                assert 'SMP threads spinner=0 high=0 mobile=0 destructors=3 status=PASS' in log, serial
            assert f'SMP calls cpus={count} increments={count * 512} status=PASS' in log, serial
        print(f'PASS {count} vCPU(s): {serial}', flush=True)
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--cpus', nargs='+', type=int, default=[1, 2, 4, 8])
    parser.add_argument('--calls', action='store_true', help='check concurrent callbacks with TIMER_SELFTEST=1')
    parser.add_argument('--users', action='store_true', help='also run the SDK VM suite at each CPU count')
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-smp-'))
    print(f'Artifacts: {out}', flush=True)
    for count in args.cpus:
        check(args.image, count, out, args.calls)
        if args.users:
            runner = Path(__file__).with_name('qemu_vm_validation.py')
            subprocess.run([sys.executable, '-B', str(runner), '--image', str(args.image),
                            '--cpus', str(count)], check=True)
