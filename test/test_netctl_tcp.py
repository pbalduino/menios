#!/usr/bin/env python3
"""Validate TCP diagnostic commands against real local host sockets."""
import contextlib
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile

BINARY = str(Path(sys.argv[1]).resolve())


def command(*args):
    return [BINARY, 'tcp', *map(str, args)]


def run(*args, status=0, data=None):
    result = subprocess.run(command(*args), input=data, capture_output=True, timeout=12)
    assert result.returncode == status, (args, result.returncode, result.stdout[:200], result.stderr)
    return result.stdout, result.stderr


def port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


@contextlib.contextmanager
def server(count=None):
    number = port()
    process = subprocess.Popen(command('server', '127.0.0.1', number, *([] if count is None else [count])),
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert select.select([process.stdout], [], [], 4)[0], 'server readiness timed out'
        assert b'ready' in process.stdout.readline()
        yield process, number
    finally:
        if process.poll() is None:
            process.kill()
        process.communicate(timeout=3)


def finish(process, status=0):
    out, err = process.communicate(timeout=8)
    assert process.returncode == status, (process.returncode, out[:200], err)
    return out, err


def peer(reply, status=0):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0)); listener.listen(); listener.settimeout(4)
        process = subprocess.Popen(command('client', '127.0.0.1', listener.getsockname()[1], 'hello'),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            connection, _ = listener.accept()
            with connection:
                connection.settimeout(4)
                data = b''
                while True:
                    part = connection.recv(100)
                    if not part:
                        break
                    data += part
                assert data == b'hello'
                reply(connection, process)
                return finish(process, status)
        finally:
            if process.poll() is None:
                process.kill(); process.communicate()


for args in [(), ('client',), ('server',), ('show', 'extra'), ('connect', 'localhost', 9000, 'extra'),
             ('server', 'localhost', 9000), ('server', '127.0.0.1', 9000, 0),
             ('server', '127.0.0.1', 9000, 1001), ('client', '', 9000),
             ('client', '127.0.0.1', 9000, 'x'*4097), ('client', '127.0.0.1', 9000, 'x'*4096, '')]:
    run(*args, status=2)
for value in ('0', '65536', '-1', '+1', '', '1x', '4294967297', '99999999999999999999'):
    run('client', '127.0.0.1', value, status=2)

with server(3) as (process, number):
    assert b'9 bytes verified' in run('client', 'localhost', number, 'hello', 'TCP')[0]
    assert b'0 bytes verified' in run('client', '127.0.0.1', number)[0]
    assert b'4096 bytes verified' in run('client', '127.0.0.1', number, 'x'*4096)[0]
    assert b'3 connections handled, 0 failed' in finish(process)[0]

# Concurrent upload/download exceeds both TCP windows; preserves binary bytes and EOF.
payload = bytes(i % 256 for i in range(262144))
with server(2) as (process, number):
    out, err = run('connect', '127.0.0.1', number, data=payload)
    assert out == payload and not err
    with tempfile.TemporaryFile() as source:
        source.write(payload); source.seek(0)
        result = subprocess.run(command('connect', '127.0.0.1', number), stdin=source, capture_output=True, timeout=12)
        assert result.returncode == 0 and result.stdout == payload and not result.stderr
    assert b'2 connections handled, 0 failed' in finish(process)[0]

# Fragmented responses, incorrect/truncated/extra echoes, refusal and idle timeout.
def fragmented(connection, _):
    for byte in b'hello':
        connection.sendall(bytes([byte]))
    connection.shutdown(socket.SHUT_WR)


assert b'5 bytes verified' in peer(fragmented)[0]
for reply in (b'HELLO', b'hello!', b'hel'):
    def respond(connection, _, data=reply):
        connection.sendall(data); connection.shutdown(socket.SHUT_WR)
    assert b'tcp:' in peer(respond, status=1)[1]
assert b'tcp transfer' in peer(lambda *_: None, status=1)[1]
assert b'tcp connect' in run('client', '127.0.0.1', port(), 'hello', status=1)[1]

# Listener conflicts, idle/active cancellation, and reusing a released port.
for signo in (signal.SIGINT, signal.SIGTERM):
    with server() as (process, number):
        run('server', '127.0.0.1', number, 1, status=1)
        process.send_signal(signo)
        assert b'0 connections handled' in finish(process, 128+signo)[0]
        with socket.socket() as rebound:
            rebound.bind(('127.0.0.1', number))
    peer(lambda connection, child: child.send_signal(signo), status=128+signo)
    with server() as (process, number), socket.create_connection(('127.0.0.1', number)) as connection:
        connection.sendall(b'active'); assert connection.recv(6) == b'active'
        process.send_signal(signo)
        assert b'1 connections handled' in finish(process, 128+signo)[0]

# The relay's stdout error is local. The peer may finish echoing before the relay closes TCP.
with server(1) as (process, number):
    reader, writer = os.pipe()
    os.close(reader)
    with os.fdopen(writer, 'wb') as broken_stdout:
        transfer = subprocess.run(command('connect', '127.0.0.1', number), input=payload,
                                  stdout=broken_stdout, stderr=subprocess.PIPE, timeout=8,
                                  env={**os.environ, 'LC_ALL': 'C'})
    assert transfer.returncode == 1, (transfer.returncode, transfer.stderr)
    assert b'tcp transfer: Broken pipe' in transfer.stderr, transfer.stderr
    out, err = process.communicate(timeout=8)
    assert process.returncode in (0, 1), (process.returncode, out, err)
    assert f'1 connections handled, {process.returncode} failed'.encode() in out, (out, err)
    if process.returncode == 1:
        assert b'tcp echo:' in err, err

# Reset an established session while the server is awaiting further input.
with server(1) as (process, number):
    with socket.create_connection(('127.0.0.1', number), timeout=4) as connection:
        connection.sendall(b'x')
        assert connection.recv(1) == b'x'
        connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
    out, err = finish(process, 1)
    assert b'1 connections handled, 1 failed' in out and b'tcp echo:' in err, (out, err)

print('netctl TCP: CLI/DNS, echo integrity/EOF, 256 KiB bidirectional pipes/files, timeouts, signals, conflicts and broken output passed')
