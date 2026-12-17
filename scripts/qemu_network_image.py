"""Prepare disposable network test disks without changing the user's image."""
from pathlib import Path
import shutil

from qemu_root_image import edit


def network_image(source, directory, config='version=1\n'):
    directory = Path(directory)
    image = directory / 'network-test.hdd'
    shutil.copyfile(source, image)
    if config is not None:
        policy = directory / 'network.conf'
        policy.write_text(config)
        edit(image, '/etc/network.conf', str(policy))
    return image.resolve()
