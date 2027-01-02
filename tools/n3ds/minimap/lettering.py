#!/usr/bin/env python3
"""python3 -I tools/n3ds/minimap/lettering.py PTSerif.ttc PTSans.ttc OUT.h

The letters of the lower screen's headers as pictures of four bits a point (host/n3ds/maptext.h): PT Serif Bold Italic for a room's name, PT Sans Bold for its
world's.  Both are ParaType's, free to use, change and pass on (LICENCES.txt).  The outlines are filled here, 8 x 8 to a point."""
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
    serif, sans, out = sys.argv[1:4]; T = Font(serif, "PT Serif Bold Italic"); W = Font(sans, "PT Sans Bold"); all_ = "".join(chr(c) for c in range(32, 127)) + "\u2019"
    o = ["/* made by tools/n3ds/minimap/lettering.py from PT Serif Bold Italic and PT Sans Bold (ParaType, LICENCES.txt): letters of 4 bits a point, two to a byte */",
         "typedef struct { unsigned short at; signed char left, top; unsigned char w, h, wide; } MapLetter; /* wide: to the next, in quarters of a point */"]
    for name, f, size in (("big", T, 23), ("mid", T, 18), ("low", T, 14), ("world", W, 11), ("word", W, 13)):
        L = []; D = []
        for ch in all_:
            x, y, w, h, adv, c = picture(f, ch, size); L.append("{%d,%d,%d,%d,%d,%d}" % (len(D), x, y, w, h, round(adv * 4))); c += [0] * (len(c) & 1); D += [c[i] | c[i + 1] << 4 for i in range(0, len(c), 2)]
        o.append("static const unsigned char map_%s_points[%d] = {%s};" % (name, len(D), ",".join(map(str, D)))); o.append("static const MapLetter map_%s[%d] = {%s};" % (name, len(L), ",".join(L)))
    open(out, "w").write("\n".join(o) + "\n"); print(sum(len(l) for l in o), "bytes of text")
main()
