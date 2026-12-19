"""Embed the supported profiles so locale selection also works before mounting /usr."""
import json
import sys
from pathlib import Path


def literal(value):
    if isinstance(value, list):
        return "{" + ", ".join(map(literal, value)) + "}"
    return json.dumps(value, ensure_ascii=False)


for path in map(Path, sys.argv[1:]):
    profile = json.loads(path.read_text(encoding="utf-8"))
    print("{")
    for field, value in profile.items():
        print(f"  .{field} = {literal(value)},")
    marker = ("-" if profile["precedes"] else "+") + profile["symbol"]
    print(f"  .currency_info = {literal(marker if profile['symbol'] else '')},")
    print("},")
