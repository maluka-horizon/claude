#!/usr/bin/env python3
"""Packs a directory tree into a Nordlys initrd image (format "NLRD1").

Layout (little endian):
  header  : magic b"NLRD1\\0\\0\\0", u32 version=1, u32 count,
            u64 table_offset, u64 table_size, u64 total_size
  table   : per entry: u32 mode, u32 uid, u32 gid, u32 reserved,
            u64 mtime, u64 data_offset, u64 size, u16 path_len, u16 link_len,
            then path bytes and link bytes, padded to 8 bytes
  data    : regular file contents, each starting on a 4 KiB boundary and
            zero-padded to a full page, so the kernel can adopt the pages
            directly into its tmpfs page cache without copying.
Entries are sorted so parents precede children.
"""
import os
import stat
import struct
import sys

PAGE = 4096


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: mkinitrd.py <rootdir> <out.img>", file=sys.stderr)
        return 1
    root, out = sys.argv[1], sys.argv[2]
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", "1700000000"))
    entries = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        rel_dir = os.path.relpath(dirpath, root)
        names = sorted(dirnames + filenames)
        for name in names:
            full = os.path.join(dirpath, name)
            rel = name if rel_dir == "." else os.path.join(rel_dir, name)
            st = os.lstat(full)
            link = b""
            if stat.S_ISLNK(st.st_mode):
                link = os.readlink(full).encode()
                mode = stat.S_IFLNK | 0o777
            elif stat.S_ISDIR(st.st_mode):
                mode = stat.S_IFDIR | (st.st_mode & 0o7777)
            elif stat.S_ISREG(st.st_mode):
                mode = stat.S_IFREG | (st.st_mode & 0o7777)
            else:
                continue
            entries.append((rel.encode(), mode, full, link))
    entries.sort(key=lambda e: (e[0].count(b"/"), e[0]))

    table = bytearray()
    data_chunks = []
    # First pass: compute table size to know where data begins.
    def entry_size(path: bytes, link: bytes) -> int:
        n = 48 + len(path) + len(link)
        return (n + 7) & ~7

    table_offset = PAGE
    table_size = sum(entry_size(p, l) for p, _, _, l in entries)
    data_offset = (table_offset + table_size + PAGE - 1) // PAGE * PAGE
    cursor = data_offset
    for path, mode, full, link in entries:
        size = 0
        off = 0
        if stat.S_ISREG(mode):
            with open(full, "rb") as f:
                content = f.read()
            size = len(content)
            off = cursor
            padded = (size + PAGE - 1) // PAGE * PAGE
            data_chunks.append((off, content, padded))
            cursor += padded
        elif stat.S_ISLNK(mode):
            size = len(link)
        rec = struct.pack("<IIIIQQQHH", mode, 0, 0, 0, epoch, off, size, len(path), len(link)) + path + link
        rec += b"\0" * ((8 - len(rec) % 8) % 8)
        table += rec
    total = cursor
    header = struct.pack("<8sIIQQQ", b"NLRD1\0\0\0", 1, len(entries), table_offset, len(table), total)
    with open(out, "wb") as f:
        f.write(header)
        f.write(b"\0" * (table_offset - len(header)))
        f.write(table)
        f.write(b"\0" * (data_offset - table_offset - len(table)))
        for off, content, padded in data_chunks:
            assert f.tell() == off
            f.write(content)
            f.write(b"\0" * (padded - len(content)))
    print(f"  initrd: {len(entries)} entries, {total // 1024} KiB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
