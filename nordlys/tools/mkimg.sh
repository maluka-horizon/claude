#!/usr/bin/env bash
# Builds a raw disk image (MBR, one FAT32 EFI system partition) that boots
# with both BIOS (Limine stage 1 in the MBR) and UEFI. Suitable for dd to a
# USB stick or as a VM disk.
#   mkimg.sh <limine-dir> <limine.conf> <kernel.elf> <initrd.img> <out.img>
set -euo pipefail
LIMINE=$1 CONF=$2 KERNEL=$3 INITRD=$4 OUT=$5
TOOLS=$(cd "$(dirname "$0")" && pwd)
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
llvm-strip --strip-debug -o "$STAGE/nordlys.elf" "$KERNEL"
payload=$(( $(stat -c %s "$STAGE/nordlys.elf") + $(stat -c %s "$INITRD") + 4 * 1024 * 1024 ))
part_mb=$(( payload / 1024 / 1024 + 16 ))
[ $part_mb -lt 64 ] && part_mb=64
PART="$STAGE/part.img"
truncate -s "${part_mb}M" "$PART"
mformat -i "$PART" -F -v NORDLYS ::
mmd -i "$PART" ::/boot ::/boot/limine ::/EFI ::/EFI/BOOT
mcopy -i "$PART" "$STAGE/nordlys.elf" ::/boot/nordlys.elf
mcopy -i "$PART" "$INITRD" ::/boot/initrd.img
mcopy -i "$PART" "$CONF" "$LIMINE/limine-bios.sys" ::/boot/limine/
mcopy -i "$PART" "$LIMINE/BOOTX64.EFI" "$LIMINE/BOOTIA32.EFI" ::/EFI/BOOT/
python3 "$TOOLS/mbrimg.py" "$PART" "$OUT"
"$LIMINE/limine" bios-install "$OUT" >/dev/null 2>&1
size=$(stat -c %s "$OUT")
echo "  IMG size: $((size / 1024 / 1024)) MiB"
if [ "$size" -gt $((256 * 1024 * 1024)) ]; then
    echo "error: system image exceeds 256 MiB budget" >&2
    exit 1
fi
