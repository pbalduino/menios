"""Exercise offline tooling on a built disk and disposable copies."""
import argparse
import filecmp
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
from fs_image import archive, check, partitions


def validate(image, layout, mib):
    parts = partitions(image)
    expected = ['bios', 'esp', 'linux'] if layout == 'ext2' else ['bios', 'esp']
    if [kind for _, kind, _, _ in parts] != expected or image.stat().st_size != mib << 20:
        raise AssertionError('unexpected partition layout or disk size')
    check(image)
    with tempfile.TemporaryDirectory() as directory:
        backup = Path(directory) / 'disk.gz'
        copy = Path(directory) / 'restored.hdd'
        archive(image, backup, False)
        archive(backup, copy, True)
        if not filecmp.cmp(image, copy, shallow=False):
            raise AssertionError('backup/restore changed the disk')
        try:
            archive(backup, copy, True)
        except FileExistsError:
            pass
        else:
            raise AssertionError('overwrote an existing destination')
        with copy.open('r+b') as out:
            out.seek(2 * 512)
            out.write(bytes(16))
        try:
            partitions(copy)
        except ValueError:
            pass
        else:
            raise AssertionError('corrupted partition table accepted')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('layout', choices=('ext2', 'fat32'))
    parser.add_argument('size_mib', type=int)
    args = parser.parse_args()
    validate(args.image, args.layout, args.size_mib)
