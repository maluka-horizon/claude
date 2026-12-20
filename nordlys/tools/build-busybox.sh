#!/usr/bin/env bash
# Builds BusyBox with the native Nordlys toolchain.
#   build-busybox.sh <tarball> <work-dir> <cc-wrapper> <config-fragment> <out-binary>
set -euo pipefail
TARBALL=$(realpath "$1")
WORK=$(realpath -m "$2")
NCC=$(realpath "$3")
FRAG=$(realpath "$4")
OUT=$(realpath -m "$5")
rm -rf "$WORK"
mkdir -p "$WORK" "$(dirname "$OUT")"
tar -xjf "$TARBALL" -C "$WORK" --strip-components=1
cd "$WORK"
# Independent of the calling make's jobserver: busybox uses its own -j.
unset MAKEFLAGS MFLAGS MAKELEVEL
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1700000000} KCONFIG_NOTIMESTAMP=1
make -s HOSTCC=gcc defconfig >/dev/null
while IFS= read -r line; do
    case "$line" in
        "# CONFIG_"*) key=${line#\# }; key=${key%% *} ;;
        CONFIG_*) key=${line%%=*} ;;
        *) continue ;;
    esac
    sed -i "/^$key=/d; /^# $key is not set/d" .config
    echo "$line" >>.config
done <"$FRAG"
# 'yes' dies of SIGPIPE once oldconfig is done; that is expected.
(set +o pipefail; yes "" | make -s HOSTCC=gcc oldconfig >/dev/null 2>&1)
make -s -j"$(nproc)" HOSTCC=gcc CC="$NCC" SKIP_STRIP=y \
    EXTRA_CFLAGS="-ffile-prefix-map=$WORK=busybox -Wno-unused-command-line-argument" busybox >build.log 2>&1 || {
    grep -E "error|Error" build.log | head -40 >&2
    exit 1
}
cp busybox "$OUT"
echo "busybox -> $OUT"
