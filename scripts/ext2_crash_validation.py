"""Cut filesystem writes at reproducible points on private ext2 images."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def fsck(image, *, repair=False, allow_dirty=False):
    run = subprocess.run(['e2fsck', '-fy' if repair else '-fn', image],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if run.returncode not in ((0, 1) if repair else (0, 4) if allow_dirty else (0,)):
        raise RuntimeError(run.stdout.decode(errors='replace'))
    return run.returncode


def contents(image, path):
    return subprocess.check_output(['debugfs', '-R', 'cat ' + path, image],
                                   stderr=subprocess.DEVNULL)


def validate(program, base):
    expected = {'create': ('/added', b'added'), 'rename': ('/dst', b'new'),
                'truncate': ('/cut', b'ttt')}
    with tempfile.TemporaryDirectory() as tmp:
        image = Path(tmp) / 'volume.img'
        for operation, (name, data) in expected.items():
            shutil.copyfile(base, image)
            log = subprocess.check_output([program, image, operation, '0'], text=True)
            total = int(re.search(r'mutation writes=(\d+)', log)[1])
            fsck(image)
            if contents(image, name) != data or contents(image, '/sample') != b'ext2test':
                raise AssertionError(f'{operation}: synchronized contents after restart')
            # Repeat on a fresh image. An unsynced ext2 operation may need
            # offline repair, while previously synced unrelated data must survive.
            for point in sorted({1, (total + 1) // 2, total}):
                shutil.copyfile(base, image)
                run = subprocess.run([program, image, operation, str(point)],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                if run.returncode != 77:
                    raise AssertionError(f'{operation}: missed cut at {point}: {run.stdout!r}')
                needed_repair = bool(fsck(image, allow_dirty=True))
                if needed_repair:
                    fsck(image, repair=True)
                fsck(image)
                if contents(image, '/sample') != b'ext2test':
                    raise AssertionError(f'{operation}: damaged synchronized file')
                print(f'{operation} write {point}/{total}: clean after check, needed repair={needed_repair}')


if __name__ == '__main__':
    validate(Path(sys.argv[1]).resolve(), Path(sys.argv[2]))
