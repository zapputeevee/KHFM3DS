#!/usr/bin/env python3
"""banner.py BANNER.bnr PICTURE.rgba OUT.bnr [crown | title]: the HOME Menu banner with another crown (64 x 64) or other letters (256 x 128), as
tools/n3ds/title/title.swift draws them (title.swift OUTDIR crown, title.swift OUTDIR letters).  A banner is a model (CGFX, LZ11-packed) and a sound (CWAV);
only the texture of that name is changed.  Nothing in it is taken from the game or its logo."""
import struct, sys

banner, crown, out = sys.argv[1:4]
what = sys.argv[4] if len(sys.argv) > 4 else "crown"
W, H = {"crown": (64, 64), "title": (256, 128)}[what]
b, px = open(banner, "rb").read(), open(crown, "rb").read()
assert b[:4] == b"CBMD" and len(px) == W * H * 4
at, sound = struct.unpack_from("<I", b, 8)[0], struct.unpack_from("<I", b, 0x84)[0]


def unpack(d):
    n, i, o = d[1] | d[2] << 8 | d[3] << 16, 4, bytearray()
    assert d[0] == 0x11
    while len(o) < n:
        f = d[i]; i += 1
        for k in range(7, -1, -1):
            if len(o) >= n: break
            if not f >> k & 1: o.append(d[i]); i += 1; continue
            h = d[i] >> 4
            if h == 0: l, far, i = ((d[i] & 15) << 4 | d[i + 1] >> 4) + 17, ((d[i + 1] & 15) << 8 | d[i + 2]) + 1, i + 3
            elif h == 1: l, far, i = ((d[i] & 15) << 12 | d[i + 1] << 4 | d[i + 2] >> 4) + 273, ((d[i + 2] & 15) << 8 | d[i + 3]) + 1, i + 4
            else: l, far, i = h + 1, ((d[i] & 15) << 8 | d[i + 1]) + 1, i + 2
            for _ in range(l): o.append(o[-far])
    return bytes(o)


def pack(d):
    o, i, n, at = bytearray((0x11, len(d) & 255, len(d) >> 8 & 255, len(d) >> 16)), 0, len(d), {}
    while i < n:
        flag = len(o); o.append(0)
        for k in range(7, -1, -1):
            if i >= n: break
            best = far = 0
            for j in reversed(at.get(d[i:i + 3], ())[-48:]):
                if i - j > 4096: break
                l = 3
                while l < 272 and i + l < n and d[j + l] == d[i + l]: l += 1
                if l > best: best, far = l, i - j - 1
                if best == 272: break
            if best >= 3:
                o[flag] |= 1 << k
                if best <= 16: o += bytes(((best - 1) << 4 | far >> 8, far & 255))
                else: o += bytes(((best - 17) >> 4, ((best - 17) & 15) << 4 | far >> 8, far & 255))
            else: best = 1; o.append(d[i])
            for q in range(i, i + best): at.setdefault(d[q:q + 3], []).append(q)
            i += best
    return bytes(o)


model = bytearray(unpack(b[at:sound]))
p = -1
while True:  # the texture's record: its name, its sides, where its pixels are
    p = model.index(b"TXOB", p + 1)
    name = p + 8 + struct.unpack_from("<I", model, p + 8)[0]
    if struct.unpack_from("<I", model, p - 4)[0] == 0x20000011 and model[name:name + len(what) + 1] == what.encode() + b"\0": break
assert struct.unpack_from("<2I", model, p + 0x14) == (H, W) and struct.unpack_from("<I", model, p + 0x30)[0] == 4  # RGBA4
size, far = struct.unpack_from("<2I", model, p + 0x40)
to = p + 0x44 + far
assert size == W * H * 2
for y in range(H):  # (the model has its pictures upside down)
    for x in range(W):
        r, g, c, a = (min(15, v * 15 // 255 + (v * 15 % 255 > 127)) for v in px[(y * W + x) * 4:(y * W + x) * 4 + 4])
        if a: r, g, c = (min(15, round(v / (px[(y * W + x) * 4 + 3] / 255) * 15 / 255)) for v in px[(y * W + x) * 4:(y * W + x) * 4 + 3])  # (the drawing's colours are times their alpha)
        m = sum((x >> k & 1) << 2 * k | (H - 1 - y >> k & 1) << 2 * k + 1 for k in range(3))
        struct.pack_into("<H", model, to + (((H - 1 - y >> 3) * (W // 8) + (x >> 3)) * 64 + m) * 2, r << 12 | g << 8 | c << 4 | a)
new = pack(bytes(model))
assert unpack(new) == bytes(model)
new += bytes(-len(new) % 16)
head = bytearray(b[:at])
struct.pack_into("<I", head, 0x84, at + len(new))
open(out, "wb").write(bytes(head) + new + b[sound:])
print("banner: %d bytes, was %d" % (at + len(new) + len(b) - sound, len(b)))
