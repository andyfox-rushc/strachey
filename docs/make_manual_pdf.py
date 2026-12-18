#!/usr/bin/env python3
"""Build docs/strachey-manual.pdf from docs/manual.md with reportlab.

Handles the Markdown the manual uses: # / ## / ### headings, paragraphs, - and 1. lists,
``` code blocks, | tables (with \\| inside cells), and inline `code`, **bold** and *italic*.
Usage: python3 docs/make_manual_pdf.py [docs/manual.md] [docs/strachey-manual.pdf]
"""
import re
import sys
from xml.sax.saxutils import escape

from reportlab.lib import colors
from reportlab.lib.enums import TA_LEFT
from reportlab.lib.fonts import addMapping
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, Frame, KeepTogether, PageBreak, PageTemplate,
                                Paragraph, Preformatted, Spacer, Table, TableStyle)
from reportlab.platypus.tableofcontents import TableOfContents

F = "/usr/share/fonts/truetype/dejavu/"
pdfmetrics.registerFont(TTFont("Sans", F + "DejaVuSans.ttf"))
pdfmetrics.registerFont(TTFont("Sans-Bold", F + "DejaVuSans-Bold.ttf"))
pdfmetrics.registerFont(TTFont("Sans-Oblique", F + "DejaVuSans-Oblique.ttf"))
pdfmetrics.registerFont(TTFont("Sans-BoldOblique", F + "DejaVuSans-BoldOblique.ttf"))
pdfmetrics.registerFont(TTFont("Mono", F + "DejaVuSansMono.ttf"))
pdfmetrics.registerFont(TTFont("Mono-Bold", F + "DejaVuSansMono-Bold.ttf"))
addMapping("Sans", 0, 0, "Sans"); addMapping("Sans", 1, 0, "Sans-Bold")
addMapping("Sans", 0, 1, "Sans-Oblique"); addMapping("Sans", 1, 1, "Sans-BoldOblique")
addMapping("Mono", 0, 0, "Mono"); addMapping("Mono", 1, 0, "Mono-Bold")
addMapping("Mono", 0, 1, "Mono"); addMapping("Mono", 1, 1, "Mono-Bold")

INK = colors.HexColor("#1b2430")
ACCENT = colors.HexColor("#1f5f8b")
CODE_INK = colors.HexColor("#7a2e12")
CODE_BG = colors.HexColor("#f4f5f7")
RULE = colors.HexColor("#c9ced6")

body = ParagraphStyle("body", fontName="Sans", fontSize=9.6, leading=13.6, textColor=INK,
                      alignment=TA_LEFT, spaceAfter=5)
bullet = ParagraphStyle("bullet", parent=body, leftIndent=14, bulletIndent=3, spaceAfter=2.5)
cell = ParagraphStyle("cell", parent=body, fontSize=8.4, leading=11, spaceAfter=0)
cellh = ParagraphStyle("cellh", parent=cell, fontName="Sans-Bold", textColor=colors.white)
code = ParagraphStyle("code", fontName="Mono", fontSize=7.6, leading=9.6, textColor=INK)
h1 = ParagraphStyle("h1", fontName="Sans-Bold", fontSize=16, leading=20, textColor=ACCENT,
                    spaceBefore=4, spaceAfter=8)
h2 = ParagraphStyle("h2", fontName="Sans-Bold", fontSize=11.5, leading=15, textColor=INK,
                    spaceBefore=8, spaceAfter=5, keepWithNext=1)
title = ParagraphStyle("title", fontName="Sans-Bold", fontSize=30, leading=36, textColor=ACCENT)
subtitle = ParagraphStyle("subtitle", fontName="Sans", fontSize=13, leading=18, textColor=INK)
toc1 = ParagraphStyle("toc1", fontName="Sans-Bold", fontSize=10.5, leading=16, leftIndent=0)
toc2 = ParagraphStyle("toc2", fontName="Sans", fontSize=9, leading=12.5, leftIndent=16)


def inline(text):
    """Markdown inline markup to reportlab's paragraph markup. Code spans are set aside first, so
    bold and italic may contain them."""
    text = text.replace("\\|", "|")
    spans = []

    def keep(m):
        spans.append('<font face="Mono" size="-0.6" color="#7a2e12">%s</font>' % escape(m.group(1)))
        return "\x00%d\x00" % (len(spans) - 1)
    text = re.sub(r"`([^`]+)`", keep, text)
    text = escape(text)
    text = re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", text)
    text = re.sub(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", r"<i>\1</i>", text)
    return re.sub("\x00(\\d+)\x00", lambda m: spans[int(m.group(1))], text)


def split_row(line):
    line = line.strip()
    assert line.startswith("|") and line.endswith("|"), line
    cells, cur, i = [], "", 1
    while i < len(line) - 1:
        if line[i] == "\\" and line[i + 1] == "|":
            cur += "\\|"; i += 2; continue
        if line[i] == "|":
            cells.append(cur.strip()); cur = ""
        else:
            cur += line[i]
        i += 1
    cells.append(cur.strip())
    return cells


def table(rows, width):
    head, data = rows[0], rows[2:]
    n = len(head)
    # column widths in proportion to their longest cell, within limits
    lens = [max(len(r[k]) if k < len(r) else 0 for r in [head] + data) for k in range(n)]
    lens = [min(max(l, 6), 70) for l in lens]
    # no column narrower than its longest header word, so headers never break inside a word
    def wmax(k):   # the widest word of the column's header, and of its cells up to 10 letters
        ws = [pdfmetrics.stringWidth(w, "Sans-Bold", cellh.fontSize) for w in head[k].split()]
        ws += [pdfmetrics.stringWidth(w, "Sans", cell.fontSize) for r in data if k < len(r)
               for w in r[k].split() if len(w) <= 10 and "`" not in w]
        return max(ws or [0]) + 10
    need = [wmax(k) for k in range(n)]
    tot = sum(lens)
    widths = [width * l / tot for l in lens]
    for k in range(n):
        if widths[k] < need[k]:
            give = need[k] - widths[k]; widths[k] = need[k]
            j = max(range(n), key=lambda c: widths[c])
            widths[j] -= give
    cells = [[Paragraph(inline(c), cellh) for c in head]]
    for r in data:
        r = r + [""] * (n - len(r))
        cells.append([Paragraph(inline(c), cell) for c in r])
    t = Table(cells, colWidths=widths, repeatRows=1, hAlign="LEFT")
    style = [("BACKGROUND", (0, 0), (-1, 0), ACCENT),
             ("VALIGN", (0, 0), (-1, -1), "TOP"),
             ("LINEBELOW", (0, 0), (-1, -1), 0.4, RULE),
             ("TOPPADDING", (0, 0), (-1, -1), 3), ("BOTTOMPADDING", (0, 0), (-1, -1), 3),
             ("LEFTPADDING", (0, 0), (-1, -1), 4), ("RIGHTPADDING", (0, 0), (-1, -1), 4)]
    for k in range(1, len(cells)):
        if k % 2 == 0:
            style.append(("BACKGROUND", (0, k), (-1, k), colors.HexColor("#f7f9fb")))
    t.setStyle(TableStyle(style))
    return t


def codeblock(lines, width):
    # wrap long lines by hand so nothing runs off the page
    maxc = int(width / (pdfmetrics.stringWidth("m", "Mono", code.fontSize))) - 2
    out = []
    for l in lines:
        while len(l) > maxc:
            cut = l.rfind(" ", 0, maxc)
            cut = cut if cut > maxc // 2 else maxc
            out.append(l[:cut]); l = "    " + l[cut:].lstrip()
        out.append(l)
    pre = Preformatted("\n".join(out), code)
    t = Table([[pre]], colWidths=[width], hAlign="LEFT")
    t.setStyle(TableStyle([("BACKGROUND", (0, 0), (-1, -1), CODE_BG),
                           ("LINEBEFORE", (0, 0), (0, -1), 2, ACCENT),
                           ("LEFTPADDING", (0, 0), (-1, -1), 7), ("RIGHTPADDING", (0, 0), (-1, -1), 5),
                           ("TOPPADDING", (0, 0), (-1, -1), 5), ("BOTTOMPADDING", (0, 0), (-1, -1), 5)]))
    return t


class Doc(BaseDocTemplate):
    def __init__(self, path, **kw):
        super().__init__(path, pagesize=A4, leftMargin=20 * mm, rightMargin=20 * mm,
                         topMargin=20 * mm, bottomMargin=18 * mm,
                         title="Strachey Programmer's Manual", author="Strachey project", **kw)
        frame = Frame(self.leftMargin, self.bottomMargin, self.width, self.height, id="f")
        self.addPageTemplates([PageTemplate("cover", [frame]),
                               PageTemplate("body", [frame], onPage=self.decorate)])

    def decorate(self, canv, doc):
        canv.saveState()
        canv.setFont("Sans", 7.5); canv.setFillColor(colors.HexColor("#6b7380"))
        canv.drawString(self.leftMargin, 10 * mm, "Strachey Programmer's Manual")
        canv.drawRightString(A4[0] - self.rightMargin, 10 * mm, str(doc.page))
        canv.setStrokeColor(RULE); canv.setLineWidth(0.4)
        canv.line(self.leftMargin, 13 * mm, A4[0] - self.rightMargin, 13 * mm)
        canv.restoreState()

    def afterFlowable(self, f):
        if isinstance(f, Paragraph) and getattr(f, "_toc", None) is not None:
            level, text, key = f._toc
            self.canv.bookmarkPage(key)
            self.canv.addOutlineEntry(text, key, level=level, closed=level > 0)
            self.notify("TOCEntry", (level, text, self.page, key))


_keys = []


def heading(text, style, level):
    p = Paragraph(inline(text), style)
    _keys.append(text)
    p._toc = (level, re.sub(r"[`*]", "", text), "h%d" % len(_keys))   # fixed across passes
    return p


def build(md_path, pdf_path):
    lines = open(md_path, encoding="utf-8").read().split("\n")
    doc = Doc(pdf_path)
    W = doc.width
    story = []

    # cover and contents
    i = 0
    assert lines[0].startswith("# ")
    note = ""
    i = 1
    while i < len(lines) and not lines[i].startswith("## "):
        if lines[i].strip():
            note += lines[i].strip() + " "
        i += 1
    story += [Spacer(1, 55 * mm), Paragraph("Strachey", title), Spacer(1, 4 * mm),
              Paragraph("Programmer's Manual", ParagraphStyle("t2", parent=title, fontSize=20, leading=26,
                                                              textColor=INK)),
              Spacer(1, 10 * mm),
              Paragraph("Writing synchronous programs, running them on the host and on an FPGA, "
                        "proving their properties, and translating Verilog and VHDL", subtitle),
              Spacer(1, 70 * mm),
              Paragraph(inline(note.strip()), ParagraphStyle("n", parent=body, fontSize=8.5, leading=12,
                                                              textColor=colors.HexColor("#4b5563")))]
    from reportlab.platypus.doctemplate import NextPageTemplate
    story += [NextPageTemplate("body"), PageBreak(), Paragraph("Contents", h1)]
    toc = TableOfContents(); toc.levelStyles = [toc1, toc2]; toc.dotsMinLevel = 0
    story += [toc]

    para, items, ordered = [], [], False

    def flush_para():
        nonlocal para
        if para:
            story.append(Paragraph(inline(" ".join(para)), body)); para = []

    def flush_list():
        nonlocal items
        if items:
            for k, it in enumerate(items):
                b = ("%d." % (k + 1)) if ordered else "•"
                text = "<br/>– ".join(inline(x) for x in it.split("\x01"))
                story.append(Paragraph(text, bullet, bulletText=b))
            story.append(Spacer(1, 3)); items = []

    while i < len(lines):
        l = lines[i]
        s = l.strip()
        if s.startswith("```"):
            flush_para(); flush_list()
            j = i + 1; block = []
            while not lines[j].strip().startswith("```"):
                block.append(lines[j]); j += 1
            story.append(codeblock(block, W)); story.append(Spacer(1, 6))
            i = j + 1; continue
        if s.startswith("## "):
            flush_para(); flush_list()
            story.append(PageBreak())          # each chapter starts a page
            story.append(heading(s[3:], h1, 0)); i += 1; continue
        if s.startswith("### "):
            flush_para(); flush_list()
            story.append(heading(s[4:], h2, 1)); i += 1; continue
        if s.startswith("|"):
            flush_para(); flush_list()
            rows = []
            while i < len(lines) and lines[i].strip().startswith("|"):
                rows.append(split_row(lines[i])); i += 1
            story.append(table(rows, W)); story.append(Spacer(1, 7)); continue
        m = re.match(r"^(\s*)(- |\d+\. )(.*)$", l)
        if m and not m.group(1):
            flush_para()
            is_ord = m.group(2)[0].isdigit()
            if items and is_ord != ordered:
                flush_list()
            ordered = is_ord
            items.append(m.group(3)); i += 1; continue
        if m and m.group(1) and items:          # a nested item: shown as a sub-point of the last
            items[-1] += "\x01" + m.group(3); i += 1; continue
        if not s:
            flush_para(); flush_list(); i += 1; continue
        if items and l.startswith("  "):        # continuation of a list item
            items[-1] += " " + s; i += 1; continue
        flush_list()
        para.append(s); i += 1
    flush_para(); flush_list()
    doc.multiBuild(story)


if __name__ == "__main__":
    src = sys.argv[1] if len(sys.argv) > 1 else "docs/manual.md"
    dst = sys.argv[2] if len(sys.argv) > 2 else "docs/strachey-manual.pdf"
    build(src, dst)
    print("wrote", dst)
