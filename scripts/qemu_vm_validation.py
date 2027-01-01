#!/usr/bin/env python3
"""Run the VM regression payload on a disposable QEMU image."""
import argparse
import hashlib
import struct
import json
import os
from pathlib import Path
import re
import select
import socket
import subprocess
import tempfile
import time
from check_usercopy_elf import copy_instruction
from qemu_network_image import network_image
from qemu_root_image import edit, make_storage_fixture, partitions, root_slice, verify_storage_fixture


def boot_digest(disk):
    _, _, first, last = next(p for p in partitions(disk) if p[1] == 'esp')
    digest = hashlib.sha256()
    with open(disk, 'rb') as stream:
        stream.seek(first * 512)
        remaining = (last - first + 1) * 512
        while remaining:
            chunk = stream.read(min(remaining, 1 << 20))
            if not chunk:
                raise EOFError('truncated boot partition')
            digest.update(chunk)
            remaining -= len(chunk)
    return digest.digest()


def fat_data_disk(path, seed):
    sectors = 262144
    mbr = bytearray(512)
    mbr[450] = 0x0c
    struct.pack_into('<II', mbr, 454, 2048, sectors)
    mbr[510:] = bytes.fromhex('55aa')
    with path.open('wb') as out:
        out.write(mbr)
        out.truncate((2048 + sectors) * 512)
    volume = f'{path}@@1M'
    subprocess.run(['mformat', '-F', '-T', str(sectors), '-i', volume], check=True)
    subprocess.run(['mcopy', '-i', volume, seed, '::fsseed.bin'], check=True)


def record_benchmark(args, disk, serial):
    metrics = {}
    for name, values in re.findall(r'^FS_METRIC (\w+) ([^\r\n]+)', serial, re.M):
        row = {key: int(value) for key, value in re.findall(r'(\w+)=(-?\d+)', values)}
        required = {'ops', 'ns', 'hits', 'misses', 'evictions', 'writes', 'heap_bytes',
                    'heap_delta', 'pool_bytes'}
        if set(row) != required or row['ns'] <= 0 or row['pool_bytes'] <= 0:
            raise ValueError(f'incomplete {name} sample: {values}')
        metrics[name] = row
    for name in ('first_read', 'repeat_read', 'random_read', 'seq_write', 'create', 'lookup'):
        operations = args.bench_files if name in ('create', 'lookup') else 64
        if metrics.get(name, {}).get('ops') != operations:
            raise ValueError(f'missing or incomplete {name} workload')
    layout = 'ext2' if root_slice(disk) else 'fat32'
    result = {'filesystem': layout, 'cpus': args.cpus, 'block_bytes': 4096, 'metrics': metrics}
    args.fs_bench.write_text(json.dumps(result, indent=2) + '\n')
    print(f'PASS {layout} filesystem benchmark: {args.fs_bench}', flush=True)


def validate_fault_report(text, instruction, serial):
    """Check both recovery and fatal markers in order, against the linked fixup."""
    announced = re.search(r'UACCESS_FATAL_SELFTEST fault=0x([0-9a-f]+) recovered=(\d+) unmatched=(\d+)', text)
    if not announced:
        raise AssertionError(f'fatal fixture did not start; inspect {serial}')
    boot = text[:announced.start()].splitlines()
    for marker in ('POLL_COPY_OUT_SELFTEST PASS', 'UACCESS_SELFTEST PASS'):
        if marker not in boot:
            raise AssertionError(f'missing {marker} before the fatal case in {serial}')
    if (int(announced[2]), int(announced[3])) != (2, 0):
        raise AssertionError(f'unexpected fault counts before injection: {announced[0]}')
    report = text[announced.end():]
    address = re.search(r'Faulting address: 0x([0-9a-f]+)', report)
    rip = re.search(r'Fault RIP: 0x([0-9a-f]+)', report)
    if '= Page fault caught =' not in report or not address or not rip:
        raise AssertionError(f'expected a fatal page fault report; inspect {serial}')
    if int(address[1], 16) != int(announced[1], 16):
        raise AssertionError(f'fault at {address[1]}, expected {announced[1]}')
    if int(rip[1], 16) != instruction:
        raise AssertionError(f'fault RIP {rip[1]}, expected annotated rep movsb at {instruction:x}')
    if 'user=no' not in report or 'SURVIVED' in report or '[mosh]' in report:
        raise AssertionError(f'kernel continued after the unmatched copy fault; inspect {serial}')
    # The report must end in halt(), which announces itself; any other output
    # would mean execution continued.
    if 'Saved RFLAGS snapshot' not in report:
        raise AssertionError(f'incomplete page fault report in {serial}')
    tail = [line for line in report[report.index('Saved RFLAGS snapshot'):].splitlines()[1:] if line.strip()]
    if len(tail) != 1 or not tail[0].endswith('System halted.'):
        raise AssertionError(f'expected only "System halted." after the fatal report, got {tail[:3]}')
    return address[1], rip[1], announced[2], announced[3]


def expect_kernel_fault(args, serial, process, verify_cr4):
    """A fault at the copy instruction without a published window must stay fatal."""
    instruction = copy_instruction(args.kernel)
    deadline = time.monotonic() + args.timeout
    text = ''
    while time.monotonic() < deadline:
        text = serial.read_text(errors='replace') if serial.exists() else ''
        if any(marker in text for marker in ('System halted.', 'SURVIVED', 'SETUP_FAIL', '[mosh]')):
            break
        if process.poll() is not None:
            raise RuntimeError('QEMU exited')
        time.sleep(.2)
    else:
        raise TimeoutError('expected fatal kernel page fault')
    time.sleep(2)  # Anything after the report would mean execution continued.
    text = serial.read_text(errors='replace')
    address, rip, recovered, unmatched = validate_fault_report(text, instruction, serial)
    verify_cr4()
    print(f'PASS unmatched copy fault at 0x{address} rip=0x{rip} is fatal '
          f'(recovered={recovered} unmatched_before={unmatched})', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--payload', type=Path, default=Path('build/bin/vm_check.elf'))
    parser.add_argument('--cpus', type=int, choices=(1, 2, 4, 8, 16), default=2)
    parser.add_argument('--uaccess-selftest', action='store_true', help='require the private-root user-copy and poll fixtures at boot')
    parser.add_argument('--expect-kernel-fault', action='store_true',
                        help='require the fatal unmatched copy fault from MENIOS_UACCESS_FATAL_SELFTEST')
    parser.add_argument('--uaccess-stress', metavar='SEED:ITERATIONS',
                        help='run the randomized user-pointer suite and mapping churn instead of the VM suite')
    parser.add_argument('--cpu-protection', choices=('none', 'smep', 'smap', 'both'),
                        help='select SMEP/SMAP support and verify CR4 on every vCPU')
    parser.add_argument('--mutex-timing', action='store_true', help='check the 1 ms error budget with TIMER_SELFTEST=1')
    parser.add_argument('--icount', action='store_true', help='advance virtual time by the guest instruction count')
    parser.add_argument('--no-hpet', action='store_true', help='exercise PIT calibration without an HPET')
    parser.add_argument('--timeout', type=float, default=180)
    parser.add_argument('--gdb-check', action='store_true', help='inspect a blocked pthread through QEMU and GDB')
    parser.add_argument('--kernel', type=Path, default=Path('build/bin/kernel.elf'))
    parser.add_argument('--rng', choices=('host', 'absent', 'delayed'),
                        help='run the entropy regression with this host source')
    parser.add_argument('--storage', action='store_true', help='exercise a second MBR disk and ext2 remounts')
    parser.add_argument('--fs-bench', type=Path, metavar='JSON', help='record guest filesystem benchmarks')
    parser.add_argument('--bench-files', type=int, default=256, help='directory workload size (1 to 100000)')
    args = parser.parse_args()
    if args.uaccess_stress is not None:
        match = re.fullmatch(r'([0-9]{1,20}):([0-9]{1,7})', args.uaccess_stress)
        if not match or int(match[1]) == 0 or not 4 <= int(match[2]) <= 1000000 or int(match[1]) >= 1 << 64:
            parser.error('--uaccess-stress takes SEED:ITERATIONS with a nonzero 64-bit seed and 4 to 1000000 '
                         'iterations, for example 1287:20000')
        args.uaccess_stress = f'{int(match[1])}:{int(match[2])}'
    # Each of these replaces the regular guest suite, so at most one applies.
    exclusive = [name for name, chosen in (('--expect-kernel-fault', args.expect_kernel_fault),
                                           ('--uaccess-stress', args.uaccess_stress),
                                           ('--storage', args.storage), ('--fs-bench', args.fs_bench),
                                           ('--rng', args.rng)) if chosen]
    if len(exclusive) > 1:
        parser.error(f'{" and ".join(exclusive)} select different runs; choose one')
    if (args.expect_kernel_fault or args.uaccess_stress) and (args.gdb_check or args.mutex_timing):
        parser.error('--gdb-check and --mutex-timing inspect the regular guest suite')
    if args.expect_kernel_fault and args.uaccess_selftest:
        parser.error('--expect-kernel-fault already requires the recoverable selftest markers')
    if args.fs_bench and (not 1 <= args.bench_files <= 100000 or args.storage or args.rng):
        parser.error('--fs-bench needs 1 to 100000 files and a dedicated run')
    if args.storage:
        with tempfile.TemporaryDirectory(prefix='ext2-', dir='/tmp') as work:
            scratch = make_storage_fixture(Path(work))
            run_guest(args, scratch, 'syncseed')
            run_guest(args, scratch, 'storage')
            verify_storage_fixture(scratch)
            print('PASS ext2 fsync across QEMU restart, secondary MBR disk and offline e2fsck')
    else:
        run_guest(args)


def run_guest(args, scratch=None, storage_mode=None):
    artifacts = os.environ.get('MENIOS_VM_ARTIFACTS')
    if artifacts:
        Path(artifacts).mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='menios-vm-', dir=artifacts or None)).resolve()
    serial = out / 'serial.log'
    print(f'Artifacts: {out}', flush=True)
    with tempfile.TemporaryDirectory(prefix='mvm-', dir='/tmp') as temporary:
        disk = network_image(args.image, temporary)
        edit(disk, '/bin/vm_check', str(args.payload))
        if args.fs_bench:
            seed = Path(temporary) / 'seed'
            seed.write_bytes(b''.join(bytes([i]) * 4096 for i in range(64)))
            legacy_bench = root_slice(disk) is None
            if legacy_bench:
                scratch = Path(temporary) / 'fat-data.hdd'
                fat_data_disk(scratch, seed)
            else:
                edit(disk, '/home/fsseed.bin', str(seed))
            initial_boot = boot_digest(disk)
        qmp_path = Path(temporary) / 'qmp'
        command = ['qemu-system-x86_64', '-smp', str(args.cpus), '-M', 'q35,hpet=off' if args.no_hpet else 'q35,hpet=on', '-m', '2G',
                   '-vga', 'std', '-nic', 'none', '-no-reboot', '-snapshot', '-display', 'none', '-monitor', 'none',
                   '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                   '-drive', f'file={disk},format=raw,if=none,id=hd0', '-serial', f'file:{serial}',
                   '-qmp', f'unix:{qmp_path},server=on,wait=off', '-rtc', 'base=utc,clock=host']
        if args.fs_bench or args.storage:
            command.remove('-snapshot')
        if scratch:
            command.extend(['-drive', f'file={scratch},format=raw,if=none,id=scratch',
                            '-device', 'ide-hd,drive=scratch,bus=ahci.1'])
        if args.cpu_protection:
            smep = args.cpu_protection in ('smep', 'both')
            smap = args.cpu_protection in ('smap', 'both')
            command.extend(['-cpu', f'qemu64,smep={"on" if smep else "off"},smap={"on" if smap else "off"}'])
        if args.rng in ('host', 'delayed'):
            if args.rng == 'delayed':
                entropy_path = Path(temporary) / 'entropy'
                command.extend(['-chardev', f'socket,id=feed,path={entropy_path},server=on,wait=on',
                                '-object', 'rng-egd,id=entropy,chardev=feed'])
            else:
                command.extend(['-object', 'rng-builtin,id=entropy'])
            rng_device = 'virtio-rng-pci,disable-modern=on,disable-legacy=off,rng=entropy'
            if args.rng == 'delayed':
                rng_device += ',max-bytes=16,period=80'
            command.extend(['-device', rng_device])
        if args.icount:
            command.extend(['-icount', 'shift=3,align=off,sleep=off'])
        if args.gdb_check:
            gdb_socket = Path(temporary) / 'gdb'
            command.extend(['-gdb', f'unix:{gdb_socket},server=on,wait=off'])
        (out / 'command.json').write_text(json.dumps(command, indent=2))
        with (out / 'qemu.stderr').open('w') as errors:
            process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
            debugger = None
            feed = None
            connection = None
            try:
                deadline = time.monotonic() + 10
                if args.rng == 'delayed':
                    feed = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    feed.settimeout(10)
                    while not entropy_path.exists():
                        if process.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError('Entropy socket did not start')
                        time.sleep(.05)
                    feed.connect(str(entropy_path))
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

                entropy_requests = []

                def wait_for(pattern, supply_entropy=False):
                    deadline = time.monotonic() + args.timeout
                    while time.monotonic() < deadline:
                        text = serial.read_text(errors='replace') if serial.exists() else ''
                        if re.search(r'= Page fault caught =|General protection|System halted|panic', text, re.I):
                            raise AssertionError('Kernel exception; inspect serial.log')
                        if re.search(pattern, text):
                            return text
                        if supply_entropy and select.select([feed], [], [], 0)[0]:
                            request = feed.recv(2, socket.MSG_WAITALL)
                            if len(request) != 2 or request[0] != 2 or not request[1]:
                                raise AssertionError(f'Invalid EGD entropy request {request!r}')
                            feed.sendall(os.urandom(request[1]))
                            entropy_requests.append(request[1])
                        if process.poll() is not None:
                            raise RuntimeError('QEMU exited')
                        time.sleep(.2)
                    raise TimeoutError(pattern)

                qmp('qmp_capabilities')

                def verify_cr4():
                    if not args.cpu_protection:
                        return
                    expected = (int(smep) << 20) | (int(smap) << 21)
                    cpus = qmp('query-cpus-fast')
                    if len(cpus) != args.cpus:
                        raise AssertionError(f'Expected {args.cpus} vCPUs, found {len(cpus)}')
                    for cpu in cpus:
                        index = cpu['cpu-index']
                        registers = qmp('human-monitor-command', {'command-line': 'info registers', 'cpu-index': index})
                        cr4 = re.search(r'\bCR4=([0-9a-fA-F]+)', registers)
                        if not cr4 or int(cr4[1], 16) & (3 << 20) != expected:
                            raise AssertionError(f'CPU {index}: expected {args.cpu_protection}, got {cr4 and cr4[0]}')
                        print(f'PASS CPU {index} {cr4[0]} ({args.cpu_protection})', flush=True)

                if args.expect_kernel_fault:
                    expect_kernel_fault(args, serial, process, verify_cr4)
                    return
                boot = wait_for(r'\[mosh\] entering main loop|\[mosh\] main entry')
                if args.uaccess_selftest:
                    for marker in ('UACCESS_SELFTEST', 'POLL_COPY_OUT_SELFTEST'):
                        if f'{marker} PASS' not in boot.splitlines():
                            raise AssertionError(f'missing successful {marker} in {serial}')
                        print(f'PASS {marker}', flush=True)
                verify_cr4()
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
                keys = {'/': 'slash', '-': 'minus', '_': 'shift-minus', ' ': 'spc', '>': 'shift-dot'}
                payload_args = ' ' + storage_mode if args.storage else (' ' + args.rng if args.rng else '')
                if args.uaccess_stress:
                    payload_args = ' uaccess-stress ' + args.uaccess_stress.replace(':', ' ')
                if args.fs_bench:
                    payload_args = f' fsbench {args.bench_files}' + (' fat' if legacy_bench else '')
                for char in f'/bin/vm_check{payload_args} > /dev/ttyS0\n':
                    key = 'ret' if char == '\n' else keys.get(char, 'shift-' + char.lower() if char.isupper() else char)
                    qmp('human-monitor-command', {'command-line': 'sendkey ' + key + ' 40'})
                    time.sleep(.09)
                if args.storage:
                    if storage_mode == 'syncseed':
                        if 'STORAGE_SYNC_READY' not in wait_for(r'STORAGE_SYNC_READY|STORAGE_CHECK FAIL'):
                            raise AssertionError('Guest fsync failed before restart')
                        process.kill()  # No close, unmount or orderly emulator shutdown.
                        process.wait(timeout=10)
                        return
                    if 'STORAGE_CHECK PASS' not in wait_for(r'STORAGE_CHECK (PASS|FAIL)'):
                        raise AssertionError(serial.read_text(errors='replace')[-2000:])
                    qmp('quit')
                    process.wait(timeout=10)
                    return
                if args.uaccess_stress:
                    result = wait_for(r'UACCESS_STRESS (?:PASS|FAIL)[^\n]*\n')
                    for line in result.splitlines():
                        if line.startswith('VM_UACCESS '):
                            print(line, flush=True)
                    seed, count = args.uaccess_stress.split(':')
                    summary = f'UACCESS_STRESS PASS seed={seed} iterations={count}'
                    stats = f'VM_UACCESS random seed={seed} iterations={count} cases={count} '
                    if summary not in result.splitlines() or not any(
                            line.startswith(stats) and ' failed=0 ' in line for line in result.splitlines()):
                        raise AssertionError(f'User-pointer stress failed; inspect {serial}')
                    print(f'PASS user-pointer stress ({args.uaccess_stress})', flush=True)
                    return
                if args.fs_bench:
                    result = wait_for(r'FS_BENCH (PASS|FAIL)')
                    if 'FS_BENCH PASS' not in result:
                        raise AssertionError(f'Guest benchmark failed in {serial}:\n{result[-6000:]}')
                    qmp('quit')
                    process.wait(timeout=10)
                    if boot_digest(disk) != initial_boot:
                        raise AssertionError('boot partition changed during guest run')
                    record_benchmark(args, disk, result)
                    return
                if args.rng:
                    if feed is not None:
                        if 'RNG_WAITING' not in wait_for(r'RNG_WAITING|RNG_CHECK FAIL'):
                            raise AssertionError(f'Guest failed before the first seed; inspect {serial}')
                    result = wait_for(r'RNG_CHECK (PASS|FAIL)', supply_entropy=feed is not None)
                    if feed is not None and (len(entropy_requests) < 2 or entropy_requests[0] >= 80):
                        raise AssertionError(f'Expected a split seed delivery, got requests {entropy_requests!r}')
                    if 'RNG_CHECK PASS' not in result:
                        raise AssertionError(f'Entropy regression failed; inspect {serial}')
                    print(f'PASS entropy regression ({args.rng})', flush=True)
                    return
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
                    if line.startswith(('VM_PAGES ', 'VM_MAP ', 'VM_BENCH ', 'VM_USER_CPU ', 'VM_UACCESS ')):
                        print(line, flush=True)
                if any(result != 'PASS' for result, _ in cases) or 'VM_CHECK PASS failures=0' not in text:
                    raise AssertionError('VM regression failed; inspect serial.log')
                names = [name for _, name in cases]
                for required in (('ext2-symbolic-links', 'boot-files-on-esp', 'ext2-bin-programs') if root_slice(disk) else ()) + ('mount-lifetime', 'tmpfs-symbolic-links', 'process-memory-40-mib', 'signal-handler-mask', 'sigsuspend-handler-mask', 'signal-fp-state', 'signal-red-zone', 'exec-user-page-boundaries', 'framebuffer-mode-queries', 'tty-window-size', 'tmpfs-zero-filled-gap', 'framebuffer-map-lifetime', 'file-buffer-permissions', 'poll-buffer-permissions', 'stat-buffer-permissions', 'poll-timeout-writeback', 'listdir-output', 'syscall-invalid-pointers', 'syscall-pointer-random', 'syscall-mapping-churn', 'user-cpu-migration', 'user-shared-remap', 'shared-surface-permissions', 'private-page-protections', 'sibling-page-revocation', 'elf-image-mappings', 'dynamic-region-scale', 'futex-cancel-fork-unmap', 'extended-clocks', 'pthread-debug-profile', 'pthread-sync-phases', 'pthread-sync-condition', 'pthread-robust-shared',
                                 'canonical-image-and-stack', 'image-guard-sigsegv', 'elf-rodata-write-sigsegv',
                                 'init-reaps-orphans', 'futex-wait-requeue', 'libc-threads', 'pthread-lifecycle', 'stack-overflow-sigsegv', 'kernel-text-isolated', 'rapid-heap-growth-and-exit'):
                    if required not in names:
                        raise AssertionError(f'Missing VM regression: {required}')
                if names.count('free-pages-after-waitpid') != 3 or names.count('concurrent-resident-heaps') != 3:
                    raise AssertionError('Expected three measured heap batches')
                faults = re.findall(r'User page fault at .*terminating pid=(\d+)', text)
                if len(faults) != 18 or len(set(faults)) != 18:
                    raise AssertionError('Expected one diagnostic for each of eighteen fatal user faults')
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
                if feed is not None:
                    feed.close()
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
