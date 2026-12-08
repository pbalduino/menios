"""Prepare disposable network test disks without changing the user's image."""
from pathlib import Path
import shutil
import subprocess


def network_image(source, directory, config='version=1\n'):
    directory = Path(directory)
    image = directory / 'network-test.hdd'
    shutil.copyfile(source, image)
    if config is not None:
        policy = directory / 'network.conf'
        policy.write_text(config)
        subprocess.run(['mmd', '-i', f'{image}@@2M', '::/etc'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        subprocess.run(['mcopy', '-o', '-i', f'{image}@@2M', str(policy), '::/etc/network.conf'], check=True)
    return image.resolve()
