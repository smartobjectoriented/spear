#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Render the UML chapter's diagrams to the SVG files its pages show.

    doc/utils/uml.py           render every diagram, in one PlantUML run
    doc/utils/uml.py --check   fail when a diagram changed since its render

The pages embed the SVG files, so every class, struct and enum a diagram
names links to its page in the class reference Doxygen builds (doc/Doxyfile),
as published next to the manual: the links work from a local build too,
which has no reference of its own. The page names follow Doxygen's own rule, so rendering needs neither
Doxygen nor its output.
"""

import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile

DOC = pathlib.Path(__file__).resolve().parent.parent
REPO = DOC.parent
SOURCES = DOC / 'source' / 'uml' / 'diagrams'
OUTPUT = DOC / 'source' / 'uml' / 'svg'
MANIFEST = OUTPUT / 'sources.sha256'
JAR = DOC / 'utils' / 'plantuml.jar'
API = 'https://smartobjectoriented.github.io/spear/api/'

ELEMENT = re.compile(r'^\s*(?:abstract class|abstract|class|struct|enum|interface|'
                     r'entity|participant|component)\s+("[^"]*"|[\w.:~]+)'
                     r'(?:\s+as\s+(\w+))?', re.M)
DEFINITION = re.compile(r'^\s*(?:typedef\s+)?(class|struct|union)\s+(\w+)'
                        r'(?:\s+final)?\s*(?::[^;{]*)?\{', re.M)
ENUM = re.compile(r'^\s*(?:typedef\s+)?enum\s+(?:class\s+)?(\w+)', re.M)


def escape(name):
    """Doxygen's file name for a compound, with CASE_SENSE_NAMES = YES."""

    table = {'_': '__', ':': '_1', '/': '_2', '<': '_3', '>': '_4', '.': '_8'}
    return ''.join(table.get(c, c) for c in name)


def reference():
    """Maps the names a diagram may use to their page in the class reference."""

    pages, enums, basenames = {}, {}, {}
    for path in sorted((REPO / 'src').rglob('*')):
        if path.suffix not in ('.h', '.cpp') or 'tests' in path.parts:
            continue
        basenames.setdefault(path.name, []).append(path)
        text = path.read_text(errors='replace')
        for kind, name in DEFINITION.findall(text):
            pages.setdefault(name, kind + escape(name) + '.html')
        if path.suffix == '.h':
            for name in ENUM.findall(text):
                enums.setdefault(name, path.name)
    files = {name: escape(name) + '.html' for name, paths in basenames.items()
             if len(paths) == 1}
    for name, header in enums.items():
        if name not in pages and header in files:
            pages[name] = files[header]
    for name, page in files.items():
        pages.setdefault(name, page)
    return pages


def linked(text, pages):
    """The diagram with a link on every element the reference has a page for."""

    links = []
    for label, alias in ELEMENT.findall(text):
        name = label.strip('"').split('\\n')[0].strip()
        page = pages.get(name) or pages.get(name.split('(')[0].strip())
        if page:
            target = alias or (label if not label.startswith('"') else None)
            if target:
                links.append('url of %s is [[%s%s{%s}]]' % (target, API, page, name))
    if not links:
        return text
    lines = '\n'.join(sorted(set(links)))
    return text.replace('@enduml', 'skinparam svgLinkTarget _top\n' + lines + '\n@enduml', 1)


def digests():
    """The digest of every diagram, with the shared style it includes."""

    style = (SOURCES / 'style.iuml').read_bytes()
    return {p.stem: hashlib.sha256(style + p.read_bytes()).hexdigest()
            for p in sorted(SOURCES.glob('*.puml'))}


def check():
    """Exits non-zero when the SVG files do not match the diagrams."""

    current = '\n'.join('%s  %s' % (d, n) for n, d in digests().items()) + '\n'
    if not MANIFEST.exists() or MANIFEST.read_text() != current:
        sys.exit('UML diagrams changed since their render: run doc/utils/uml.py')
    missing = [n for n in digests() if not (OUTPUT / (n + '.svg')).exists()]
    if missing:
        sys.exit('missing SVG for: ' + ', '.join(missing))


def render():
    pages = reference()
    OUTPUT.mkdir(parents=True, exist_ok=True)
    for old in OUTPUT.glob('*.svg'):
        old.unlink()
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        (work / 'style.iuml').write_bytes((SOURCES / 'style.iuml').read_bytes())
        for path in sorted(SOURCES.glob('*.puml')):
            (work / path.name).write_text(linked(path.read_text(), pages))
        subprocess.run(['java', '-jar', str(JAR), '-tsvg', '-nbthread', 'auto',
                        '-failfast2', '-o', str(OUTPUT)] +
                       sorted(str(p) for p in work.glob('*.puml')), check=True)
    MANIFEST.write_text('\n'.join('%s  %s' % (d, n) for n, d in digests().items()) + '\n')


if __name__ == '__main__':
    check() if sys.argv[1:] == ['--check'] else render()
