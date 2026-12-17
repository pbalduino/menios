"""Check local links in the filesystem operations guide and architecture reference."""
from pathlib import Path
import re


def check(page):
    for href in re.findall(r'\[[^\]\n]*\]\(([^)\n]+)\)', page.read_text()):
        if '://' in href:
            continue
        path, _, anchor = href.partition('#')
        target = page.parent / path if path else page
        if not target.is_file():
            raise ValueError(f'{page}: missing {href}')
        if anchor and target.suffix == '.md':
            titles = re.findall(r'^#+ (.+)$', target.read_text(), re.M)
            anchors = {re.sub(r'[^\w -]', '', t.lower()).replace(' ', '-') for t in titles}
            if anchor not in anchors:
                raise ValueError(f'{page}: missing anchor {href}')


if __name__ == '__main__':
    for file in ('docs/filesystem/README.md', 'docs/architecture/filesystem.md'):
        check(Path(file))
