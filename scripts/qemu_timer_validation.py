#!/usr/bin/env python3
"""Measure the 2 ms mutex deadline with both QEMU clock modes and references."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile
import time


def measure(image, out, hpet, icount):
    reference = 'HPET' if hpet else 'PIT'
    mode = 'icount' if icount else 'host'
    serial = out / f'{reference}-{mode}.log'
    cmd = ['qemu-system-x86_64', '-machine', f'q35,hpet={"on" if hpet else "off"}',
           '-smp', '1', '-m', '512M', '-drive', f'file={image},format=raw,if=ide',
           '-snapshot', '-display', 'none', '-serial', f'file:{serial}', '-monitor', 'none',
           '-nic', 'none', '-no-reboot']
    if icount:
        cmd.extend(['-icount', 'shift=3,align=off,sleep=off'])
    proc = subprocess.Popen(cmd)
    try:
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            log = serial.read_text(errors='replace') if serial.exists() else ''
            if 'TIMER_SAMPLE complete' in log:
                break
            if proc.poll() is not None:
                raise RuntimeError(f'Guest exited: {serial}')
            time.sleep(.1)
        else:
            raise TimeoutError(serial)
    finally:
        if proc.poll() is None:
            proc.terminate()
        proc.wait()
    if f'reference={reference} ' not in log:
        raise AssertionError(f'Missing {reference} calibration: {serial}')
    for phase, label in [('idle', 'TIMER_MUTEX'), ('loaded', 'TIMER_MUTEX_LOAD')]:
        samples = re.findall(rf'TIMER_SAMPLE phase={phase} n=(\d+) due=(\d+) irq=(\d+) '
                             rf'wake=(\d+) resumed=(\d+) work=(\d+)\s+{label} elapsed_us=(\d+) result=(-?\d+)', log)
        if [int(s[0]) for s in samples] != list(range(5)):
            raise AssertionError(f'Incomplete {phase} samples: {serial}')
        for n, due, irq, wake, resumed, work, elapsed, result in samples:
            if int(result) != -110 or (phase == 'loaded' and not int(work)):
                raise AssertionError(f'Invalid {phase} timeout or load at sample {n}: {serial}')
            irq_delta = int(irq) - int(due) if int(irq) else '-'
            wake_delta = int(wake) - int(irq) if int(irq) else '-'
            print(reference, mode, phase, n, elapsed, irq_delta, wake_delta, int(resumed)-int(wake), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-timers-'))
    print(f'Artifacts: {out}', flush=True)
    print('reference mode phase sample elapsed_us deadline_to_irq_us irq_to_wake_us wake_to_resume_us')
    for hpet in (True, False):
        for icount in (False, True):
            measure(args.image, out, hpet, icount)
