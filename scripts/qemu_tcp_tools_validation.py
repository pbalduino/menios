#!/usr/bin/env python3
"""Exercise TCP CLI tools with loopback and local host peers on a disposable QEMU disk."""
import argparse
import json
from pathlib import Path
import re
import select
import socket
import subprocess
import tempfile
import threading
import time
from qemu_network_image import network_image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--loopback', action='store_true', help='run without a NIC or host peers')
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-tcp-tools-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as echo, \
         socket.socket(socket.AF_INET, socket.SOCK_STREAM) as silent, \
         socket.socket(socket.AF_INET, socket.SOCK_STREAM) as client:
        echo.bind(('127.0.0.1', 0))
        silent.bind(('127.0.0.1', 0))
        client.settimeout(10)
        echo.listen(4); silent.listen(4)
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as reservation:
            reservation.bind(('127.0.0.1', 0))
            forward_port = reservation.getsockname()[1]
        payload = bytes(i % 256 for i in range(131072))
        cases = [
            ('local', 'netctl tcp client 127.0.0.1 9100 hello TCP', 0, '9 bytes verified'),
            ('empty', 'netctl tcp client 127.0.0.1 9100', 0, '0 bytes verified'),
            ('invalid', 'netctl tcp client 127.0.0.1 0 hello', 2, 'usage:'),
            ('file', 'netctl tcp connect 127.0.0.1 9100 < /home/input.bin > /home/output.bin', 0, ''),
            ('pipe', 'cat /home/input.bin | netctl tcp connect 127.0.0.1 9100 > /home/pipe.bin', 0, ''),
            ('diagnostics', '/bin/net_stack_check tcp-diagnostics', 0, 'STACK PASS: tcp-diagnostics'),
            ('show', 'netctl tcp show', 0, 'LISTEN 0.0.0.0:9100 0.0.0.0:0 0 0 0'),
        ]
        if not args.loopback:
            cases += [('host', f'netctl tcp client 10.0.2.2 {echo.getsockname()[1]} hello host', 0, '10 bytes verified'),
                      ('hostfile', f'netctl tcp connect 10.0.2.2 {echo.getsockname()[1]} < /home/input.bin > /home/host.bin', 0, ''),
                      ('mismatch', f'netctl tcp client 10.0.2.2 {echo.getsockname()[1]} bad-reply', 1, 'does not match'),
                      ('timeout', f'netctl tcp client 10.0.2.2 {silent.getsockname()[1]} silent', 1, 'tcp transfer:')]
        image = network_image(args.image, out)
        input_file = out / 'input.bin'
        input_file.write_bytes(payload)
        subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', str(input_file), '::/home/input.bin'], check=True)
        startup = out / 'moshrc'
        startup.write_text(('netctl config 0 10.0.2.15 255.255.255.0\n' if not args.loopback else '') +
                           'netctl tcp server 0.0.0.0 9100 > /dev/ttyS0 2>&1 &\n')
        script = []
        for name, options, _, _ in cases:
            script += [f'/bin/echo BEGIN {name} > /dev/ttyS0',
                       options + (' 2> /dev/ttyS0' if '> /home/' in options else ' > /dev/ttyS0 2>&1'),
                       f'/bin/echo END {name} status=$? > /dev/ttyS0']
        script.append('/bin/echo TCP_SCRIPT_DONE > /dev/ttyS0')
        script_path = out / 'tcp-tools.mosh'
        script_path.write_text('\n'.join(script)+'\n')
        for source, target in ((startup, '.moshrc'), (script_path, 'tcp-tools.mosh')):
            subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', str(source), f'::/home/{target}'], check=True)
        serial = out / 'serial.log'
        stop = threading.Event()
        answered = []

        failures = []
        handlers = []

        def respond(connection, quiet):
            try:
                with connection:
                    connection.settimeout(10)
                    if quiet:
                        stop.wait(7)
                        return
                    received = bytearray()
                    while True:
                        data = connection.recv(997)
                        if not data:
                            break
                        received.extend(data)
                        connection.sendall(b'wrong' if data == b'bad-reply' else data)
                    connection.shutdown(socket.SHUT_WR)
                    answered.append(bytes(received))
            except (ConnectionResetError, BrokenPipeError):
                pass  # A client rejecting a bad echo may reset the connection.
            except Exception as error:
                failures.append(error)

        def responder():
            while not stop.is_set():
                for listener in select.select([echo, silent], [], [], .1)[0]:
                    connection, _ = listener.accept()
                    task = threading.Thread(target=respond, args=(connection, listener is silent), daemon=True)
                    handlers.append(task); task.start()

        worker = threading.Thread(target=responder)
        worker.start()
        try:
            with tempfile.TemporaryDirectory(prefix='mut-', dir='/tmp') as directory:
                command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', '2',
                           '-display', 'none', '-vga', 'std', '-monitor', 'none', '-no-reboot',
                           '-serial', f'file:{serial}', '-qmp', f'unix:{directory}/qmp,server=on,wait=off',
                           '-device', 'ahci,id=ahci', '-device', 'ide-hd,drive=hd0,bus=ahci.0',
                           '-drive', f'file={image},format=raw,if=none,id=hd0']
                command += (['-nic', 'none'] if args.loopback else
                            ['-netdev', f'user,id=net0,hostfwd=tcp:127.0.0.1:{forward_port}-:9100',
                             '-device', 'e1000,netdev=net0'])
                (out / 'command.json').write_text(json.dumps(command, indent=2))
                with (out / 'qemu.stderr').open('w') as errors:
                    process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
                    monitor = stream = None
                    try:
                        deadline = time.monotonic()+15
                        while not Path(f'{directory}/qmp').exists():
                            if process.poll() is not None or time.monotonic() > deadline:
                                raise RuntimeError('QEMU startup failed')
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

                        def log():
                            return serial.read_text(errors='replace').replace('\r', '') if serial.exists() else ''

                        def wait_for(predicate):
                            deadline = time.monotonic()+90
                            while time.monotonic() < deadline:
                                text = log()
                                assert not re.search(r'User page fault|Page fault caught|General protection|panic|System halted', text, re.I)
                                if predicate(text):
                                    return text
                                if process.poll() is not None:
                                    raise RuntimeError('Guest exited; see logs')
                                time.sleep(.1)
                            raise TimeoutError('TCP tools validation timed out; see serial.log')

                        def line(text):
                            for char in text:
                                key = {' ': 'spc', '/': 'slash', '-': 'minus', '_': 'shift-minus',
                                       '>': 'shift-dot', '&': 'shift-7', '$': 'shift-4', '?': 'shift-slash',
                                       '=': 'equal', '.': 'dot', '<': 'shift-comma', '|': 'shift-backslash'}.get(char, 'shift-'+char.lower() if char.isupper() else char)
                                result = qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                                assert result == '', result
                                time.sleep(.08)
                            qmp('human-monitor-command', {'command-line': 'sendkey ret 40'})

                        qmp('qmp_capabilities')
                        wait_for(lambda t: re.search(r'^tcp echo server: 0.0.0.0:9100 ready$', t, re.M))
                        if not args.loopback:
                            client.connect(('127.0.0.1', forward_port))
                            def upload():
                                try:
                                    client.sendall(payload); client.shutdown(socket.SHUT_WR)
                                except Exception as error:
                                    failures.append(error)
                            sender = threading.Thread(target=upload)
                            sender.start()
                            reply = bytearray()
                            while True:
                                part = client.recv(4096)
                                if not part:
                                    break
                                reply.extend(part)
                            sender.join(timeout=10)
                            assert not sender.is_alive() and bytes(reply) == payload and not failures
                        line('mosh /home/tcp-tools.mosh')
                        text = wait_for(lambda t: re.search(r'^TCP_SCRIPT_DONE$', t, re.M))
                        for name, _, expected_status, expected_output in cases:
                            block = re.search(rf'^BEGIN {name}\n(.*?)^END {name} status=(\d+)$', text, re.M | re.S)
                            assert block and int(block[2]) == expected_status, (name, block[0] if block else text[-2000:])
                            assert expected_output in block[1], block[1]
                        if not args.loopback:
                            assert b'hello host' in answered and payload in answered and not failures
                        # Exercise foreground Ctrl+C, then rebind and serve another connection.
                        line('netctl tcp server 127.0.0.1 9102 > /dev/ttyS0 2>&1')
                        wait_for(lambda t: re.search(r'^tcp echo server: 127.0.0.1:9102 ready$', t, re.M))
                        qmp('human-monitor-command', {'command-line': 'sendkey ctrl-c 80'})
                        wait_for(lambda t: 'tcp echo server: 0 connections handled, 0 failed' in t)
                        line('/bin/echo STOP status=$? > /dev/ttyS0')
                        wait_for(lambda t: re.search(r'^STOP status=130$', t, re.M))
                        line('netctl tcp server 127.0.0.1 9102 1 > /dev/ttyS0 2>&1 &')
                        wait_for(lambda t: len(re.findall(r'^tcp echo server: 127.0.0.1:9102 ready$', t, re.M)) == 2)
                        line('netctl tcp client 127.0.0.1 9102 reused > /dev/ttyS0 2>&1')
                        wait_for(lambda t: 'tcp reply from 127.0.0.1:9102: 6 bytes verified' in t)
                        line('/bin/echo REUSE status=$? > /dev/ttyS0')
                        wait_for(lambda t: re.search(r'^REUSE status=0$', t, re.M) and 'tcp echo server: 1 connections handled, 0 failed' in t)
                        print('PASS TCP CLI: echo, 128 KiB file/pipe streams, snapshot ABI, Ctrl+C and port reuse' +
                              (' without NIC' if args.loopback else ', host streams, mismatch and timeout'), flush=True)
                    finally:
                        if stream:
                            stream.close()
                        if monitor:
                            monitor.close()
                        process.terminate()
                        try:
                            process.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait(timeout=5)
        finally:
            stop.set()
            worker.join(timeout=2)
            for task in handlers:
                task.join(timeout=2)
        for name in (['output.bin', 'pipe.bin'] + ([] if args.loopback else ['host.bin'])):
            destination = out / name
            subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', f'::/home/{name}', str(destination)], check=True)
            assert destination.read_bytes() == payload, name
        print('PASS transferred file bytes verified from the stopped test disk', flush=True)


if __name__ == '__main__':
    main()
