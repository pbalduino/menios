"""Gate host line coverage separately for the Unicode components exercised here."""
import gzip
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def main(directory):
    # The codec and cell renderer share source files with unrelated facilities.
    components = {
        "src/libc/string.c": {"utf8_decode", "utf8_decode_n", "utf8_encode", "utf8_strlen", "utf8_validate"},
        "src/kernel/framebuffer/framebuffer.c": {"draw_cell", "put_cell", "write_char", "backspace"},
        "src/kernel/framebuffer/fonts.c": None,
        "src/kernel/drivers/input/ps2kb/keytext.c": None,
        "user/libc/multibyte.c": None,
        "user/libc/wideio.c": None,
        "src/kernel/fs/fat32/fat32.c": {"fat32_decode_sfn", "fat32_encode_lfn", "fat32_decode_lfn", "fat32_fill_lfn_entry", "fat32_append_lfn_segment"},
        "src/libc/unicode.c": None,
        "src/libc/locale.c": None,
        "src/libc/collation.c": None,
    }
    functions = {path: set() for path in components}
    lines = {path: {} for path in components}
    notes = sorted(directory.resolve().glob("*.gcno"))
    if not notes:
        raise SystemExit("missing instrumented Unicode test binaries")
    with tempfile.TemporaryDirectory() as temp:
        subprocess.run(["gcov", "--json-format", *notes], cwd=temp, check=True, stdout=subprocess.DEVNULL)
        for report in Path(temp).glob("*.gcov.json.gz"):
            with gzip.open(report, "rt") as stream:
                for source in json.load(stream)["files"]:
                    resolved = Path(source["file"]).resolve()
                    if not resolved.is_relative_to(Path.cwd()):
                        continue
                    path = resolved.relative_to(Path.cwd()).as_posix()
                    if path not in components:
                        continue
                    for line in source["lines"]:
                        if components[path] and line.get("function_name") not in components[path]:
                            continue
                        functions[path].add(line.get("function_name"))
                        n = line["line_number"]
                        lines[path][n] = lines[path].get(n, False) or line["count"] > 0
    passed = True
    for path, counts in lines.items():
        total, hit = len(counts), sum(counts.values())
        print(f"{path}: {hit}/{total} lines ({100*hit/max(1,total):.2f}%)")
        missing = (components[path] or set()) - functions[path]
        if missing:
            print(f"Missing coverage data for {sorted(missing)}")
        passed &= 10*hit > 9*total and not missing
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1])))
