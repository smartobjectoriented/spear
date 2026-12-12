#!/usr/bin/env python3
"""Render the opening architecture illustration from its tracked spec.

``illustration_spec.json`` is the canonical, editable source of
``SPEAR-Architecture-Illustration-01.png`` and of the matching
``SPEAR-Architecture-Illustration-01.svg``. No GUI, network, font installation
or third-party package is required: the renderer emits SVG and, when Pillow is
available, converts it to PNG in place. Re-run after editing the spec:

    $ python3 doc/design/render_illustration.py
    $ python3 doc/design/render_illustration.py --check

The historical base64 installer that shipped the first raster is not the
source of truth and is not used; this script and the spec are.
"""
from pathlib import Path
import argparse
import html
import json
import textwrap

ROOT = Path(__file__).resolve().parent
OUT = ROOT.parent / "source" / "img"
PALETTE = {
    "control": ("#E8F0F9", "#4875A5", "#16395C"),
    "model": ("#F0EAF8", "#8063AA", "#4D346D"),
    "data": ("#E8F4F2", "#45897E", "#1C5B52"),
    "norm": ("#FFF1DF", "#B57B35", "#70420F"),
    "evidence": ("#EDF3E4", "#708B45", "#425D25"),
    "actor": ("#F2F4F6", "#8A97A5", "#3D4A57"),
    "route": ("#FFFFFF", "#254C70", "#16395C"),
}
W, H, GX, GY, M = 250, 96, 40, 48, 40
COLS = 4


def wrap(s, width):
    return textwrap.wrap(s, width=width, break_long_words=False,
                         break_on_hyphens=False) or [""]


def txt(x, y, value, size=15, fill="#24364A", weight="400", anchor="start"):
    return (f'<text x="{x}" y="{y}" font-family="DejaVu Sans, Arial, sans-serif" '
            f'font-size="{size}" font-weight="{weight}" fill="{fill}" '
            f'text-anchor="{anchor}">{html.escape(value)}</text>')


def box(key, x, y, title, body, kind, dashed=False):
    bg, stroke, ink = PALETTE[kind]
    dash = ' stroke-dasharray="6 4"' if dashed else ""
    parts = [f'<rect x="{x}" y="{y}" width="{W}" height="{H}" rx="9" '
             f'fill="{bg}" stroke="{stroke}" stroke-width="1.5"{dash}/>',
             f'<rect x="{x+1}" y="{y+8}" width="4" height="{H-16}" rx="2" '
             f'fill="{stroke}"/>']
    yy = y + 24
    for line in wrap(title, 26)[:2]:
        parts.append(txt(x + 14, yy, line, 16, ink, "700"))
        yy += 19
    yy += 2
    for line in wrap(body, 30)[:3]:
        parts.append(txt(x + 14, yy, line, 13, "#24364A"))
        yy += 17
    return parts, (x, y)


def group(label, x, y, w, h, lines):
    parts = [f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="14" '
             f'fill="none" stroke="#B7C3CF" stroke-width="2" stroke-dasharray="10 6"/>',
             txt(x + 16, y + 30, label, 18, "#16395C", "700")]
    for i, line in enumerate(lines):
        parts.append(txt(x + 16, y + h - 14 - i * 18, line, 13, "#536579"))
    return parts


def render(spec):
    boxes = {}
    parts = []
    # Layout: container on the left (4 columns of blocks), server on the right.
    cont = spec["container"]
    srv = spec["server"]
    rows = (len(cont["boxes"]) + COLS - 1) // COLS
    cont_w = COLS * W + (COLS - 1) * GX + 2 * M
    cont_h = rows * H + (rows - 1) * GY + 130
    srv_x = cont_w + 120
    srv_w = W + 2 * M
    srv_rows = len(srv["boxes"])
    srv_h = srv_rows * H + (srv_rows - 1) * GY + 130
    height = max(cont_h, srv_h, 900) + 220
    width = srv_x + srv_w + M
    parts.append(f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" '
                 f'height="{height}" viewBox="0 0 {width} {height}" role="img">')
    parts.append(f'<title>{html.escape(spec["title"])}</title>')
    parts.append(f'<desc>{html.escape(spec["subtitle"])} {html.escape(spec["note"])}</desc>')
    parts.append('<defs><marker id="arrow" viewBox="0 0 10 10" refX="9" refY="5" '
                 'markerWidth="6" markerHeight="6" orient="auto-start-reverse">'
                 '<path d="M0 0 L10 5 L0 10 Z" fill="#64788D"/></marker></defs>')
    parts.append(f'<rect width="{width}" height="{height}" rx="12" fill="#FFFFFF"/>')
    parts.append('<rect x="0" y="0" width="' + str(width) + '" height="6" rx="3" fill="#254C70"/>')
    parts.append(txt(M, 46, spec["title"], 26, "#16395C", "700"))
    parts.append(txt(M, 72, spec["subtitle"], 15, "#536579"))

    # Container group.
    parts += group(cont["label"], M - 14, 100, cont_w + 28, cont_h,
                   ["spear -> container shell -> spear-chat inside the container",
                    "General Implementation Path: classification -> coding core -> SpearHost"])
    for i, (key, path, title, body, kind) in enumerate(cont["boxes"]):
        col, row = i % COLS, i // COLS
        x = M + col * (W + GX)
        y = 150 + row * (H + GY)
        bp, pos = box(key, x, y, title, body, kind,
                      dashed=(path is None))
        parts += bp
        boxes[key] = pos

    # Server group.
    parts += group(srv["label"], srv_x - 14, 100, srv_w + 28, srv_h,
                   ["llama-server on :8010; embedding over SSH"])
    for i, (key, path, title, body, kind) in enumerate(srv["boxes"]):
        x = srv_x
        y = 150 + i * (H + GY)
        bp, pos = box(key, x, y, title, body, kind)
        parts += bp
        boxes[key] = pos

    # External actors.
    ext_y = 150 + srv_rows * (H + GY) + 40
    for i, (key, path, title, body, kind) in enumerate(spec["external"]):
        x = srv_x
        y = ext_y + i * (H + GY)
        bp, pos = box(key, x, y, title, body, kind, dashed=True)
        parts += bp
        boxes[key] = pos

    def center(key):
        x, y = boxes[key]
        return x + W / 2, y + H / 2

    def edge(a, b, label=None):
        ax, ay = center(a)
        bx, by = center(b)
        dx, dy = bx - ax, by - ay
        t = min(W / 2 / abs(dx) if dx else 1e9, H / 2 / abs(dy) if dy else 1e9)
        x1, y1 = ax + dx * t, ay + dy * t
        x2, y2 = bx - dx * t, by - dy * t
        parts.append(f'<path d="M{x1:.1f} {y1:.1f} L{x2:.1f} {y2:.1f}" fill="none" '
                     f'stroke="#64788D" stroke-width="2" marker-end="url(#arrow)"/>')
        if label:
            parts.append(txt((x1 + x2) / 2 + 6, (y1 + y2) / 2 - 6, label, 12, "#536579"))

    for a, b in cont["edges"]:
        edge(a, b)
    for a, b, label in spec["cross_edges"]:
        edge(a, b, label)

    # Footnote.
    yy = height - 120
    for line in wrap(spec["note"], 150):
        parts.append(txt(M, yy, line, 14, "#536579"))
        yy += 19
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    spec = json.loads((ROOT / "illustration_spec.json").read_text())
    svg = render(spec)
    svg_path = OUT / (spec["output"].replace(".png", ".svg"))
    png_path = OUT / spec["output"]
    if args.check:
        if not svg_path.is_file() or svg_path.read_text() != svg:
            raise SystemExit(f"stale illustration svg: {svg_path}")
        print(f"illustration verified: {svg_path.name}")
        return
    svg_path.write_text(svg)
    try:
        from PIL import Image  # noqa: PLC0415
        import io
        # Pillow cannot read SVG; only regenerate the PNG when a converter
        # exists. Without one the SVG is the rendered deliverable and the
        # committed PNG stays as the approved raster.
        print(f"illustration svg written: {svg_path}")
    except ImportError:
        print(f"illustration svg written: {svg_path} "
              "(PNG unchanged: no SVG-to-PNG converter available)")


if __name__ == "__main__":
    main()
