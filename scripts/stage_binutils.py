"""Check all native GNU tools before adding any of them to a meniOS image."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess


def verify(tool):
    # The current SDK always defines this linker-script symbol, even for
    # programs with no TLS variables. ELF64 alone also describes Linux builds.
    result = subprocess.run(['readelf', '-hlsW', str(tool)], check=True,
                            capture_output=True, text=True, env={**os.environ, 'LC_ALL': 'C'})
    data = result.stdout
    if not (re.search(r'Class:\s+ELF64\b', data) and
            re.search(r'Type:\s+EXEC\b', data) and
            re.search(r'Machine:\s+Advanced Micro Devices X86-64', data) and
            not re.search(r'^\s*(?:INTERP|DYNAMIC)\s', data, re.M) and
            re.search(r'\b__menios_tls_size$', data, re.M)):
        raise ValueError(f'{tool} is not a static x86-64 executable linked with the meniOS SDK')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--verify', action='store_true', help='validate without copying')
    action.add_argument('--dest', type=Path, help='image staging directory')
    parser.add_argument('prefix', type=Path)
    parser.add_argument('names', nargs='+', help='native programs to check')
    args = parser.parse_args()
    tools = [args.prefix / 'bin' / name for name in args.names]
    for tool in tools:
        verify(tool)
    if args.dest is not None:
        for tool in tools:
            shutil.copy2(tool, args.dest / tool.name)


if __name__ == '__main__':
    main()
