#!/usr/bin/env python3
"""Verify the linked read-only fixup table targets the expected copy and cleanup."""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def copy_instruction(elf):
    """Read the annotated instruction from the kernel actually under test."""
    with tempfile.TemporaryDirectory() as directory:
        data = Path(directory) / "table"
        subprocess.run(["objcopy", "--dump-section", f".menios_ex_table={data}",
                        elf, str(Path(directory) / "inspected.elf")], check=True)
        instruction, cleanup = struct.unpack("<QQ", data.read_bytes())
    code = subprocess.check_output(["objdump", "-d", "--disassemble=x86_copy_user_bytes", elf], text=True)
    if not re.search(rf"^\s*{instruction:x}:.*\brep movsb", code, re.M):
        raise AssertionError(f"invalid user-copy instruction at {instruction:x} in {elf}")
    if not re.search(rf"^\s*{cleanup:x}:.*\btest\s+%r8d,%r8d", code, re.M):
        raise AssertionError(f"invalid user-copy cleanup at {cleanup:x} in {elf}")
    return instruction


def check(elf):
    sections = subprocess.check_output(["readelf", "-SW", elf], text=True)
    assert re.search(r"\.menios_ex_table\s+PROGBITS\s+\w+\s+\w+\s+000010\s+00\s+A\s", sections)
    copy_instruction(elf)


if __name__ == "__main__":
    check(sys.argv[1])
    print("PASS linked user-copy fixup")
