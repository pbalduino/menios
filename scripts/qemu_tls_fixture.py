"""Controlled TLS peers and disposable trust material for the native SDK client."""
import os
from pathlib import Path
from socketserver import BaseRequestHandler, ThreadingTCPServer
import ssl
import subprocess
from threading import Thread
import time

from qemu_root_image import edit


def certificates(work):
    def openssl(*args):
        subprocess.run(['openssl', *args], cwd=work, check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE)

    def request(name):
        key = ['rsa:2048'] if name == 'rsa' else ['ec', '-pkeyopt', 'ec_paramgen_curve:P-256']
        openssl('req', '-new', '-newkey', *key,
                '-nodes', '-keyout', name + '.key', '-out', name + '.csr', '-subj', '/CN=' + name)

    def sign(name, ca, start, end, extension, self_signed=False):
        args = ['-selfsign'] if self_signed else ['-cert', ca + '.pem']
        openssl('ca', '-batch', '-config', 'openssl.cnf', *args, '-keyfile', ca + '.key',
                '-extensions', extension, '-startdate', start + '0101000000Z',
                '-enddate', end + '0101000000Z', '-in', name + '.csr', '-notext',
                '-out', name + '.pem')

    (work/'index').touch()
    (work/'serial').write_text('1000\n')
    (work/'openssl.cnf').write_text("""
[ca]
default_ca = local
[local]
database = index
new_certs_dir = .
serial = serial
default_md = sha256
policy = policy
unique_subject = no
[policy]
commonName = supplied
[authority]
basicConstraints = critical,CA:true
keyUsage = critical,keyCertSign
subjectKeyIdentifier = hash
[server]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:service.test
[wrong]
basicConstraints = critical,CA:false
keyUsage = critical,digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:wrong.test
""")
    for ca in ('root', 'other'):
        request(ca)
        sign(ca, ca, '2020', '2040', 'authority', self_signed=True)
    for name, ca, start, end, ext in [
        ('good', 'root', '2025', '2035', 'server'),
        ('rsa', 'root', '2025', '2035', 'server'),
        ('expired', 'root', '2020', '2029', 'server'),
        ('future', 'root', '2031', '2035', 'server'),
        ('wrong', 'root', '2025', '2035', 'wrong'),
        ('untrusted', 'other', '2025', '2035', 'server')]:
        request(name)
        sign(name, ca, start, end, ext)


def peer(work, mode, cipher='CHACHA20-POLY1305'):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    auth = 'RSA' if mode == 'rsa' else 'ECDSA'
    ctx.set_ciphers(f'ECDHE-{auth}-{cipher}')
    name = 'good' if mode in ('timeout', 'interrupt', 'truncated') else mode
    ctx.load_cert_chain(work/(name + '.pem'), work/(name + '.key'))

    def sni(sock, hostname, context):
        if hostname != 'service.test':
            return ssl.ALERT_DESCRIPTION_UNRECOGNIZED_NAME
    ctx.set_servername_callback(sni)

    class Handler(BaseRequestHandler):
        def handle(self):
            if mode == 'interrupt':
                return
            if mode == 'timeout':
                time.sleep(3)
                return
            self.request.settimeout(20)
            try:
                with ctx.wrap_socket(self.request, server_side=True) as sock:
                    if mode == 'truncated':
                        os.close(sock.detach())
                    elif mode in ('good', 'rsa'):
                        body = bytearray()
                        while len(body) < 17000:
                            chunk = sock.recv(17000 - len(body))
                            if not chunk:
                                return
                            body.extend(chunk)
                        sock.sendall(body[:1000])
                        sock.sendall(body[1000:])
                        sock.unwrap().close()
            except (ssl.SSLError, ConnectionError, TimeoutError):
                # Certificate rejection and guest teardown can close a connection.
                pass

    server = ThreadingTCPServer(('127.0.0.1', 0), Handler)
    server.daemon_threads = True
    Thread(target=server.serve_forever, daemon=True).start()
    return server


def start(image, out, no_rng):
    edit(image, '/bin/tls_check', Path('build/test/tls_check.elf'))
    if not no_rng:
        certificates(out)
        edit(image, '/home/test-ca.pem', out/'root.pem')
        edit(image, '/etc/tls-ca.pem', operation='delete')
    servers = []
    expected = []
    script = ['netctl config 0 10.0.2.15 255.255.255.0']

    def check(name, command, status=0):
        script.extend([command + ' > /dev/ttyS0 2>&1',
                       f'/bin/echo TLS_{name} status=$? > /dev/ttyS0'])
        expected.append((name, status))

    check('clock_missing', '/bin/tls_check clock_missing 0 61')
    check('clock_wrong', '/sbin/tlsclock 1577836800', 1)
    check('clock_set', '/sbin/tlsclock 1906502400')
    if no_rng:
        check('entropy_missing', '/bin/tls_check entropy_missing 0 11')
    else:
        check('missing_ca', '/bin/tls_check missing_ca 0 2')
        script += ['/bin/echo malformed > /etc/tls-ca.pem']
        check('malformed', '/bin/tls_check malformed 0 22')
        script += ['/bin/cat /home/test-ca.pem > /etc/tls-ca.pem']
        for mode, error in [('good', 0), ('rsa', 0), ('expired', 13), ('future', 13), ('wrong', 13),
                            ('untrusted', 13), ('interrupt', 71), ('timeout', 110),
                            ('truncated', 71)]:
            server = peer(out, mode)
            servers.append(server)
            check(mode, f'/bin/tls_check {mode} {server.server_address[1]} {error}')
        server = peer(out, 'good', cipher='AES128-GCM-SHA256')
        servers.append(server)
        check('aes128_ecdsa', f'/bin/tls_check good {server.server_address[1]} 0')
    return servers, '\n'.join(script) + '\n', expected
