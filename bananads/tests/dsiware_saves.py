#!/usr/bin/env python3
"""DSiWare saves between the NAND and the files beside the game: none may be lost or replaced by an older one.

usage: dsiware_saves.py <bananads> <a DS ROM, e.g. stressrom/out/dsstress-L3.nds>

The ROM is made into two DSiWare titles, A and B, that don't fit into one 16 MB NAND together: starting one removes the
other. The ROM itself never writes a save, so what comes back at the quit is what the NAND held.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

SIZE = 0x4000
EXTS = {"public": ".public.sav", "private": ".private.sav"}
BIN, ROM = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
W = tempfile.mkdtemp(prefix="bananads-dsiware-")
fails = 0


def rom(name, title, private=SIZE, extra=0, mb=9):
    r = bytearray(open(ROM, "rb").read())
    r += b"\xA5" * (mb * 1024 * 1024 + extra - len(r))
    r[0x12] = 3
    struct.pack_into("<I", r, 0x210, len(r))
    struct.pack_into("<II", r, 0x230, title, 0x00030004)
    struct.pack_into("<II", r, 0x238, SIZE, private)
    open(f"{W}/{name}.nds", "wb").write(r)


def save(name, c, kind="public", when=None, size=SIZE):
    p = f"{W}/saves/{name}{EXTS[kind]}"
    open(p, "wb").write(c.encode() * size)
    if when:
        os.utime(p, (when, when))


def got(name, kind="public"):
    """the save's letter; '-' none; '?' not one letter throughout"""
    try:
        b = open(name if name.startswith("/") else f"{W}/saves/{name}{EXTS[kind]}", "rb").read()
    except FileNotFoundError:
        return "-"
    return chr(b[0]) if len(b) == SIZE and b == b[:1] * SIZE else "?"


def run(name, *more):
    env = dict(os.environ, BANANADS_DATA=f"{W}/data")
    args = ["headless.frames=5", "console=dsi", "dsi.nand_mb=16", "save.dir=saves", "wifi.dns=off", "resume.on_start=off"]
    cmd = [BIN, "--frontend", "headless"] + [x for a in [*args, *more] for x in ("--set", a)] + [f"{name}.nds"]
    r = subprocess.run(cmd, cwd=W, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    log = r.stdout.decode(errors="replace")
    if r.returncode:
        check(f"{name} runs", r.returncode, 0)
        print(log[-2000:])
    return log


def check(what, have, want):
    global fails
    ok = have == want
    fails += not ok
    print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {have!r}, not {want!r}"))


def mark(title, kind="public"):
    return f"{NAND}.saves/00030004-{title:08x}{EXTS[kind]}"


def fnv(b):
    h = 0xCBF29CE484222325
    for c in b:
        h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}-{len(b):x}"


def clean(data=True):
    shutil.rmtree(f"{W}/saves", ignore_errors=True)
    os.makedirs(f"{W}/saves")
    if data:
        shutil.rmtree(f"{W}/data", ignore_errors=True)


A, B = 0x4B414141, 0x4B424242
OLD = 1577836800  # 2020: a handheld whose clock was never set
NAND = f"{W}/data/dsi/nand-bananads.bin"
REMOVED = f"{W}/data/dsi/removed"

rom("A", A)
rom("B", B)
shutil.copy(f"{W}/A.nds", f"{W}/A2.nds")

clean()
save("A", "X", when=OLD)
save("A", "Y", "private", when=OLD)
run("A")
check("a new NAND takes the saves in", got("A") + got("A", "private"), "XY")

run("A")
check("nothing changed: nothing replaced or set aside", (got("A"), sorted(os.listdir(f"{W}/saves"))),
      ("X", sorted(["A.public.sav", "A.private.sav", "A.public.sav.bak", "A.private.sav.bak"])))

save("A", "S", when=OLD)
run("B")
check("a removed title's saves are kept", sorted(os.listdir(REMOVED)), [f"{A:08x}.private.sav", f"{A:08x}.public.sav"])
run("A")
check("a save replaced before the other title was played goes in, however old its time", got("A") + got("A", "private"), "SY")
check("an exported save has no older copy left to come back", got(f"{REMOVED}/{A:08x}.public.sav"), "-")

save("A", "R", when=OLD)
run("A")
check("a save replaced with an old time goes in", got("A"), "R")

save("A", "N", when=time.time() + 5)
save("A", "M", "private", when=time.time() + 5)
run("A")
check("both saves replaced: both go in", got("A") + got("A", "private"), "NM")

# the game was killed after it saved: the NAND has N, and the file outside is the one the mark knows
save("A", "O", when=time.time() + 100)
open(mark(A), "w").write(f"ok\n{fnv(b'O' * SIZE)}\n{W}/saves/A.public.sav\n")
run("A")
check("a save the last quit didn't export stays, whatever the clock says", got("A"), "N")

save("A", "O", when=time.time() + 100)
open(mark(A), "w").write(f"ok\n{fnv(b'O' * SIZE)}\n{W}/saves/A.public.sav\n")
run("B")
run("A")
check("the same when its title was removed meanwhile", got("A"), "N")

# killed after it saved, and the file outside replaced as well
save("A", "U")
open(mark(A), "w").write(f"ok\n{fnv(b'O' * SIZE)}\n{W}/saves/A.public.sav\n")
run("A")
check("both changed: the user's file goes in, the NAND's is set aside", got("A") + got(f"{W}/saves/A.public.sav.nand"), "UN")

os.remove(mark(A))
save("A", "V", when=OLD)
run("A")
check("nothing known (0.6.0's NAND): an older file is set aside", got("A") + got(f"{W}/saves/A.public.sav.older"), "UV")

os.remove(mark(A))
save("A", "W", when=time.time() + 5)
run("A")
check("nothing known: a newer file goes in, the NAND's is set aside", got("A") + got(f"{W}/saves/A.public.sav.nand.1"), "WU")

os.remove(f"{W}/saves/A.public.sav")
run("A")
check("the file outside deleted: the NAND's save comes back", got("A"), "W")

run("A2")
check("the same title under another file name has the same save", got("A2"), "W")

# the first start was cut short between the install and the import: the NAND's save is blank and newer
clean()
run("A")
save("A", "X", when=OLD)
open(mark(A), "w").write("pending\n\n\n")
run("A")
check("an import that was cut short is done at the next start", got("A"), "X")

save("A", "Q", size=0x100)
log = run("A")
check("a file of another length isn't taken, and is kept", (got("A"), os.path.getsize(f"{W}/saves/A.public.sav.rejected")), ("X", 0x100))

with open(NAND, "r+b") as f:  # 0.6.0's NAND once it had filled up
    f.seek(-0x40, 2)
    f.write(b"\xA5" * 0x40)
log = run("A")
check("a NAND whose footer was overwritten is read", (got("A"), "saves aren't available" in log or "isn't a DSi NAND" in log), ("X", False))

# the card is full (or read-only): the game starts without the NAND, and nothing is replaced
save("A", "Z")
shutil.rmtree(f"{NAND}.saves")
open(f"{NAND}.saves", "w").close()
log = run("A")
check("the marks can't be written: the saves are left alone", (got("A"), "runs without its saves" in log), ("Z", True))
os.remove(f"{NAND}.saves")
save("A", "Z", when=time.time() + 5)
run("A")
check("and the next start goes on from there", got("A"), "Z")

# the user adds a dsi_nand.bin that has the title and a save of its own (here BananaDS's NAND, which has its footer)
clean()
save("A", "Y")
run("A")
shutil.copy(NAND, f"{W}/user.bin")
clean()
save("A", "X")
run("A")
run("B")  # (A's X goes to removed/)
os.remove(f"{W}/saves/A.public.sav")
run("A", f"dsi.nand={W}/user.bin")
check("a user's NAND: its own save isn't lost", got("A") + got(f"{W}/saves/A.public.sav.nand"), "XY")

# one kind of save only, and another dump (length) of the title: installed again, with what the last quit didn't export
rom("A", A, private=0)
rom("A3", A, private=0, extra=0x1000)
clean()
save("A", "Y")
run("A")
save("A", "X", when=OLD)
os.remove(mark(A))  # (the NAND has Y, the file beside the game is older)
run("A3")
check("another dump of a title without a private save keeps its save", got("A3"), "Y")

# a title that can't fit
rom("C", 0x4B434343, mb=20)
clean()
save("C", "X")
log = run("C")
check("no room for the title: said, and its save left alone", (got("C"), "runs without its saves" in log), ("X", True))

shutil.rmtree(W) if not fails else print("left in", W)
sys.exit(1 if fails else 0)
