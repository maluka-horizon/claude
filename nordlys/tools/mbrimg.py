#!/usr/bin/env python3
"""Wraps a FAT32 partition image into an MBR-partitioned disk image.

The single partition starts at 1 MiB, has type 0xEF (EFI system partition)
and is marked active so both UEFI firmware and the Limine BIOS stage find it.
"""
import struct
import sys


def main() -> int:
    part_path, out_path = sys.argv[1], sys.argv[2]
    with open(part_path, "rb") as f:
        part = f.read()
    start_lba = 2048
    sectors = (len(part) + 511) // 512
    mbr = bytearray(512)
    struct.pack_into("<I", mbr, 440, 0x4E4C5953)  # disk signature "NLYS"
    entry = struct.pack(
        "<B3sB3sII",
        0x80,                 # active
        b"\xfe\xff\xff",      # CHS start (LBA mode)
        0xEF,                 # EFI system partition
        b"\xfe\xff\xff",      # CHS end
        start_lba,
        sectors,
    )
    mbr[446:446 + 16] = entry
    mbr[510] = 0x55
    mbr[511] = 0xAA
    with open(out_path, "wb") as f:
        f.write(mbr)
        f.write(b"\0" * (start_lba * 512 - 512))
        f.write(part)
        pad = sectors * 512 - len(part)
        if pad:
            f.write(b"\0" * pad)
        # 1 MiB tail so the image size is a whole number of MiB.
        f.write(b"\0" * (1024 * 1024))
    return 0


if __name__ == "__main__":
    sys.exit(main())
