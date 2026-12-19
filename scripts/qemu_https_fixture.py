"""Exercise the installed CLI and libcurl against disposable HTTPS peers."""
from hashlib import sha256
from http.server import ThreadingHTTPServer
from pathlib import Path
import ssl
from threading import Thread
import time

from qemu_curl_fixture import Handler, PAYLOAD
from qemu_root_image import edit
from qemu_tls_fixture import certificates


class HTTPSHandler(Handler):
    def do_GET(self):
        if self.path == '/cancel':
            self.send_response(200)
            self.send_header('Content-Length', '32768')
            self.end_headers()
            self.wfile.write(b'x' * 4096)
            time.sleep(4)
        elif self.path == '/abrupt':
            self.request.abrupt = True
            self.send_response(200)
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(b'incomplete')
            self.close_connection = True
        elif self.path == '/bad-redirect':
            self.send_response(302)
            self.send_header('Location', self.server.redirect_target)
            self.send_header('Content-Length', '0')
            self.end_headers()
        else:
            super().do_GET()


def serve(context):
    class Peer(ThreadingHTTPServer):
        def process_request_thread(self, sock, addr):
            try:
                sock.settimeout(20)
                with context.wrap_socket(sock, server_side=True) as stream:
                    self.finish_request(stream, addr)
                    if not getattr(stream, 'abrupt', False):
                        stream.unwrap().close()
            except (ConnectionError, ssl.SSLError, TimeoutError):
                pass
            finally:
                self.shutdown_request(sock)
    peer = Peer(('127.0.0.1', 0), HTTPSHandler)
    Thread(target=peer.serve_forever, daemon=True).start()
    return peer


def start(image, out, unseeded, boot_clock=False):
    certificates(out)
    edit(image, '/home/test-ca.pem', out/'root.pem')
    if boot_clock:
        installed = out/'installed-ca.pem'
        edit(image, '/etc/tls-ca.pem', installed, 'read')
        der = ssl.PEM_cert_to_DER_cert(installed.read_text())
        assert sha256(der).hexdigest() == '8ecde6884f3d87b1125ba31ac3fcb13d7016de7f57cc904fe1cb97c6ae98196e'
    else:
        edit(image, '/etc/tls-ca.pem', operation='delete')
    edit(image, '/bin/curl_check', Path('build/test/curl_check.elf'))
    servers = {}
    for name in ('good',) if unseeded else ('good', 'rsa', 'wrong', 'untrusted', 'expired'):
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        suite = {'rsa': 'ECDHE-RSA-AES128-GCM-SHA256',
                 'expired': 'ECDHE-ECDSA-AES128-GCM-SHA256'}.get(name, 'ECDHE-ECDSA-CHACHA20-POLY1305')
        ctx.set_ciphers(suite)
        ctx.load_cert_chain(out/(name+'.pem'), out/(name+'.key'))
        ctx.set_servername_callback(check_sni)
        servers[name] = serve(ctx)

    commands = ['netctl config 0 10.0.2.15 255.255.255.0']
    cases = []

    def check(name, command, status=0):
        commands.extend([command + ' > /dev/ttyS0 2>&1', f'/bin/echo HTTPS_{name} status=$? > /dev/ttyS0'])
        cases.append((name, status))

    def mapping(name):
        return f'service.test:{servers[name].server_port}:10.0.2.2'

    def url(name, path):
        return f'https://service.test:{servers[name].server_port}/{path}'

    def cli(name, path, options=''):
        return f'/bin/curl -sSf --resolve {mapping(name)} {options} {url(name, path)}'

    def easy(name, path, expected):
        return f'/bin/curl_check https {mapping(name)} {url(name, path)} {expected}'

    if boot_clock:
        check('boot_clock', cli('good', 'chunk', '--cacert /home/test-ca.pem'))
    else:
        if not unseeded:
            check('clock', cli('good', 'chunk'), 60)
        check('confirm', '/sbin/tlsclock 1906502400')
    if not unseeded:
        if boot_clock:
            check('default_ca_rejects_test_peer', cli('good', 'chunk'), 60)
        else:
            check('missing_ca', cli('good', 'chunk'), 77)
        commands.append('/bin/echo invalid > /etc/tls-ca.pem')
        check('malformed', cli('good', 'chunk'), 77)
        check('explicit_ca', cli('good', 'chunk', '--cacert /home/test-ca.pem'))
    commands.append('/bin/cat /home/test-ca.pem > /etc/tls-ca.pem')
    if unseeded:
        # With TLS enabled curl seeds its hash tables in curl_global_init.
        check('entropy', cli('good', 'chunk'), 2)
        check('easy_init', '/bin/curl_check unseeded')
    else:
        servers['good'].redirect_target = url('untrusted', 'chunk')
        check('download', cli('good', 'redirect', '-L -H X-Test:yes -o /home/https.bin'))
        check('upload', cli('good', 'post', '--data-binary @/home/https.bin'))
        check('easy', easy('good', 'chunk', 0))
        check('aes128_rsa', cli('rsa', 'chunk'))
        check('easy_aes128_rsa', easy('rsa', 'chunk', 0))
        for name in ('wrong', 'untrusted', 'expired'):
            check(name, cli(name, 'chunk'), 60)
        check('easy_untrusted', easy('untrusted', 'chunk', 60))
        check('redirect_verify', cli('good', 'bad-redirect', f'-L --resolve {mapping("untrusted")}'), 60)
        check('timeout', cli('good', 'slow', '--max-time 1'), 28)
        check('cancel', easy('good', 'cancel', 42))
        check('short', cli('good', 'short'), 18)
        check('close', cli('good', 'close'))
        check('abrupt', cli('good', 'abrupt'), 56)
    return list(servers.values()), '\n'.join(commands) + '\n', cases


def check_sni(sock, hostname, context):
    if hostname != 'service.test':
        return ssl.ALERT_DESCRIPTION_UNRECOGNIZED_NAME


def verify(image, out, text, cases, unseeded):
    for name, status in cases:
        assert f'\nHTTPS_{name} status={status}\n' in text, f'HTTPS {name} failed; see {out}/serial.log'
    if not unseeded:
        target = out/'https.bin'
        edit(image, '/home/https.bin', target, 'read')
        assert target.read_bytes() == PAYLOAD
    print('PASS native HTTPS: ' + ', '.join(name for name, _ in cases))
