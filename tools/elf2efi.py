#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes a 32-bit ARM EFI application of a static PIE ELF linked with efi/armv7.ld.

  elf2efi.py IN.elf OUT.efi

Rust has no 32-bit ARM UEFI target and LLVM can't build one as a PE (its Windows ARM
library calls are gone), so the programs are linked as ELF and converted here. Every
absolute address in such a file is an R_ARM_RELATIVE relocation, which becomes a PE
base relocation that the firmware applies. Anything else is an error. The output
depends on the input's bytes only.
"""
import struct
import sys

PAGE, FILE_ALIGN = 0x1000, 0x200
EM_ARM, ET_DYN, PT_LOAD, SHT_RELA, SHT_REL = 40, 3, 1, 4, 9
R_ARM_NONE, R_ARM_RELATIVE = 0, 23
# IMAGE_FILE_MACHINE_ARMTHUMB_MIXED, as Linux's own 32-bit ARM EFI stub says.
MACHINE = 0x01C2
HIGHLOW = 3


def align(n, a):
    return (n + a - 1) // a * a


def read_elf(b):
    """(entry, [(vaddr, bytes, memory size, flags)], [relocated addresses])."""
    if b[:6] != b"\x7fELF\x01\x01":
        raise SystemExit("not a 32-bit little-endian ELF")
    kind, machine = struct.unpack_from("<HH", b, 16)
    entry, phoff, shoff = struct.unpack_from("<III", b, 24)
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", b, 42)
    if (kind, machine) != (ET_DYN, EM_ARM):
        raise SystemExit("not an ARM PIE")
    loads = []
    for i in range(phnum):
        t, off, vaddr, _, filesz, memsz, flags, _ = struct.unpack_from("<8I", b, phoff + i * phentsize)
        if t == PT_LOAD and memsz:
            loads.append((vaddr, b[off:off + filesz], memsz, flags))
    relocs = []
    for i in range(shnum):
        _, t, _, _, off, size = struct.unpack_from("<6I", b, shoff + i * shentsize)
        if t == SHT_RELA:
            raise SystemExit("a RELA section: not expected on ARM")
        if t != SHT_REL:
            continue
        for at, info in struct.iter_unpack("<II", b[off:off + size]):
            if info & 0xFF == R_ARM_RELATIVE:
                relocs.append(at)
            elif info & 0xFF != R_ARM_NONE:
                raise SystemExit(f"relocation type {info & 0xFF} at {at:#x}: only R_ARM_RELATIVE")
    return entry, loads, sorted(relocs)


def base_relocations(addrs):
    out = b""
    for page in sorted({a & ~(PAGE - 1) for a in addrs}):
        entries = [(HIGHLOW << 12) | (a - page) for a in addrs if a & ~(PAGE - 1) == page]
        if len(entries) % 2:
            entries.append(0)
        out += struct.pack(f"<II{len(entries)}H", page, 8 + 2 * len(entries), *entries)
    # A table with no entry is still a table: firmware then knows the image may move.
    return out or struct.pack("<II", 0, 8)


def pe(entry, loads, relocs):
    # name, address, content, size in memory, characteristics
    kinds = {5: (b".text", 0x60000020), 4: (b".rdata", 0x40000040), 6: (b".data", 0xC0000040)}
    sections = []
    for vaddr, data, memsz, flags in loads:
        if vaddr % PAGE or vaddr < PAGE or flags not in kinds:
            raise SystemExit(f"segment at {vaddr:#x} flags {flags}: not linked with efi/armv7.ld")
        name, chars = kinds[flags]
        sections.append((name, vaddr, data, memsz, chars))
    sections.sort(key=lambda s: s[1])
    reloc_at = align(sections[-1][1] + sections[-1][3], PAGE)
    table = base_relocations(relocs)
    sections.append((b".reloc", reloc_at, table, len(table), 0x42000040))

    headers = align(0x40 + 24 + 224 + 40 * len(sections), FILE_ALIGN)
    body, heads, at = b"", b"", headers
    sizes = {}
    for name, vaddr, data, memsz, chars in sections:
        raw = data + bytes(align(len(data), FILE_ALIGN) - len(data))
        heads += struct.pack("<8sIIIIIIHHI", name, memsz, vaddr, len(raw), at if raw else 0, 0, 0, 0, 0, chars)
        body += raw
        at += len(raw)
        sizes[name] = len(raw)

    dos = bytearray(0x40)
    dos[:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x40)
    # COFF: no timestamp, so the same input gives the same file.
    coff = struct.pack("<4sHHIIIHH", b"PE\0\0", MACHINE, len(sections), 0, 0, 0, 224, 0x0102)
    opt = struct.pack("<HBBIIIIII", 0x10B, 0, 0, sizes.get(b".text", 0),
                      sum(v for k, v in sizes.items() if k != b".text"), 0, entry, PAGE, 0)
    opt += struct.pack("<IIIHHHHHHIIIIHHIIIIII", 0, PAGE, FILE_ALIGN, 0, 0, 0, 0, 0, 0, 0,
                       align(reloc_at + len(table), PAGE), headers, 0, 10, 0x0140, 0x10000, 0x10000, 0x10000, 0, 0, 16)
    dirs = [(0, 0)] * 16
    dirs[5] = (reloc_at, len(table))
    opt += b"".join(struct.pack("<II", *d) for d in dirs)
    assert len(opt) == 224
    head = bytes(dos) + coff + opt + heads
    return head + bytes(headers - len(head)) + body


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as f:
        image = pe(*read_elf(f.read()))
    with open(sys.argv[2], "wb") as f:
        f.write(image)


if __name__ == "__main__":
    main()
