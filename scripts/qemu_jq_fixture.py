"""Exercise the packaged jq with Mosh and the release's portable filter tests."""
import tarfile
from pathlib import Path

from qemu_root_image import edit


def start(image, out):
    def put(name, data):
        local = out / name
        local.write_bytes(data)
        edit(image, '/home/' + name, local)

    put('health.json', '{"status":"ok","city":"Maceió","n":12345678901234567890.125}\n'.encode())
    put('fields.jq', b'[.city, .n, (.status | test("^ok$"))]\n')
    put('invalid.json', b'{oops}\n')
    put('bad.jq', b'. | ]\n')
    cases = [
        ('version', 'jq --version', 0, 'jq-1.8.2', ''),
        ('pipe', '/bin/cat /home/health.json | jq -r .status', 0, 'ok', ''),
        ('fields', 'jq -c -f /home/fields.jq /home/health.json', 0, '["Maceió",12345678901234567890.125,true]', ''),
        ('true', 'jq -ne true', 0, 'true', ''),
        ('false', 'jq -ne false', 1, 'false', ''),
        ('null', 'jq -ne null', 1, 'null', ''),
        ('empty', 'jq -ne empty', 4, '', ''),
        ('syntax', 'jq -nf /home/bad.jq', 3, '', 'compile'),
        ('malformed', 'jq . /home/invalid.json', 5, '', 'parse'),
    ]
    commands = ['export PAGER=less']
    # Mosh emits child-exit diagnostics on the console. Verify jq's own streams
    # via redirection, including the trailing newline and the empty stream.
    for name, command, status, stdout, stderr in cases:
        commands += [f'{command} > /tmp/jq-out 2> /tmp/jq-err',
                     f'/bin/echo JQ_{name}=$? > /dev/ttyS0']
        # Compare the Unicode JSON on the host to avoid shell quoting/encoding.
        if name == 'fields':
            commands.append('/bin/cat /tmp/jq-out > /dev/ttyS0')
        elif stdout:
            commands.append(f'/bin/shell_check file /tmp/jq-out {stdout} && /bin/echo JQ_OUT_{name} > /dev/ttyS0')
        else:
            commands.append(f'/bin/shell_check empty /tmp/jq-out && /bin/echo JQ_OUT_{name} > /dev/ttyS0')
        assertion = f'contains /tmp/jq-err {stderr}' if stderr else 'empty /tmp/jq-err'
        commands.append(f'/bin/shell_check {assertion} && /bin/echo JQ_ERR_{name} > /dev/ttyS0')

    suites = {'base64': 10, 'uri': 20, 'onig': 47, 'manonig': 19, 'man': 231, 'optional': 2}
    archive = Path('vendor/jq-dist/jq-1.8.2.tar.gz')
    with tarfile.open(archive) as tar:
        for suite in suites:
            name = suite + '.test'
            put(name, tar.extractfile('jq-1.8.2/tests/' + name).read())
    for suite in suites:
        commands += [f'/usr/bin/jq --run-tests /home/{suite}.test > /home/{suite}.log 2>&1',
                     f'/bin/echo JQ_SUITE_{suite}=$? > /dev/ttyS0',
                     f'/usr/bin/grep malformed /home/{suite}.log > /dev/ttyS0']
    return '\n'.join(commands) + '\n', cases, suites


def verify(text, cases, suites):
    for name, _, status, stdout, _ in cases:
        expected = [f'JQ_{name}={status}', f'JQ_ERR_{name}', stdout if name == 'fields' else f'JQ_OUT_{name}']
        for marker in expected:
            assert f'\n{marker}\n' in text, f'missing jq result {marker}'
    for suite, count in suites.items():
        assert f'\n{count} of {count} tests passed (0 malformed, 0 skipped)\n' in text, f'incomplete {suite} fixture'
        assert f'\nJQ_SUITE_{suite}=0\n' in text, f'upstream jq fixture failed: {suite}'
    print('PASS native jq CLI and upstream fixtures: ' + ', '.join(suites))
