#!/usr/bin/env python3
"""Inspect and check offline meniOS GPT images, or archive and restore them."""
import argparse
import gzip
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from qemu_root_image import SECTOR, partitions, run_fs_tool, transfer

def check(image):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory).resolve()
        found = False
        with image.open('rb') as disk:
            for index, kind, first, last in partitions(image):
                if kind not in ('esp', 'linux'):
                    continue
                found = True
                print(f'Checking partition {index} ({kind})', flush=True)
                part = work / 'volume.img'
                with part.open('wb') as out:
                    disk.seek(first * SECTOR)
                    transfer(disk, out, (last - first + 1) * SECTOR)
                if kind == 'linux':
                    run_fs_tool('e2fsck', work, '-fn', part.name)
                elif shutil.which('fsck_msdos') and not shutil.which('fsck.fat'):
                    subprocess.run(['fsck_msdos', '-n', str(part)], check=True)
                else:
                    run_fs_tool('fsck.fat', work, '-n', part.name)
        if not found:
            raise ValueError('no meniOS filesystem partitions found')


def archive(source, destination, restoring):
    # Publish only a complete stream. link() also refuses an existing destination.
    with tempfile.TemporaryDirectory(dir=destination.parent) as directory:
        staged = Path(directory) / 'output'
        reader, writer = (gzip.open, open) if restoring else (open, gzip.open)
        with reader(source, 'rb') as src, writer(staged, 'wb') as dst:
            shutil.copyfileobj(src, dst, 1 << 20)
        os.link(staged, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest='command', required=True)
    for command in ('inspect', 'check', 'sector', 'backup', 'restore'):
        sub = subs.add_parser(command)
        sub.add_argument('image', type=Path)
        if command in ('backup', 'restore'):
            sub.add_argument('destination', type=Path)
        if command == 'sector':
            sub.add_argument('lba', type=int)
    args = parser.parse_args()
    if args.command == 'inspect':
        print('partition type first_lba last_lba bytes')
        for index, kind, first, last in partitions(args.image):
            print(index, kind, first, last, (last - first + 1) * SECTOR)
    elif args.command == 'check':
        check(args.image)
    elif args.command == 'sector':
        if not 0 <= args.lba < args.image.stat().st_size // SECTOR:
            parser.error('LBA is outside the image')
        with args.image.open('rb') as disk:
            disk.seek(args.lba * SECTOR)
            data = disk.read(SECTOR)
        for i in range(0, SECTOR, 16):
            print(f'{args.lba * SECTOR + i:012x}  {data[i:i+16].hex(" ")}')
    else:
        archive(args.image, args.destination, args.command == 'restore')


if __name__ == '__main__':
    main()
