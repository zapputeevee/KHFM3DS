#!/usr/bin/env python3
"""python3 -I tools/n3ds/minimap/names.py AREAS.json SCRIPTS.json OUT.h

The rooms' names for the lower screen (host/n3ds/roomnames.h), each by its floor's own number (how many pieces and corners, a hash of the first and last), and
of each world the scripts that send the player to another place: their doors are the red bars.  SCRIPTS.json: make.py's door_scripts of every world's file."""
import json, sys
areas, scripts, out = sys.argv[1:4]; A = json.load(open(areas)); S = json.load(open(scripts)); W = []; P = []; R = {}
for a in A:
    p = a["tag"][:2]
    if a["world"] not in W: W.append(a["world"])
    if p not in P: P.append(p)
    R.setdefault(a["key"][:18], (W.index(a["world"]), P.index(p), a["area"].replace("\u2019", "\x7f"), a["tag"] in ("di00_01", "di00_03", "dh00_03")))
o = ["/* made by tools/n3ds/minimap/names.py: names and numbers, nothing of the game's own data.  7F is the apostrophe */",
     "static const char *const room_worlds[] = {%s};" % ", ".join('"%s"' % w.upper() for w in W),
     "static const unsigned int room_doors[][4] = { /* by the world's file: bit n, its script n leads to another place */ %s };" % ", ".join("{%s}" % ", ".join("0x%08xu" % sum(1 << (n & 31) for n in S.get(p, []) if n >> 5 == k and n < 128) for k in range(4)) for p in P),
     "typedef struct { unsigned short pieces, corners; unsigned int hash; unsigned char world, file, sea; const char *name; } RoomName;",
     "static const RoomName room_names[] = {"] + ['    {0x%s, 0x%s, 0x%su, %d, %d, %d, "%s"},' % (k[:4], k[5:9], k[10:18], w, p, sea, n.replace("\x7f", "\\x7f\" \"")) for k, (w, p, n, sea) in sorted(R.items())] + ["};"]
open(out, "w").write("\n".join(o) + "\n"); print(len(R), "rooms,", len(W), "worlds; the highest script", max(max(v or [0]) for v in S.values()))
