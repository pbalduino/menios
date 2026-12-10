#!/usr/bin/env python3
"""Exercise poll readiness and interruption on a disposable meniOS disk."""
import argparse
from pathlib import Path
import socket
import tempfile
import threading
import time
from qemu_network_image import network_image
from qemu_network_validation import boot


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--loopback', action='store_true')
    parser.add_argument('--devices', action='store_true', help='exercise device readiness and delayed keyboard input')
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-poll-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    image = network_image(args.image, out)
    if args.devices:
        boot(image, out, 'none', 'devices', marker='STACK PASS: device readiness')
        print('PASS native device poll: null, zero, console alias and delayed input', flush=True)
        return
    if args.loopback:
        boot(image, out, 'none', 'poll', marker='STACK PASS: poll readiness')
    else:
        errors = []
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0)); listener.listen(1); listener.settimeout(120)
            def serve():
                try:
                    conn, _ = listener.accept()
                    with conn:
                        conn.settimeout(10)
                        request = bytearray()
                        while len(request) < 4:
                            part = conn.recv(4-len(request))
                            if not part:
                                raise RuntimeError('Guest closed request early')
                            request.extend(part)
                        assert request == b'poll'
                        data = bytes((i*23)&255 for i in range(131072))
                        for i in range(0, len(data), 997):
                            conn.sendall(data[i:i+997]); time.sleep(.001)
                        conn.shutdown(socket.SHUT_WR)
                        assert conn.recv(1) == b''
                except Exception as error:
                    errors.append(error)
            worker = threading.Thread(target=serve, daemon=True)
            worker.start()
            boot(image, out, 'tcp', f'poll {listener.getsockname()[1]}', marker='STACK PASS: poll readiness')
            worker.join(timeout=10)
            assert not worker.is_alive() and not errors, errors
    print('PASS native poll: files, pipes, UDP, TCP, deadlines, EINTR, cancellation and 128 KiB streams', flush=True)


if __name__ == '__main__':
    main()
