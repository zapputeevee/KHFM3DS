#!/usr/bin/env python3
"""The New 3DS build again with the compiler told which paths a played game takes (GCC's profile-guided optimization).

    python3 -I tools/n3ds/profiled.py record        # out/n3ds/kh1-arm counts its own branches; closing it writes them to the SD card
    python3 -I tools/n3ds/profiled.py use FOLDER     # out/n3ds/kh1-arm compiled with those counts (FOLDER holds null/pipes.c.gcda ..)

After a full tools/n3ds/build.py, whose commands it repeats (out/n3ds/commands.json) for every file but the overlays.  In the
devkitpro/devkitarm container.  The counts hold no game data: how often each branch of the program was taken.  A file changed
since they were made is compiled without them where they no longer fit."""
import json, os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "out", "n3ds")
mode = sys.argv[1]
again = set(sys.argv[3:])  # use FOLDER null/pipes.c ..: only those and host/n3ds's compiled again, the rest as the last run left it
where = os.path.join(ROOT, "out", "n3ds-" + mode)
saved = json.load(open(os.path.join(OUT, "commands.json")))
if mode == "record":
    # (values: their recording needs storage of its own for each thread, and the counts of branches are what pays)
    extra = ["-fprofile-generate", "-fno-profile-values", "-fprofile-update=single", "-DKH1_N3DS_RECORD"]
    if os.environ.get("LINES"): extra.append("-ftest-coverage") # (the .gcno files: gcov then says how often each line ran)
else:
    counts = os.path.abspath(sys.argv[2])
    first = next(os.path.join(d, f) for d, _, fs in os.walk(counts) for f in fs if f.endswith(".gcda"))
    stamp = open(first, "rb").read(8)[4:8][::-1].decode("latin-1")  # "B61*": GCC 16.1
    gcc = subprocess.run([next(iter(saved["compile"].values()))[0], "-dumpfullversion"], capture_output=True, text=True).stdout.strip().split(".")
    want = "%s%d%s" % (chr(ord("A") + int(gcc[0]) // 10), int(gcc[0]) % 10, gcc[1])
    if stamp[:3] != want: sys.exit("n3ds: the counts in %s are of another GCC (%s, this one is %s): the program would be slower. Use the image release.sh names" % (counts, stamp, ".".join(gcc)))
    # (partial: what the recorded scenes never ran is compiled for speed as before, not for size)
    extra = ["-fprofile-partial-training", "-fprofile-correction", "-Wno-missing-profile", "-Wno-coverage-mismatch", "-fno-tree-vectorize"]
    # WHERE=1: room at every function's start for its mark (where.py), for a profile of the real console
    if os.environ.get("WHERE"): extra += ["-fpatchable-function-entry=3", "-DKH1_N3DS_MARKED"]


# files with a function host/ovr replaces: their objects were altered after the compile (tools/vita/build.py, kh1c_), and more inlining
# could keep a call from its replacement.  They stay as they are
nm = os.path.join(os.path.dirname(next(iter(saved["compile"].values()))[0]), "arm-none-eabi-nm")
names = [n for n in saved["compile"] if n.endswith(".c")]
syms = subprocess.run([nm, "-A", "--defined-only"] + [os.path.join(OUT, n + ".o") for n in names], capture_output=True, text=True).stdout
altered = {l.split(":")[0] for l in syms.splitlines() if " kh1c_" in l}


# (the files that go through a copy: made again from the file as it is now, or a change to one never reaches the program and nothing says so: build.py prepared)
_t = open(os.path.join(ROOT, "tools", "n3ds", "build.py")).read()
_b = {"__file__": os.path.join(ROOT, "tools", "n3ds", "build.py"), "__name__": "b"}
exec(compile(_t[:_t.index('if __name__ == "__main__" and sys.argv[1:2]')], "build.py", "exec"), _b)


def job(item):
    name, cmd = item
    _b["prepared"](cmd)
    cmd = list(cmd)
    o = os.path.join(where, name + ".o")
    os.makedirs(os.path.dirname(o), exist_ok=True)
    keep = mode == "use" and again and name not in again and not name.startswith("n3ds/") and os.path.exists(o)
    if not name.endswith(".c") or os.path.join(OUT, name + ".o") in altered: return None
    cmd[cmd.index("-o") + 1] = o
    more = list(extra)
    if mode == "use":
        g = os.path.join(counts, name + ".gcda")
        if not os.path.exists(g): return "%s: no counts" % name, None, None, None
        more += ["-fprofile-use=" + g]
    more.append("-ffunction-sections") # (a section each, for order.txt below)
    if keep: return name, cmd, o, subprocess.CompletedProcess(cmd, 0, "", "")
    if mode == "use" and os.environ.get("QUICK") and name in again:  # for a look only: port/vu1.c takes a minute and a half as it should be
        more = []
        cmd = ["-O1" if x in ("-O2", "-O3", "-Ofast") else x for x in cmd]
    r = subprocess.run(cmd[:1] + cmd[1:cmd.index("-c")] + more + cmd[cmd.index("-c"):], cwd=ROOT, capture_output=True, text=True)
    return name, cmd, o, r


swap, bad, without = {}, 0, 0
with ThreadPoolExecutor(os.cpu_count() or 4) as ex:
    for x in ex.map(job, saved["compile"].items()):
        if not x: continue
        name, cmd, o, r = x
        if r is None: without += 1; continue
        if r.returncode:
            bad += 1
            if bad < 4: print(name, r.stderr[-600:])
            continue
        swap[os.path.join(OUT, name + ".o")] = o
link = []
for a in saved["link"]:
    p = os.path.normpath(os.path.join(ROOT, a)) if a.endswith(".o") else a
    link.append(swap.get(p, a))
if not any("--wrap=abort" in a for a in link): link.append("-Wl,--wrap=abort") # (a link line kept from before build 39)
if not any("__system_allocateHeaps" in a for a in link): link.append("-Wl,--wrap=__system_allocateHeaps") # (the memory split at the start: main.c)
if not any("--wrap=linearAlloc" in a for a in link): link.append("-Wl," + ",".join("--wrap=" + n for n in "linearAlloc linearMemAlign linearFree linearSpaceFree linearGetSize vramAlloc vramAllocAt vramFree vramSpaceFree".split())) # (one at a time at the chip's memory: main.c)
# the often used functions side by side: the chip's small caches hold more of them
ld = open(os.path.join(os.environ.get("DEVKITPRO", "/opt/devkitpro"), "devkitARM", "arm-none-eabi", "lib", "3dsx.ld")).read()
assert ld.count("\t\t*(.text)\n") == 1
# and first of all those the samples found (order.txt, from the owner's console and the test fights: tools/n3ds/order.py), the costliest side's first.  90 % of the
# graphics side's time was in 93 KiB of functions that lay in 74 pages; the chip keeps the places of 64, the data's among them
order = os.path.join(ROOT, "tools", "n3ds", "order.txt")
names = open(order).read().split() if os.path.exists(order) and not os.environ.get("NOORDER") else []
ld = ld.replace("\t\t*(.text)\n", "".join("\t\t*(.text.hot.%s .text.%s)\n" % (n, n) for n in names) + "\t\t*(.text.hot .text.hot.*)\n\t\t*(.text)\n")
script = os.path.join(where, "3dsx.ld")
open(script, "w").write(ld)
specs = open(os.path.join(os.environ.get("DEVKITPRO", "/opt/devkitpro"), "devkitARM", "arm-none-eabi", "lib", "3dsx.specs")).read()
specs, n = re.subn(r"-T\s*\S*3dsx\.ld\S*", "-T " + script, specs)
assert n == 1, specs
open(os.path.join(where, "3dsx.specs"), "w").write(specs)
link = [("-specs=" + os.path.join(where, "3dsx.specs")) if a == "-specs=3dsx.specs" else a for a in link]
if mode == "record": link.append("-lgcov")
if os.environ.get("NANWHO"): link += ["-Wl,--wrap=" + f for f in ("atan2f", "sceVu0Normalize", "func_00121fc4", "func_00137688")] # (host/n3ds/nanwatch.h: who hands them no number)
r = subprocess.run(link, cwd=ROOT, capture_output=True, text=True)
print(r.stderr[-2500:] if r.returncode else "n3ds %s: %d files compiled, %d without counts, %d failed, %d left as they are, linked" % (mode, len(swap), without, bad, len(altered)))
if mode == "use" and os.environ.get("WHERE") and not r.returncode:
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "n3ds", "where.py"), os.path.join(OUT, "kh1-arm")], text=True)
sys.exit(r.returncode or bad > 0)
