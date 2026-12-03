#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate src/font_data.c and src/charset.c.

font_data.c: the outlines of the 3270 font (fonts/3270-Regular.woff,
BSD-3-Clause, see fonts/LICENSE-3270.txt), flattened to straight lines
in font units, for the glyphs the client can show.  The client rasterizes
them at whatever cell size the screen needs, so text is sharp at any
resolution.  Box drawing and block characters are not taken from the
font: the renderer draws those itself so they join across cells.

charset.c: EBCDIC code page 037 and the Graphic Escape (APL, code page
310) characters, as Unicode.

Python standard library only.  Run from the repository root:

    python3 tools/mkdata.py
"""
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WOFF = ROOT / "fonts" / "3270-Regular.woff"

# Graphic Escape (GE X'08' + byte), code page 310: the characters snahost
# and most hosts use (box drawing, blocks, arrows, comparison signs).
GE_CP310 = {
    0x85: "│", 0xA2: "─", 0xC4: "└", 0xC5: "┌", 0xC6: "├", 0xC7: "┴",
    0xD3: "┼", 0xD4: "┘", 0xD5: "┐", 0xD6: "┤", 0xD7: "┬",
    0x91: "▌", 0x92: "▐", 0x93: "▀", 0x94: "▄", 0x95: "█",
    0x9D: "○", 0x70: "⋄", 0x8F: "→", 0x9F: "←", 0x8A: "↑", 0x8B: "↓",
    0x8C: "≤", 0xAE: "≥", 0xBE: "≠",
}
# drawn by the renderer, not the font
DRAWN = set("─│┌┐└┘├┤┬┴┼▌▐▀▄█")


# -- WOFF 1.0 -> sfnt tables ------------------------------------------------------
def woff_tables(data: bytes) -> dict:
    sig, flavor, _, ntables = struct.unpack(">4s4sIH", data[:14])
    if sig != b"wOFF":
        sys.exit("not a WOFF 1.0 file")
    tables = {}
    for i in range(ntables):
        tag, off, comp, orig, _ = struct.unpack(
            ">4sIIII", data[44 + 20 * i:64 + 20 * i])
        raw = data[off:off + comp]
        tables[tag.decode("latin-1")] = (zlib.decompress(raw)
                                         if comp < orig else raw)
    return tables


# -- cmap --------------------------------------------------------------------------
def parse_cmap(t: bytes) -> dict:
    """Unicode code point -> glyph id, from a (3,1) format 4 or (3,10)
    format 12 subtable."""
    _, n = struct.unpack(">HH", t[:4])
    best = None
    for i in range(n):
        pid, eid, off = struct.unpack(">HHI", t[4 + 8 * i:12 + 8 * i])
        fmt = struct.unpack(">H", t[off:off + 2])[0]
        if (pid, eid, fmt) == (3, 10, 12) or (best is None and fmt == 4
                                              and pid in (0, 3)):
            best = off
    if best is None:
        sys.exit("no usable cmap subtable")
    fmt = struct.unpack(">H", t[best:best + 2])[0]
    out = {}
    if fmt == 4:
        segx2 = struct.unpack(">H", t[best + 6:best + 8])[0]
        seg = segx2 // 2
        ends = struct.unpack(">%dH" % seg, t[best + 14:best + 14 + segx2])
        p = best + 16 + segx2
        starts = struct.unpack(">%dH" % seg, t[p:p + segx2])
        deltas = struct.unpack(">%dh" % seg, t[p + segx2:p + 2 * segx2])
        ro_at = p + 2 * segx2
        ranges = struct.unpack(">%dH" % seg, t[ro_at:ro_at + segx2])
        for k in range(seg):
            for c in range(starts[k], ends[k] + 1):
                if c == 0xFFFF:
                    continue
                if ranges[k] == 0:
                    g = (c + deltas[k]) & 0xFFFF
                else:
                    a = ro_at + 2 * k + ranges[k] + 2 * (c - starts[k])
                    g = struct.unpack(">H", t[a:a + 2])[0]
                    if g:
                        g = (g + deltas[k]) & 0xFFFF
                if g:
                    out[c] = g
    else:
        ngroups = struct.unpack(">I", t[best + 12:best + 16])[0]
        for k in range(ngroups):
            s, e, g = struct.unpack(">III", t[best + 16 + 12 * k:
                                             best + 28 + 12 * k])
            for c in range(s, e + 1):
                out[c] = g + (c - s)
    return out


# -- CFF -----------------------------------------------------------------------------
def read_index(b: bytes, p: int):
    count = struct.unpack(">H", b[p:p + 2])[0]
    if count == 0:
        return [], p + 2
    osz = b[p + 2]
    offs = []
    for i in range(count + 1):
        q = p + 3 + i * osz
        offs.append(int.from_bytes(b[q:q + osz], "big"))
    base = p + 3 + (count + 1) * osz - 1
    items = [b[base + offs[i]:base + offs[i + 1]] for i in range(count)]
    return items, base + offs[-1]


def read_dict(d: bytes) -> dict:
    out, stack, i = {}, [], 0
    while i < len(d):
        b0 = d[i]
        if b0 <= 21:
            op = b0
            i += 1
            if b0 == 12:
                op = 1200 + d[i]
                i += 1
            out[op] = stack
            stack = []
        elif b0 == 28:
            stack.append(struct.unpack(">h", d[i + 1:i + 3])[0]); i += 3
        elif b0 == 29:
            stack.append(struct.unpack(">i", d[i + 1:i + 5])[0]); i += 5
        elif b0 == 30:                         # real: skip the nibbles
            i += 1
            while True:
                n = d[i]; i += 1
                if (n & 0x0F) == 0x0F or (n >> 4) == 0x0F:
                    break
            stack.append(0.0)
        elif 32 <= b0 <= 246:
            stack.append(b0 - 139); i += 1
        elif 247 <= b0 <= 250:
            stack.append((b0 - 247) * 256 + d[i + 1] + 108); i += 2
        elif 251 <= b0 <= 254:
            stack.append(-(b0 - 251) * 256 - d[i + 1] - 108); i += 2
        else:
            i += 1
    return out


def bias(n: int) -> int:
    return 107 if n < 1240 else 1131 if n < 33900 else 32768


class Outline:
    """Runs a Type 2 charstring, collecting contours as lists of points
    with cubic curves flattened."""
    STEPS = 8

    def __init__(self, gsubrs, lsubrs):
        self.gsubrs, self.lsubrs = gsubrs, lsubrs
        self.contours, self.cur = [], None
        self.x = self.y = 0.0
        self.nstems = 0
        self.width_done = False

    def move(self, dx, dy):
        self.close()
        self.x += dx; self.y += dy
        self.cur = [(self.x, self.y)]

    def line(self, dx, dy):
        self.x += dx; self.y += dy
        self.cur.append((self.x, self.y))

    def curve(self, d1x, d1y, d2x, d2y, d3x, d3y):
        x0, y0 = self.x, self.y
        x1, y1 = x0 + d1x, y0 + d1y
        x2, y2 = x1 + d2x, y1 + d2y
        x3, y3 = x2 + d3x, y2 + d3y
        for k in range(1, self.STEPS + 1):
            t = k / self.STEPS
            u = 1 - t
            self.cur.append((u**3 * x0 + 3 * u * u * t * x1
                             + 3 * u * t * t * x2 + t**3 * x3,
                             u**3 * y0 + 3 * u * u * t * y1
                             + 3 * u * t * t * y2 + t**3 * y3))
        self.x, self.y = x3, y3

    def close(self):
        if self.cur and len(self.cur) > 2:
            self.contours.append(self.cur)
        self.cur = None

    def run(self, cs: bytes, stack=None):
        st = stack if stack is not None else []
        i = 0
        while i < len(cs):
            b0 = cs[i]
            if b0 >= 32 or b0 == 28:
                if b0 == 28:
                    st.append(struct.unpack(">h", cs[i + 1:i + 3])[0]); i += 3
                elif b0 <= 246:
                    st.append(b0 - 139); i += 1
                elif b0 <= 250:
                    st.append((b0 - 247) * 256 + cs[i + 1] + 108); i += 2
                elif b0 <= 254:
                    st.append(-(b0 - 251) * 256 - cs[i + 1] - 108); i += 2
                else:
                    st.append(struct.unpack(">i", cs[i + 1:i + 5])[0]
                              / 65536.0); i += 5
                continue
            i += 1
            op = b0
            if op == 12:
                op = 1200 + cs[i]; i += 1
            if op in (1, 3, 18, 23):                   # stems
                if len(st) % 2:
                    st.pop(0)
                self.nstems += len(st) // 2
                st.clear()
            elif op in (19, 20):                       # hintmask, cntrmask
                if len(st) % 2:
                    st.pop(0)
                self.nstems += len(st) // 2
                st.clear()
                i += (self.nstems + 7) // 8
            elif op == 21:                             # rmoveto
                if len(st) > 2:
                    st.pop(0)
                self.move(st[0], st[1]); st.clear()
            elif op == 22:                             # hmoveto
                if len(st) > 1:
                    st.pop(0)
                self.move(st[0], 0); st.clear()
            elif op == 4:                              # vmoveto
                if len(st) > 1:
                    st.pop(0)
                self.move(0, st[0]); st.clear()
            elif op == 5:                              # rlineto
                for k in range(0, len(st) - 1, 2):
                    self.line(st[k], st[k + 1])
                st.clear()
            elif op in (6, 7):                         # hlineto, vlineto
                horiz = op == 6
                for v in st:
                    self.line(v, 0) if horiz else self.line(0, v)
                    horiz = not horiz
                st.clear()
            elif op == 8:                              # rrcurveto
                for k in range(0, len(st) - 5, 6):
                    self.curve(*st[k:k + 6])
                st.clear()
            elif op == 24:                             # rcurveline
                n = len(st) - 2
                for k in range(0, n - 5, 6):
                    self.curve(*st[k:k + 6])
                self.line(st[n], st[n + 1]); st.clear()
            elif op == 25:                             # rlinecurve
                n = len(st) - 6
                for k in range(0, n, 2):
                    self.line(st[k], st[k + 1])
                self.curve(*st[n:n + 6]); st.clear()
            elif op == 26:                             # vvcurveto
                k = 0
                dx1 = 0
                if len(st) % 4:
                    dx1 = st[0]; k = 1
                while k + 3 < len(st):
                    self.curve(dx1, st[k], st[k + 1], st[k + 2], 0, st[k + 3])
                    dx1 = 0; k += 4
                st.clear()
            elif op == 27:                             # hhcurveto
                k = 0
                dy1 = 0
                if len(st) % 4:
                    dy1 = st[0]; k = 1
                while k + 3 < len(st):
                    self.curve(st[k], dy1, st[k + 1], st[k + 2], st[k + 3], 0)
                    dy1 = 0; k += 4
                st.clear()
            elif op in (30, 31):                       # vhcurveto, hvcurveto
                horiz = op == 31
                k = 0
                while k + 3 < len(st):
                    last = len(st) - k == 5
                    e = st[k + 4] if last else 0
                    if horiz:
                        self.curve(st[k], 0, st[k + 1], st[k + 2], e, st[k + 3])
                    else:
                        self.curve(0, st[k], st[k + 1], st[k + 2], st[k + 3], e)
                    horiz = not horiz
                    k += 4
                st.clear()
            elif op == 10:                             # callsubr
                n = int(st.pop()) + bias(len(self.lsubrs))
                if self.run(self.lsubrs[n], st):
                    return True
            elif op == 29:                             # callgsubr
                n = int(st.pop()) + bias(len(self.gsubrs))
                if self.run(self.gsubrs[n], st):
                    return True
            elif op == 11:                             # return
                return False
            elif op == 14:                             # endchar
                self.close()
                st.clear()
                return True
            elif op == 1235:                           # flex
                self.curve(*st[0:6]); self.curve(*st[6:12]); st.clear()
            elif op == 1234:                           # hflex
                d = st
                self.curve(d[0], 0, d[1], d[2], d[3], 0)
                self.curve(d[4], 0, d[5], -d[2], d[6], 0); st.clear()
            elif op == 1236:                           # hflex1
                d = st
                self.curve(d[0], d[1], d[2], d[3], d[4], 0)
                self.curve(d[5], 0, d[6], d[7], d[8],
                           -(d[1] + d[3] + d[7])); st.clear()
            elif op == 1237:                           # flex1
                d = st
                dx = d[0] + d[2] + d[4] + d[6] + d[8]
                dy = d[1] + d[3] + d[5] + d[7] + d[9]
                self.curve(*d[0:6])
                if abs(dx) > abs(dy):
                    self.curve(d[6], d[7], d[8], d[9], d[10], -dy)
                else:
                    self.curve(d[6], d[7], d[8], d[9], -dx, d[10])
                st.clear()
            else:
                st.clear()
        return False


def cff_glyphs(cff: bytes):
    hdr = cff[2]
    _, p = read_index(cff, hdr)                       # names
    tops, p = read_index(cff, p)
    _, p = read_index(cff, p)                         # strings
    gsubrs, p = read_index(cff, p)
    top = read_dict(tops[0])
    if 1230 in top:
        sys.exit("CID-keyed CFF fonts are not supported")
    charstrings, _ = read_index(cff, top[17][0])
    psize, poff = top[18]
    priv = read_dict(cff[poff:poff + psize])
    lsubrs = []
    if 19 in priv:
        lsubrs, _ = read_index(cff, poff + priv[19][0])
    return charstrings, gsubrs, lsubrs


# -- output ----------------------------------------------------------------------------
def main() -> None:
    t = woff_tables(WOFF.read_bytes())
    upem = struct.unpack(">H", t["head"][18:20])[0]
    asc, desc = struct.unpack(">hh", t["hhea"][4:8])
    nhm = struct.unpack(">H", t["hhea"][34:36])[0]
    advance = struct.unpack(">H", t["hmtx"][0:2])[0]
    adv_all = {struct.unpack(">H", t["hmtx"][4 * i:4 * i + 2])[0]
               for i in range(nhm)}
    cmap = parse_cmap(t["cmap"])
    charstrings, gsubrs, lsubrs = cff_glyphs(t["CFF "])
    # the font is monospaced; use the advance of "0"
    g0 = cmap[ord("0")]
    g0 = min(g0, nhm - 1)            # later glyphs share the last advance
    advance = struct.unpack(">H", t["hmtx"][4 * g0:4 * g0 + 2])[0]

    ebcdic = bytes(range(256)).decode("cp037")
    wanted = sorted({ord(c) for c in ebcdic if c.isprintable()}
                    | {ord(c) for c in GE_CP310.values() if c not in DRAWN}
                    | {ord("?")})
    glyphs = []
    missing = []
    for cp in wanted:
        if chr(cp) in DRAWN:
            continue
        g = cmap.get(cp)
        if g is None:
            missing.append(cp)
            continue
        o = Outline(gsubrs, lsubrs)
        o.run(charstrings[g])
        o.close()
        glyphs.append((cp, o.contours))

    pts, cons, gl = [], [], []
    for cp, contours in glyphs:
        first = len(cons)
        for c in contours:
            # drop repeated points
            clean = []
            for x, y in c:
                q = (round(x), round(y))
                if not clean or clean[-1] != q:
                    clean.append(q)
            if len(clean) > 1 and clean[0] == clean[-1]:
                clean.pop()
            if len(clean) < 3:
                continue
            cons.append((len(pts), len(clean)))
            pts.extend(clean)
        gl.append((cp, first, len(cons) - first))

    out = []
    w = out.append
    w("/* SPDX-License-Identifier: BSD-3-Clause */")
    w("/* Generated by tools/mkdata.py from fonts/3270-Regular.woff.")
    w(" * The 3270 font: Copyright (c) 2011-2022, Ricardo Banffy, and")
    w(" * others; see fonts/LICENSE-3270.txt.  Do not edit. */")
    w('#include "font.h"')
    w("")
    w("const font_t font3270 = {")
    w("    .units_per_em = %d, .ascent = %d, .descent = %d, .advance = %d,"
      % (upem, asc, desc, advance))
    w("    .nglyphs = %d," % len(gl))
    w("    .glyphs = (const font_glyph_t[]){")
    for cp, first, n in gl:
        w("        {0x%04X, %d, %d}," % (cp, first, n))
    w("    },")
    w("    .contours = (const font_contour_t[]){")
    for k in range(0, len(cons), 6):
        w("        " + " ".join("{%d, %d}," % c for c in cons[k:k + 6]))
    w("    },")
    w("    .points = (const int16_t[]){")
    flat = [v for p in pts for v in p]
    for k in range(0, len(flat), 16):
        w("        " + ", ".join(str(v) for v in flat[k:k + 16]) + ",")
    w("    },")
    w("};")
    (ROOT / "src" / "font_data.c").write_text("\n".join(out) + "\n")

    cs = []
    w = cs.append
    w("/* SPDX-License-Identifier: GPL-3.0-or-later */")
    w("/* Generated by tools/mkdata.py.  Do not edit. */")
    w('#include "charset.h"')
    w("")
    w("/* EBCDIC code page 037 to Unicode */")
    w("const uint16_t ebcdic037[256] = {")
    vals = [ord(c) if c.isprintable() else 0x20 for c in ebcdic]
    for k in range(0, 256, 8):
        w("    " + " ".join("0x%04X," % v for v in vals[k:k + 8]))
    w("};")
    w("")
    w("/* Graphic Escape (code page 310) to Unicode; 0 = not known */")
    w("const uint16_t ge310[256] = {")
    vals = [ord(GE_CP310[b]) if b in GE_CP310 else 0 for b in range(256)]
    for k in range(0, 256, 8):
        w("    " + " ".join("0x%04X," % v for v in vals[k:k + 8]))
    w("};")
    w("")
    w("/* Unicode to EBCDIC 037 for typed text: printable ASCII */")
    w("const uint8_t ascii_to_ebcdic[128] = {")
    vals = [(chr(c).encode("cp037")[0] if 0x20 <= c < 0x7F else 0x40)
            for c in range(128)]
    for k in range(0, 128, 8):
        w("    " + " ".join("0x%02X," % v for v in vals[k:k + 8]))
    w("};")
    (ROOT / "src" / "charset.c").write_text("\n".join(cs) + "\n")

    print("font: %d glyphs, %d contours, %d points; em %d, ascent %d, "
          "descent %d, advance %d (advances %s)"
          % (len(gl), len(cons), len(pts), upem, asc, desc, advance,
             sorted(adv_all)[:6]))
    if missing:
        print("not in the font:", " ".join("U+%04X" % c for c in missing))


if __name__ == "__main__":
    main()
