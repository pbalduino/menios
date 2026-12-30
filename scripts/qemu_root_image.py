"""Edit fixtures on the ext2 root or the FAT-only fallback of a disposable test disk."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import uuid
import zlib


SECTOR = 512
TYPES = {
    '21686148-6449-6e6f-744e-656564454649': 'bios',
    'c12a7328-f81f-11d2-ba4b-00a0c93ec93b': 'esp',
    '0fc63daf-8483-4772-8e79-3d69d8477de4': 'linux',
}


def partitions(image):
    """Read the primary GPT, verifying its checksums and extent bounds."""
    sectors = image.stat().st_size // SECTOR
    with image.open('rb') as disk:
        disk.seek(SECTOR)
        header = bytearray(disk.read(SECTOR))
        if header[:8] != b'EFI PART' or len(header) != SECTOR:
            raise ValueError('expected a GPT disk image')
        size, crc = struct.unpack_from('<II', header, 12)
        header[16:20] = bytes(4)
        if not 92 <= size <= SECTOR or zlib.crc32(header[:size]) != crc:
            raise ValueError('invalid primary GPT header')
        low, high = struct.unpack_from('<QQ', header, 40)
        start, count, stride, crc = struct.unpack_from('<QIII', header, 72)
        table_size = count * stride
        if not (2 <= start < low <= high < sectors and 128 <= stride and
                0 < table_size <= min((low - start) * SECTOR, 16 << 20)):
            raise ValueError('invalid GPT table bounds')
        disk.seek(start * SECTOR)
        table = disk.read(table_size)
        if len(table) != table_size or zlib.crc32(table) != crc:
            raise ValueError('invalid primary GPT entries')
        parts = []
        for index in range(count):
            entry = table[index * stride:(index + 1) * stride]
            if entry[:16] == bytes(16):
                continue
            guid = str(uuid.UUID(bytes_le=entry[:16]))
            first, last = struct.unpack_from('<QQ', entry, 32)
            if not low <= first <= last <= high or any(first <= end and begin <= last
                                                       for _, _, begin, end in parts):
                raise ValueError(f'invalid extent for partition {index + 1}')
            parts.append((index + 1, TYPES.get(guid, guid), first, last))
        return parts


def root_slice(disk):
    disk = Path(disk)
    with disk.open('rb') as stream:
        stream.seek(SECTOR)
        if stream.read(8) != b'EFI PART':
            return None
    for _, kind, first, last in partitions(disk):
        if kind == 'linux':
            return first * SECTOR, (last - first + 1) * SECTOR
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
            if guest.startswith('/bin/') or (guest.startswith(('/lib/', '/usr/lib/')) and os.access(local, os.X_OK)):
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
