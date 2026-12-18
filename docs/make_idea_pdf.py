"""Generate docs/strachey-idea-summary.pdf: a summary of the idea in idea.txt."""
import sys
from reportlab.lib.pagesizes import A4
from reportlab.lib import colors
from reportlab.lib.units import mm
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.enums import TA_LEFT
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (SimpleDocTemplate, Paragraph, Spacer, Table, TableStyle,
                                Preformatted, KeepTogether, PageBreak)
from reportlab.graphics.shapes import Drawing, Rect, String, Line, Polygon

F = "/usr/share/fonts/truetype/dejavu/"
pdfmetrics.registerFont(TTFont("Sans", F + "DejaVuSans.ttf"))
pdfmetrics.registerFont(TTFont("Sans-Bold", F + "DejaVuSans-Bold.ttf"))
pdfmetrics.registerFont(TTFont("Sans-Oblique", F + "DejaVuSans-Oblique.ttf"))
pdfmetrics.registerFont(TTFont("Mono", F + "DejaVuSansMono.ttf"))
from reportlab.lib.fonts import addMapping
addMapping("Sans", 0, 0, "Sans"); addMapping("Sans", 1, 0, "Sans-Bold")
addMapping("Sans", 0, 1, "Sans-Oblique"); addMapping("Sans", 1, 1, "Sans-Bold")

INK = colors.HexColor("#1f2933")
MUTED = colors.HexColor("#52606d")
ACCENT = colors.HexColor("#1d4e89")
RULE = colors.HexColor("#cbd2d9")
SHADE = colors.HexColor("#f0f4f8")

body = ParagraphStyle("body", fontName="Sans", fontSize=9.6, leading=13.2, textColor=INK,
                      spaceAfter=5, alignment=TA_LEFT)
small = ParagraphStyle("small", parent=body, fontSize=8.4, leading=11.4, textColor=MUTED)
cell = ParagraphStyle("cell", parent=body, fontSize=8.6, leading=11.4, spaceAfter=0)
cellb = ParagraphStyle("cellb", parent=cell, fontName="Sans-Bold")
h1 = ParagraphStyle("h1", fontName="Sans-Bold", fontSize=19, leading=24, textColor=INK, spaceAfter=4)
sub = ParagraphStyle("sub", fontName="Sans", fontSize=10.5, leading=14, textColor=MUTED, spaceAfter=14)
h2 = ParagraphStyle("h2", fontName="Sans-Bold", fontSize=12.5, leading=16, textColor=ACCENT,
                    spaceBefore=10, spaceAfter=4, keepWithNext=1)
h3 = ParagraphStyle("h3", fontName="Sans-Bold", fontSize=10.5, leading=14, textColor=INK,
                    spaceBefore=10, spaceAfter=4, keepWithNext=1)
bullet = ParagraphStyle("bullet", parent=body, leftIndent=12, bulletIndent=2, spaceAfter=3)
code = ParagraphStyle("code", fontName="Mono", fontSize=8.2, leading=10.8, textColor=INK,
                      backColor=SHADE, borderPadding=(6, 6, 6, 6), leftIndent=6, rightIndent=6,
                      spaceBefore=4, spaceAfter=10)
callout = ParagraphStyle("callout", parent=body, backColor=SHADE, borderPadding=(8, 8, 8, 8),
                         leftIndent=8, rightIndent=8, spaceBefore=14, spaceAfter=14)


def P(t, s=body): return Paragraph(t, s)
def B(t): return Paragraph(t, bullet, bulletText="•")


def table(rows, widths, header=True):
    data = [[Paragraph(c, cellb if (header and i == 0) else cell) for c in r] for i, r in enumerate(rows)]
    t = Table(data, colWidths=widths, repeatRows=1 if header else 0)
    st = [("VALIGN", (0, 0), (-1, -1), "TOP"),
          ("LINEBELOW", (0, 0), (-1, -1), 0.4, RULE),
          ("TOPPADDING", (0, 0), (-1, -1), 4), ("BOTTOMPADDING", (0, 0), (-1, -1), 4),
          ("LEFTPADDING", (0, 0), (-1, -1), 4), ("RIGHTPADDING", (0, 0), (-1, -1), 6)]
    if header:
        st += [("LINEBELOW", (0, 0), (-1, 0), 0.9, INK)]
    t.setStyle(TableStyle(st))
    return t


def numtable(rows, widths):
    """A table of figures: the first column is text, the others right-aligned numbers."""
    t = table(rows, widths)
    t.setStyle(TableStyle([("ALIGN", (1, 0), (-1, -1), "RIGHT")]))
    for row in t._cellvalues:
        for c in row[1:]:
            c.style = ParagraphStyle("num", parent=c.style, alignment=2)
    return t


def box(d, x, y, w, h, title, lines=(), fill=colors.white, stroke=INK, bold=True):
    d.add(Rect(x, y, w, h, rx=3, ry=3, fillColor=fill, strokeColor=stroke, strokeWidth=0.8))
    ty = y + h - 12
    d.add(String(x + w / 2, ty, title, fontName="Sans-Bold" if bold else "Sans", fontSize=8.4,
                 fillColor=INK, textAnchor="middle"))
    for i, ln in enumerate(lines):
        d.add(String(x + w / 2, ty - 11 * (i + 1), ln, fontName="Sans", fontSize=7.4,
                     fillColor=MUTED, textAnchor="middle"))


def arrow(d, x1, y1, x2, y2, label=None, lx=0, ly=0):
    d.add(Line(x1, y1, x2, y2, strokeColor=INK, strokeWidth=0.8))
    import math
    a = math.atan2(y2 - y1, x2 - x1); s = 4.5
    p1 = (x2 - s * math.cos(a - 0.45), y2 - s * math.sin(a - 0.45))
    p2 = (x2 - s * math.cos(a + 0.45), y2 - s * math.sin(a + 0.45))
    d.add(Polygon([x2, y2, p1[0], p1[1], p2[0], p2[1]], fillColor=INK, strokeColor=INK, strokeWidth=0.3))
    if label:
        d.add(String((x1 + x2) / 2 + lx, (y1 + y2) / 2 + ly, label, fontName="Sans-Oblique",
                     fontSize=7, fillColor=MUTED, textAnchor="middle"))


def flow_diagram():
    W, H = 480, 262
    d = Drawing(W, H)
    box(d, 0, 200, 92, 54, "Sources", ["Strachey language", "Verilog / VHDL", "prompt input"])
    box(d, 122, 200, 104, 54, "Functional core", ["one small typed", "functional language"])
    box(d, 256, 200, 98, 54, "Transformations", ["μFP-style laws,", "proved correct"])
    box(d, 384, 200, 96, 54, "Portable image", ["compiled once,", "runs on any FPGA"], fill=SHADE)
    arrow(d, 92, 227, 122, 227)
    arrow(d, 226, 233, 256, 233)
    arrow(d, 256, 221, 226, 221)
    arrow(d, 354, 227, 384, 227, "compile", 0, 5)
    # host
    box(d, 0, 20, 150, 132, "Host  (x86, C++)", ["reduces the same image", "slower, fully inspectable", "symbolic and concrete",
        "proof tools attached", "", "prompt:  strachey>"], fill=SHADE)
    arrow(d, 400, 200, 120, 152)
    # FPGA
    d.add(Rect(190, 10, 290, 152, rx=4, ry=4, fillColor=None, strokeColor=ACCENT, strokeWidth=1.1,
               strokeDashArray=[3, 2]))
    d.add(String(335, 150, "FPGA: interpreter bitstream, built once per FPGA", fontName="Sans-Bold",
                 fontSize=8, fillColor=ACCENT, textAnchor="middle"))
    box(d, 200, 62, 70, 76, "Monitor", ["prompt,", "link,", "commands"], fill=colors.white)
    d.add(Rect(280, 62, 192, 76, rx=3, ry=3, fillColor=colors.white, strokeColor=INK, strokeWidth=0.8))
    d.add(String(376, 126, "Parallel graph-reduction engine", fontName="Sans-Bold", fontSize=8.4,
                 fillColor=INK, textAnchor="middle"))
    for k in range(5):
        x = 288 + k * 36
        d.add(Rect(x, 96, 30, 20, rx=2, ry=2, fillColor=SHADE, strokeColor=INK, strokeWidth=0.6))
        d.add(String(x + 15, 103, "core" if k < 4 else "…", fontName="Sans", fontSize=7, fillColor=INK,
                     textAnchor="middle"))
    d.add(Rect(288, 68, 174, 20, rx=2, ry=2, fillColor=SHADE, strokeColor=INK, strokeWidth=0.6))
    d.add(String(375, 75, "shared graph heap", fontName="Sans", fontSize=7, fillColor=INK, textAnchor="middle"))
    for k in range(4):
        d.add(Line(303 + k * 36, 96, 303 + k * 36, 88, strokeColor=INK, strokeWidth=0.6))
    box(d, 200, 18, 272, 36, "Thin platform layer: AC701 · Altera · Gowin · …",
        ["clock, reset, memory, link: the only FPGA-specific part"], fill=SHADE)
    arrow(d, 440, 200, 440, 162)
    d.add(String(446, 184, "same image on", fontName="Sans-Oblique", fontSize=7, fillColor=MUTED))
    d.add(String(446, 175, "every FPGA", fontName="Sans-Oblique", fontSize=7, fillColor=MUTED))
    arrow(d, 150, 104, 200, 104, "USB", 0, 4)
    arrow(d, 200, 96, 150, 96)
    arrow(d, 270, 100, 280, 100)
    return d


def chain_diagram():
    W, H = 480, 128
    d = Drawing(W, H)
    cols = [("Languages and types", ["Scott: data types", "as lattices", "Myhill–Nerode:", "states = congruence"]),
            ("Machines", ["Hartmanis–Stearns:", "partition pairs,", "serial and parallel", "decomposition"]),
            ("Logic", ["De Micheli: symbolic", "minimisation, state", "assignment; Ashenhurst,", "Curtis: decomposition"]),
            ("FPGA realisation", ["parallel reduction", "cores; LUT-sized", "tables; later the", "processor array"])]
    w, gap = 108, 16
    for i, (t, ls) in enumerate(cols):
        x = i * (w + gap)
        box(d, x, 40, w, 84, t, ls, fill=SHADE if i == 3 else colors.white)
        if i < 3:
            arrow(d, x + w, 82, x + w + gap, 82)
    d.add(Rect(0, 4, W, 24, rx=3, ry=3, fillColor=ACCENT, strokeColor=ACCENT))
    d.add(String(W / 2, 12.5, "one algebra throughout: partitions and lattices, every step a proved transformation",
                 fontName="Sans-Bold", fontSize=8, fillColor=colors.white, textAnchor="middle"))
    return d


def lattice_diagram():
    W, H = 480, 200
    d = Drawing(W, H)

    def node(x, y, t, hi=False):
        w = 8 + 5.2 * len(t)
        d.add(Rect(x - w / 2, y - 8, w, 16, rx=3, ry=3, fillColor=ACCENT if hi else colors.white,
                   strokeColor=ACCENT if hi else INK, strokeWidth=0.8))
        d.add(String(x, y - 3, t, fontName="Sans", fontSize=7.4, fillColor=colors.white if hi else INK,
                     textAnchor="middle"))

    def edge(a, b):
        d.add(Line(a[0], a[1] - 8, b[0], b[1] + 8, strokeColor=MUTED, strokeWidth=0.7))

    # left: congruence lattice of Z/1001 (a cube)
    cx = 125
    top = (cx, 160); l2 = [(cx - 75, 120), (cx, 120), (cx + 75, 120)]
    l3 = [(cx - 75, 80), (cx, 80), (cx + 75, 80)]; bot = (cx, 40)
    for b in l2: edge(top, b)
    for a, b in [(0, 0), (0, 1), (1, 0), (1, 2), (2, 1), (2, 2)]: edge(l2[a], l3[b])
    for a in l3: edge(a, bot)
    node(*top, "mod 1  (one block)")
    for (x, y), t in zip(l2, ["mod 7", "mod 11", "mod 13"]): node(x, y, t, True)
    for (x, y), t in zip(l3, ["mod 77", "mod 91", "mod 143"]): node(x, y, t)
    node(*bot, "mod 1001  (identity)")
    d.add(String(cx, 186, "Mod[1001]: a cube", fontName="Sans-Bold", fontSize=8.4, fillColor=INK, textAnchor="middle"))
    d.add(String(cx, 12, "meet of mod 7, 11, 13 = identity  ⇒  three parallel channels (RNS)",
                 fontName="Sans-Oblique", fontSize=7.4, fillColor=ACCENT, textAnchor="middle"))
    # right: Z/256 (a chain)
    rx = 380
    ys = [160, 134, 108, 82, 56, 30]
    labels = ["mod 1  (one block)", "mod 2", "mod 4", "⋮", "mod 128", "mod 256  (identity)"]
    for i in range(len(ys) - 1):
        if labels[i] != "⋮" and labels[i + 1] != "⋮":
            edge((rx, ys[i]), (rx, ys[i + 1]))
    for y, t in zip(ys, labels):
        if t == "⋮":
            d.add(String(rx, y - 4, "⋮", fontName="Sans", fontSize=10, fillColor=INK, textAnchor="middle"))
        else:
            node(rx, y, t)
    d.add(String(rx, 186, "Mod[256]: a chain", fontName="Sans-Bold", fontSize=8.4, fillColor=INK, textAnchor="middle"))
    d.add(String(rx, 12, "no two parts meet in the identity  ⇒  serial only (carries)",
                 fontName="Sans-Oblique", fontSize=7.4, fillColor=MUTED, textAnchor="middle"))
    d.add(Line(258, 30, 258, 170, strokeColor=RULE, strokeWidth=0.6))
    return d


def build(out):
    doc = SimpleDocTemplate(out, pagesize=A4, leftMargin=20 * mm, rightMargin=20 * mm,
                            topMargin=18 * mm, bottomMargin=18 * mm,
                            title="Strachey: interpreting typed functional hardware designs on an FPGA",
                            author="Strachey project", subject="Summary of the idea, for review")
    TW = A4[0] - 40 * mm
    s = []
    s.append(P("Strachey: interpreting hardware designs on an FPGA", h1))
    s.append(P("A summary of the idea  ·  agreed 16 December 2026  ·  progress to M7, as of 18 December 2026", sub))

    s.append(P("The language is named <b>Strachey</b>, after Christopher Strachey (1916–1975), the English "
               "computer scientist who, with Dana Scott, founded denotational semantics: the idea that a program "
               "means a mathematical object. That is the foundation this language is built on.", callout))
    s.append(P("The idea in one paragraph", h2))
    s.append(P(
        "Today a hardware design written in Verilog or VHDL is compiled to a bitstream through synthesis, "
        "placement and routing. That takes minutes to hours for each change, ties the design to one vendor's "
        "tools, and is <i>as hard as chip design</i>. The idea is to load the FPGA <b>once</b> with a fixed "
        "<b>interpreter</b>, a parallel graph-reduction engine, and then run designs on it the way a functional language runs programs: "
        "type a design or an expression at a <b>prompt</b> on the host, and the FPGA evaluates it "
        "immediately, with <b>no placement and routing</b>. Designs are written in <b>Strachey</b>, a small <b>functional "
        "language</b> with high-level types. Its meaning is defined formally, so properties can be "
        "<b>proved</b>, and numbers need not be committed to binary: each value can be "
        "two's complement, or another encoding, or left <b>symbolic</b>. "
        "Designs can be entered <b>symbolically</b>, as named states and values with no encoding, so that formal "
        "language theory, the algebraic theory of machines and logic decomposition connect directly to FPGA "
        "realisation. "
        "A design is compiled <b>once</b> into a portable image that runs <b>unchanged on any FPGA</b>: "
        "only a thin platform layer differs between FPGAs, and moving a design to another FPGA needs no "
        "recompilation and no vendor tools."))

    s.append(P("<b>Where it stands (18 December 2026).</b> Milestones M0\u2013M3 are done: the core semantics and "
               "portable image, the Lean proofs, the C++ host and front end, the graph-reduction engine on the AC701, "
               "and the prompt on the FPGA, where machines are entered symbolically and decomposed with Lean "
               "certificates. One compiled image gives the same checksum on the host, the Lean oracle, the engine "
               "and the board. M4, the engine\u2019s speed, is in progress: 8 cores now beat one host thread on "
               "the largest design, but the \u2265\u2009100\u00d7 ambition is still far off. M5 is done apart from "
               "load-time sizing: small tables are an engine primitive, logic is decomposed into tables "
               "(Ashenhurst\u2013Curtis) and state codes are chosen by minimisation, each result proved equal to its "
               "original. M6 has platform layers for a DE10-Nano (Altera) and a Tang Primer 20K (Gowin), checked in "
               "simulation; their bitstreams are not yet built. M7, the HDL front end, is in progress: picorv32, a RISC-V "
               "core in Verilog, translated into Strachey gives the original RTL\u2019s checksums on the host, the Lean "
               "oracle, the engine and the AC701 itself, whole or split into pieces across its cores, and range recovery "
               "narrows its registers with proved obligations. Details are at the end.", callout))

    s.append(P("Why", h2))
    s.append(table([
        ["Problem today", "What the idea offers"],
        ["Synthesis, place and route takes minutes to hours per change.",
         "Load a new design in milliseconds; the FPGA bitstream never changes."],
        ["A design is tied to one vendor's tools and device.",
         "A compiled design runs on Xilinx/AMD, Altera, Gowin… without recompilation. Only a thin platform layer is ported, once per FPGA."],
        ["Debugging needs probes planned in advance and a rebuild.",
         "Every value is inspectable at the prompt, at any time."],
        ["HDL types are bit vectors: overflow and width bugs are everyday.",
         "Types are mathematical (ranges, modular, enumerations). Overflow cannot happen."],
        ["The number system (binary) is fixed in the source.",
         "The number system is a choice per value: binary, residue (RNS), abstract or symbolic."],
        ["State encoding and logic decomposition happen inside synthesis tools, after the designer has committed to bits.",
         "Designs are entered symbolically. Minimisation, decomposition and encoding are explicit algebraic steps on partitions and lattices, each proved."],
        ["Simulation and synthesis can disagree; proofs are an afterthought.",
         "One formal meaning, shared by host, FPGA and proof tools."],
    ], [TW * 0.45, TW * 0.55]))

    s.append(P("Key ideas", h2))
    s.append(B("<b>No placement and routing per design.</b> The design is <i>functionally reduced</i> on the "
               "FPGA fabric by a parallel graph-reduction engine, and evaluated by interpretation."))
    s.append(B("<b>Interactive.</b> The FPGA runs a small run-time system that gives the user a prompt on the "
               "host over USB (or another link), like a functional-language interpreter such as GHCi."))
    s.append(B("<b>Compile once, run on any FPGA.</b> A compiled design is a portable image, like bytecode "
               "for a virtual machine. It runs without recompilation on any FPGA system that has the "
               "interpreter. Only a thin platform layer (clock, reset, memory, link) is FPGA-specific. The first "
               "target is the AMD AC701 evaluation kit, then Altera, Gowin and others."))
    s.append(B("<b>Symbolic entry.</b> States, inputs and outputs can be entered as names, with no encoding. "
               "The design then passes from formal language theory, through the algebraic structure of "
               "machines, to logic design and FPGA realisation, in one theory."))
    s.append(B("<b>High-level types, no fixed number system.</b> The user can choose a binary number system "
               "(for example two's complement) for a value, or leave it symbolic."))
    s.append(B("<b>A formally defined graph.</b> Designs, including ones translated from Verilog and VHDL, become a "
               "graph with provably correct semantics. It runs on a host (slower) and in parallel on the "
               "FPGA (much faster), and properties can be proved on it."))
    s.append(B("<b>Structure imposed, parallelism proved.</b> Partitions are general: of states, of numbers, "
               "of inputs. A designer can impose a decomposition on any part of a design, and the tools prove it "
               "valid. The design then becomes parallel by a theorem, not by hand."))
    s.append(B("<b>Clean enough to transform.</b> Like Mary Sheeran's μFP, the representation obeys algebraic "
               "laws, so it can be rewritten safely to make the best use of a given FPGA's resources."))

    s.append(KeepTogether([P("How it fits together", h2), flow_diagram(),
        P("Figure 1. Designs from any source become one functional core with a formal meaning. After "
          "transformation it is compiled once into a portable image. The host and every FPGA run the same "
          "image; only the thin platform layer differs between FPGAs.", small)]))

    s.append(P("Inside the FPGA, all in one bitstream that is built once per FPGA:", body))
    s.append(B("<b>Monitor:</b> a small processor that owns the USB link, shows the prompt and carries out "
               "commands (load, run, stop, step, inspect)."))
    s.append(B("<b>Parallel graph-reduction engine:</b> several reduction cores share one graph heap. Each "
               "core evaluates the functional program by rewriting the graph, instantiating a whole function "
               "body at a time, as in the Reduceron. Idle cores take work from busy ones, so the parallelism is "
               "found at run time. The design's independent processes, and the arguments of its operators, "
               "are reduced in parallel. The same engine elaborates designs, evaluates expressions typed at the "
               "prompt and computes with symbolic values."))
    s.append(B("<b>Thin platform layer:</b> the only part written per FPGA: clock, reset, memory and the link "
               "to the host. Everything above it is portable, vendor-neutral logic."))
    s.append(KeepTogether(P("<b>Why graph reduction makes portability possible.</b> FPGAs differ in size, so the number of "
               "reduction cores differs: a few on a small Gowin part, many on the AC701. An image that was "
               "scheduled for a fixed number of processors would have to be recompiled for each FPGA. A graph "
               "image says only <i>what</i> to compute; the engine decides at run time how to spread the work "
               "over the cores it has. The same image therefore runs everywhere, faster on bigger FPGAs. "
               "Parallelism is also safe: every computation within a clock tick is guaranteed to terminate, so "
               "cores can evaluate arguments eagerly and in parallel without changing the result.", callout)))
    s.append(P("<b>Start small, then go fast.</b> The first system is the graph-reduction engine alone. The "
               "eventual goal also includes a fast implementation on an array of statically scheduled processors, "
               "for designs that need more speed. That area is heavily patented, so it comes later, after review. "
               "Both engines will run the same language with the same formal meaning.", small))

    s.append(P("Numbers: chosen per value", h2))
    s.append(P("A type says which values are allowed. The representation says how they are stored, and it is "
               "the user's choice for each type or signal, or the tools' choice if left open:"))
    s.append(Preformatted(
        "type Sample = Int[-2048..2047] as twos          -- two's complement (12 bits)\n"
        "type Acc    = Mod[1001]        as rns(7,11,13)  -- residue number system\n"
        "type Coef   = Int[-100..100]                    -- abstract: the tools choose\n"
        "type Expr   = Sym Int[0..255]                   -- symbolic: x + y stays a term\n"
        "type Word   = Bits[16]                          -- HDL-style wrap-around bits", code))
    s.append(table([
        ["Choice", "Meaning", "Typical use"],
        ["Binary (two's complement, offset…)", "Exact values stored in a chosen binary encoding.",
         "Interfacing with real hardware, matching an existing design."],
        ["Residue (RNS) and others", "Carry-free channels; correctness is proved once per operator.",
         "Fast, wide arithmetic (DSP, crypto)."],
        ["Abstract", "An exact mathematical number; the tools pick the encoding.",
         "The default: write the algorithm, decide encoding later."],
        ["Symbolic", "The value is an expression (term) over named unknowns, not a number.",
         "Symbolic simulation, checking an algorithm for all inputs, proofs."],
    ], [TW * 0.27, TW * 0.40, TW * 0.33]))
    s.append(P("Changing a representation never changes what a design means: every encoding must agree with the "
               "exact mathematical value, and that is a theorem, not a hope. <i>Built so far:</i> exact ranged and "
               "modular types, <font name='Mono'>Bits[n]</font>, the <font name='Mono'>as \u2026</font> declarations "
               "(two\u2019s complement, binary, offset, Gray, one-hot and RNS, each proved exact in Lean; RNS is "
               "realised by the proved decomposition) and abstract types, for which the tools choose. "
               "<font name='Mono'>Sym</font> types are planned.", small))

    s.append(P("Symbolic entry: from formal languages to logic to the FPGA", h2))
    s.append(P("A central aim is to <b>connect formal language theory to logic design to FPGA realisation</b>. "
               "A designer enters behaviour symbolically: states, inputs and outputs are names, not bit "
               "patterns. Every later step (minimisation, decomposition, encoding, mapping to the FPGA) is then "
               "an explicit transformation in one algebra, rather than a hidden decision inside a synthesis tool."))
    s.append(KeepTogether([chain_diagram(),
        P("Figure 2. The chain from language to FPGA. Each stage is a classical theory, and all of them are "
          "theories of partitions and lattices.", small)]))
    s.append(KeepTogether([Preformatted(
        "type Phase = enum { Idle, Fetch, Exec, Wait, Done }   -- names, no encoding\n"
        "type Cmd   = enum { Nop, Go, Stop }\n"
        "\n"
        "machine ctrl(c: Cmd, ready: Bool) -> (busy: Bool) {\n"
        "  state s : Phase = Idle\n"
        "  next s = case (s, c) of\n"
        "    (_,     Stop) -> Idle\n"
        "    (Idle,  Go)   -> Fetch\n"
        "    (Fetch, _)    -> Exec\n"
        "    (Exec,  _)    -> if ready then Done else Wait\n"
        "    (Wait,  _)    -> if ready then Done else Wait\n"
        "    (Done,  _)    -> Idle\n"
        "    _             -> s\n"
        "  busy = s /= Idle\n"
        "}\n"
        "encode Phase            -- left open: optimal state assignment by the tools\n"
        "-- or: encode Phase as onehot | gray | binary | partitions { ... }", code),
        P("Illustrative syntax. The machine runs on the interpreter as written, with its states as names. "
          "Nothing needs to be encoded just to run it. The syntax built in M2 "
          "(<font name='Mono'>examples/machines.strachey</font>) enters a machine as states and transitions, "
          "as a state table or with <font name='Mono'>case</font>. Since M5, <font name='Mono'>strachey encode</font> "
          "chooses the code by two-level minimisation (traffic\u2019s phase: 161 literals in binary, 117 chosen).", small)]))
    s.append(table([
        ["Source", "Key idea", "Role in Strachey"],
        ["Dana Scott, <i>Data Types as Lattices</i> (1976); Scott and Strachey's denotational semantics",
         "Types are lattices ordered by information; meanings are fixed points.",
         "The semantic foundation. A symbolic value is partial information, lying below the concrete values it may become."],
        ["Myhill–Nerode theorem (1957–58)",
         "The states of a minimal machine are the classes of a right congruence of its language.",
         "The bridge from formal languages to machines: state minimisation, and machines entered from language descriptions."],
        ["Hartmanis and Stearns, <i>Algebraic Structure Theory of Sequential Machines</i> (1966)",
         "Partitions with the substitution property, and partition pairs, form lattices that give serial and "
         "parallel decompositions and reduced-dependence state assignments.",
         "Splitting a machine into smaller machines. A parallel decomposition becomes independent processes, which "
         "run on parallel reduction cores."],
        ["Ashenhurst (1957); Curtis (1962)",
         "Partition (decomposition) matrices and column multiplicity decide when a function splits into simpler functions.",
         "Splitting logic into pieces with few inputs: small tables for the interpreter and the FPGA's LUTs."],
        ["De Micheli, Brayton and Sangiovanni-Vincentelli (1985); De Micheli (1986)",
         "Symbolic minimisation yields encoding constraints, and optimal state assignment satisfies them.",
         "Symbolic entry with the encoding chosen late, as a proved representation step."],
        ["Sheeran, μFP (1984)",
         "Circuit combinators obey algebraic laws.",
         "The transformation framework that carries all of these steps."],
    ], [TW * 0.27, TW * 0.36, TW * 0.37]))
    s.append(P("<b>The common thread: partitions and lattices.</b> Scott orders values by information, so a "
               "symbolic value sits below every concrete value it could become. The partitions of a machine's "
               "states form a lattice. The ones compatible with its transitions (Hartmanis and Stearns) are its "
               "decompositions, and the Myhill–Nerode congruence links them back to the language the machine "
               "recognises. A state bit is a two-block partition, and an encoding is a set of such partitions "
               "whose meet separates every state. An Ashenhurst decomposition is a partition of a function's "
               "inputs with low column multiplicity. Strachey makes these objects first-class, so the path from "
               "language to logic to FPGA is a sequence of steps in one algebra, each checked by proof. Lean's "
               "library already provides lattices and equivalence relations to build on.", callout))
    s.append(KeepTogether([P("What the tools do with a symbolically entered design:", body),
        B("<b>Run it as entered.</b> The reduction engine computes with the symbols directly, so a design "
          "can be tried at the prompt before any encoding exists.")]))
    s.append(B("<b>Minimise.</b> Merge equivalent states (Myhill–Nerode, Hartmanis–Stearns) and minimise the "
               "next-state and output functions symbolically (De Micheli), producing encoding constraints."))
    s.append(B("<b>Decompose the machine.</b> Compute the lattice of substitution-property partitions and partition "
               "pairs. Serial and parallel decompositions become separate processes that run in parallel."))
    s.append(B("<b>Encode.</b> Choose state bits as two-block partitions that satisfy the encoding constraints and "
               "keep the dependence between bits low. Choosing the encoding is a representation step with a proof "
               "that the meaning is unchanged."))
    s.append(B("<b>Decompose the logic.</b> Use partition matrices (Ashenhurst, Curtis) to split functions into "
               "pieces with few inputs, which map to small tables in the interpreter or to LUTs on an FPGA."))

    s.append(P("General partitions: impose a structure, make the design parallel formally", h2))
    s.append(P("Partitions are not only of a machine's states. Any value set in a design can be partitioned: the "
               "numbers flowing through an adder or multiplier, the inputs of a logic function, the state of a "
               "whole system. Edwin Farr, in \u201cLattice Properties of Sequential Machines\u201d (1963), developed the "
               "lattice properties of standard machines such as adders, multipliers and shift registers, giving "
               "their structure as lattice decompositions. One theorem then covers state "
               "machines, arithmetic and logic alike:"))
    s.append(P("<b>Decomposition theorem.</b> Take several partitions of a design's values, each of which respects "
               "its operations (the substitution property). If their meet is the identity partition, then the "
               "design is realised exactly by independent parts running <b>in parallel</b>, one per partition, "
               "each computing only which block the value lies in, plus a fixed map back to the original values. "
               "If a partition respects the operations only given another one (a partition pair), the parts are "
               "connected <b>serially</b>.", callout))
    s.append(KeepTogether([lattice_diagram(),
        P("Figure 3. The lattices of partitions that respect + and \u00d7, for two number types. Coarser partitions "
          "are higher. <font name='Mono'>Mod[1001]</font> has three partitions whose meet is the identity, so its "
          "arithmetic splits into three independent channels: the residue number system, with the Chinese "
          "Remainder Theorem as a special case of the decomposition theorem. <font name='Mono'>Mod[256]</font> has "
          "only a chain, so its arithmetic decomposes only serially: the low bits feed the high bits, and that "
          "is the carry. The lattice says, formally, how much parallelism a design has.", small)]))
    s.append(KeepTogether([P("In Strachey the designer can <b>impose</b> a structure, and the tools <b>prove</b> it:", body),
        Preformatted(
        "proc mac(a: Int[0..7], b: Int[0..7], clr: Bool) -> (s: Mod[1001]) {\n"
        "  reg acc: Mod[1001] = 0\n"
        "  next acc = if clr then 0 else acc + a * b      -- written once, no channels\n"
        "  s = acc\n"
        "}\n"
        "system mac_split(a: Int[0..7], b: Int[0..7], clr: Bool) -> (y: Mod[1001]) {\n"
        "  inst u = mac(a, b, clr)\n"
        "  y = u.s\n"
        "  decompose u by {mod 7, mod 11, mod 13}       -- impose a structure\n"
        "}\n"
        "\n"
        "$ strachey compile mac_split.strachey -o mac_split.sti\n"
        "$ strachey dump mac_split.sti | grep ^proc\n"
        "proc mac__mod7 step 0\n"
        "proc mac__mod11 step 1\n"
        "proc mac__mod13 step 2\n"
        "proc mac__crt step 3                             -- the one map back\n"
        "$ strachey run mac.sti --ticks 1000                         # undecomposed\n"
        "checksum e5f41ef6a5de89db  ticks=1000 ...\n"
        "$ engine_sim_4 mac_split.sti --ticks 1000                   # engine RTL, 4 cores\n"
        "checksum e5f41ef6a5de89db  ticks=1000 ... cores=4 ...", code),
        P("Real since M3, shortened from <font name='Mono'>examples/mac_split.strachey</font>. The front end "
          "applies the transformation that Lean proves (<font name='Mono'>mac_decomposition</font> in "
          "<font name='Mono'>Crt.lean</font>, <font name='Mono'>rns_refine</font> in "
          "<font name='Mono'>Repr.lean</font>): the accumulator becomes three carry-free processes and a "
          "map back, and the outputs are unchanged. The prompt does the same for a state machine "
          "(Hartmanis\u2013Stearns), as the session below shows; since M5, logic functions are split into tables (Ashenhurst\u2013Curtis).", small)]))
    s.append(P("So the decomposition theorem is the formal route from a design to parallel hardware:", body))
    s.append(B("Partitions are chosen by the designer, or found by the tools by searching the lattice."))
    s.append(B("Their validity (the substitution property and the meet) is decidable for finite types, so it is "
               "checked by computation. Algebraic families such as residue arithmetic are covered by general "
               "lemmas instead."))
    s.append(B("Each parallel part becomes an independent process, so it runs on its own reduction core today, "
               "and on the processor array later."))
    s.append(B("The theorem is proved once in Lean, and every decomposition the tools perform is an instance of it."))

    s.append(P("The formal foundation", h2))
    s.append(B("<b>Synchronous semantics.</b> A design is a set of equations over clocked streams. Registers are the "
               "only state. There are no delta cycles or event queues, so the meaning of a design is a pure "
               "function and simulation equals execution by construction."))
    s.append(B("<b>Machine-provable.</b> The definition is written to translate directly into a proof assistant "
               "(Lean 4). Determinism, type soundness (no overflow), parallel execution equals sequential "
               "execution, and the correctness of each number representation are proved there, once, for every "
               "design."))
    s.append(B("<b>Properties of designs.</b> Assertions in a design are proved for all inputs by model checking "
               "or SMT solving, or a counterexample trace is produced."))
    s.append(B("<b>μFP-style transformations.</b> Designs can be written with combinators such as serial and "
               "parallel composition, <font name='Mono'>map</font>, <font name='Mono'>row</font>, "
               "<font name='Mono'>col</font> and feedback, whose laws are proved. For example, "
               "<font name='Mono'>map&nbsp;f&nbsp;;&nbsp;map&nbsp;g&nbsp;=&nbsp;map&nbsp;(f&nbsp;;&nbsp;g)</font>, retiming a register through logic, or "
               "folding <font name='Mono'>map&nbsp;n&nbsp;f</font> into one <font name='Mono'>f</font> used <i>n</i> times. "
               "These rewrite a design to fit a particular FPGA without changing its meaning."))

    s.append(KeepTogether([P("The seven parts of the system", h2), table([
        ["#", "Part", "What it does", "Runs on"],
        ["1", "Formal definition", "The language and graph, with semantics that translate directly to a proof assistant.", "Paper and Lean 4"],
        ["2", "Host execution unit", "A C++ environment that runs designs (concrete and symbolic), with a prompt.", "x86 host"],
        ["3", "FPGA execution unit", "A parallel graph-reduction engine that loads portable images and runs them much faster than the host.", "FPGA"],
        ["4", "Device driver", "Lets the host send commands over USB: load, start, stop, interrogate.", "Host (user space)"],
        ["5", "FPGA run-time system", "Gives the user a prompt on the host to interact with the FPGA as with a functional interpreter.", "FPGA (monitor)"],
        ["6", "Transformations", "μFP-style rewrites that optimise a design. FPGA-specific choices are made by the engine when it loads or runs the image, so the image stays portable.", "Host and FPGA"],
        ["7", "Portability", "A thin platform layer per FPGA. Compiled designs run on the AC701, Altera, Gowin and others without recompilation.", "Platform layers"],
    ], [TW * 0.05, TW * 0.22, TW * 0.53, TW * 0.20])]))

    s.append(KeepTogether([P("A session at the FPGA prompt", h2),
        P("A real transcript (M2), from the prompt running on the FPGA's own RISC-V monitor; the same "
          "script is replayed in simulation and on the board. The design is a counter mod 6: the prompt "
          "reads its machine off the engine, finds its substitution-property lattice, splits it into "
          "mod 2 ∥ mod 3 and checks the result by checksum.", small),
        Preformatted(
        "strachey> load mod6\n"
        "mod6: system mod6, 1 process, 1 input, 1 output, 1 register\n"
        "strachey> lattice\n"
        "machine of mod6: 6 reachable states x 2 input combinations, evaluated on the engine\n"
        "  minimal: 6 states (the Myhill-Nerode classes of its input/output behaviour)\n"
        "SP partitions (Hartmanis-Stearns), besides 0 and 1: 2\n"
        "  p0   2 blocks  {q0 q2 q4}{q1 q3 q5}\n"
        "  p1   3 blocks  {q0 q3}{q1 q4}{q2 q5}\n"
        "  p0 . p1 = 0: a parallel decomposition into machines of 2 and 3 states\n"
        "strachey> decompose m6split\n"
        "  (Strachey.Machine.parallel_decomposition, Strachey.Machine.outputs_reconstructed)\n"
        "m6split: system mod6_hs, 3 processes, 1 input, 1 output, 2 registers\n"
        "  checked and placed on 4 cores: [o] [c2] [c1] []\n"
        "golden run, 1000 ticks x 2 lanes, seed 1:\n"
        "  mod6       checksum b673b8a3f4603fc6\n"
        "  m6split    checksum b673b8a3f4603fc6\n"
        "  identical\n"
        "strachey> regex ends (a|b)*abb over ab\n"
        "regex ends = (a|b)*abb over {a,b}: 4 derivatives, 4 Myhill-Nerode classes\n"
        "         a    b    residual language\n"
        "    q0  q1   q0    (a|b)*abb\n"
        "    q1  q1   q2    bb|(a|b)*abb\n"
        "    q2  q1   q3    b|(a|b)*abb\n"
        "  * q3  q1   q0    ((a|b)*abb)?", code)]))

    s.append(P("Honest limits", h2))
    s.append(B("<b>Speed.</b> An interpreter cannot match a placed-and-routed design. Graph reduction does "
               "more work per operation than a statically scheduled processor, so the first engine trades raw "
               "speed for portability and elegance. Its speed comes from parallel cores, and “orders of "
               "magnitude faster than the host” must be measured early, not assumed. Where full native "
               "speed is needed, the same graph can still be compiled to ordinary RTL (with place-and-route), "
               "keeping its meaning and proofs."))
    s.append(B("<b>Link bandwidth.</b> On the AC701, USB is a serial bridge: ample for the prompt, loading and "
               "control, but not for streaming large amounts of data. A faster USB module, Ethernet or PCIe "
               "can be added later."))
    s.append(B("<b>Symbolic values</b> are much slower than concrete ones on any hardware, because building "
               "terms is limited by memory accesses."))
    s.append(B("<b>Memory.</b> Graph reduction needs heap memory and garbage collection. On-chip block RAM "
               "limits design size; larger designs need the board's external memory, which the platform layer "
               "would provide."))
    s.append(B("<b>Patents.</b> Parallel graph reduction has a long published history (ALICE, GRIP, the "
               "Reduceron), but that is not a legal opinion. Before any commercial release, both approaches "
               "would need a professional freedom-to-operate review."))
    s.append(B("<b>HDL translation</b> covers the synthesisable, synchronous subset of Verilog and VHDL: "
               "single clock, no tristates or latches at first."))

    s.append(P("Decisions so far, and points to confirm", h2))
    s.append(table([
        ["Question", "Decision or current reading"],
        ["What does “functionally reduced on the FPGA fabric” mean?",
         "<b>Decided:</b> start small with an elegant parallel graph-reduction engine as the FPGA execution unit. "
         "A fast processor-array implementation is wanted eventually, as a later stage."],
        ["What counts as “porting between FPGAs”?",
         "<b>Decided:</b> compile once; the portable image runs on any FPGA system without recompilation. "
         "Only a thin platform layer is written per FPGA."],
        ["What does “leave the numbers symbolic” mean?",
         "<b>Decided:</b> chosen per value: <i>abstract</i> (exact number, encoding chosen later) or truly "
         "<i>symbolic</i> (x + y stays a term)."],
        ["May the engine adapt an image when loading it (e.g. size its heap, split work for its core count)?",
         "<i>Reading:</i> yes, provided it happens automatically on the FPGA in milliseconds, never with "
         "vendor tools or a host recompile."],
        ["“Execute at natively very fast speeds” against “by interpretation”.",
         "<i>Reading:</i> much faster than the host, below placed-and-routed speed; native RTL is an optional, "
         "non-portable final step for full speed."],
        ["What does \u201csymbolic entry\u201d include?",
         "<i>Reading:</i> states, inputs and outputs entered as names (enumerations, state tables, <font name='Mono'>case</font> "
         "equations) with no encoding, and machines entered as regular expressions, compiled through "
         "Myhill–Nerode. <b>Built (M2):</b> regular expressions become minimal machines at the FPGA prompt."],
        ["Where do minimisation, decomposition and encoding happen, given that images must stay portable?",
         "<i>Reading:</i> machine minimisation and decomposition are FPGA-independent, so they happen before the "
         "image is made. LUT size differs between FPGAs (4-input on many Gowin parts, 6-input on the AC701's "
         "Artix-7), so logic decomposition for LUTs is decided on the FPGA at load time, or only when "
         "realising on fixed hardware."],
        ["Which Altera and Gowin boards?", "Chosen in M6: a Terasic DE10-Nano (Cyclone V) and a Sipeed Tang Primer 20K "
         "(GW2A-18). The Tang\u2019s chip proved too small for the 64-bit engine; a larger Gowin part is likely."],
    ], [TW * 0.40, TW * 0.60]))

    s.append(P("Starting point", h2))
    s.append(P("A first version, <b>Strachey 0.1</b> (originally written under the working name Weft), already exists in this repository. It has the typed language, the formal "
               "graph with written proofs, a model checker, a fast host runtime, and a 16-processor FPGA "
               "interpreter that matches the host bit for bit in simulation and over the AC701's serial link. "
               "That interpreter is a small statically scheduled processor array. It is set aside for now and "
               "becomes the starting point for the later fast implementation. The parallel graph-reduction "
               "engine comes first, keeping the same strict bit-for-bit checking. "
               "What is new in this idea: symbolic entry tied to the algebraic theory of machines and logic, "
               "portable images that need no recompilation, per-value number systems "
               "including symbolic values, parallel reduction on the FPGA, the prompt on the FPGA, the C++ host environment, machine-checked proofs, μFP "
               "transformations and other FPGA vendors. The implementation plan is in "
               "<font name='Mono'>docs/plan.md</font>.", body))

    s.append(P("Progress so far", h2))
    s.append(P("The plan (<font name='Mono'>docs/plan.md</font>) has milestones M0–M7. Status on 18 December 2026:", body))
    s.append(table([
        ["Milestone", "Status"],
        ["M0 foundations",
         "<b>Done.</b> The core definition (FCore, its tick semantics, the portable image format "
         "<font name='Mono'>.sti</font>), golden checksums, and the build and conformance framework."],
        ["M1 the thin slice",
         "<b>Done, on the AC701.</b> Lean 4 proves the parallel decomposition theorem and its "
         "<font name='Mono'>Mod[1001]</font> → 7/11/13 instance. One <font name='Mono'>.sti</font> image gives the same "
         "checksum, and the same first failure, on the C++ reducer (1 and 4 threads), the executable Lean "
         "oracle, the engine RTL at 1, 2 and 4 cores, the UART path, the AC701 and a Gowin gate-level netlist. "
         "On the board: 120,000 ticks/s at 80 MHz, exactly as simulation predicted. "
         "<i>Finding:</i> this first engine is 4–11× slower than one host thread; the causes are known and are M4’s agenda."],
        ["M2 symbolic entry and the FPGA prompt",
         "<b>Done in simulation; the first prompt transcript also ran on the AC701.</b> A RISC-V monitor beside the engine runs the "
         "<font name='Mono'>strachey&gt;</font> prompt over the USB-UART. Machines are entered as regular expressions (minimal machines built on "
         "the FPGA), as states and transitions, or as state tables. The prompt reads a design\u2019s machine off the engine, lists its "
         "SP-partition lattice, builds parallel or serial decompositions checked by checksum, and prints a Lean certificate that Lean "
         "checks. It shows a design\u2019s step as symbolic terms, cross-checked against the engine. On the host, Z3 proves asserts by "
         "k-induction or gives the shortest counterexample, in agreement with the explicit model checker. <i>Deferred to M4:</i> "
         "symbolic reduction in the engine hardware."],
        ["M3 the language and proofs at full size",
         "<b>Complete in simulation.</b> The C++ front end reads the whole language and gives graphs "
         "byte-identical to the prototype\u2019s, checked on all examples, its test sources and 1000 random programs. "
         "Memories and <font name='Mono'>Bits[n]</font> HDL operators work on every executor and match independent "
         "models. Lean proves two\u2019s complement and RNS refinement, the \u03bcFP laws (fusion, retiming, "
         "space\u2013time folding), the memory and bit-operator desugarings, the binary encodings, and every step of "
         "elaboration (inlining, sharing and folding, path conditions, dead-node removal). Types can declare their "
         "representation (<font name='Mono'>as twos</font>, <font name='Mono'>as rns(7,11,13)</font>, \u2026; "
         "residues are realised by the proved decomposition), and designs can be written with \u03bcFP "
         "combinators (<font name='Mono'>row</font>, <font name='Mono'>map</font>, <font name='Mono'>loop</font>, "
         "\u2026) whose laws Z3 checks on instances. <i>Still to do:</i> a board run of the <font name='Mono'>repr</font> and <font name='Mono'>mufp</font> examples (the others now run on the board)."],
        ["M4 parallel performance",
         "<b>In progress.</b> The Lean semantics evaluates a template\u2019s locals in order, so the new core streams them "
         "through a six-stage pipeline with forwarding, about one node a cycle. A radix-16 divider, shared code tables and "
         "a controller that draws stimulus while the cores evaluate come with it. Per core the engine is 3.5\u20137\u00d7 faster "
         "than in M1, and the copies between ticks now stream one word a cycle. Memories are carried by the image and kept "
         "in the engine\u2019s block RAM: a read is one node, and writes are applied in place after the tick\u2019s reads, "
         "with Lean proving this is the memory\u2019s function-update semantics. Four background units draw the stimulus "
         "and fold the checksum for different ports at once (1.7\u20133.1\u00d7 on designs with many ports). An 8-core "
         "AC701 build met 80 MHz after placement. On a 64-cell ring, 8 cores run 1.3\u20131.8\u00d7 faster than one "
         "host thread. A profile per controller state then showed three copies between ticks running one after another; "
         "they are now one pass, 4\u201316% faster on every design. On small designs the engine is still 1.5\u20137\u00d7 "
         "slower than one host thread. "
         "<i>Finding:</i> the \u2265\u2009100\u00d7 ambition is far off; the next steps are known and measured."],
        ["M5 logic decomposition and encoding",
         "<b>Done, apart from load-time sizing.</b> Small read-only tables are an engine primitive (one <font name='Mono'>tbl</font> node, "
         "kept with the code), on every executor. <font name='Mono'>strachey tabulate</font> turns cones of logic over "
         "small domains into tables and splits large ones by an Ashenhurst\u2013Curtis decomposition: a thermostat\u2019s "
         "5120-point next-state function becomes tables of 256 and 100 words, since its temperature matters only through "
         "five bands. <font name='Mono'>strachey encode</font> chooses each state register\u2019s code by two-level "
         "minimisation and symbolic face constraints. Lean proves the table index, the split (with Ashenhurst\u2019s "
         "condition) and any encoding exact; Z3 proves every transformed M2 controller equal to its original, and the "
         "checksums agree on every executor. <i>Still to do:</i> choosing table and LUT sizes at load time."],
        ["M6 more platforms",
         "<b>In simulation.</b> Platform layers for a Terasic DE10-Nano (Cyclone V) and a Sipeed Tang Primer 20K "
         "(Gowin GW2A-18): a clock, a reset, pins and sizes, built with open-source tools. Two engine parameters suit "
         "small FPGAs without changing any image: the number of background units and the divider\u2019s radix. "
         "Simulated with each board\u2019s exact parameters, the DE10-Nano runs M2\u2019s whole prompt session and "
         "gives M2\u2019s transcript (only sizes and times differ), and 21 of 23 images give the host\u2019s checksums. "
         "The Tang runs 17 of 23; the others are refused at load time as too large, never answered wrongly. "
         "<i>Still to do:</i> bitstreams. The Tang\u2019s chip is too small for one 64-bit core, and the open-source "
         "Cyclone V router did not finish."],
        ["M7 HDL front end", "<b>In progress.</b> <font name='Mono'>strachey verilog</font> (and "
         "<font name='Mono'>vhdl</font>) reads a design through Yosys and writes Strachey source over "
         "<font name='Mono'>Bits[n]</font>. Each flip-flop becomes a register and each memory a memory; the clock "
         "becomes the tick. A generated Verilator testbench drives the <i>original</i> RTL with the executors\u2019 "
         "stimulus and checksum. picorv32 running a C program becomes one process of 1,641 nodes. Over 120,000 "
         "cycles its checksums equal the original\u2019s, and the Lean oracle and the engine RTL agree. To make this "
         "practical, the core\u2019s <font name='Mono'>and</font>, <font name='Mono'>or</font> and "
         "<font name='Mono'>xor</font> became bitwise on non-negative integers, with Lean proofs; "
         "<font name='Mono'>Bits</font> logic is then one node per operator. "
         "<b>Splitting:</b> the loader splits a process too large for the engine into pieces, each computing "
         "some registers and reading the others\u2019 through registered links, so no output changes. picorv32 runs "
         "on the AC701 board in 2 pieces, or in 3 or 4 on as many cores at 2\u00d7 one core\u2019s speed (54,600 cycles/s). "
         "<b>Range recovery:</b> an abstract interpretation finds each register\u2019s values; registers are "
         "narrowed, a one-hot state becomes an enum, and constants fold (1,641 \u2192 1,599 nodes), each new "
         "type a <font name='Mono'>narrow</font> obligation that Z3 proves. "
         "The first board run found a Vivado fault in every AC701 build since M4 (a RAM port\u2019s load address "
         "optimised away), found by simulating the synthesised netlist and now fenced off. "
         "<i>Still to do:</i> several clock domains."],
    ], [TW * 0.24, TW * 0.76]))

    s.append(KeepTogether([P("M4 benchmark: ticks per second", h3),
        numtable([
            ["Design (nodes per tick)", "Host, 1 thread", "M1 engine, 1 core", "Engine, 1 core", "4 cores", "8 cores"],
            ["ring64 (1536)", "43,956", "2,189", "7,782", "29,892", "<b>56,779</b>"],
            ["mac_split (32)", "1,459,854", "\u2014", "292,846", "773,698", "929,746"],
            ["fir (8)", "5,882,353", "206,000", "844,581", "844,581", "844,581"],
            ["traffic (32)", "1,652,893", "96,000", "1,011,807", "1,011,807", "1,011,807"],
            ["fifo (22)", "1,769,912", "21,000", "588,644", "597,184", "597,184"],
            ["bits (304)\u2020", "201,816", "12,500", "57,055", "57,055", "57,055"],
            ["histogram (56)", "727,273", "\u2014", "213,235", "370,531", "370,563"],
        ], [TW * 0.22, TW * 0.16, TW * 0.17, TW * 0.15, TW * 0.15, TW * 0.15]),
        Spacer(1, 5),
        P("<font name='Mono'>tests/m4/bench.sh 1 4 8</font>. The engine\u2019s figures are exact cycle counts from the "
          "Verilator model at 80 MHz, which M1\u2019s board run matched to the cycle; every run checks its checksum "
          "against the host\u2019s. The host\u2019s figures vary by 10\u201325% between runs on a shared machine. fifo is "
          "measured with its memories in block RAM (165 nodes a tick before). \u2020 Measured before M7 made "
          "<font name='Mono'>Bits</font> logic bitwise; bits is now 97 nodes a tick. Only "
          "ring64 has enough independent instances to use many cores; the small designs are bound by the cost of "
          "starting each job. The full table is in "
          "<font name='Mono'>docs/plan.md</font>.", small)]))

    s.append(P("Background reading", h2))
    for ref in [
        "C. Strachey and D. Scott, <i>Toward a Mathematical Semantics for Computer Languages</i>, Oxford PRG-6, 1971.",
        "D. Scott, \u201cData Types as Lattices\u201d, <i>SIAM Journal on Computing</i> 5(3), 1976.",
        "J. Hartmanis and R. E. Stearns, <i>Algebraic Structure Theory of Sequential Machines</i>, Prentice-Hall, 1966.",
        "R. L. Ashenhurst, \u201cThe Decomposition of Switching Functions\u201d, International Symposium on the Theory of Switching, Harvard, 1957.",
        "H. A. Curtis, <i>A New Approach to the Design of Switching Circuits</i>, Van Nostrand, 1962.",
        "G. De Micheli, R. K. Brayton and A. Sangiovanni-Vincentelli, \u201cOptimal State Assignment for Finite State Machines\u201d, <i>IEEE Trans. CAD</i> 4(3), 1985.",
        "G. De Micheli, \u201cSymbolic Design of Combinational and Sequential Logic Circuits Implemented by Two-Level Logic Macros\u201d, <i>IEEE Trans. CAD</i> 5(4), 1986.",
        "G. De Micheli, <i>Synthesis and Optimization of Digital Circuits</i>, McGraw-Hill, 1994.",
        "M. Sheeran, \u201cμFP, a Language for VLSI Design\u201d, ACM Symposium on LISP and Functional Programming, 1984.",
        "M. Naylor and C. Runciman, \u201cThe Reduceron Reconfigured\u201d, ICFP 2010.",
        "E. H. Farr, \u201cLattice Properties of Sequential Machines\u201d, <i>Journal of the ACM</i> 10(3), 365–385, 1963.",
        "P. Loewenstein and A. Fox, \u201cClosing the Semantic Gap\u201d, <i>Microprocessing and Microprogramming</i> 24(1–5), 767–772, 1988.",
    ]:
        s.append(Paragraph(ref, ParagraphStyle("ref", parent=small, leftIndent=12, bulletIndent=2, spaceAfter=2),
                           bulletText="•"))

    def footer(canv, doc_):
        canv.saveState()
        canv.setFont("Sans", 7.5); canv.setFillColor(MUTED)
        canv.drawString(20 * mm, 10 * mm, "Strachey: interpreting hardware designs on an FPGA (summary of the idea, agreed; progress to M7, 18 December 2026)")
        canv.drawRightString(A4[0] - 20 * mm, 10 * mm, f"{doc_.page}")
        canv.restoreState()

    doc.build(s, onFirstPage=footer, onLaterPages=footer)


if __name__ == "__main__":
    build(sys.argv[1])
