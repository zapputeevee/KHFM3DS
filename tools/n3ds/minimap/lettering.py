#!/usr/bin/env python3
"""python3 -I tools/n3ds/minimap/lettering.py PTSerif.ttc PTSans.ttc host/n3ds/maptext.h
python3 -I tools/n3ds/minimap/lettering.py FONT.otf host/n3ds/maptext_own.h "NAME by MAKER, LICENCE"

The letters of the lower screen's headers as pictures of four bits a point, and where each line stands (host/n3ds/fieldmap.c).  The repository's are PT Serif
Bold Italic for a room's name and PT Sans Bold for its world's: ParaType's, free to use, change and pass on (LICENCES.txt).  The second way makes them of a
font of your own; fieldmap.c takes that file when it is there, and git leaves it out (.gitignore), since a font may allow its letters in a program but not
to be passed on.  The places below are for KH System by Victor La (https://fontstruct.com/fontstructions/show/1356607), which the released file has: it is
built of nine blocks to its size, so at 9 and 18 a block is one or two whole points of the screen.  The outlines are filled here, 8 x 8 to a point."""
import struct, sys

class Font:
    def __init__(s, path, name):
        s.b = b = open(path, "rb").read(); n = struct.unpack_from(">I", b, 8)[0]
        for o in struct.unpack_from(">%dI" % n, b, 12):
            t = {}
            for i in range(struct.unpack_from(">H", b, o + 4)[0]): g = struct.unpack_from(">4sIII", b, o + 12 + 16 * i); t[g[0]] = g[2]
            a = t[b"name"]; _, c, st = struct.unpack_from(">HHH", b, a)
            for i in range(c):
                pl, _, la, id_, ln, of = struct.unpack_from(">6H", b, a + 6 + 12 * i)
                if pl == 3 and la == 0x409 and id_ == 4 and b[a + st + of:a + st + of + ln].decode("utf-16-be") == name: s.t = t
        s.em = struct.unpack_from(">H", b, s.t[b"head"] + 18)[0]; s.long = struct.unpack_from(">h", b, s.t[b"head"] + 50)[0]; s.nh = struct.unpack_from(">H", b, s.t[b"hhea"] + 34)[0]
        a = s.t[b"cmap"]; s.map = {}
        for i in range(struct.unpack_from(">H", b, a + 2)[0]):
            pl, en, of = struct.unpack_from(">HHI", b, a + 4 + 8 * i); q = a + of
            if struct.unpack_from(">H", b, q)[0] != 4 or pl not in (0, 3): continue
            k = struct.unpack_from(">H", b, q + 6)[0] // 2
            for j in range(k):
                e = struct.unpack_from(">H", b, q + 14 + 2 * j)[0]; f = struct.unpack_from(">H", b, q + 16 + 2 * k + 2 * j)[0]; d = struct.unpack_from(">H", b, q + 16 + 4 * k + 2 * j)[0]; rp = q + 16 + 6 * k + 2 * j; r = struct.unpack_from(">H", b, rp)[0]
                for c in range(f, min(e, 0xFFFE) + 1):
                    g = (c + d) & 0xFFFF if not r else struct.unpack_from(">H", b, rp + r + 2 * (c - f))[0]
                    if g: s.map[c] = g if not r else (g + d) & 0xFFFF
    def wide(s, g): return struct.unpack_from(">H", s.b, s.t[b"hmtx"] + 4 * min(g, s.nh - 1))[0]
    def lines(s, g):
        """the outlines of a letter: closed lines of points"""
        l = s.t[b"loca"]; a, e = (struct.unpack_from(">II", s.b, l + 4 * g) if s.long else [2 * v for v in struct.unpack_from(">HH", s.b, l + 2 * g)])
        if a == e: return []
        q = s.t[b"glyf"] + a; n = struct.unpack_from(">h", s.b, q)[0]; q += 10
        if n < 0:
            out = []
            while True:
                fl, sub = struct.unpack_from(">HH", s.b, q); q += 4
                dx, dy = struct.unpack_from(">hh" if fl & 1 else ">bb", s.b, q); q += 4 if fl & 1 else 2; m = [1, 0, 0, 1]
                if fl & 8: m[0] = m[3] = struct.unpack_from(">h", s.b, q)[0] / 16384; q += 2
                elif fl & 64: m[0], m[3] = (v / 16384 for v in struct.unpack_from(">hh", s.b, q)); q += 4
                elif fl & 128: m = [v / 16384 for v in struct.unpack_from(">4h", s.b, q)]; q += 8
                out += [[(x * m[0] + y * m[2] + dx, x * m[1] + y * m[3] + dy) for x, y in c] for c in s.lines(sub)]
                if not fl & 32: return out
        ends = struct.unpack_from(">%dH" % n, s.b, q); q += 2 * n; q += 2 + struct.unpack_from(">H", s.b, q)[0]; N = ends[-1] + 1; F = []
        while len(F) < N:
            f = s.b[q]; q += 1; F.append(f)
            if f & 8: F += [f] * s.b[q]; q += 1
        P = []
        for short, same in ((2, 16), (4, 32)):
            v = 0; c = []
            for f in F:
                if f & short: v += s.b[q] if f & same else -s.b[q]; q += 1
                elif not f & same: v += struct.unpack_from(">h", s.b, q)[0]; q += 2
                c.append(v)
            P.append(c)
        out = []; a = 0
        for e in ends:
            c = [(P[0][i], P[1][i], F[i] & 1) for i in range(a, e + 1)]; a = e + 1; full = []
            for i, p in enumerate(c): # (between two points beside the line lies one on it)
                r = c[i - 1]
                if not p[2] and not r[2]: full.append(((p[0] + r[0]) / 2, (p[1] + r[1]) / 2, 1))
                full.append(p)
            while not full[0][2]: full.append(full.pop(0))
            l = []; i = 0; full.append(full[0])
            while i < len(full) - 1:
                if full[i + 1][2]: l.append(full[i][:2]); i += 1
                else:
                    A, B, C = full[i], full[i + 1], full[i + 2]
                    l += [((1 - t) ** 2 * A[0] + 2 * t * (1 - t) * B[0] + t * t * C[0], (1 - t) ** 2 * A[1] + 2 * t * (1 - t) * B[1] + t * t * C[1]) for t in (k / 8 for k in range(8))]; i += 2
            out.append(l)
        return out

class Cff(Font):
    """the same of an OpenType font with PostScript outlines (.otf, one font a file)"""
    def __init__(s, path):
        s.b = b = open(path, "rb").read(); assert b[:4] == b"OTTO"; t = {}
        for i in range(struct.unpack_from(">H", b, 4)[0]): g = struct.unpack_from(">4sIII", b, 12 + 16 * i); t[g[0]] = g[2]
        s.t = t; s.em = struct.unpack_from(">H", b, t[b"head"] + 18)[0]; s.nh = struct.unpack_from(">H", b, t[b"hhea"] + 34)[0]; s.map = {}; a = t[b"cmap"]
        for i in range(struct.unpack_from(">H", b, a + 2)[0]):
            pl, en, of = struct.unpack_from(">HHI", b, a + 4 + 8 * i); q = a + of
            if struct.unpack_from(">H", b, q)[0] != 4 or pl not in (0, 3): continue
            k = struct.unpack_from(">H", b, q + 6)[0] // 2
            for j in range(k):
                e, f, d = (struct.unpack_from(">H", b, q + o + 2 * j)[0] for o in (14, 16 + 2 * k, 16 + 4 * k)); rp = q + 16 + 6 * k + 2 * j; r = struct.unpack_from(">H", b, rp)[0]
                for c in range(f, min(e, 0xFFFE) + 1):
                    g = (c + d) & 0xFFFF if not r else struct.unpack_from(">H", b, rp + r + 2 * (c - f))[0]
                    if g: s.map[c] = g if not r else (g + d) & 0xFFFF
        c = t[b"CFF "]; p = c + b[c + 2]; _, p = s.index(p); top, p = s.index(p); _, p = s.index(p); s.glob, p = s.index(p); D = s.dict(top[0])
        s.chars, _ = s.index(c + D[17][0]); s.subs = []
        if 18 in D:
            size, at = D[18]; P = s.dict(b[c + at:c + at + size])
            if 19 in P: s.subs, _ = s.index(c + at + P[19][0])
    def index(s, p):
        b = s.b; n = struct.unpack_from(">H", b, p)[0]
        if not n: return [], p + 2
        z = b[p + 2]; o = [int.from_bytes(b[p + 3 + z * i:p + 3 + z * (i + 1)], "big") for i in range(n + 1)]; d = p + 2 + z * (n + 1)
        return [b[d + o[i]:d + o[i + 1]] for i in range(n)], d + o[n]
    def dict(s, q):
        out = {}; v = []; i = 0
        while i < len(q):
            c = q[i]; i += 1
            if c <= 21:
                if c == 12: c = 1200 + q[i]; i += 1
                out[c] = v; v = []
            elif c == 28: v.append(struct.unpack_from(">h", q, i)[0]); i += 2
            elif c == 29: v.append(struct.unpack_from(">i", q, i)[0]); i += 4
            elif c == 30:
                n = ""
                while True:
                    h = q[i]; i += 1; n += "".join("0123456789.EE -"[x] if x != 12 else "E-" for x in (h >> 4, h & 15) if x != 15)
                    if h & 15 == 15 or h >> 4 == 15: break
                v.append(float(n))
            elif c <= 246: v.append(c - 139)
            elif c <= 250: v.append((c - 247) * 256 + q[i] + 108); i += 1
            else: v.append(-(c - 251) * 256 - q[i] - 108); i += 1
        return out
    def lines(s, g):
        out = []; st = []; at = [0, 0]; hints = [0]; cur = []
        def move(x, y):
            nonlocal cur
            if len(cur) > 2: out.append(cur)
            at[0] += x; at[1] += y; cur = [tuple(at)]
        def line(x, y): at[0] += x; at[1] += y; cur.append(tuple(at))
        def curve(a, b_, c, d, e, f):
            A = tuple(at); B = (A[0] + a, A[1] + b_); C = (B[0] + c, B[1] + d); D = (C[0] + e, C[1] + f); at[:] = D
            for k in range(1, 9): t = k / 8; u = 1 - t; cur.append(tuple(u ** 3 * A[i] + 3 * u * u * t * B[i] + 3 * u * t * t * C[i] + t ** 3 * D[i] for i in (0, 1)))
        def run(q, deep=0):
            i = 0
            while i < len(q):
                c = q[i]; i += 1
                if c == 28: st.append(struct.unpack_from(">h", q, i)[0]); i += 2
                elif 32 <= c <= 246: st.append(c - 139)
                elif 247 <= c <= 250: st.append((c - 247) * 256 + q[i] + 108); i += 1
                elif 251 <= c <= 254: st.append(-(c - 251) * 256 - q[i] - 108); i += 1
                elif c == 255: st.append(struct.unpack_from(">i", q, i)[0] / 65536); i += 4
                elif c in (10, 29):
                    l = s.subs if c == 10 else s.glob; k = int(st.pop()) + (107 if len(l) < 1240 else 1131 if len(l) < 33900 else 32768)
                    if run(l[k], deep + 1): return True
                elif c == 11: return False
                elif c == 14: return True
                elif c in (1, 3, 18, 23): hints[0] += len(st) // 2; st.clear()
                elif c in (19, 20): hints[0] += len(st) // 2; st.clear(); i += (hints[0] + 7) // 8
                elif c == 21: move(st[-2], st[-1]); st.clear()
                elif c == 22: move(st[-1], 0); st.clear()
                elif c == 4: move(0, st[-1]); st.clear()
                else:
                    v = st[:]; st.clear()
                    if c == 5:
                        for j in range(0, len(v) - 1, 2): line(v[j], v[j + 1])
                    elif c in (6, 7):
                        for j, d in enumerate(v): line(*((d, 0) if (j & 1) == (c == 7) else (0, d)))
                    elif c == 8:
                        for j in range(0, len(v) - 5, 6): curve(*v[j:j + 6])
                    elif c == 24:
                        for j in range(0, len(v) - 7, 6): curve(*v[j:j + 6])
                        line(v[-2], v[-1])
                    elif c == 25:
                        for j in range(0, len(v) - 7, 2): line(v[j], v[j + 1])
                        curve(*v[-6:])
                    elif c == 26:
                        x = v.pop(0) if len(v) & 1 else 0
                        for j in range(0, len(v) - 3, 4): curve(x, v[j], v[j + 1], v[j + 2], 0, v[j + 3]); x = 0
                    elif c == 27:
                        y = v.pop(0) if len(v) & 1 else 0
                        for j in range(0, len(v) - 3, 4): curve(v[j], y, v[j + 1], v[j + 2], v[j + 3], 0); y = 0
                    elif c in (30, 31):
                        flat = c == 31; j = 0
                        while j + 4 <= len(v):
                            last = v[j + 4] if len(v) - j == 5 else 0
                            if flat: curve(v[j], 0, v[j + 1], v[j + 2], last, v[j + 3])
                            else: curve(0, v[j], v[j + 1], v[j + 2], v[j + 3], last)
                            flat = not flat; j += 4
                    else: raise SystemExit("an outline order this does not know: %d" % c)
            return False
        run(s.chars[g])
        if len(cur) > 2: out.append(cur)
        return out

def picture(f, ch, size, S=8):
    """left, top (from the line down), width, height, how far to the next, the points 0 to 15"""
    g = f.map[ord(ch)]; k = size / f.em; L = [[(x * k, -y * k) for x, y in l] for l in f.lines(g)]; adv = f.wide(g) * k
    if not L: return 0, 0, 0, 0, adv, []
    xs = [x for l in L for x, _ in l]; ys = [y for l in L for _, y in l]; x0 = int(min(xs) // 1); y0 = int(min(ys) // 1); w = int(-(-max(xs) // 1)) - x0; h = int(-(-max(ys) // 1)) - y0; c = [0] * (w * h)
    for row in range(h * S):
        y = y0 + (row + .5) / S; cross = []
        for l in L:
            for (ax, ay), (bx, by) in zip(l, l[1:] + l[:1]):
                if (ay <= y) != (by <= y): cross.append((ax + (y - ay) * (bx - ax) / (by - ay), 1 if by > ay else -1))
        cross.sort(); wind = 0
        for (x, d), (nx, _) in zip(cross, cross[1:]):
            wind += d
            if wind:
                for i in range(max(0, int((x - x0) * S + .5)), min(w * S, int((nx - x0) * S + .5))): c[row // S * w + i // S] += 1
    return x0, y0, w, h, adv, [min(15, int((v / (S * S)) ** .85 * 15 + .5)) for v in c]

def main():
    all_ = "".join(chr(c) for c in range(32, 127)) + "\u2019"; o = []; made = {}
    def line(f, size, x, y):
        k = (id(f), size)
        if k not in made:
            L = []; D = []; n = made[k] = "map_l%d" % len(made)
            for ch in all_:
                a, b, w, h, adv, c = picture(f, ch, size); L.append("{%d,%d,%d,%d,%d,%d}" % (len(D), a, b, w, h, round(adv * 4))); c += [0] * (len(c) & 1); D += [c[i] | c[i + 1] << 4 for i in range(0, len(c), 2)]
            assert len(D) < 65536
            o.append("static const unsigned char %s_points[%d] = {%s};" % (n, len(D), ",".join(map(str, D)))); o.append("static const MapLetter %s[%d] = {%s};" % (n, len(L), ",".join(L)))
        return "{%s, %s_points, %d, %d}" % (made[k], made[k], x, y)
    def long(f, size, t): return sum(round(picture(f, c, size)[4] * 4) for c in t) // 4
    if len(sys.argv) == 4 and not sys.argv[1].lower().endswith(".otf"):
        serif, sans, out = sys.argv[1:4]; T = Font(serif, "PT Serif Bold Italic"); W = Font(sans, "PT Sans Bold"); of = "PT Serif Bold Italic and PT Sans Bold (ParaType, LICENCES.txt)"
        names = [line(T, 23, 12, 39), line(T, 18, 12, 38), line(T, 14, 12, 37)]; two = [line(T, 14, 12, 29), line(T, 14, 12, 44)]
        world = line(W, 11, 13, 15); sora = line(W, 13, 25, 227); zoom = line(T, 14, 246, 227)
    else:
        font, out, of = sys.argv[1:4]; F = Cff(font)
        names = [line(F, 18, 12, 42), line(F, 13.5, 12, 40), line(F, 9, 12, 36)]; two = [line(F, 9, 12, 31), line(F, 9, 12, 44)]
        world = line(F, 9, 13, 16); sora = line(F, 9, 25, 228); zoom = line(F, 9, 277 - long(F, 9, "Zoom") // 2, 227)
    o = ["/* made by tools/n3ds/minimap/lettering.py from %s: letters of 4 bits a point, two to a byte */" % of,
         "typedef struct { unsigned short at; signed char left, top; unsigned char w, h, wide; } MapLetter; /* wide: to the next, in quarters of a point */",
         "typedef struct { const MapLetter *l; const unsigned char *points; short x, y; } MapLine; /* where its first letter stands */"] + o
    o.append("static const MapLine map_names[] = {%s}; /* a room's name: the largest it fits in */" % ", ".join(names))
    o.append("static const MapLine map_two[] = {%s}; /* too long for any: two lines */" % ", ".join(two))
    o.append("static const MapLine map_world = %s, map_sora = %s, map_zoom = %s;" % (world, sora, zoom))
    open(out, "w").write("\n".join(o) + "\n"); print(sum(len(l) for l in o), "bytes of text")
main()
