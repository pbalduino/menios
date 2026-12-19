"""Compile the bundled 8x16 BDF faces into immutable lookup tables."""
import sys
from pathlib import Path


def read_face(path):
    face = {}
    for record in Path(path).read_text().split("STARTCHAR ")[1:]:
        fields, bitmap = record.split("\nBITMAP\n", 1)
        props = dict(line.split(" ", 1) for line in fields.splitlines()[1:])
        code = int(props["ENCODING"])
        rows = bytes.fromhex(bitmap.split("ENDCHAR")[0])
        if props["BBX"] != "8 16 0 -4" or len(rows) != 16 or code in face:
            raise ValueError(f"unsupported glyph {code} in {path}")
        face[code] = rows
    return face


def compile_faces(paths):
    faces = [read_face(path) for path in paths]
    codes = sorted(faces[0])
    if 0xfffd not in codes or any(face.keys() != faces[0].keys() for face in faces):
        raise ValueError("faces must cover the same repertoire including U+FFFD")
    pool = {}
    print("static const struct { uint32_t code; uint16_t face[3]; } glyphs[] = {")
    for code in codes:
        indices = [pool.setdefault(face[code], len(pool)) for face in faces]
        print(f"  {{{code}, {{{', '.join(map(str, indices))}}}}},")
    print("};\nstatic const uint8_t bitmaps[][16] = {")
    for rows in pool:
        print("  {" + ",".join(map(str, rows)) + "},")
    print("};")
    print(f"enum {{ fallback = {codes.index(0xfffd)}, ascii_start = {codes.index(32)} }};")
    assert codes[codes.index(32):codes.index(32) + 95] == list(range(32, 127))


if __name__ == "__main__":
    compile_faces(sys.argv[1:])
