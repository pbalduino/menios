"""Exercise the meniOS NFC and NFD APIs against Unicode 17 NormalizationTest.txt."""
import argparse
import ctypes
import hashlib
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("vectors", type=Path)
    args = parser.parse_args()
    data = args.vectors.read_bytes()
    if hashlib.sha256(data).hexdigest() != "5019ffd530751a741900c849c0e010332f142a3612234639bd200b82138a87db":
        parser.error("expected the Unicode 17.0.0 NormalizationTest.txt")
    lib = ctypes.CDLL(str(args.library.resolve()))
    output = ctypes.create_string_buffer(4096)
    count = 0
    for form, expected in (("nfc", (1, 1, 1, 3, 3)), ("nfd", (2, 2, 2, 4, 4))):
        normalize = getattr(lib, "unicode_normalize_" + form)
        normalize.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
        normalize.restype = ctypes.c_size_t
        for number, line in enumerate(data.decode().splitlines(), 1):
            line = line.partition("#")[0].strip()
            if not line or line.startswith("@"):
                continue
            columns = ["".join(chr(int(cp, 16)) for cp in field.split()).encode()
                       for field in line.split(";")[:5]]
            for value, index in zip(columns, expected):
                n = normalize(value, output, len(output))
                if n != len(columns[index]) or output.value != columns[index]:
                    raise ValueError(f"{form} failed on vector line {number}")
                count += 1
    print(f"PASS {count} Unicode 17 canonical normalization assertions")


if __name__ == "__main__":
    main()
