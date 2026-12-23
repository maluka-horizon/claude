#!/usr/bin/env python3
"""Converts a statically linked i386 ELF program into a Linux/i386 a.out file.

    mkaout.py {qmagic|zmagic|nmagic|omagic} input.elf output

The ELF must have been linked with tests/guest/aout/aout.ld: .text (with
read-only data) from 0x1020 for QMAGIC or 0 otherwise, .data on the next page
boundary and .bss after it. The result has the layout Linux' binfmt_aout
loads:

    QMAGIC 0314  header is the first 32 bytes of the text, text at 0x1000
    ZMAGIC 0413  1024-byte header block, text at 0
    NMAGIC 0410  32-byte header, text at 0, data on the next 1 KiB segment
    OMAGIC 0407  32-byte header, text and data contiguous from 0

Only the program bits are kept (no symbols, no relocations).
"""
import struct
import sys

MAGIC = {"qmagic": 0o314, "zmagic": 0o413, "nmagic": 0o410, "omagic": 0o407}
M_386 = 100
PAGE = 4096


def align(v, a):
    return (v + a - 1) // a * a


def sections(elf):
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        sys.exit("mkaout: not a little-endian ELF32 file")
    (e_type, e_machine, _, e_entry, _, e_shoff, _, _, _, _, e_shentsize, e_shnum,
     e_shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", elf, 16)
    if e_machine != 3:
        sys.exit("mkaout: not an i386 ELF file")
    hdrs = [struct.unpack_from("<IIIIIIIIII", elf, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    strtab = hdrs[e_shstrndx]
    out = {}
    for h in hdrs:
        name_off = strtab[4] + h[0]
        name = elf[name_off:elf.index(b"\0", name_off)].decode()
        out[name] = {"type": h[1], "addr": h[3], "offset": h[4], "size": h[5]}
    return e_entry, out


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in MAGIC:
        sys.exit(__doc__)
    kind, src, dst = sys.argv[1:]
    elf = open(src, "rb").read()
    entry, sec = sections(elf)
    text, data, bss = sec[".text"], sec.get(".data"), sec.get(".bss")
    base = 0x1020 if kind == "qmagic" else 0
    if text["addr"] != base:
        sys.exit(f"mkaout: .text must start at {base:#x} for {kind} (link with aout.ld)")
    text_bytes = elf[text["offset"]:text["offset"] + text["size"]]
    data_addr = data["addr"] if data else align(base + len(text_bytes), PAGE)
    data_bytes = elf[data["offset"]:data["offset"] + data["size"]] if data else b""
    bss_addr = bss["addr"] if bss else data_addr + len(data_bytes)
    bss_size = bss["size"] if bss else 0
    # Fill the gap between .data and .bss with zeros so that the a.out data
    # segment ends exactly where .bss starts.
    data_bytes += b"\0" * (bss_addr - data_addr - len(data_bytes))

    if kind == "qmagic":
        text_seg = b"\0" * 32 + text_bytes  # the header is overwritten below
        a_text = data_addr - 0x1000
    else:
        text_seg = text_bytes
        a_text = data_addr
    if len(text_seg) > a_text:
        sys.exit("mkaout: text overlaps data")
    text_seg += b"\0" * (a_text - len(text_seg))
    header = struct.pack("<IIIIIIII", MAGIC[kind] | (M_386 << 16), a_text, len(data_bytes), bss_size, 0, entry, 0, 0)
    if kind == "qmagic":
        image = header + text_seg[32:] + data_bytes
    elif kind == "zmagic":
        image = header + b"\0" * (1024 - 32) + text_seg + data_bytes
    else:
        image = header + text_seg + data_bytes
    with open(dst, "wb") as f:
        f.write(image)


if __name__ == "__main__":
    main()
