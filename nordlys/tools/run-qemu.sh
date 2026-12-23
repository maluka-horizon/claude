#!/usr/bin/env bash
# Boots a Nordlys image in QEMU with the reference configuration
# (q35, 4 vCPUs, 4 GiB RAM). Uses KVM when available.
#   run-qemu.sh [--uefi] [--iso F | --img F] [--headless] [--smp N] [--mem M]
#               [--cmdline "opts"] [--serial FILE] [-- extra qemu args]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
UEFI=0
ISO=""
IMG=""
HEADLESS=0
SMP=4
MEM=4G
CMDLINE=""
SERIAL="stdio"
EXTRA=()
while [ $# -gt 0 ]; do
    case "$1" in
        --uefi) UEFI=1 ;;
        --iso) ISO=$2; shift ;;
        --img) IMG=$2; shift ;;
        --headless) HEADLESS=1 ;;
        --smp) SMP=$2; shift ;;
        --mem) MEM=$2; shift ;;
        --cmdline) CMDLINE=$2; shift ;;
        --serial) SERIAL=$2; shift ;;
        --) shift; EXTRA=("$@"); break ;;
        *) EXTRA+=("$1") ;;
    esac
    shift
done
[ -z "$ISO$IMG" ] && ISO="$ROOT/build/nordlys.iso"

ARGS=(-machine q35 -smp "$SMP" -m "$MEM" -no-reboot -vga std)
if [ -w /dev/kvm ]; then
    ARGS+=(-accel kvm -cpu host)
else
    ARGS+=(-accel tcg,thread=multi -cpu max)
fi
if [ "$SERIAL" = stdio ]; then ARGS+=(-serial stdio); else ARGS+=(-serial "file:$SERIAL"); fi
if [ $HEADLESS = 1 ]; then ARGS+=(-display none); fi
# QEMU option syntax: a literal comma is written as ",,".
if [ -n "$CMDLINE" ]; then ARGS+=(-fw_cfg "name=opt/nordlys/cmdline,string=${CMDLINE//,/,,}"); fi
if [ $UEFI = 1 ]; then
    CODE=/usr/share/OVMF/OVMF_CODE_4M.fd
    VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd
    [ -f "$CODE" ] || { echo "OVMF not found (apt install ovmf)" >&2; exit 1; }
    VARS=$(mktemp)
    trap 'rm -f "$VARS"' EXIT
    cp "$VARS_SRC" "$VARS"
    ARGS+=(-drive "if=pflash,format=raw,unit=0,file=$CODE,readonly=on" -drive "if=pflash,format=raw,unit=1,file=$VARS")
fi
if [ -n "$ISO" ]; then
    ARGS+=(-cdrom "$ISO" -boot d)
else
    ARGS+=(-drive "file=$IMG,format=raw,if=virtio")
fi
ARGS+=(-netdev user,id=n0 -device virtio-net-pci,netdev=n0)
ARGS+=(-device isa-debug-exit,iobase=0xf4,iosize=0x04)
exec qemu-system-x86_64 "${ARGS[@]}" "${EXTRA[@]}"
