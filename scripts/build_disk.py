"""Build the Limine ESP and the system volume without mounting host filesystems."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from build_zoneinfo import install as install_zoneinfo


def run(*args):
    subprocess.run(args, check=True)


def build(image, out, config, layout, legacy_bin=None, size_mib=None, tls_ca_bundle=None):
    dual = layout == 'ext2'
    if size_mib is None:
        size_mib = 256 if dual else 128
    if size_mib < (128 if dual else 64):
        raise ValueError('disk too small for the requested layout')
    total_sectors = size_mib * 2048
    with tempfile.TemporaryDirectory(dir=image.parent) as tmp:
        work = Path(tmp)
        disk = work / 'disk'
        with disk.open('wb') as stream:
            stream.truncate(size_mib << 20)
        run('sgdisk', '-n', '1:2048:4095', '-t', '1:ef02', '-n',
            '2:4096:200703' if dual else '2:4096:0', '-t', '2:ef00', disk)
        esp = f'{disk}@@2M'
        # -T bounds mformat to partition 2 instead of the rest of the disk.
        sectors = 196608 if dual else total_sectors - 4096 - 33
        run('mformat', '-F', '-T', str(sectors), '-i', esp)
        run('mmd', '-i', esp, '::/EFI', '::/EFI/BOOT', '::/limine', '::/boot', '::/boot/limine')
        run('mcopy', '-i', esp, out/'kernel.elf', 'limine.conf', out/'limine-bios.sys', '::/')
        for directory in ('limine', 'boot', 'boot/limine'):
            run('mcopy', '-i', esp, out/'limine-bios.sys', '::/'+directory+'/')
        run('mcopy', '-i', esp, out/'EFI/BOOT/BOOTX64.EFI', '::/EFI/BOOT/')
        root = work/'root'
        root.mkdir()
        for directory in ('etc', 'home', 'root', 'doom', 'sbin', 'lib', 'usr/bin', 'usr/sbin', 'usr/lib',
                          'usr/local/bin', 'usr/local/sbin', 'usr/share/doc', 'usr/share/man',
                          'usr/share/zoneinfo', 'var/log', 'var/spool/cron/crontabs', 'var/tmp', 'run', 'opt'):
            (root/directory).mkdir(parents=True, exist_ok=True)
        shutil.copy2(out/'ld-menios-x86-64.so.1', root/'lib/ld-menios-x86-64.so.1')
        for library in ('libmeniosc.so.1', 'libm.so.1'):
            shutil.copy2(out.parent/'sdk/lib'/library, root/'lib'/library)
        if legacy_bin:
            if not dual:
                raise ValueError('--from-fat32 requires the ext2 layout')
            # Replace the destination only once the new boot disk is complete.
            run('mcopy', '-s', '-i', f'{legacy_bin}@@2M', '::/bin', root)
        shutil.copytree(out/'bin', root/'bin', dirs_exist_ok=True)
        for binary in (root/'bin').iterdir():
            binary.chmod(0o755)
        for directory, names in [('usr/bin', ('grep', 'xargs', 'mem', 'tcc', 'jq')), ('usr/sbin', ('crond',)), ('sbin', ('mount', 'umount', 'shutdown', 'tlsclock'))]:
            for name in names:
                source = root/'bin'/name
                if not source.exists():
                    continue
                destination = root/directory/name
                source.replace(destination)
                if dual:
                    source.symlink_to('../'+directory+'/'+name)
                else:
                    shutil.copyfile(destination, source)
        if (root/'usr/bin/tcc').exists():
            sdk = out.parent/'sdk'
            compiler = out.parent/'ports/tcc-0.9.27'
            lib = root/'usr/lib/tcc'
            lib.mkdir()
            shutil.copytree(compiler/'include', lib/'include', ignore=shutil.ignore_patterns('stddef.h'))
            shutil.copy(compiler/'tcc',lib/'tcc-compiler')
            (lib/'tcc-compiler').chmod(0o755)
            shutil.copy(compiler/'libtcc1.a',lib)
            for artifact in ('crt0.o','libmeniosc.a','libm.a','user_elf.ld'):
                shutil.copy(sdk/'lib'/artifact,root/'usr/lib')
            shutil.copytree(sdk/'include',root/'usr/include')
            if (root/'sbin/tlsclock').exists():
                for library in ('libmeniostls.a', 'libmbedtls.a', 'libmbedx509.a', 'libmbedcrypto.a'):
                    shutil.copy(sdk/'lib'/library, root/'usr/lib')
        if (root/'sbin/tlsclock').exists():
            notices = root/'usr/share/doc/mbedtls'
            notices.mkdir()
            shutil.copy('vendor/mbedtls-dist/LICENSE', notices)
        usb_notices = root/'usr/share/doc/libpayload-usb'
        usb_notices.mkdir()
        shutil.copy('vendor/libpayload-usb/LICENSE', usb_notices)
        math_notices = root/'usr/share/doc/musl'
        math_notices.mkdir()
        for notice in ('COPYRIGHT', 'MATH-NOTICES'):
            shutil.copy(Path('vendor/musl-dist')/notice, math_notices)
        if (root/'usr/bin/jq').exists():
            notices = root/'usr/share/doc/jq'
            notices.mkdir()
            for notice in ('COPYING', 'ONIGURUMA-COPYING'):
                shutil.copy(Path('vendor/jq-dist')/notice, notices)
        if (root/'bin/curl').exists():
            notices = root/'usr/share/doc/curl'
            notices.mkdir()
            shutil.copy('vendor/curl-dist/COPYING', notices)
        if tls_ca_bundle:
            if not 0 < tls_ca_bundle.stat().st_size <= 256 * 1024:
                raise ValueError('TLS CA bundle must contain at most 256 KiB of PEM data')
            shutil.copyfile(tls_ca_bundle, root/'etc/tls-ca.pem')
        shutil.copyfile(config, root/'etc/network.conf')
        shutil.copyfile('config/motd', root/'etc/motd')
        for catalog in Path('config/locales/messages').glob('*.cat'):
            folder = root/'usr/share/locale'/catalog.stem/'LC_MESSAGES'
            folder.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(catalog, folder/'menios.cat')
        install_zoneinfo(root/'usr/share/zoneinfo')
        (root/'etc/timezone').write_text('UTC\n')
        (root/'home/.moshrc').write_text('/bin/motd\n')
        for src in ('samples/hello.s', 'scripts/shell_validation.mosh'):
            shutil.copy(src, root/'home')
        for wad in ('doom.wad', 'doom2.wad'):
            if (out/wad).exists():
                shutil.copy(out/wad, root/'doom')
        if dual:
            (root/'bin/gunzip').symlink_to('gzip')
            for directory in ('boot', 'dev', 'proc', 'root', 'tmp', 'usr', 'usr/bin', 'var'):
                (root/directory).mkdir(parents=True, exist_ok=True)
            for alias, target in (('sh', 'mosh'), ('printenv', 'env')):
                link = root/'bin'/alias
                link.unlink(missing_ok=True)
                link.symlink_to(target)
            (root/'var/spool/cron/crontabs').chmod(0o700)
            (root/'root').chmod(0o700)
            (root/'boot').chmod(0o700)
            (root/'var/tmp').chmod(0o1777)
            (root/'tmp').chmod(0o1777)
            (root/'etc/environment').write_text('PATH=/bin:/usr/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/local/sbin\n')
            run('sgdisk', '-n', '3:200704:0', '-t', '3:8300', disk)
            root_blocks = (total_sectors - 33 - 200704) // 8
            volume = work/'root.ext2'
            run('mke2fs', '-q', '-t', 'ext2', '-b', '4096', '-I', '256', '-L', 'menios-root',
                '-E', 'root_owner=0:0', '-d', root, '-F', volume, str(root_blocks))
            # mke2fs -d copies the build user's UID/GID on native Linux builds.
            if os.getuid() or os.getgid():
                commands = work/'owners'
                with commands.open('w') as stream:
                    for entry in sorted(root.rglob('*')):
                        name = '/' + entry.relative_to(root).as_posix()
                        for field in ('uid', 'gid'):
                            stream.write(f'set_inode_field "{name}" {field} 0\n')
                run('debugfs', '-w', '-f', commands, volume)
            with disk.open('r+b') as dest, volume.open('rb') as src:
                dest.seek(200704 * 512)
                shutil.copyfileobj(src, dest)
        else:
            shutil.copyfile(root/'bin/gzip',root/'bin/gunzip')
            for directory in root.iterdir():
                run('mcopy', '-s', '-i', esp, directory, '::/')
        run(out/'limine', 'bios-install', disk, '1')
        os.replace(disk, image)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('config', type=Path)
    parser.add_argument('layout', choices=('ext2', 'fat32'))
    parser.add_argument('--from-fat32', type=Path, help='import /bin from a legacy meniOS FAT-only disk')
    parser.add_argument('--size-mib', type=int, help='total disk size in MiB')
    parser.add_argument('--tls-ca-bundle', type=Path, help='trusted PEM certificates for TLS clients')
    args = parser.parse_args()
    build(args.image, args.output, args.config, args.layout, args.from_fat32, args.size_mib, args.tls_ca_bundle)
