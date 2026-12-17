#!/usr/bin/env python3
"""Boot the ISO with a disposable AHCI root disk that has no Limine configuration."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time
from qemu_network_image import network_image
from qemu_root_image import edit, root_slice


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    parser.add_argument('--iso', type=Path, default=Path('menios.iso'))
    parser.add_argument('--timeout', type=float, default=90)
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-iso-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    image = network_image(args.image, out)
    # Limine can search other disks: prevent a good HDD config from masking a bad ISO.
    subprocess.run(['mdel', '-i', f'{image}@@2M', '::/limine.conf'], check=True)
    startup = out / 'moshrc'
    startup.write_text('/bin/echo ISO_BOOT_OK > /dev/ttyS0\n')
    edit(image, '/home/.moshrc', str(startup))
    serial = out / 'serial.log'
    command = ['qemu-system-x86_64', '-M', 'q35,hpet=on', '-m', '2G', '-smp', '2',
               '-vga', 'std', '-display', 'none', '-monitor', 'none', '-no-reboot', '-nic', 'none',
               '-serial', f'file:{serial}', '-device', 'ahci,id=ahci',
               '-drive', f'file={image},format=raw,if=none,id=hd0',
               '-device', 'ide-hd,drive=hd0,bus=ahci.0',
               '-drive', f'file={args.iso.resolve()},format=raw,media=cdrom,readonly=on,if=none,id=cd0',
               '-device', 'ide-cd,drive=cd0,bus=ahci.1,bootindex=1', '-boot', 'strict=on']
    (out / 'command.json').write_text(json.dumps(command, indent=2))
    with (out / 'qemu.stderr').open('w') as errors:
        process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=errors)
        try:
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                text = serial.read_text(errors='replace').replace('\r', '') if serial.exists() else ''
                if re.search(r'User page fault|Page fault caught|General protection|panic|System halted', text, re.I):
                    raise AssertionError('Guest exception; see serial.log')
                if re.search(r'^ISO_BOOT_OK$', text, re.M):
                    root_type = 'ext2' if root_slice(image) else 'FAT32'
                    assert f'init: mounted {root_type} root' in text
                    assert '[mosh] main entry' in text
                    print('PASS ISO configuration/kernel, AHCI root mount, Mosh and external command', flush=True)
                    return
                if process.poll() is not None:
                    raise RuntimeError('QEMU exited before shell validation; see qemu.stderr')
                time.sleep(.1)
            raise TimeoutError('ISO did not reach the shell; inspect ISO boot configuration and serial.log')
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == '__main__':
    main()
