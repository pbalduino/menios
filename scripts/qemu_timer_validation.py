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
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
    if f'reference={reference} ' not in log:
        raise AssertionError(f'Missing {reference} calibration: {serial}')
    for phase, label in [('idle', 'TIMER_MUTEX'), ('loaded', 'TIMER_MUTEX_LOAD')]:
        controls = re.findall(rf'TIMER_CONTROL phase={phase} n=(\d+) work=(\d+)\s+'
                              rf'{label} elapsed_us=\d+ result=(-?\d+) elapsed_ns=(\d+)', log)
        if [int(s[0]) for s in controls] != list(range(5)):
            raise AssertionError(f'Incomplete {phase} controls: {serial}')
        durations = []
        for n, work, result, elapsed_ns in controls:
            if int(result) != -110 or (phase == 'loaded' and not int(work)):
                raise AssertionError(f'Invalid {phase} control {n}: {serial}')
            durations.append(int(elapsed_ns))
            print(reference, mode, phase, 'control', n, elapsed_ns, '-', '-', '-', '-', '-', '-', flush=True)
        samples = re.findall(rf'TIMER_SAMPLE phase={phase} n=(\d+) due=(\d+) irq=(\d+) '
                             rf'ready=(\d+) selected=(\d+) switched=(\d+) resumed=(\d+) other=(\d+) work=(\d+) '
                             rf'elapsed_ns=(\d+) result=(-?\d+)', log)
        if [int(s[0]) for s in samples] != list(range(5)):
            raise AssertionError(f'Incomplete {phase} samples: {serial}')
        irq_delays = []
        for row in samples:
            n, due, irq, ready, selected, switched, resumed, other, work, elapsed_ns, result = map(int, row)
            if not (due <= ready <= selected <= switched <= resumed) or (irq and irq > ready):
                raise AssertionError(f'Invalid scheduler timestamps at {phase} sample {n}: {serial}')
            if result != -110 or (phase == 'loaded' and not work):
                raise AssertionError(f'Invalid {phase} timeout or load at sample {n}: {serial}')
            irq_delta = irq - due if irq else '-'
            wake_delta = ready - irq if irq else '-'
            if irq:
                irq_delays.append(irq_delta)
            print(reference, mode, phase, 'trace', n, elapsed_ns, irq_delta, wake_delta, selected - ready, switched - selected,
                  resumed - switched, other, flush=True)
        accuracy = sum(abs(ns - 2000000) <= 20000 for ns in durations)
        mutex_budget = sum(2000000 <= ns <= 3000000 for ns in durations)
        irq_jitter = max(irq_delays) - min(irq_delays) if len(irq_delays) > 1 else '-'
        print(f'SUMMARY {reference} {mode} {phase} within_1pct={accuracy}/5 mutex_budget={mutex_budget}/5 '
              f'return_jitter_ns={max(durations)-min(durations)} irq_samples={len(irq_delays)} '
              f'irq_jitter_us={irq_jitter}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-timers-'))
    print(f'Artifacts: {out}', flush=True)
    print('reference mode phase series sample elapsed_ns deadline_to_irq_us irq_to_ready_us ready_to_select_us select_to_switch_us switch_to_return_us other_dispatches')
    for hpet in (True, False):
        for icount in (False, True):
            measure(args.image, out, hpet, icount)
