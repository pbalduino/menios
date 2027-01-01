#!/usr/bin/env python3
"""Verify the linked read-only fixup table targets the expected copy and cleanup."""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

def check(elf):
    with tempfile.TemporaryDirectory() as directory:
        data = Path(directory) / "table"
        subprocess.run(["objcopy", "--dump-section", f".menios_ex_table={data}",
                        elf, str(Path(directory) / "inspected.elf")], check=True)
        instruction, cleanup = struct.unpack("<QQ", data.read_bytes())
    sections = subprocess.check_output(["readelf", "-SW", elf], text=True)
    assert re.search(r"\.menios_ex_table\s+PROGBITS\s+\w+\s+\w+\s+000010\s+00\s+A\s", sections)
    code = subprocess.check_output(["objdump", "-d", "--disassemble=x86_copy_user_bytes", elf], text=True)
    assert re.search(rf"^\s*{instruction:x}:.*\brep movsb", code, re.M), code
    assert re.search(rf"^\s*{cleanup:x}:.*\btest\s+%r8d,%r8d", code, re.M), code
    print("PASS linked user-copy fixup")

if __name__ == "__main__":
    check(sys.argv[1])
