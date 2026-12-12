#!/usr/bin/env python3
"""Offline documentation preflight; not a substitute for sphinx-build -W."""
from pathlib import Path
from collections import defaultdict
import re
import json
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent / "source"
pages = sorted(ROOT.rglob("*.rst"))
labels = defaultdict(list)
errors = []
for page in pages:
    for label in re.findall(r"^\.\. _([^:]+):\s*$", page.read_text(), re.M):
        labels[label].append(page)
for label, owners in labels.items():
    if len(owners) > 1:
        errors.append(f"duplicate label {label}: {owners}")

def target_path(page, target, suffix=None):
    p = ROOT / target.lstrip("/") if target.startswith("/") else page.parent / target
    return p.with_suffix(suffix) if suffix else p

figures = set()
reachable = {ROOT / "index.rst"}
links = defaultdict(set)
for page in pages:
    text = page.read_text()
    for typ, target in re.findall(r":(ref|doc):`([^`]+)`", text):
        target = target.rsplit("<", 1)[-1].rstrip(">") if "<" in target else target
        if typ == "ref" and target not in labels:
            errors.append(f"{page.name}: unresolved label {target}")
        if typ == "doc" and not target_path(page, target, ".rst").is_file():
            errors.append(f"{page.name}: unresolved doc {target}")
    for target in re.findall(r"^\s*\.\. (?:image|figure)::\s+(\S+)", text, re.M):
        p = target_path(page, target)
        if not p.is_file():
            errors.append(f"{page.name}: missing figure {target}")
        elif p.suffix == ".svg":
            ET.parse(p)
            if p.name.startswith("SPEAR-") and p.name != "SPEAR-Architecture-Illustration-01.svg":
                figures.add(p.name)
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == ".. toctree::":
            for child in lines[i+1:]:
                if not child.strip():
                    continue
                if not child.startswith("   "):
                    break
                item = child.strip()
                if item.startswith(":"):
                    continue
                target = item.rsplit("<", 1)[-1].rstrip(">") if "<" in item else item
                if "://" in target:
                    continue
                p = target_path(page, target, ".rst").resolve()
                if not p.is_file():
                    errors.append(f"{page.name}: unresolved toctree entry {target}")
                links[page.resolve()].add(p)
        if i and re.fullmatch(r"[=#*~^+-]{3,}", line) and len(set(line)) == 1:
            prev = lines[i-1]
            if prev.strip() and not prev.startswith((" ", ".", "|")) and not re.fullmatch(r"[=#*~^+-]+", prev) and len(line) < len(prev):
                errors.append(f"{page.name}:{i+1}: short heading underline")
reachable = {(ROOT / "index.rst").resolve()}
while True:
    new = reachable | {p for parent in reachable for p in links[parent]}
    if new == reachable:
        break
    reachable = new
for page in pages:
    if page.resolve() not in reachable and ":orphan:" not in page.read_text():
        errors.append(f"not in toctree: {page.relative_to(ROOT)}")
expected = {p.name for p in (ROOT / "img").glob("SPEAR-*.svg")
            if p.name != "SPEAR-Architecture-Illustration-01.svg"}
if expected != figures:
    errors.append(f"figure coverage mismatch: {expected ^ figures}")
# The package map is an executable architecture contract, not an illustration
# that can silently drift away from the checkout.
repo = ROOT.parent.parent
specs = json.loads((ROOT.parent / "design" / "diagrams.json").read_text())
architecture = next(s for s in specs if s[0] == "Source_architecture")
seen = set()
for node in architecture[3]:
    path = node[4]
    package = repo / path if path.startswith("server/") else repo / "client" / path
    if path in seen:
        errors.append(f"duplicate architecture directory: {path}")
    seen.add(path)
    if not package.is_dir() or not any(p.is_file() and p.name != "__init__.py"
            and p.suffix in (".py", ".sh") for p in package.rglob("*")):
        errors.append(f"missing or empty architecture directory: {path}")
overview = ET.parse(ROOT.parent / "design" / "architecture_overview.svg")
ns = {"s": "http://www.w3.org/2000/svg"}
overview_paths = [e.text for e in overview.findall(".//s:text", ns)
                  if "DejaVu Sans Mono" in e.get("font-family", "")
                  and e.text != "server/"]
if len(overview_paths) != len(set(overview_paths)) or set(overview_paths) != seen:
    errors.append("overview/package map directory mismatch: "
                  + repr(set(overview_paths) ^ seen))
print(f"Source architecture: {len(seen)} functional blocks checked.")
subprocess.run([sys.executable, str(ROOT.parent / "design" / "generate_diagrams.py"), "--check"], check=True)
if errors:
    raise SystemExit("\n".join(errors))
print(f"Offline preflight: {len(pages)} pages, {len(labels)} labels, {len(figures)} technical figures; all explicit references and toctree entries resolve.")
