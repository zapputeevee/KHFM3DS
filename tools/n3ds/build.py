#!/usr/bin/env python3
"""The New 3DS build: the game's C, the shared port code and host/n3ds, with devkitARM and libctru.

    python3 -I tools/n3ds/build.py                        # everything: out/n3ds/kh1-arm (about a minute)
    python3 -I tools/n3ds/build.py --only null/present.c  # host/n3ds and the port files named, then the link (seconds)

Run it in the devkitpro/devkitarm container.

It drives tools/vita/build.py's ARM build (the compile of every game file, the override table, the overlays, the data map)
with this target's compiler, flags and folders.  As the Vita's, the program holds none of the disc's bytes: the data pieces
are zeros, filled from the player's own disc image at start (host/port/lang.c)."""
import json, os, subprocess, sys, types
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, "tools", "vita"), os.path.join(ROOT, "tools", "host")]
# (wm.x and gb.x must be in out/overlays: without them the Gummi flight runs at a picture a second.  build.py stops and says so)
DKP = os.environ.get("DEVKITPRO", "/opt/devkitpro")
CTRU = os.path.join(DKP, "libctru")
ARCH = ["-march=armv6k", "-mtune=mpcore", "-marm", "-mfpu=vfp", "-mfloat-abi=hard", "-mtp=soft"]
JOBS = os.cpu_count() or 4
SAVED = os.path.join(ROOT, "out", "n3ds", "commands.json")


def shader():
    run_ = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "n3ds", "shader.py"), os.path.join(ROOT, "out", "n3ds", "gen", "gpu_shbin.h")])
    if run_.returncode:
        sys.exit("n3ds: host/n3ds/gpu.v.pica does not assemble")


def prepared(command):
    """A game file that calls overlays is compiled from a copy with those calls rewritten (tools/vita/build.py, ovl_rewrite): the copy made again from
    the file as it is now.  (2026-12-30: without this a change to such a file never reached the program, and nothing said so.)"""
    copy = command[-1]
    if not copy.endswith(".i"): return
    out = command[command.index("-o") + 1]
    path = os.path.relpath(copy, os.path.join(ROOT, "out", "n3ds"))[:-2]
    text = open(os.path.join(ROOT, "tools", "vita", "build.py")).read()
    names_ = {"re": __import__("re"), "os": os}
    tree = __import__("ast").parse(text)
    want = [n for n in tree.body if (isinstance(n, __import__("ast").FunctionDef) and n.name.startswith("ovl_")) or
            (isinstance(n, __import__("ast").Assign) and any(getattr(x, "id", "").startswith("OVL") for x in n.targets))]
    exec(compile(__import__("ast").Module(body=want, type_ignores=[]), "ovl_rewrite", "exec"), names_)
    flags = [x for x in command[:command.index("-c")] if x != "-O2"]
    r = subprocess.run(flags + ["-E", path], cwd=ROOT, capture_output=True, text=True)
    if r.returncode: sys.exit("n3ds: %s: %s" % (path, r.stderr[-600:]))
    new = names_["ovl_rewrite"](r.stdout)[0]
    if new != open(copy).read(): open(copy, "w").write(new)


def replaced(command):
    """What tools/vita/build.py's apply_overrides does to an object after its compile, for one compiled alone: a function host/ovr replaces is made weak
    and its code named kh1c_<name> too."""
    obj = command[command.index("-o") + 1]
    tool = lambda n: os.path.join(os.path.dirname(command[0]), "arm-none-eabi-" + n)
    table = {l.split()[0] for l in open(os.path.join(ROOT, "host", "ovr", "overrides.tsv")) if l.strip() and not l.startswith("#") and l[0] not in " \t"}
    out = lambda a: subprocess.run(a, cwd=ROOT, capture_output=True, text=True, check=True).stdout
    secs = {m.group(1): m.group(2) for m in __import__("re").finditer(r"\[\s*(\d+)\]\s+(\S+)", out([tool("readelf"), "-SW", obj]))}
    args = []
    for l in out([tool("readelf"), "-sW", obj]).splitlines():
        w = l.split()
        if len(w) == 8 and w[3] == "FUNC" and w[4] == "GLOBAL" and w[6].isdigit() and w[7] in table:
            args += ["--weaken-symbol=" + w[7], "--add-symbol", "kh1c_%s=%s:0x%x,global,function" % (w[7], secs[w[6]], int(w[1], 16))]
    if args: out([tool("objcopy")] + args + [obj])


def only(names):
    """The files named and host/n3ds's, compiled and linked with the full build's own commands."""
    shader()
    saved = json.load(open(SAVED))
    for f in sorted(os.listdir(os.path.join(ROOT, "host", "n3ds"))):  # a file made since the full build: compiled and linked as timing.S / .c is
        base, ext = os.path.splitext(f)
        if ext not in (".c", ".S"): continue
        like = next(o for o, c in saved["compile"].items() if o.startswith("n3ds/timing" + ext))
        name = like.replace("timing", base)
        if name in saved["compile"]: continue
        saved["compile"][name] = [x.replace("n3ds/timing", "n3ds/" + base).replace("n3ds_timing", "n3ds_" + base) for x in saved["compile"][like]]
        old = saved["compile"][like][saved["compile"][like].index("-o") + 1]
        new = saved["compile"][name][saved["compile"][name].index("-o") + 1]
        assert new != old
        at = next(i for i, x in enumerate(saved["link"]) if x == old or x.endswith(old))
        saved["link"].insert(at, saved["link"][at].replace(old, new))
        json.dump(saved, open(SAVED, "w"))
    want = [c for o, c in saved["compile"].items() if o.startswith("n3ds/") or o in names]
    missing = [n for n in names if n not in saved["compile"]]
    if missing:
        sys.exit("n3ds: not in the last full build: " + " ".join(missing))
    for c in want: prepared(c)
    with ThreadPoolExecutor(JOBS) as ex:
        for r in ex.map(lambda c: subprocess.run(c, cwd=ROOT, capture_output=True, text=True), want):
            if r.returncode or (r.stderr and "host/n3ds" in r.stderr):
                print(r.stderr[-3000:])
            if r.returncode:
                sys.exit(1)
    for n in names:
        if n.startswith("src/"): replaced(saved["compile"][n])
    r = subprocess.run(saved["link"], cwd=ROOT, capture_output=True, text=True)
    print(r.stderr[-2000:] if r.returncode else "n3ds: %d files compiled, linked" % len(want))
    sys.exit(r.returncode)


if __name__ == "__main__" and sys.argv[1:2] == ["--only"]:
    only(sys.argv[2:])

# tools/vita/build.py is taken as it is but for one line: its own test of the target's name decides whether the data pieces are zeros
path = os.path.join(ROOT, "tools", "vita", "build.py")
text, line = open(path).read(), 'census.DISC_ZERO = DISC_ZERO and name == "vita"'
if text.count(line) != 1:
    sys.exit("n3ds: tools/vita/build.py changed: DISC_ZERO")
build = types.ModuleType("build")
build.__file__ = path
sys.modules["build"] = build
exec(compile(text.replace(line, "census.DISC_ZERO = DISC_ZERO"), path, "exec"), build.__dict__)
import census, ovlnative  # noqa: E402

T = build.TARGETS["linux-arm"]
T["out"], T["prefix"] = "out/n3ds", "arm-none-eabi-"
# the game's enums are ints, as on the EE; host/n3ds takes the SDK's own small ones
T["defines"] = [d for d in T["defines"] if d != "-mfpu=neon"] + ["-D__3DS__", "-DKH1_N3DS", "-fno-short-enums"] + ARCH
T["dirs"] = [d for d in T["dirs"] if d[0] != "vita"] + [("n3ds", ())]
T["link"] = ["-specs=3dsx.specs"] + ARCH + ["-Wl,--no-enum-size-warning", "-Wl,--no-warn-rwx-segments", "-L" + os.path.join(CTRU, "lib"),
             # plat_null.c's range of the program's own memory
             "-Wl,--defsym=__executable_start=__start__", "-Wl,--defsym=end=__end__", "-Wl,--wrap=malloc,--wrap=calloc,--wrap=abort,--wrap=pthread_create,--wrap=__system_allocateHeaps",
             "-Wl," + ",".join("--wrap=" + n for n in "linearAlloc linearMemAlign linearFree linearSpaceFree linearGetSize vramAlloc vramAllocAt vramFree vramSpaceFree".split())]
TIMED = "kh1_dma_walk func_00181b30 func_001b3870 func_0011eeb0 func_00175b70 func_001655e0 func_001636d0 func_0015ff78 kh1_pipes_frame kh1_gsq_wait kh1_n3ds_frame"
if os.environ.get("KH1_N3DS_TIMING") == "1":  # host/n3ds/timing.S
    T["defines"].append("-DKH1_N3DS_TIMING")
    T["link"].append("-Wl," + ",".join("--wrap=" + n for n in TIMED.split()))
T["libs"] = ["-lcitro3d", "-lctru", "-lm"]
build.tool_prefix = lambda name: os.path.join(DKP, "devkitARM", "bin") + os.sep

COMPAT = ["-Ihost/n3ds/include", "-include", "host/n3ds/include/n3ds_compat.h"]
UNIT = {("null", "main.c"): COMPAT + ["-Dmain=kh1_host_main"], ("port", "b3870mesh.c"): COMPAT}
shared_flags = build.armlinux_platform_flags
# the hot arithmetic, from samples of the running game (-O3 also writes out the four-lane loops)
HOT = {("port", f) for f in ("vu0r_native.c", "vu0r.c", "vu0r_fast.c", "b3870mesh.c", "libvu0.c", "vu0.c", "asm_c.c", "vu1.c", "natdraw.c", "ppp.c", "ppp_batch.c", "spu2.c", "moviedec.c")} | \
      {("ovr", f) for f in ("ik.c", "motion.c", "skel.c", "mdl.c", "draw.c", "pppstep.c", "coll.c", "clip.c")}


def platform_flags(d, f):
    if d == "n3ds" and f == "render.c":  # the glue: the game's types and flags
        return shared_flags("null", f) + ["-Ihost/null", "-Wall"]
    if d == "n3ds":
        return ["-std=gnu11", "-fshort-enums", "-Wall", "-Wextra", "-I" + os.path.join(CTRU, "include"), "-Iout/n3ds/gen"]
    return shared_flags(d, f) + UNIT.get((d, f), []) + (["-O3", "-fno-tree-vectorize"] if (d, f) in HOT else [])


build.armlinux_platform_flags = platform_flags

real_link = census.link_census


def link_census(results, cc, jobs=1):
    return real_link(results, cc, JOBS)


census.link_census = link_census

# the overlays' files (about 1,400) compiled together: the commands are kept, then all run before their symbols are read
queue, run = [], subprocess.run
shim = types.SimpleNamespace(**{k: getattr(subprocess, k) for k in dir(subprocess) if not k.startswith("__")})


def record(cmd, *a, **k):
    if isinstance(cmd, list) and "-c" in cmd:
        queue.append((cmd, k))
        return subprocess.CompletedProcess(cmd, 0, "", "")
    return run(cmd, *a, **k)


def flush():
    with ThreadPoolExecutor(JOBS) as ex:
        bad = [r for r in ex.map(lambda c: run(c[0], **c[1]), queue) if r.returncode]
    queue.clear()
    if bad:
        sys.exit("n3ds: %d overlay files do not compile, first %s:\n%s" % (len(bad), bad[0].args[-1], bad[0].stderr[-800:]))


shim.run = record
ovlnative.subprocess = shim
real_build = ovlnative.build


def overlays(cc, cflags, out, nm):
    def symbols(objs, defined):
        flush()
        return nm(objs, defined)
    r = real_build(cc, cflags, out, symbols)
    flush()
    return r


ovlnative.build = overlays

commands = {"compile": {}, "link": None}


def remember(cmd, *a, **k):
    if isinstance(cmd, list) and "-o" in cmd:
        o = cmd[cmd.index("-o") + 1]
        if "-c" in cmd:
            commands["compile"][os.path.relpath(os.path.join(ROOT, o), os.path.join(ROOT, "out", "n3ds"))[:-2]] = cmd
        elif o.endswith("kh1-arm"):
            commands["link"] = cmd
    return run(cmd, *a, **k)


if __name__ == "__main__":
    shader()
    sys.argv = ["build.py", "--linux-arm"]
    subprocess.run = remember
    program = os.path.join(ROOT, "out", "n3ds", "kh1-arm")
    if os.path.exists(program): os.remove(program)
    result = build.main()
    if commands["link"]:
        json.dump(commands, open(SAVED, "w"))
    # its last check, after the link, takes libctru's own weak functions (meant to be replaced) for faults: here only a weak name no library has is one
    if result and os.path.exists(program):
        nm = os.path.join(DKP, "devkitARM", "bin", "arm-none-eabi-nm")
        weak = lambda f: {l.split()[-1] for l in run([nm, f], capture_output=True, text=True).stdout.splitlines() if l.split()[-2:-1] in (["W"], ["V"])}
        libs = [run([commands["link"][0]] + ARCH + ["-print-file-name=" + n], capture_output=True, text=True).stdout.strip() for n in ("libc.a", "libm.a", "libgcc.a", "libsysbase.a")]
        ours = weak(program).difference(*[weak(l) for l in libs + [os.path.join(CTRU, "lib", "lib%s.a" % n) for n in ("ctru", "citro3d")] if os.path.isfile(l)])
        ours = sorted(n for n in ours if not n.startswith(("__aeabi_", "_Z", "__cxa_", "__gnu_", "_Unwind_")))
        print("n3ds: weak code no library has: " + " ".join(ours) if ours else "n3ds: the weak names above are the libraries' own: no fault")
        result = 1 if ours else 0
    sys.exit(result)
