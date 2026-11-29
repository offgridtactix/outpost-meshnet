#!/usr/bin/env python3
"""Build the Outpost user-manual PDF from docs/MANUAL.md.

Rebuilds the v1.1 pipeline (lost with its throwaway env):
markdown -> styled HTML (cover + generated TOC with page numbers)
-> WeasyPrint 70. Run with the dedicated venv python:

  ~/workspace/manual-pdf-venv/bin/python tools/build-manual-pdf.py

Output: ~/workspace/your_files/outpost-user-manual.pdf
The site copy (offgridtactix-site/downloads/) is a plain copy of it.
"""
import re
import sys
from pathlib import Path

import markdown
from weasyprint import HTML

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "docs" / "MANUAL.md"
OUT = Path.home() / "workspace" / "your_files" / "outpost-user-manual.pdf"

VERSION = "1.46"
TRACKS_COVER = "App 0.9.90 · Console 0.9.114 · Firmware 0.9.31 (T-Deck/Indicator) / 0.9.28"
MONTH = "November 28, 2026"

CSS = """
@page {
  size: Letter;
  margin: 2.1cm 1.9cm 2.2cm 1.9cm;
  @bottom-left  { content: "Outpost User Manual · OFFGRID TACTIX";
                  font-family: "Noto Sans"; font-size: 8pt; color: #8a877e; }
  @bottom-right { content: counter(page) " / " counter(pages);
                  font-family: "Noto Sans"; font-size: 8pt; color: #8a877e; }
}
@page cover { margin: 0; @bottom-left { content: none; } @bottom-right { content: none; } }
* { box-sizing: border-box; }
body { font-family: "Noto Sans", sans-serif; font-size: 10.3pt; line-height: 1.5; color: #171713; }
.cover { page: cover; height: 27.9cm; background: #0a0a08; color: #f2f0ea;
         padding: 5.2cm 2.2cm; text-align: center; }
.cover .logo { display:block; width:3.4cm; margin:2.3cm auto 0; }
.cover .shield { display:block; width:1.35cm; margin:1.0cm auto 0.18cm; }
.cover .brand-top { color: #ffb300; font-family: "Noto Sans Display"; font-weight: 900;
                    font-size: 47pt; letter-spacing: .12em; line-height: 1.12; margin-top: 1.4cm; }
.cover .rule { border: none; border-top: 3px solid #ffb300; width: 34%; margin: 1.1cm auto; }
.cover .ver { font-size: 13.5pt; color: #d8d5cc; letter-spacing: .04em; }
.cover .date { font-size: 12pt; color: #a7a396; margin-top: .35cm; }
.cover .company { margin-top: .35cm; font-family: "Noto Sans Display"; font-weight: 900;
                  font-size: 25pt; letter-spacing: .34em; color: #f2f0ea; }
.cover .tag { margin-top: .5cm; font-size: 11pt; letter-spacing: .3em; color: #ffb300; }
h1 { font-family: "Noto Sans Display"; font-weight: 900; font-size: 19pt;
     letter-spacing: .02em; margin: 0 0 .5em 0; page-break-before: always; }
h1:first-of-type { page-break-before: avoid; }
h2 { font-family: "Noto Sans Display"; font-weight: 700; font-size: 14.5pt;
     margin: 1.15em 0 .45em 0; page-break-after: avoid;
     border-bottom: 2px solid #ffb300; padding-bottom: 3px; }
h3 { font-family: "Noto Sans Display"; font-weight: 700; font-size: 11.8pt;
     margin: 1em 0 .35em 0; page-break-after: avoid; }
p { margin: 0 0 .62em 0; }
ul, ol { margin: 0 0 .62em 0; padding-left: 1.35em; }
li { margin-bottom: .28em; }
code { font-family: "DejaVu Sans Mono", monospace; font-size: 9.2pt;
       background: #f0eee8; padding: 0 3px; border-radius: 2px; }
pre { background: #f0eee8; padding: 8px 10px; font-size: 9pt; overflow-x: hidden;
      white-space: pre-wrap; }
pre code { background: none; padding: 0; }
table { border-collapse: collapse; margin: 0 0 .8em 0; font-size: 9.8pt; }
th, td { border: 1px solid #c9c6bb; padding: 4px 8px; text-align: left; vertical-align: top; }
th { background: #f4f2ec; }
hr { border: none; border-top: 1px solid #d8d5cc; margin: 1.2em 0; }
a { color: #171713; text-decoration: none; }
.toc h2 { border-bottom: 2px solid #ffb300; }
.toc ul { list-style: none; padding-left: 0; }
.toc li { margin-bottom: .34em; }
.toc li.l3 { padding-left: 1.5em; font-size: 9.8pt; }
.toc a::after { content: leader(". ") target-counter(attr(href), page); color: #55534c; }
"""


def slug(text: str) -> str:
    s = re.sub(r"[^a-z0-9 ]", "", text.lower())
    return re.sub(r"\s+", "-", s.strip())


def main() -> int:
    md_text = SRC.read_text(encoding="utf-8")

    # The manual's own Contents section is replaced in the PDF by a
    # generated, page-numbered TOC; the md file keeps its list (the
    # in-app manual renders the md directly).
    md_text = re.sub(r"\n## Contents\n.*?\n(?=## )", "\n", md_text, flags=re.S)

    body = markdown.markdown(md_text, extensions=["tables", "fenced_code"])

    # Assign ids to headings and collect the TOC.
    toc = []

    def add_id(m):
        level, text = m.group(1), re.sub(r"<[^>]+>", "", m.group(2))
        sid = slug(text)
        toc.append((level, text, sid))
        return f'<h{level} id="{sid}">{m.group(2)}</h{level}>'

    body = re.sub(r"<h([23])>(.*?)</h\1>", add_id, body)

    items = []
    for level, text, sid in toc:
        cls = ' class="l3"' if level == "3" else ""
        items.append(f'<li{cls}><a href="#{sid}">{text}</a></li>')
    toc_html = ('<div class="toc"><h2>Contents</h2><ul>'
                + "\n".join(items) + "</ul></div>")

    from pathlib import Path as _P
    ASSETS_URI = (_P(__file__).resolve().parent / "assets").as_uri()
    cover = f"""
<div class="cover">
  <img class="logo" src="{ASSETS_URI}/outpost-logo.png">
  <div class="brand-top">OUTPOST<br>USER MANUAL</div>
  <hr class="rule">
  <div class="ver">Manual v{VERSION} · {TRACKS_COVER}</div>
  <div class="date">{MONTH}</div>
  <img class="shield" src="{ASSETS_URI}/ogt-shield.png">
  <div class="company">OFFGRID TACTIX</div>
  <div class="tag">OFF-GRID MESH COMMUNICATIONS</div>
</div>"""

    html = f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<title>Outpost — User Manual · OFFGRID TACTIX</title>
<meta name="author" content="OFFGRID TACTIX">
<meta name="description" content="Outpost User Manual v{VERSION} — OFFGRID TACTIX">
<style>{CSS}</style></head>
<body>{cover}{toc_html}{body}</body></html>"""

    OUT.parent.mkdir(parents=True, exist_ok=True)
    HTML(string=html).write_pdf(str(OUT))
    print(f"wrote {OUT} ({OUT.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
