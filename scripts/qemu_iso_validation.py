#!/usr/bin/env python3
"""Boot the ISO with a disposable AHCI root disk that has no Limine configuration."""
import argparse
import qemu_jq_fixture
import qemu_tls_fixture
import qemu_https_fixture
import qemu_curl_fixture
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time
from qemu_network_image import network_image
from qemu_root_image import edit, root_slice


def utility_fixture(image, out, native_ld=False):
    import io
    import tarfile
    archive = out / 'sample.tar.gz'
    with tarfile.open(archive, 'w:gz', format=tarfile.USTAR_FORMAT) as tar:
        content = b'first\nMiXeD-marker\nlast\n'
        info = tarfile.TarInfo('bundle/data')
        info.size = len(content)
        tar.addfile(info, io.BytesIO(content))
    edit(image, '/home/sample.tar.gz', str(archive))
    crontab = out / 'crontab'
    crontab.write_text('@reboot /bin/echo cron-ok > /home/cron-result\n')
    edit(image, '/home/fixture.cron', str(crontab))
    system_table = out / 'system.cron'
    system_table.write_text('@reboot root /bin/echo init-cron-ok > /home/cron-started\n')
    edit(image, '/etc/crontab', str(system_table))
    sample = out / 'native.c'
    sample.write_text('void _start(void) { double n=1.25; long ok=(n*4.0==5.0); '
                      '__asm__ volatile("syscall" : : "a"(60L), "D"(!ok)); }\n')
    edit(image, '/home/native.c', str(sample))
    linked = ''
    if native_ld:
        sample.write_text('#include <stdio.h>\n#include <signal.h>\n#include <unistd.h>\n'
                          'static void handler(int sig) { if(sig==SIGSEGV) write(1, \"native-link-ok\\n\", 15); _exit(0); }\n'
                          'int main(void) { struct sigaction a={0}; a.sa_handler=handler; '
                          'if(sigaction(SIGSEGV,&a,0)) return 1; '
                          'kill(getpid(),SIGSEGV); return 1; }\n')
        edit(image, '/home/hello.c', str(sample))
        linked = ('/bin/as --64 /home/hello.s -o /tmp/hello.o\n'
                  '/bin/ld -T /usr/lib/user_elf.ld -o /tmp/asm-hello /tmp/hello.o\n'
                  '/tmp/asm-hello > /tmp/asm-result\n'
                  '/bin/shell_check contains /tmp/asm-result meniOS && /bin/echo NATIVE_AS_OK > /dev/ttyS0\n'
                  '/usr/bin/tcc /home/hello.c -o /home/hello\n'
                  '/home/hello > /tmp/link-test\n'
                  '/bin/shell_check file /tmp/link-test native-link-ok && /bin/echo NATIVE_LINK_OK > /dev/ttyS0\n')
    return linked + (
        '/usr/bin/tcc -nostdlib -static /home/native.c -o /home/native\n'
        '/home/native && /bin/echo UTIL_TCC > /dev/ttyS0\n'
        'cd /home\n'
        '/bin/gunzip /home/sample.tar.gz | /bin/tar -x\n'
        'alias match="/usr/bin/grep -in"\n'
        'match mixed /home/bundle/data | /usr/bin/xargs -n 1 /bin/echo > /tmp/matched\n'
        '/bin/shell_check file /tmp/matched 2:MiXeD-marker && /bin/echo UTIL_MATCH > /dev/ttyS0\n'
        '/bin/gzip -dc /home/sample.tar.gz | /bin/tar -t > /tmp/archive-list\n'
        '/bin/shell_check file /tmp/archive-list bundle/data && /bin/echo UTIL_TAR > /dev/ttyS0\n'
        '/bin/motd > /tmp/greeting\n'
        '/usr/bin/grep -- meniOS /tmp/greeting && /bin/echo UTIL_MOTD > /dev/ttyS0\n'
        '/bin/touch /.hushlogin\n'
        '/bin/motd > /tmp/hushed\n'
        '/bin/shell_check empty /tmp/hushed && /bin/echo UTIL_HUSH > /dev/ttyS0\n'
        '/bin/true 2> /tmp/debug-test\n'
        '/bin/shell_check empty /tmp/debug-test && /bin/echo UTIL_STDERR > /dev/ttyS0\n'
        '/bin/shell_check root-mode && /bin/echo UTIL_ROOT > /dev/ttyS0\n'
        '/bin/shell_check stdio && /bin/echo UTIL_STDIO > /dev/ttyS0\n'
        '/bin/ps -f | /usr/bin/grep mosh > /tmp/ps\n'
        '/bin/shell_check contains /tmp/ps mosh && /bin/echo UTIL_PS > /dev/ttyS0\n'
        '/bin/uptime > /tmp/uptime\n'
        '/bin/shell_check contains /tmp/uptime average && /bin/echo UTIL_UPTIME > /dev/ttyS0\n'
        '/bin/shell_check timezone && /bin/echo UTIL_ZONE > /dev/ttyS0\n'
        '/bin/shell_check file /home/cron-started init-cron-ok && /bin/echo UTIL_INIT_CRON > /dev/ttyS0\n'
        '/bin/crontab /home/fixture.cron && /usr/sbin/crond --once\n'
        '/bin/shell_check file /home/cron-result cron-ok && /bin/echo UTIL_CRON > /dev/ttyS0\n'
        'unalias match\n'
        'cd /\n'
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--iso', type=Path, default=Path('menios.iso'))
    parser.add_argument('--timeout', type=float, default=90)
    parser.add_argument('--hardware', action='store_true', help='also validate lsh with supported and unclaimed PCI NICs')
    parser.add_argument('--jq', action='store_true', help='test packaged jq and upstream filter fixtures')
    parser.add_argument('--pixman-fence', action='store_true', help='run upstream Pixman guarded-row and compositing regressions')
    parser.add_argument('--elf-sdk', action='store_true', help='exercise the installed shared libc, libm and an ABI-compatible DSO replacement')
    parser.add_argument('--elf-hooks', action='store_true', help='verify dynamic process lifecycle and exit')
    parser.add_argument('--elf-reloc', action='store_true', help='verify eager AMD64 relocation and RELRO')
    parser.add_argument('--elf-graph', action='store_true', help='exercise the installed interpreter dependency graph')
    parser.add_argument('--elf-entry', action='store_true', help='verify dynamic fixed and PIE process entry')
    parser.add_argument('--elf-lifecycle', action='store_true', help='check static ELF startup, termination and archive hooks')
    parser.add_argument('--ipc', action='store_true', help='exercise shared pages and Unix sockets across processes')
    parser.add_argument('--unicode', action='store_true', help='exercise Unicode, regional locales, ext2 filenames and wide I/O')
    parser.add_argument('--math', action='store_true', help='exercise SDK libm and fenv in the guest')
    parser.add_argument('--utilities', action='store_true', help='check archives, Mosh aliases and text utilities on ext2')
    parser.add_argument('--native-ld', action='store_true', help='also exercise an image built with guest GNU ld')
    network = parser.add_mutually_exclusive_group()
    network.add_argument('--https', choices=('seeded', 'unseeded'), help='test authenticated curl transfers')
    network.add_argument('--http', action='store_true', help='validate native curl against a local HTTP fixture')
    network.add_argument('--tls', choices=('seeded', 'unseeded'), help='validate the userspace TLS client')
    parser.add_argument('--https-clock', choices=('boot', 'stale', 'malformed'),
                        help='supply a QEMU firmware UTC sample for the seeded HTTPS fixture')
    args = parser.parse_args()
    if args.https_clock and args.https != 'seeded':
        parser.error('--https-clock requires --https seeded')
    entropy_mode = args.tls or args.https
    if args.jq and entropy_mode == 'unseeded':
        parser.error('--jq needs a seeded guest for /dev/urandom')
    if args.native_ld and not (args.utilities or args.math):
        parser.error('--native-ld requires --utilities or --math')
    out = Path(tempfile.mkdtemp(prefix='menios-iso-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    image = network_image(args.image, out)
    # Limine can search other disks: prevent a good HDD config from masking a bad ISO.
    subprocess.run(['mdel', '-i', f'{image}@@2M', '::/limine.conf'], check=True)
    startup = out / 'moshrc'
    report = ''
    if args.hardware:
        report = ('/bin/lsh | /bin/less > /tmp/lsh.txt\n'
                  '/bin/shell_check hardware /tmp/lsh.txt && /bin/echo LSH_OK > /dev/ttyS0\n')
    if args.jq:
        commands, jq_cases, jq_suites = qemu_jq_fixture.start(image, out)
        report += commands
    if args.pixman_fence:
        directory = Path('build/test/pixman-fence')
        for mode in ('scalar','sse2'):
            for test in ('fence','composite'):
                name = f'{test}-{mode}'
                edit(image, '/bin/' + name, directory / name)
                report += f'/bin/{name} && /bin/echo PIXMAN_{name} > /dev/ttyS0\n'
    if args.elf_sdk:
        directory = Path('build/test/dynamic-elf')
        edit(image, '/lib/libfixture.so.1', directory / 'v2/libfixture.so.1')
        edit(image, '/bin/sdk-main', directory / 'sdk-main')
        for lib in ('plugin.so','tls-plugin.so','bad-plugin.so','bad-tls.so','lazy.so','missing-plt.so','pages.so','pages-next.so',
                    'diamond.so','libldleaf.so','libldright.so','libldleft.so'):
            edit(image, '/lib/'+lib, directory / lib)
        edit(image, '/bin/plugins-main', directory / 'plugins-main')
        for name in ('binding','sharing','static-dl'):
            edit(image, '/bin/'+name, directory / name)
            report += f'/bin/{name} > /dev/ttyS0\n'
        report += '/bin/sdk-main > /dev/ttyS0\n/bin/plugins-main > /dev/ttyS0\n'

    if args.elf_hooks:
        directory = Path('build/test/dynamic-elf')
        for name in ('libldbase.so','libldB.so','libldD.so'):
            edit(image, '/lib/' + name, directory / name)
        edit(image, '/bin/ld_life', directory / 'life_main')
        edit(image, '/bin/ld_life_driver', directory / 'life_driver')
        report += '/bin/ld_life_driver > /dev/ttyS0\n'
    if args.elf_reloc:
        directory = Path('build/test/dynamic-elf')
        for lib in ('symbols', 'imports'):
            name = f'libld{lib}.so'
            edit(image, '/lib/' + name, directory / name)
        for kind in ('fixed', 'pie'):
            name = 'reloc-' + kind
            edit(image, '/bin/' + name, directory / name)
            report += f'/bin/{name} && /bin/echo ELF_RELOC_{kind} > /dev/ttyS0\n'
    if args.elf_graph:
        if args.elf_entry:
            parser.error('--elf-entry uses a different interpreter fixture')
        directory = Path('build/test/dynamic-elf')
        for lib in ('leaf', 'left', 'right'):
            name = f'libld{lib}.so'
            edit(image, '/lib/' + name, directory / name)
        edit(image, '/bin/graph', directory / 'graph')
        report += '/bin/ln /lib/libldleaf.so /usr/lib/libldleaf.so && /bin/graph && /bin/echo ELF_GRAPH_OK > /dev/ttyS0\n'
    if args.elf_graph and args.elf_reloc:
        for name in ('bad_interp','no_library','no_symbol','negative'):
            edit(image, '/bin/' + name, Path('build/test/dynamic-elf') / name)
        report += '/bin/negative > /dev/ttyS0\n'
    if args.elf_entry:
        directory = Path('build/test/dynamic-elf')
        edit(image, '/lib/ld-menios-x86-64.so.1', directory / 'inspect.so')
        for kind in ('fixed', 'pie'):
            edit(image, '/bin/' + kind, directory / kind)
            report += f'/bin/{kind} ok && /bin/echo ELF_ENTRY_{kind} > /dev/ttyS0\n'
    if args.elf_lifecycle:
        directory = Path('build/test/elf-lifecycle')
        edit(image, '/bin/elf_hooks', directory / 'hooks.elf')
        edit(image, '/bin/elf_check', directory / 'check.elf')
        report += '/bin/elf_check > /dev/ttyS0\n'
    if args.ipc:
        edit(image, '/bin/ipc_check', Path('build/test/ipc_check.elf'))
        report += '/bin/ipc_check > /dev/ttyS0\n'
    if args.unicode:
        edit(image, '/bin/locale_check', Path('build/test/locale_check.elf'))
        edit(image, '/bin/unicode_check', Path('build/test/unicode_check.elf'))
        regional_jq = "/bin/jq -n 1.5+2 > /dev/ttyS0\n" if args.jq else ""
        report += ("export LC_ALL=pt_BR.UTF-8\n"
                   "/bin/date -u +REGIONAL_MES=%B > /dev/ttyS0\n"
                   "/bin/date invalid 2> /dev/ttyS0\n"
                   f"{regional_jq}"
                   "export LC_ALL=C\n"
                   '/bin/locale_check > /dev/ttyS0\n'
                   '/bin/unicode-demo --bench > /dev/ttyS0\n'
                   '/bin/unicode_check > /dev/ttyS0\n'
                   '/bin/echo sample 42 > /tmp/unicode-input\n'
                   '/bin/unicode_check --stdio < /tmp/unicode-input > /dev/ttyS0\n')
    if args.math:
        edit(image, '/bin/math_check', Path('build/test/math_check.elf'))
        report += '/bin/math_check > /dev/ttyS0\n'
        if args.native_ld:
            source = out / 'native-math.c'
            source.write_text('#include <math.h>\n#include <fenv.h>\n'
                              'int main(void) { volatile double x = 2; '
                              'return sqrt(x*x) != x || !isfinite(x) || fegetround() != FE_TONEAREST; }\n')
            edit(image, '/home/native-math.c', source)
            report += ('/usr/bin/tcc /home/native-math.c -lm -o /tmp/native-math && '
                       '/tmp/native-math && /bin/echo NATIVE_MATH_OK > /dev/ttyS0\n')
    if args.http:
        servers, commands, cases = qemu_curl_fixture.start(image, out)
        report += commands
    if args.https:
        servers, commands, https_cases = qemu_https_fixture.start(image, out, args.https == 'unseeded', args.https_clock == 'boot')
        report += commands
    if args.tls:
        servers, commands, tls_cases = qemu_tls_fixture.start(image, out, args.tls == 'unseeded')
        report += commands
    if args.utilities:
        report += utility_fixture(image,out,args.native_ld)
    startup.write_text(report + '/bin/echo ISO_BOOT_OK > /dev/ttyS0\n')
    edit(image, '/home/.moshrc', str(startup))
    serial = out / 'serial.log'
    command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', '2',
               '-vga', 'std', '-display', 'none', '-monitor', 'none', '-no-reboot', '-nic', 'none',
               '-serial', f'file:{serial}', '-device', 'ahci,id=ahci',
               '-drive', f'file={image},format=raw,if=none,id=hd0',
               '-device', 'ide-hd,drive=hd0,bus=ahci.0',
               '-drive', f'file={args.iso.resolve()},format=raw,media=cdrom,readonly=on,if=none,id=cd0',
               '-device', 'ide-cd,drive=cd0,bus=ahci.1,bootindex=1', '-boot', 'strict=on']
    if args.http:
        command.extend(['-drive', f'file={out/"http-fat.hdd"},format=raw,if=none,id=curlstore',
                        '-device', 'ide-hd,drive=curlstore,bus=ahci.2'])
    if args.https_clock:
        utc = {'boot': '1906502400', 'stale': '1906502000', 'malformed': '1906502400x'}[args.https_clock]
        command.extend(['-fw_cfg', f'name=opt/org.menios/tls-utc,string={utc}'])
    if entropy_mode:
        command.extend(['-rtc', 'base=2030-06-01T00:00:00,clock=vm'])
    if args.http or entropy_mode == 'seeded' or args.jq:
        command.extend(['-device', 'vmgenid,guid=auto', '-object', 'rng-builtin,id=entropy',
                        '-device', 'virtio-rng-pci,rng=entropy,disable-modern=on,disable-legacy=off'])
    if (args.http or entropy_mode) and not args.hardware:
        command.extend(['-netdev', 'user,id=intel', '-device', 'e1000,netdev=intel,addr=05.0'])
    if args.hardware:
        command.extend(['-netdev', 'user,id=intel', '-device', 'e1000,netdev=intel,addr=05.0',
                        '-netdev', 'user,id=realtek', '-device', 'rtl8139,netdev=realtek,addr=06.0'])
    (out / 'command.json').write_text(json.dumps(command, indent=2))
    with (out / 'qemu.stderr').open('w') as errors:
        process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
        try:
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                text = serial.read_text(errors='replace').replace('\r', '') if serial.exists() else ''
                kernel_error = re.search(r'Page fault caught|General protection|panic|System halted', text, re.I)
                if kernel_error or ('User page fault' in text and not args.pixman_fence):
                    raise AssertionError('Guest exception; see serial.log')
                if re.search(r'^ISO_BOOT_OK$', text, re.M):
                    root_type = 'ext2' if root_slice(image) else 'FAT32'
                    assert f'init: mounted {root_type} root' in text
                    assert '[mosh] main entry' in text
                    if args.http:
                        process.terminate()
                        process.wait(timeout=10)
                        qemu_curl_fixture.verify(image, out, text, cases)
                        qemu_curl_fixture.verify_restart(image, out, command, args.timeout)
                        print('PASS native curl HTTP/1.1 transfers and error statuses')
                    if args.https:
                        process.terminate()
                        process.wait(timeout=10)
                        qemu_https_fixture.verify(image, out, text, https_cases, args.https == 'unseeded')
                    if args.tls:
                        for name, status in tls_cases:
                            assert f'\nTLS_{name} status={status}\n' in text, f'TLS {name} failed; see {serial}'
                        print(f'PASS TLS {args.tls}: ' + ', '.join(name for name, _ in tls_cases))
                    if args.jq:
                        qemu_jq_fixture.verify(text, jq_cases, jq_suites)
                    if args.pixman_fence:
                        for mode in ('scalar','sse2'):
                            for test in ('fence','composite'):
                                assert f'\nPIXMAN_{test}-{mode}\n' in text, f'{test}-{mode} failed; see {serial}'
                        faults = re.findall(r'User page fault at .*terminating pid=(\d+)', text)
                        assert len(faults) == len(set(faults)) == 96, f'unexpected Pixman fault count; see {serial}'
                        print('PASS scalar and SSE2 guarded rows, 96 child SIGSEGVs, canaries and exact ARGB pixels')
                    if args.elf_graph and args.elf_reloc:
                        assert '\nELF_FAILURES_OK\n' in text, f'ELF failure statuses; see {serial}'
                    if args.elf_sdk:
                        assert '\nDYNAMIC_SDK_OK\n' in text and '\nSTATIC_DL_OK\n' in text, f'shared SDK failed; see {serial}'
                        assert '\nDYNAMIC_PLUGIN_OK\n' in text and text.count('\nPLUGIN_FINI\n') == 2, f'plugin regression; see {serial}'
                        assert '\nDYNAMIC_BIND_OK\n' in text and '\nDYNAMIC_PAGES_OK released=' in text, f'loader optimization regression; see {serial}'
                        for line in text.splitlines():
                            if line.startswith(('BIND_NS ', 'SHARING_LIVE ', 'DYNAMIC_PAGES_OK ')):
                                print(line)
                        print('PASS shared libc, pthreads, libm and ABI-compatible library replacement')
                    if args.elf_hooks:
                        traces = re.findall(r'^DYNAMIC_TRACE ([A-Za-z0-9!]+)$', text, re.M)
                        expected = ['PL12BDIM' + marker + 'Aidbbal' for marker in ('','','W','C','F','')]
                        assert traces == expected, f'dynamic callback order {traces}; see {serial}'
                        assert '\nDYNAMIC_STATUS_OK\n' in text and text.count('\nDYNAMIC_IMMEDIATE\n') == 1
                        print('PASS dynamic callback order, atexit, worker exit, fork, exec and immediate exit')
                    if args.elf_reloc:
                        for kind in ('fixed', 'pie'):
                            assert f'\nELF_RELOC_{kind}\n' in text, f'{kind} relocation failed; see {serial}'
                        print('PASS eager binding, pointers, weak symbols, interposition and RELRO')
                    if args.elf_graph:
                        assert '\nELF_GRAPH_OK\n' in text, f'dynamic graph failed; see {serial}'
                        print('PASS packaged interpreter and transitive diamond dependencies')
                    if args.elf_entry:
                        for kind in ('fixed', 'pie'):
                            assert f'\nELF_ENTRY_{kind}\n' in text, f'{kind} entry failed; see {serial}'
                        print('PASS dynamic interpreter, initial stack and handoff for ET_EXEC and PIE')
                    if args.elf_lifecycle:
                        assert '\nELF_LIFECYCLE_OK\n' in text, f'ELF lifecycle failed; see {serial}'
                        print('PASS static ELF startup, archive hooks, termination order and exit status')
                    if args.ipc:
                        assert '\nIPC_OK\n' in text, f'guest IPC check failed; see {serial}'
                        for marker in ('SHM_SURFACES ', 'SHM_RETIRED '):
                            sample = next((line for line in text.splitlines() if line.startswith(marker)), None)
                            assert sample, f'missing {marker.strip()} measurements; see {serial}'
                            print(sample)
                        print('PASS shared surfaces, Unix streams and datagrams, credentials and descriptor passing')
                    if args.unicode:
                        months = 'janeiro fevereiro março abril maio junho julho agosto setembro outubro novembro dezembro'.split()
                        assert any(f'\nREGIONAL_MES={m}\n' in text for m in months), f'guest date format failed; see {serial}'
                        assert '\nuso: date [-u] [+FORMATO]\n' in text, f'guest message catalog failed; see {serial}'
                        if args.jq:
                            assert '\n3.5\n' in text, f'locale changed JSON numeric output; see {serial}'
                        assert '\nLOCALE_OK\n' in text, f'guest locale check failed; see {serial}'
                        assert '\nUNICODE_OK\n' in text, f'guest Unicode check failed; see {serial}'
                        assert '\nWIDE_STDIO sample 42 🍌\n' in text, f'wide standard I/O failed; see {serial}'
                        sample = re.search(r'^1000 canonical caseless comparisons in (\d+) microseconds$', text, re.M)
                        assert sample and 0 < int(sample[1]) < 1_000_000, f'Unicode throughput below 1000 comparisons/s; see {serial}'
                        print(sample[0])
                        print('PASS Unicode codec, normalization, ext2 names, regional locales, benchmark and wide I/O')
                    if args.math:
                        assert '\nLIBM_OK\n' in text, f'guest math check failed; see {serial}'
                        if args.native_ld:
                            assert '\nNATIVE_MATH_OK\n' in text, f'guest tcc -lm failed; see {serial}'
                        print('PASS libm float, double, long double and floating-point environment')
                    if args.hardware:
                        assert '\nLSH_OK\n' in text, 'guest lsh inventory check failed'
                        print('PASS lsh PCI/ACPI inventory, SATA disk and unclaimed Ethernet card')
                    if args.utilities:
                        for marker in ('UTIL_MATCH','UTIL_TAR','UTIL_MOTD','UTIL_HUSH','UTIL_STDERR','UTIL_ROOT','UTIL_STDIO','UTIL_TCC','UTIL_PS','UTIL_UPTIME','UTIL_ZONE','UTIL_CRON','UTIL_INIT_CRON'):
                            assert f'\n{marker}\n' in text, f'missing {marker}; see {serial}'
                        if args.native_ld:
                            assert '\nNATIVE_AS_OK\n' in text, 'guest GNU as/ld sample failed'
                            assert '\nNATIVE_LINK_OK\n' in text, 'native GNU ld check failed'
                        print('PASS archives, aliases, grep/xargs pipeline, motd and stderr isolation')
                    print('PASS ISO configuration/kernel, AHCI root mount, Mosh and external command', flush=True)
                    return
                if process.poll() is not None:
                    raise RuntimeError('QEMU exited before shell validation; see qemu.stderr')
                time.sleep(.1)
            raise TimeoutError('ISO did not reach the shell; inspect ISO boot configuration and serial.log')
        finally:
            if args.http or entropy_mode:
                for server in servers:
                    server.shutdown()
                    server.server_close()
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == '__main__':
    main()
