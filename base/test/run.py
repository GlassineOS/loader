#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The base layer in QEMU: the loader of the image starts from the FAT area of the named
partition, and nothing outside that area is ever written; and, with the stand-in panel,
what reaches the panel and when (base/docs/panel.md).

run.py U-BOOT.BIN LOADER.EFI KERNEL.EFI WORKDIR   (the emulator's build, the test kernel)"""
import concurrent.futures
import hashlib
import os
import socket
import struct
import subprocess
import sys
import time
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import importlib.util  # noqa: E402

spec = importlib.util.spec_from_file_location("pack", os.path.join(sys.path[0], "pack-loader.py"))
P = importlib.util.module_from_spec(spec)
spec.loader.exec_module(P)

UBOOT, LOADER, KERNEL, WORK = sys.argv[1:]
MIB = 1 << 20
PARTS = {1: (8 * MIB, 32 * MIB), 2: (40 * MIB, 32 * MIB)}
OFFSET = 2 * MIB
DISK = 80 * MIB
os.environ["MTOOLS_SKIP_CHECK"] = "1"


def seal(lines):
    b = ("\n".join(lines) + "\n").encode()
    return b + b"check=" + hashlib.sha256(b).hexdigest().encode() + b"\n"


def fat(path, name, key_wait=None, words="", images=()):
    """A FAT16 area with one kernel set and its loader record."""
    size = PARTS[1][1] - OFFSET
    with open(path, "wb") as f:
        f.truncate(size)
    subprocess.run(["mkfs.vfat", "-F", "16", "-n", "GLASSINE", path], check=True, stdout=subprocess.DEVNULL)
    k, i, sid = open(KERNEL, "rb").read(), b"initrd " * 1000, "0123456789abcdef"
    rec = seal(["format=1", f"id={sid}", "release=test", f"kernel_sha256={hashlib.sha256(k).hexdigest()}", f"kernel_size={len(k)}",
                f"initrd_sha256={hashlib.sha256(i).hexdigest()}", f"initrd_size={len(i)}",
                f"cmdline=area={name} glassine.system=PARTUUID=474c5352-03 glassine.userdata=PARTUUID=474c5352-04 glassine.img={sid}{words}", "initramfs="])
    slot = seal(["format=1", "seq=1", f"default={sid}", f"default_rec={hashlib.sha256(rec).hexdigest()}", "previous=", "previous_rec=", "trial=",
                 "trial_rec=", "recovery=", "recovery_rec=", "request=", "unmarked=0", "started=", "started_why=", "deploys=0"]
                + ([] if key_wait is None else [f"key_wait={key_wait}"])).ljust(16384, b"\n")
    d = path + ".d"
    os.makedirs(d, exist_ok=True)
    s = f"::/glassine/sets/{sid}"
    subprocess.run(["mmd", "-i", path, "::/glassine", "::/glassine/sets", s], check=True)
    for n, b, to in (("k", k, s + "/vmlinuz"), ("i", i, s + "/initrd"), ("r", rec, s + "/set.rec"), ("a", slot, "::/glassine/loader.a"), ("b", slot, "::/glassine/loader.b")):
        with open(f"{d}/{n}", "wb") as f:
            f.write(b)
        subprocess.run(["mcopy", "-i", path, f"{d}/{n}", to], check=True)
    if images:
        subprocess.run(["mmd", "-i", path, "::/glassine/splash"], check=True)
    for n, b in images:
        with open(f"{d}/{n}", "wb") as f:
            f.write(b)
        subprocess.run(["mcopy", "-i", path, f"{d}/{n}", f"::/glassine/splash/{n}"], check=True)


# ---- the panel -----------------------------------------------------------------------

PW, PH = 1448, 1072         # as the panel scans; the loader's screen is PH x PW


def gspl(kind, w, h, payload):
    """A format 2 image (GlassineOS/boot docs/boot-partition.md), grey, uncompressed."""
    head = struct.pack("<8sHHIIIIIIHHQI", b"GLSPLASH", 2, kind, w, h, w, h, 3 if kind == 0 else 0, 0, 0, 0,
                       len(payload), zlib.crc32(payload) if payload else 0)
    return head + struct.pack("<I", zlib.crc32(head)) + bytes(8) + payload


def picture():
    """Portrait, the same nowhere when turned or mirrored: a ramp down, a block top left."""
    ui = bytearray()
    for v in range(PW):
        row = bytearray([v * 255 // (PW - 1)]) * PH
        if 100 <= v < 300:
            row[50:450] = bytes(400)
        ui += row
    return bytes(ui)


def panel_crc(ui):
    """What must reach the panel: 16 greys, portrait (u, v) at native (v, PH - 1 - u)."""
    ui = bytes(b & 0xf0 for b in ui)
    return f"{zlib.crc32(b''.join(ui[u::PH] for u in range(PH - 1, -1, -1))):08x}"


PICTURE = 0x4c000000        # CONFIG_GLASSINE_PANEL_PICTURE_AT


def left_picture(ui):
    """What the kernel's display driver must find (struct mxc_epdc_picture)."""
    ui = bytes(b & 0xf0 for b in ui)
    px = b"".join(ui[u::PH] for u in range(PH - 1, -1, -1))
    say = struct.pack("<III", 1, PW, PH)
    return b"EPDCPICT" + say + struct.pack("<I", zlib.crc32(say + px)) + bytes(40) + px


class Monitor:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.s.connect(path)
                break
            except OSError:
                time.sleep(0.05)

    def send(self, cmd):
        self.s.sendall(cmd.encode() + b"\n")
        time.sleep(0.3)


def panel_boots(name, ram, d, starts, limit=60):
    """`starts` starts of one machine: a reset keeps its RAM, where the mark is."""
    r = f"{WORK}/{name}.ram"
    with open(r, "wb") as f:
        f.write(ram)
    # an earlier start's picture, still in RAM
    stale = f"{WORK}/{name}.stale"
    with open(stale, "wb") as f:
        f.write(left_picture(bytes(PW * PH)))
    log = f"{WORK}/{name}.log"
    mon = f"{WORK}/{name}.mon"
    out, left = [], []
    with open(log, "wb") as o:
        p = subprocess.Popen(["qemu-system-arm", "-M", "virt", "-cpu", "cortex-a15", "-m", "512", "-nographic", "-net", "none",
                              # a reset the guest asks for ends the run, unless the monitor is to reset
                              *(["-no-reboot", "-no-shutdown"] if starts == 1 else []),
                              "-bios", UBOOT, "-device", f"loader,file={r},addr=0x48000000,force-raw=on",
                              "-device", f"loader,file={stale},addr={PICTURE:#x},force-raw=on",
                              "-drive", f"file={d},format=raw,if=none,id=d", "-device", "virtio-blk-device,drive=d",
                              "-monitor", f"unix:{mon},server,nowait", "-serial", "stdio"], stdin=subprocess.DEVNULL, stdout=o, stderr=o)
    m, seen = Monitor(mon), 0
    for n in range(starts):
        t = time.time()
        if n:
            m.send("system_reset")
            m.send("cont")
        while p.poll() is None and time.time() - t < limit:
            time.sleep(0.2)
            text = open(log, "rb").read().decode("latin1")
            if "STUB_POWEROFF" in text[seen:]:
                break
        t = time.time()     # the drawing's end, in ExitBootServices
        while p.poll() is None and time.time() - t < 6 and "PANEL_SIM quiesce" not in open(log, "rb").read().decode("latin1")[seen:]:
            time.sleep(0.2)
        text = open(log, "rb").read().decode("latin1")
        out.append(text[seen:])
        seen = len(text)
        dump = f"{WORK}/{name}.left{n}"
        m.send(f"pmemsave {PICTURE:#x} {64 + PW * PH} {dump}")
        for _ in range(50):
            if os.path.exists(dump) and os.path.getsize(dump) == 64 + PW * PH:
                break
            time.sleep(0.1)
        left.append(open(dump, "rb").read())
    p.kill()
    p.wait()
    return out, left


def panel_case(name):
    loader = open(LOADER, "rb").read()
    ui = picture()
    splash = ("splash.gspl", gspl(0, PH, PW, ui))
    crc = panel_crc(ui)
    images, sim, key_wait, starts = [splash], None, 0, 1
    words = " stub.exitboot"
    if name == "panel-resume":
        images = [splash, ("override.gspl", gspl(1, 0, 0, b""))]
    elif name == "panel-hang":
        sim, starts = 1, 3
    elif name == "panel-absent":
        sim = 2
    elif name == "panel-key-line":
        key_wait = None
    elif name == "panel-reset":
        words = ""                      # the machine is reset while a drawing may run
    elif name == "panel-timer":
        words = " stub.hold=500"        # no ExitBootServices: the timer ends the drawing
    words += f" stub.memory={PICTURE:x}"
    fatimg, d = f"{WORK}/{name}.fat", f"{WORK}/{name}.disk"
    fat(fatimg, "p1", key_wait, words, images)
    disk(d, {1: fatimg})
    ram = P.pack(loader, 1, OFFSET)
    if sim:
        text = ram[2048:4096].rstrip(b"\0") + f"panel_sim={sim}\n".encode()
        ram = ram[:2048] + text.ljust(2048, b"\0") + ram[4096:]
    before = outside(d, 1)
    out, left = panel_boots(name, ram, d, starts)
    bad = []

    def expect(n, yes=(), no=()):
        bad.extend(f"start {n + 1}: no {w!r}" for w in yes if w not in out[n])
        bad.extend(f"start {n + 1}: {w!r}" for w in no if w in out[n])

    frame = f"PANEL_SIM frame {PW}x{PH} crc={crc}"
    for n in range(len(out)):
        expect(n, ["START_KERNEL", "STUB_POWEROFF"], ["data abort"])
        # the start after a hang offers no graphics output, and draws nothing
        if not (name == "panel-hang" and n == 1):
            expect(n, [f"MEMORY {PICTURE:x} Some(RESERVED)"])
        drew = name not in ("panel-resume", "panel-hang", "panel-absent")
        if drew and left[n] != left_picture(ui):
            bad.append(f"start {n + 1}: not the picture for the kernel")
        if not drew and left[n][:8] != bytes(8):
            bad.append(f"start {n + 1}: a picture for the kernel that isn't shown")
    if name in ("panel-picture", "panel-timer", "panel-reset"):
        expect(0, [frame, "PANEL_SIM off", "panel: drawn"], ["abort"])
        if out[0].count("PANEL_SIM frame") != 1:
            bad.append("not one drawing")
    if name == "panel-picture":
        expect(0, ["SPLASH_DRAWN splash", "PANEL_SIM quiesce"])
    elif name == "panel-resume":
        expect(0, ["OVERRIDE_REMOVED", "SPLASH_DRAWN leave-screen"], ["PANEL_SIM"])
    elif name == "panel-hang":
        expect(0, [frame, "the drawing didn't end", "PANEL_SIM abort"], ["PANEL_SIM off"])
        expect(1, ["the last drawing didn't finish: nothing is drawn"], ["PANEL_SIM"])
        expect(2, [frame])
    elif name == "panel-absent":
        expect(0, ["nothing is drawn: no panel answers"], ["PANEL_SIM frame"])
    elif name == "panel-key-line":
        frames = [w.split()[0] for w in out[0].split(f"PANEL_SIM frame {PW}x{PH} crc=")[1:]]
        # the picture, the line over it, the picture again
        if len(frames) != 3 or frames[0] != crc or frames[1] == crc or frames[2] != crc:
            bad.append(f"frames {frames}, the picture is {crc}")
    if outside(d, 1) != before:
        bad.append("something outside the area changed")
    return name, bad


def disk(path, areas):
    with open(path, "wb") as f:
        # every byte outside the areas has a value of its own place
        for m in range(DISK // MIB):
            f.write(bytes([m + 1]) * MIB)
        m = bytearray(512)
        m[440:444] = bytes.fromhex("52534c47")
        for n, (at, size) in PARTS.items():
            e = 446 + 16 * (n - 1)
            m[e + 4] = 0x83
            m[e + 8:e + 16] = (at // 512).to_bytes(4, "little") + (size // 512).to_bytes(4, "little")
        m[510:] = b"\x55\xaa"
        f.seek(0)
        f.write(m)
        for n, a in areas.items():
            f.seek(PARTS[n][0] + OFFSET)
            f.write(open(a, "rb").read())


def outside(path, part):
    b = open(path, "rb").read()
    if part is None:
        return hashlib.sha256(b).hexdigest()
    at, size = PARTS[part]
    return hashlib.sha256(b[:at + OFFSET] + b[at + size:]).hexdigest()


def boot(name, ram, d, typed=(), until=None, limit=50):
    r = f"{WORK}/{name}.ram"
    with open(r, "wb") as f:
        f.write(ram)
    log = open(f"{WORK}/{name}.log", "wb+")
    p = subprocess.Popen(["qemu-system-arm", "-M", "virt", "-cpu", "cortex-a15", "-m", "512", "-nographic", "-no-reboot", "-net", "none", "-bios", UBOOT,
                          "-device", f"loader,file={r},addr=0x48000000,force-raw=on", "-drive", f"file={d},format=raw,if=none,id=d",
                          "-device", "virtio-blk-device,drive=d"], stdin=subprocess.PIPE, stdout=log, stderr=log)
    t, todo, text = time.time(), list(typed), ""
    while p.poll() is None and time.time() - t < limit:
        time.sleep(0.2)
        text = open(log.name, "rb").read().decode("latin1")
        if text.rstrip(" ").endswith("=>"):
            if not todo:
                break
            p.stdin.write(todo.pop(0).encode() + b"\n")
            p.stdin.flush()
            time.sleep(0.3)
        if until and until in text:
            time.sleep(1)
            break
    p.kill()
    p.wait()
    return open(log.name, "rb").read().decode("latin1")


def case(name):
    d = f"{WORK}/{name}.disk"
    loader = open(LOADER, "rb").read()
    ram, part, want, typed, until = P.pack(loader, 1, OFFSET), 1, [], (), None
    refuse = ()
    if name in ("first", "second"):
        part = {"first": 1, "second": 2}[name]
        ram, until = P.pack(loader, part, OFFSET), "GLASSINE_TEST_KERNEL_NEVER"
        want, until = [f"boot area: partition {part}", "START_KERNEL", f"area=p{part}"], None
    elif name == "damaged-loader":
        ram = ram[:-1] + bytes([ram[-1] ^ 1])
        part, want = None, ["the loader is damaged"]
    elif name == "damaged-header":
        ram = ram[:16] + bytes([ram[16] ^ 1]) + ram[17:]
        part, want = None, ["no loader in this image"]
    elif name == "no-partition":
        ram, part, want = P.pack(loader, 3, OFFSET), None, ["partition 3 not found"]
    elif name == "no-text":
        ram, part, want = ram[:2048] + bytes(2048) + ram[4096:], None, ["the image names no boot partition"]
    elif name == "guard":
        # the loader finds no record that starts anything, then writes are typed by hand
        a = (PARTS[1][0] + OFFSET) // 512
        e = (PARTS[1][0] + PARTS[1][1]) // 512
        typed = ["mw.b 50000000 aa 2000"] + [f"virtio write 50000000 {x:x} {n:x}" for x, n in ((0, 1), (a - 1, 1), (a - 1, 2), (e - 1, 2), (e, 1), (a, 1), (e - 1, 1))]
        want, refuse = ["the loader came back"], 5
    fat_of = {n: f"{WORK}/p{n}.fat" for n in PARTS}
    if name == "guard":
        fat_of = {1: f"{WORK}/empty.fat"}
    disk(d, fat_of)
    before = outside(d, part)
    out = boot(name, ram, d, typed, limit=240 if typed else 50)     # typed: it ends at the last prompt
    bad = [w for w in want if w not in out]
    if outside(d, part) != before:
        bad.append("something outside the area changed")
    if typed and not out.rstrip(" ").endswith("=>"):
        bad.append("time ran out before every line was typed")
    if refuse and out.count("write refused") != refuse:
        bad.append(f"{out.count('write refused')} writes refused, not {refuse}")
    if refuse:
        b = open(d, "rb").read()
        if b[a * 512:a * 512 + 4] != b"\xaa" * 4 or b[(e - 1) * 512:(e - 1) * 512 + 4] != b"\xaa" * 4:
            bad.append("the first or last block of the area was not written")
    return name, bad


os.makedirs(WORK, exist_ok=True)
for n in PARTS:
    fat(f"{WORK}/p{n}.fat", f"p{n}")
with open(f"{WORK}/empty.fat", "wb") as f:
    f.truncate(PARTS[1][1] - OFFSET)
subprocess.run(["mkfs.vfat", "-F", "16", f"{WORK}/empty.fat"], check=True, stdout=subprocess.DEVNULL)
CASES = ["first", "second", "damaged-loader", "damaged-header", "no-partition", "no-text", "guard"]
PANEL = ["panel-picture", "panel-timer", "panel-resume", "panel-hang", "panel-absent", "panel-key-line", "panel-reset"]
with concurrent.futures.ThreadPoolExecutor(4) as ex:
    res = list(ex.map(case, CASES)) + list(ex.map(panel_case, PANEL))
for n, bad in res:
    print(("FAIL " if bad else "ok   ") + n, "; ".join(bad))
sys.exit(any(b for _, b in res))
