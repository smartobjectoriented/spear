#!/usr/bin/env python3
"""Render the Sphinx architecture diagrams and their editable draw.io pages.

The JSON specification is canonical. No GUI, network, font installation or
third-party Python package is required. Re-run after editing diagrams.json.
"""
from pathlib import Path
import argparse
import html
import json
import math
import textwrap
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent
OUT = ROOT.parent / "source" / "img"
PALETTE = {
    "control": ("#E8F0F9", "#4875A5", "#16395C"),
    "model": ("#F0EAF8", "#8063AA", "#4D346D"),
    "data": ("#E8F4F2", "#45897E", "#1C5B52"),
    "norm": ("#FFF1DF", "#B57B35", "#70420F"),
    "evidence": ("#EDF3E4", "#708B45", "#425D25"),
}
LEGEND = [("control", "Control / orchestration"), ("model", "Model / inference"),
          ("data", "Tools / context"), ("norm", "Authority / boundary"),
          ("evidence", "Evidence / outcome")]
ORDER = ["Harness", "Security", "Sandbox", "Network", "Cgroup", "Layout",
         "Testing", "Architecture_dark", "Workflow", "Evidence",
         "Final_architecture", "Infrastructure", "Requests", "Mixed",
         "Deployment", "Overview", "Exploration", "Supervision", "Source_architecture"]
W, H, GX, GY, M = 254, 116, 44, 56, 34

def wrap(s, width):
    return textwrap.wrap(s, width=width, break_long_words=False,
                         break_on_hyphens=False) or [""]

def txt(x, y, value, size=15, fill="#24364A", weight="400", anchor="start"):
    return (f'<text x="{x}" y="{y}" font-family="Arial, DejaVu Sans, sans-serif" '
            f'font-size="{size}" font-weight="{weight}" fill="{fill}" '
            f'text-anchor="{anchor}">{html.escape(value)}</text>')

def layout(nodes):
    cols = max(n[1] for n in nodes) + 1
    rows = max(n[2] for n in nodes) + 1
    width = max(1020, 2*M + cols*W + (cols-1)*GX)
    offset = (width - (cols*W + (cols-1)*GX))/2
    boxes = {n[0]: (offset+n[1]*(W+GX), 114+n[2]*(H+GY)) for n in nodes}
    bottom = 114 + rows*H + (rows-1)*GY
    return width, bottom, boxes

def endpoints(a, b):
    ax, ay = a[0]+W/2, a[1]+H/2
    bx, by = b[0]+W/2, b[1]+H/2
    dx, dy = bx-ax, by-ay
    if not dx and not dy:
        raise ValueError("self edge")
    t = min(W/2/abs(dx) if dx else math.inf, H/2/abs(dy) if dy else math.inf)
    return ax+dx*t, ay+dy*t, bx-dx*t, by-dy*t

def validate(spec):
    name, _, _, nodes, edges, _ = spec
    keys = [n[0] for n in nodes]
    positions = [(n[1], n[2]) for n in nodes]
    if len(set(keys)) != len(keys) or len(set(positions)) != len(positions):
        raise ValueError(f"{name}: duplicate node or position")
    _, _, boxes = layout(nodes)
    for a, b in edges:
        if a not in boxes or b not in boxes:
            raise ValueError(f"{name}: unknown edge endpoint")
        x1, y1, x2, y2 = endpoints(boxes[a], boxes[b])
        for key, (x, y) in boxes.items():
            if key in (a, b):
                continue
            for step in range(1, 100):
                px = x1 + (x2-x1)*step/100
                py = y1 + (y2-y1)*step/100
                if x+2 < px < x+W-2 and y+2 < py < y+H-2:
                    raise ValueError(f"{name}: edge {a}->{b} crosses {key}")


def render_svg(spec):
    name, title, sub, nodes, edges, note = spec
    width, bottom, boxes = layout(nodes)
    foot = wrap(note, 128 if width > 1100 else 106)
    height = bottom+72+len(foot)*19
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img">',
             f'<title>{html.escape(title)}</title><desc>{html.escape(sub+" "+note)}</desc>',
             '<defs><marker id="arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse"><path d="M0 0 L10 5 L0 10 Z" fill="#64788D"/></marker></defs>',
             f'<rect width="{width}" height="{height}" rx="12" fill="#FFFFFF"/>',
             f'<rect x="0" y="0" width="{width}" height="6" rx="3" fill="#254C70"/>',
             txt(M,38,title,26,"#16395C","700"),txt(M,64,sub,15,"#536579")]
    for a,b in edges:
        x1,y1,x2,y2=endpoints(boxes[a],boxes[b])
        parts.append(f'<path d="M{x1:.2f} {y1:.2f} L{x2:.2f} {y2:.2f}" fill="none" stroke="#64788D" stroke-width="2" marker-end="url(#arrow)"/>')
    for key,col,row,title,body,kind in nodes:
        x,y=boxes[key]; bg,stroke,ink=PALETTE[kind]
        parts.append(f'<rect x="{x}" y="{y}" width="{W}" height="{H}" rx="9" fill="{bg}" stroke="{stroke}" stroke-width="1.5"/>')
        parts.append(f'<rect x="{x+1}" y="{y+9}" width="4" height="{H-18}" rx="2" fill="{stroke}"/>')
        titles=wrap(title,27)
        lines=wrap(body,31)
        if len(titles)>2 or len(lines)>4 or len(titles)*20+len(lines)*18>H-10:
            raise ValueError(f"{name}/{key}: too much text {titles!r} {lines!r}")
        yy=y+22
        for line in titles:
            parts.append(txt(x+13,yy,line,16,ink,"700")); yy+=20
        yy+=3
        for line in lines:
            parts.append(txt(x+13,yy,line,14,"#24364A")); yy+=18
    lx=M
    for kind,label in LEGEND:
        bg,stroke,_=PALETTE[kind]
        parts.append(f'<rect x="{lx}" y="{bottom+22}" width="13" height="13" rx="3" fill="{bg}" stroke="{stroke}"/>')
        parts.append(txt(lx+19,bottom+33,label,12,"#536579"))
        lx+=max(145,19+len(label)*6.7+16)
    parts.append(f'<line x1="{M}" x2="{width-M}" y1="{bottom+47}" y2="{bottom+47}" stroke="#D7E0E8"/>')
    for i,line in enumerate(foot):
        parts.append(txt(M,bottom+66+i*19,line,14,"#536579"))
    parts.append("</svg>")
    return "\n".join(parts)+"\n"

def cell(root, id, **kw):
    return ET.SubElement(root, "mxCell", {"id":id,**{k:str(v) for k,v in kw.items()}})

def geo(c, **kw):
    ET.SubElement(c,"mxGeometry",{**{k:str(v) for k,v in kw.items()},"as":"geometry"})

def drawio(specs):
    mx=ET.Element("mxfile",host="spear-doc",type="device")
    for spec in specs:
        name,title,sub,nodes,edges,note=spec
        width,bottom,boxes=layout(nodes)
        d=ET.SubElement(mx,"diagram",name=name,id=name.lower())
        g=ET.SubElement(d,"mxGraphModel",background="#ffffff",grid="0",page="1",
                        pageWidth=str(width),pageHeight=str(bottom+110),pageScale="1")
        root=ET.SubElement(g,"root")
        cell(root,"0");cell(root,"1",parent="0")
        for key,value,y,h,size in [("title",title,12,34,26),("subtitle",sub,50,35,15),("note",note,bottom+40,58,14)]:
            c=cell(root,key,value=html.escape(value),vertex="1",parent="1",
                   style=f"text;html=1;whiteSpace=wrap;align=left;verticalAlign=middle;fontSize={size};fontColor=#16395C;"+("fontStyle=1;" if key=="title" else ""))
            geo(c,x=M,y=y,width=width-2*M,height=h)
        for key,col,row,title,body,kind in nodes:
            bg,stroke,ink=PALETTE[kind]
            value="<b>"+html.escape(title)+"</b><br>"+html.escape(body)
            c=cell(root,key,value=value,vertex="1",parent="1",
                   style=f"rounded=1;html=1;whiteSpace=wrap;align=left;verticalAlign=middle;spacing=10;fontSize=15;fillColor={bg};strokeColor={stroke};fontColor={ink};")
            x,y=boxes[key];geo(c,x=x,y=y,width=W,height=H)
        lx=M
        for i,(kind,label) in enumerate(LEGEND):
            bg,stroke,ink=PALETTE[kind]
            c=cell(root,"legend"+str(i),value="",vertex="1",parent="1",
                   style=f"rounded=1;fillColor={bg};strokeColor={stroke};")
            geo(c,x=lx,y=bottom+22,width=13,height=13)
            w=max(145,19+len(label)*6.7+16)
            c=cell(root,"legendtext"+str(i),value=html.escape(label),vertex="1",parent="1",
                   style="text;html=1;align=left;verticalAlign=middle;fontSize=12;fontColor=#536579;")
            geo(c,x=lx+19,y=bottom+17,width=w-19,height=23)
            lx+=w
        for i,(a,b) in enumerate(edges):
            c=cell(root,"edge"+str(i),edge="1",parent="1",source=a,target=b,
                   style="endArrow=block;endFill=1;strokeColor=#64788D;strokeWidth=2;html=1;")
            geo(c,relative="1")
    ET.indent(mx,space="  ")
    return ET.tostring(mx,encoding="unicode")+"\n"

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("--check",action="store_true")
    args=ap.parse_args()
    specs=json.loads((ROOT/"diagrams.json").read_text())
    by_name={s[0]:s for s in specs}
    assert set(by_name)==set(ORDER) and len(by_name)==len(specs)
    specs=[by_name[n] for n in ORDER]
    for spec in specs:
        validate(spec)
    files={OUT/("SPEAR-"+s[0]+".svg"):render_svg(s) for s in specs}
    files[OUT/"spear.drawio"]=drawio(specs)
    # The hand-laid-out overview is the approved vector source; the grid
    # package map and detailed flow diagrams remain editable in draw.io.
    files[OUT/"SPEAR-Architecture-01.svg"]=(ROOT/"architecture_overview.svg").read_text()
    for path,content in files.items():
        ET.fromstring(content)
        if args.check:
            if not path.is_file() or path.read_text()!=content:
                raise SystemExit(f"stale diagram: {path}")
        else:
            path.write_text(content)
    print(f"{len(specs)} diagram pages and {len(files)} XML artifacts "+("verified" if args.check else "generated"))
if __name__=="__main__":
    main()
