#!/usr/bin/env bash
# Assembles the root filesystem tree that is packed into the initrd.
#   mksysroot.sh <nordlys-root> <build-dir> <sysroot-out>
set -euo pipefail
ROOT=$1 BUILD=$2 OUT=$3
rm -rf "$OUT"
mkdir -p "$OUT"
# Static skeleton (configuration files, scripts, desktop assets).
cp -a "$ROOT/rootfs/." "$OUT/"
mkdir -p "$OUT"/{bin,sbin,usr/bin,usr/lib,usr/lib64,etc,tmp,dev,proc,sys,root,home/bruker,var/log,run,mnt}
# Merged /usr for libraries, as on current Linux distributions: the program
# interpreters /lib64/ld-linux-x86-64.so.2 and /lib/ld-linux.so.2 resolve
# into /usr.
ln -sfn usr/lib "$OUT/lib"
ln -sfn usr/lib64 "$OUT/lib64"
# Native userland binaries.
if [ -d "$BUILD/user/out" ]; then
    cp -a "$BUILD/user/out/." "$OUT/"
fi
# Third-party binaries and libraries staged by tools/fetch-thirdparty.sh.
if [ -d "$ROOT/deps/thirdparty/rootfs" ]; then
    cp -a "$ROOT/deps/thirdparty/rootfs/." "$OUT/"
fi
# Test programs built from tests/guest.
if [ -d "$BUILD/tests/out" ]; then
    mkdir -p "$OUT/system/tests"
    cp -a "$BUILD/tests/out/." "$OUT/system/tests/"
fi
date -u +"%Y-%m-%dT%H:%M:%SZ" -d "@${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct 2>/dev/null || echo 1700000000)}" > "$OUT/etc/build-date"
git -C "$ROOT" rev-parse --short=12 HEAD > "$OUT/etc/build-id" 2>/dev/null || echo local > "$OUT/etc/build-id"
