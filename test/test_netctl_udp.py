#!/usr/bin/env python3
"""Exercise UDP CLI processes against real, local host sockets."""
import contextlib
from pathlib import Path
import select
import signal
import socket
import subprocess
import sys
import time

BINARY = str(Path(sys.argv[1]).resolve())


def run(*args, status=0):
    result = subprocess.run([BINARY, 'udp', *map(str, args)], capture_output=True, timeout=8)
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
    return result.stdout + result.stderr


def port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


@contextlib.contextmanager
def server(count=None, address='127.0.0.1'):
    number = port()
    args = [BINARY, 'udp', 'server', address, str(number)] + ([] if count is None else [str(count)])
    process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert select.select([process.stdout], [], [], 3)[0], 'server readiness timed out'
        assert b'ready' in process.stdout.readline()
        yield process, number
    finally:
        if process.poll() is None:
            process.kill()
        process.communicate(timeout=3)


def finish(process, status=0):
    stdout, stderr = process.communicate(timeout=4)
    assert process.returncode == status, (process.returncode, stdout, stderr)
    return stdout + stderr


def peer_client(reply, *, expected=b'hello', status=0):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as peer:
        peer.bind(('127.0.0.1', 0))
        peer.settimeout(4)
        process = subprocess.Popen([BINARY, 'udp', 'client', '127.0.0.1', str(peer.getsockname()[1]), 'hello'],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            data, source = peer.recvfrom(2048)
            assert data == expected
            reply(peer, source, process)
            return finish(process, status)
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate()


# Validate malformed arguments before touching sockets.
for args in [(), ('client',), ('server',), ('other', '127.0.0.1', 9000),
             ('server', 'localhost', 9000), ('server', '127.0.0.1', 9000, '0'),
             ('server', '127.0.0.1', 9000, '1001'), ('server', '127.0.0.1', 9000, '1', 'extra'),
             ('client', '127.0.0.1', 9000, 'x' * 1473),
             ('client', '127.0.0.1', 9000, 'x' * 1472, 'y')]:
    run(*args, status=2)
for value in ('0', '65536', '-1', '+1', '', '1x', '4294967297', '99999999999999999999999'):
    run('client', '127.0.0.1', value, status=2)
    run('server', '127.0.0.1', value, status=2)

# CLI client/server interoperability, DNS, argument joining and payload boundaries.
with server(4) as (process, number):
    assert b'0 bytes verified' in run('client', '127.0.0.1', number)
    assert b'hello UDP\n' in run('client', 'localhost', number, 'hello', 'UDP')
    assert b'1472 bytes verified' in run('client', '127.0.0.1', number, 'x' * 1472)
    assert b'1472 bytes verified' in run('client', '127.0.0.1', number, 'x' * 1471, '')
    assert b'4 datagrams echoed' in finish(process)

# Server preserves zero/binary/max-size datagrams and drops oversized packets intact.
with server(3, '0.0.0.0') as (process, number), socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as peer:
    peer.settimeout(.2)
    peer.sendto(b'x' * 1473, ('127.0.0.1', number))
    try:
        peer.recvfrom(2048)
        raise AssertionError('server echoed a truncated datagram')
    except socket.timeout:
        pass
    peer.settimeout(2)
    for payload in (b'', bytes(range(256)), bytes(i % 256 for i in range(1472))):
        peer.sendto(payload, ('127.0.0.1', number))
        received, source = peer.recvfrom(2048)
        assert received == payload and source == ('127.0.0.1', number)
    assert b'3 datagrams echoed' in finish(process)

# Reject wrong contents and truncation, and filter replies from a different port.
assert b'does not match' in peer_client(lambda p, a, _: p.sendto(b'HELLO', a), status=1)
assert b'does not match' in peer_client(lambda p, a, _: p.sendto(b'hello' * 400, a), status=1)


def wrong_source(peer, address, process):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as stranger:
        stranger.sendto(b'hello', address)
    time.sleep(.1)
    assert process.poll() is None, 'client accepted a response from an unrelated port'
    peer.sendto(b'hello', address)


assert b'5 bytes verified' in peer_client(wrong_source)
assert b'timed out after 3000 ms' in peer_client(lambda *_: None, status=1)
assert b'udp receive' in run('client', '127.0.0.1', port(), 'hello', status=1)

# An idle blocked server/client responds to signals; server port can be reused.
for signo in (signal.SIGINT, signal.SIGTERM):
    with server() as (process, number):
        run('server', '127.0.0.1', number, '1', status=1)
        process.send_signal(signo)
        assert b'0 datagrams echoed' in finish(process, 128 + signo)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as rebound:
            rebound.bind(('127.0.0.1', number))
    peer_client(lambda p, a, child: child.send_signal(signo), status=128 + signo)

print('netctl UDP: CLI bounds, DNS, empty/binary/maximum datagrams, truncation, peer filtering, timeout, signals and port cleanup passed')
