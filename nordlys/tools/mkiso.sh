#!/usr/bin/env bash
# Builds a hybrid BIOS/UEFI bootable ISO with Limine.
#   mkiso.sh <limine-dir> <limine.conf> <kernel.elf> <initrd.img> <out.iso>
set -euo pipefail
LIMINE=$1 CONF=$2 KERNEL=$3 INITRD=$4 OUT=$5
for f in "$LIMINE/limine-bios.sys" "$LIMINE/limine-bios-cd.bin" "$LIMINE/limine-uefi-cd.bin" "$LIMINE/BOOTX64.EFI"; do
    [ -f "$f" ] || { echo "missing $f (run 'make deps')" >&2; exit 1; }
done
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/boot/limine" "$STAGE/EFI/BOOT"
llvm-strip --strip-debug -o "$STAGE/boot/nordlys.elf" "$KERNEL"
cp "$INITRD" "$STAGE/boot/initrd.img"
cp "$CONF" "$LIMINE/limine-bios.sys" "$LIMINE/limine-bios-cd.bin" "$LIMINE/limine-uefi-cd.bin" "$STAGE/boot/limine/"
cp "$LIMINE/BOOTX64.EFI" "$LIMINE/BOOTIA32.EFI" "$STAGE/EFI/BOOT/"
# Reproducible timestamps.
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -C "$(dirname "$0")" log -1 --format=%ct 2>/dev/null || echo 1700000000)}
find "$STAGE" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +
xorriso -as mkisofs -R -r -J -V NORDLYS \
    -b boot/limine/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table \
    -hfsplus -apm-block-size 2048 \
    --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image \
    --protective-msdos-label "$STAGE" -o "$OUT" >/dev/null 2>&1 || {
    echo "xorriso failed" >&2
    exit 1
}
"$LIMINE/limine" bios-install "$OUT" >/dev/null 2>&1
size=$(stat -c %s "$OUT")
echo "  ISO size: $((size / 1024)) KiB"
if [ "$size" -gt $((256 * 1024 * 1024)) ]; then
    echo "error: system image exceeds 256 MiB budget" >&2
    exit 1
fi
