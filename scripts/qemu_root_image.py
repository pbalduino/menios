"""Edit fixtures on the ext2 root or the FAT-only fallback of a disposable test disk."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import uuid


def root_slice(disk):
    linux = uuid.UUID('0fc63daf-8483-4772-8e79-3d69d8477de4').bytes_le
    with open(disk, 'rb') as stream:
        stream.seek(512)
        header = stream.read(512)
        if header[:8] == b'EFI PART':
            start, count, stride = struct.unpack_from('<QII', header, 72)
            stream.seek(start * 512)
            for _ in range(count):
                entry = stream.read(stride)
                if entry[:16] == linux:
                    first, last = struct.unpack_from('<QQ', entry, 32)
                    return first*512, (last-first+1)*512
    return None


def transfer(source, dest, size):
    while size:
        chunk = source.read(min(size, 1024*1024))
        if not chunk:
            raise EOFError('truncated filesystem image')
        dest.write(chunk)
        size -= len(chunk)


def edit(disk, guest, local=None, operation='write'):
    bounds = root_slice(disk)
    if bounds is None:
        image = f'{disk}@@2M'
        commands = {'delete': ['mdel', '-i', image, '::'+guest],
                    'read': ['mcopy', '-o', '-i', image, '::'+guest, local],
                    'write': ['mcopy', '-o', '-i', image, local, '::'+guest]}
        subprocess.run(commands[operation], check=True)
        return
    if any(c in guest for c in '"\\\r\n') or not guest.startswith('/'):
        raise ValueError(guest)
    offset, size = bounds
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        part = work/'root.img'
        with open(disk, 'rb') as src, part.open('wb') as dest:
            src.seek(offset)
            transfer(src, dest, size)
        def debug(command):
            tool = shutil.which('debugfs')
            prefix = [tool] if tool else ['docker','run','--rm','--platform','linux/amd64',
                '-v', f'{work.resolve()}:/work','-w','/work',
                os.environ.get('MENIOS_FS_TOOLS_IMAGE','menios:trunk'),'debugfs']
            return subprocess.run(prefix + ['-w','-R',command,'root.img'], cwd=work, check=True,
                                  capture_output=True, text=True)
        if operation == 'write':
            shutil.copyfile(local, work/'input')
            debug(f'rm "{guest}"')
            debug(f'write input "{guest}"')
            if guest.startswith('/bin/'):
                debug(f'set_inode_field "{guest}" mode 0100755')
        if operation == 'delete':
            debug(f'rm "{guest}"')
            if 'File not found' not in debug(f'stat "{guest}"').stderr:
                raise RuntimeError(f'Failed to remove {guest}')
        else:
            result = debug(f'dump "{guest}" output')
            if not (work/'output').is_file():
                raise RuntimeError(result.stderr)
            if operation == 'read':
                shutil.copyfile(work/'output', local)
                return
            if (work/'output').read_bytes() != (work/'input').read_bytes():
                raise RuntimeError(f'Failed to install {guest}')
        with part.open('rb') as src, open(disk, 'r+b') as dest:
            dest.seek(offset)
            transfer(src, dest, size)


def run_fs_tool(tool, work, *args):
    binary = shutil.which(tool)
    command = [binary] if binary else [
        'docker', 'run', '--rm', '--platform', 'linux/amd64', '-v', f'{work}:/work',
        '-w', '/work', os.environ.get('MENIOS_FS_TOOLS_IMAGE', 'menios:trunk'), tool]
    subprocess.run(command + list(args), cwd=work, check=True)


def verify_storage_fixture(disk):
    work = disk.parent
    part = work / 'scratch.ext2'
    with disk.open('rb') as src, part.open('wb') as dest:
        src.seek(2048 * 512)
        shutil.copyfileobj(src, dest)
    run_fs_tool('e2fsck', work, '-fn', part.name)


def make_storage_fixture(work):
    """Create an MBR disk with an ext2 volume in primary slot 2."""
    volume = work / 'scratch.ext2'
    with volume.open('wb') as stream:
        stream.truncate(16 << 20)
    run_fs_tool('mke2fs', work, '-q', '-F', '-t', 'ext2', '-b', '1024', '-I', '128', volume.name)
    mbr = bytearray(512)
    mbr[510:] = bytes.fromhex('55aa')
    mbr[466] = 0x83
    struct.pack_into('<II', mbr, 470, 2048, volume.stat().st_size // 512)
    disk = work / 'scratch.hdd'
    with disk.open('wb') as dest, volume.open('rb') as src:
        dest.write(mbr)
        dest.seek(2048 * 512)
        shutil.copyfileobj(src, dest)
    return disk
