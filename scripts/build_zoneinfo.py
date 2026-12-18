"""Compile the pinned IANA source into the guest image using the host zic."""
import hashlib
from pathlib import Path
import subprocess
import tarfile
import tempfile

ARCHIVE = Path(__file__).resolve().parents[1] / 'vendor/tzdata/tzdata2026f.tar.gz'
SHA512 = '26189803c8b3e903dcc467404e2feefb7d190cb1870249a23577ce31e9dcbf187e4704e0b45c8d1366d1c501bb5b53a2e80f8e2828b2163be15e532f6acab52d'
REGIONS = 'africa antarctica asia australasia europe northamerica southamerica etcetera backward'.split()


def install(destination):
    if hashlib.sha512(ARCHIVE.read_bytes()).hexdigest() != SHA512:
        raise ValueError('tzdata archive checksum mismatch')
    with tempfile.TemporaryDirectory() as work, tarfile.open(ARCHIVE) as tz:
        for name in REGIONS:
            (Path(work) / name).write_bytes(tz.extractfile(name).read())
        subprocess.run(['zic', '-b', 'fat', '-d', str(destination.resolve()), *REGIONS],
                       check=True, cwd=work)
        for name in ('zone.tab', 'version'):
            (destination / name).write_bytes(tz.extractfile(name).read())
