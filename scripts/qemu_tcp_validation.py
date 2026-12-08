#!/usr/bin/env python3
"""Validate TCP syscalls on loopback and an independent host TCP echo server."""
import argparse
from pathlib import Path
import socket
import tempfile
import threading
from qemu_network_image import network_image
from qemu_network_validation import boot


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-tcp-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    failures = []
    finished = threading.Event()
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen(1)
        server.settimeout(120)
        port = server.getsockname()[1]

        def echo():
            try:
                connection, _ = server.accept()
                with connection:
                    connection.settimeout(20)
                    received = bytearray()
                    while True:
                        data = connection.recv(997)
                        if not data:
                            break
                        received.extend(data)
                        connection.sendall(data)
                    assert received == bytes((i * 17) & 255 for i in range(131072))
                    connection.shutdown(socket.SHUT_WR)
            except Exception as error:
                failures.append(error)
            finally:
                finished.set()

        worker = threading.Thread(target=echo, daemon=True)
        worker.start()
        image = network_image(args.image, out)
        boot(image, out, 'tcp', f'tcp {port}', marker='STACK PASS: TCP')
        assert finished.wait(5), 'Host peer did not finish'
        if failures:
            raise failures[0]
    print('PASS native TCP: fork/dup, accept, signals, nonblock, half-close, 128 KiB loopback and host echo', flush=True)


if __name__ == '__main__':
    main()
