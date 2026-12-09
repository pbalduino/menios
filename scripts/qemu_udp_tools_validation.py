#!/usr/bin/env python3
"""Exercise UDP CLI tools with loopback and local host peers on a disposable QEMU disk."""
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
    out = Path(tempfile.mkdtemp(prefix='menios-udp-tools-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as echo, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as silent, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
        echo.bind(('127.0.0.1', 0))
        silent.bind(('127.0.0.1', 0))
        client.settimeout(5)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
            reservation.bind(('127.0.0.1', 0))
            forward_port = reservation.getsockname()[1]
        cases = [('local', '127.0.0.1 9000 hello UDP', 0, b'hello UDP'),
                 ('empty', '127.0.0.1 9000', 0, b'0 bytes verified'),
                 ('invalid', '127.0.0.1 0 hello', 2, b'usage:')]
        if not args.loopback:
            cases += [('host', f'10.0.2.2 {echo.getsockname()[1]} hello host', 0, b'hello host'),
                      ('mismatch', f'10.0.2.2 {echo.getsockname()[1]} bad-reply', 1, b'does not match'),
                      ('timeout', f'10.0.2.2 {silent.getsockname()[1]} silent', 1, b'timed out')]
        image = network_image(args.image, out)
        startup = out / 'moshrc'
        startup.write_text(('netctl config 0 10.0.2.15 255.255.255.0\n' if not args.loopback else '') +
                           'netctl udp server 0.0.0.0 9000 > /dev/ttyS0 2>&1 &\n')
        script = []
        for name, options, _, _ in cases:
            script += [f'/bin/echo BEGIN {name} > /dev/ttyS0',
                       f'netctl udp client {options} > /dev/ttyS0 2>&1',
                       f'/bin/echo END {name} status=$? > /dev/ttyS0']
        script.append('/bin/echo UDP_SCRIPT_DONE > /dev/ttyS0')
        script_path = out / 'udp-tools.mosh'
        script_path.write_text('\n'.join(script)+'\n')
        for source, target in ((startup, '.moshrc'), (script_path, 'udp-tools.mosh')):
            subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', str(source), f'::/home/{target}'], check=True)
        serial = out / 'serial.log'
        stop = threading.Event()
        answered = []

        def responder():
            while not stop.is_set():
                if select.select([echo], [], [], .1)[0]:
                    data, address = echo.recvfrom(2048)
                    answered.append(data)
                    echo.sendto(b'wrong' if data == b'bad-reply' else data, address)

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
                            ['-netdev', f'user,id=net0,hostfwd=udp:127.0.0.1:{forward_port}-:9000',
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
                            raise TimeoutError('UDP tools validation timed out; see serial.log')

                        def line(text):
                            for char in text:
                                key = {' ': 'spc', '/': 'slash', '-': 'minus', '_': 'shift-minus',
                                       '>': 'shift-dot', '&': 'shift-7', '$': 'shift-4', '?': 'shift-slash',
                                       '=': 'equal', '.': 'dot'}.get(char, 'shift-'+char.lower() if char.isupper() else char)
                                result = qmp('human-monitor-command', {'command-line': f'sendkey {key} 40'})
                                assert result == '', result
                                time.sleep(.08)
                            qmp('human-monitor-command', {'command-line': 'sendkey ret 40'})

                        qmp('qmp_capabilities')
                        wait_for(lambda t: re.search(r'^udp echo server: 0.0.0.0:9000 ready$', t, re.M))
                        if not args.loopback:
                            for payload in (b'', bytes(range(256)), bytes(i % 256 for i in range(1472))):
                                client.sendto(payload, ('127.0.0.1', forward_port))
                                reply, address = client.recvfrom(2048)
                                assert reply == payload and address == ('127.0.0.1', forward_port)
                        line('mosh /home/udp-tools.mosh')
                        text = wait_for(lambda t: re.search(r'^UDP_SCRIPT_DONE$', t, re.M))
                        for name, _, expected_status, expected_output in cases:
                            block = re.search(rf'^BEGIN {name}\n(.*?)^END {name} status=(\d+)$', text, re.M | re.S)
                            assert block and int(block[2]) == expected_status, (name, text[-2000:])
                            assert expected_output.decode() in block[1], block[1]
                        if not args.loopback:
                            assert answered == [b'hello host', b'bad-reply'], answered
                        # Exercise foreground Ctrl+C, then rebind and serve another datagram.
                        line('netctl udp server 127.0.0.1 9002 > /dev/ttyS0 2>&1')
                        wait_for(lambda t: re.search(r'^udp echo server: 127.0.0.1:9002 ready$', t, re.M))
                        qmp('human-monitor-command', {'command-line': 'sendkey ctrl-c 80'})
                        wait_for(lambda t: 'udp echo server: 0 datagrams echoed' in t)
                        line('/bin/echo STOP status=$? > /dev/ttyS0')
                        wait_for(lambda t: re.search(r'^STOP status=130$', t, re.M))
                        line('netctl udp server 127.0.0.1 9002 1 > /dev/ttyS0 2>&1 &')
                        wait_for(lambda t: len(re.findall(r'^udp echo server: 127.0.0.1:9002 ready$', t, re.M)) == 2)
                        line('netctl udp client 127.0.0.1 9002 reused > /dev/ttyS0 2>&1')
                        wait_for(lambda t: 'udp reply from 127.0.0.1:9002: 6 bytes verified' in t)
                        line('/bin/echo REUSE status=$? > /dev/ttyS0')
                        wait_for(lambda t: re.search(r'^REUSE status=0$', t, re.M) and 'udp echo server: 1 datagrams echoed' in t)
                        print('PASS UDP CLI: client/server, empty payload, invalid arguments, Ctrl+C and port reuse' +
                              (' without NIC' if args.loopback else ', host binary/MTU echo, mismatch and timeout'), flush=True)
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


if __name__ == '__main__':
    main()
