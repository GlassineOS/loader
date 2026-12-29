#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The base layer in QEMU: the loader of the image starts from the FAT area of the named
partition, and nothing outside that area is ever written.

run.py U-BOOT.BIN LOADER.EFI KERNEL.EFI WORKDIR   (the emulator's build, the test kernel)"""
import concurrent.futures
import hashlib
import os
import subprocess
import sys
import time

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


def fat(path, name):
    """A FAT16 area with one kernel set and its loader record."""
    size = PARTS[1][1] - OFFSET
    with open(path, "wb") as f:
        f.truncate(size)
    subprocess.run(["mkfs.vfat", "-F", "16", "-n", "GLASSINE", path], check=True, stdout=subprocess.DEVNULL)
    k, i, sid = open(KERNEL, "rb").read(), b"initrd " * 1000, "0123456789abcdef"
    rec = seal(["format=1", f"id={sid}", "release=test", f"kernel_sha256={hashlib.sha256(k).hexdigest()}", f"kernel_size={len(k)}",
                f"initrd_sha256={hashlib.sha256(i).hexdigest()}", f"initrd_size={len(i)}",
                f"cmdline=area={name} glassine.system=PARTUUID=474c5352-03 glassine.userdata=PARTUUID=474c5352-04 glassine.img={sid}", "initramfs="])
    slot = seal(["format=1", "seq=1", f"default={sid}", f"default_rec={hashlib.sha256(rec).hexdigest()}", "previous=", "previous_rec=", "trial=",
                 "trial_rec=", "recovery=", "recovery_rec=", "request=", "unmarked=0", "started=", "started_why=", "deploys=0"]).ljust(16384, b"\n")
    d = path + ".d"
    os.makedirs(d, exist_ok=True)
    s = f"::/glassine/sets/{sid}"
    subprocess.run(["mmd", "-i", path, "::/glassine", "::/glassine/sets", s], check=True)
    for n, b, to in (("k", k, s + "/vmlinuz"), ("i", i, s + "/initrd"), ("r", rec, s + "/set.rec"), ("a", slot, "::/glassine/loader.a"), ("b", slot, "::/glassine/loader.b")):
        with open(f"{d}/{n}", "wb") as f:
            f.write(b)
        subprocess.run(["mcopy", "-i", path, f"{d}/{n}", to], check=True)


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
    out = boot(name, ram, d, typed)
    bad = [w for w in want if w not in out]
    if outside(d, part) != before:
        bad.append("something outside the area changed")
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
with concurrent.futures.ThreadPoolExecutor(4) as ex:
    res = list(ex.map(case, CASES))
for n, bad in res:
    print(("FAIL " if bad else "ok   ") + n, "; ".join(bad))
sys.exit(any(b for _, b in res))
