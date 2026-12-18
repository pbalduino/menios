"""Controlled HTTP peers for the native curl smoke test."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread
import time
from pathlib import Path
import socket
import struct
import subprocess
from qemu_vm_validation import fat_data_disk
from socketserver import UDPServer, BaseRequestHandler
from qemu_dns_validation import question

from qemu_root_image import edit

PAYLOAD = bytes(range(256)) * 4096


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def response(self, body=b'', status=200):
        self.send_response(status)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        self.response(b'ok')

    def do_GET(self):
        if self.path == '/redirect':
            self.send_response(302)
            self.send_header('Location', '/data')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/data':
            self.response(PAYLOAD if self.headers.get('X-Test') == 'yes' else b'',
                          200 if self.headers.get('X-Test') == 'yes' else 400)
        elif self.path == '/chunk':
            self.send_response(200)
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            self.wfile.write(b'4\r\nmeni\r\n3\r\nos\n\r\n0\r\n\r\n')
        elif self.path == '/close':
            self.send_response(200)
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(b'menios\n')
            self.close_connection = True
        elif self.path == '/short':
            self.send_response(200)
            self.send_header('Content-Length', '64')
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(b'short')
            self.close_connection = True
        elif self.path == '/slow':
            time.sleep(4)
            self.close_connection = True
        else:
            self.response(b'missing', 404)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        self.response(b'ok' if body == PAYLOAD else b'mismatch', 200 if body == PAYLOAD else 400)

    do_PUT = do_POST

    def log_message(self, fmt, *args):
        pass


class DNS(BaseRequestHandler):
    def handle(self):
        packet, sock = self.request
        name, kind = question(packet)
        answer = name == 'curl.test' and kind == 1
        flags = 0x8180 if answer else 0x8183
        header = packet[:2] + struct.pack('!5H', flags, 1, int(answer), 0, 0)
        data = (b'\xc0\x0c' + struct.pack('!HHIH', 1, 1, 60, 4) +
                socket.inet_aton('10.0.2.2')) if answer else b''
        sock.sendto(header + packet[12:] + data, self.client_address)


def start(image, out):
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    Thread(target=server.serve_forever, daemon=True).start()
    dns = UDPServer(('127.0.0.1', 0), DNS)
    Thread(target=dns.serve_forever, daemon=True).start()
    edit(image, '/bin/curl_check', str(Path('build/test/curl_check.elf')))
    base = f'http://10.0.2.2:{server.server_port}'
    cases = [
        ('version', '--version', 0), ('help', '--help', 0),
        ('head', f'-I {base}/data', 0),
        ('download', f'-fL -H X-Test:yes -o /home/download.bin {base}/redirect', 0),
        ('post', f'-f --data-binary @/home/download.bin {base}/post', 0),
        ('put', f'-f -T /home/download.bin {base}/put', 0),
        ('chunks', f'-o /tmp/chunk {base}/chunk', 0),
        ('close', f'-o /tmp/close {base}/close', 0),
        ('truncated', f'{base}/short', 18), ('error', f'-f {base}/missing', 22),
        ('timeout', f'--max-time 1 {base}/slow', 28),
        ('refused', '--connect-timeout 2 http://127.0.0.1:1/', 7),
        ('tls', 'https://127.0.0.1/', 1),
    ]
    script = ['netctl config 0 10.0.2.15 255.255.255.0']
    for name, args, _ in cases:
        script.extend([f'/bin/curl -sS {args} > /dev/ttyS0 2>&1',
                       f'/bin/echo CURL_{name} status=$? > /dev/ttyS0'])
    for name in ('chunk', 'close'):
        script.append(f'/bin/shell_check file /tmp/{name} menios && /bin/echo CURL_{name}_BODY > /dev/ttyS0')
    script += [
        f'/bin/cat /home/download.bin | /bin/curl -fsS --data-binary @- {base}/post > /tmp/post',
        '/bin/echo CURL_stdin status=$? > /dev/ttyS0',
        f'/bin/curl_check {dns.server_address[1]} http://curl.test:{server.server_port}/chunk {base}/slow',
        '/bin/echo CURL_easy status=$? > /dev/ttyS0',
    ]
    script += ['/bin/mount -t fat32 /dev/sata1p1 /opt',
               f'/bin/curl -fsS -o /opt/reboot.txt {base}/chunk',
               '/bin/umount /opt && /bin/echo CURL_unmount status=0 > /dev/ttyS0']
    fat_data_disk(out/'http-fat.hdd', out/'network.conf')
    return (server, dns), '\n'.join(script)+'\n', cases


def verify(image, out, serial, cases):
    assert '\nProtocols: http\n' in serial, 'unexpected protocol advertised by curl --version'
    for name, _, status in [*cases, ('stdin','',0), ('easy','',0), ('unmount','',0)]:
        assert f'\nCURL_{name} status={status}\n' in serial, f'curl {name}, expected {status}'
    for name in ('chunk', 'close'):
        assert f'\nCURL_{name}_BODY\n' in serial
    target = out/'download.bin'
    edit(image, '/home/download.bin', str(target), 'read')
    assert target.read_bytes() == PAYLOAD

def verify_restart(image, out, command, timeout):
    startup = out/'curl-restart.mosh'
    startup.write_text('/bin/mount -r -t fat32 /dev/sata1p1 /opt\n'
                       '/bin/shell_check file /opt/reboot.txt menios && /bin/echo FAT_CURL_OK > /dev/ttyS0\n')
    edit(image, '/home/.moshrc', str(startup))
    serial = out/'restart.log'
    command = command.copy()
    command[command.index('-serial')+1] = f'file:{serial}'
    with (out/'restart.stderr').open('w') as errors:
        proc = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
        try:
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline and proc.poll() is None:
                if serial.exists() and b'\nFAT_CURL_OK\n' in serial.read_bytes().replace(b'\r', b''):
                    return
                time.sleep(.1)
            raise AssertionError(f'download missing after reboot; inspect {serial}')
        finally:
            proc.terminate()
            proc.wait(timeout=10)
