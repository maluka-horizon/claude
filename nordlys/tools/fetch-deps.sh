#!/usr/bin/env bash
# Downloads pinned third-party build dependencies into deps/ and verifies
# them (git commit hashes / SHA-256). Safe to re-run; cached files are reused.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEPS=${DEPS:-$ROOT/deps}
CACHE="$DEPS/cache"
UBUNTU=${UBUNTU_MIRROR:-http://archive.ubuntu.com/ubuntu}
mkdir -p "$CACHE"

log() { echo "[fetch-deps] $*"; }

# fetch URL SHA256 OUTFILE
fetch() {
    local url=$1 sha=$2 out=$3
    if [ -f "$out" ] && echo "$sha  $out" | sha256sum -c --quiet - >/dev/null 2>&1; then
        return 0
    fi
    log "downloading $url"
    local tries=0
    until curl -fsSL -o "$out.tmp" "$url"; do
        tries=$((tries + 1))
        if [ $tries -ge 4 ]; then echo "download failed: $url" >&2; exit 1; fi
        sleep $((tries * 2))
    done
    if ! echo "$sha  $out.tmp" | sha256sum -c --quiet - >/dev/null 2>&1; then
        echo "checksum mismatch for $url (got $(sha256sum "$out.tmp" | cut -d' ' -f1))" >&2
        rm -f "$out.tmp"
        exit 1
    fi
    mv "$out.tmp" "$out"
}

# deb_extract DEB DESTDIR
deb_extract() {
    rm -rf "$2"
    mkdir -p "$2"
    if command -v dpkg-deb >/dev/null; then
        dpkg-deb -x "$1" "$2"
    else
        (cd "$2" && ar x "$1" && tar xf data.tar.* && rm -f data.tar.* control.tar.* debian-binary)
    fi
}

# --- Limine boot loader (BSD-2-Clause) -------------------------------------
LIMINE_TAG=v11.4.1-binary
LIMINE_COMMIT=5be26a73d7b7b4d4477d18be94e1d16e615adf56
if [ ! -d "$DEPS/limine/.git" ] || [ "$(git -C "$DEPS/limine" rev-parse HEAD)" != "$LIMINE_COMMIT" ]; then
    log "cloning Limine $LIMINE_TAG"
    rm -rf "$DEPS/limine"
    git clone -q --depth 1 --branch "$LIMINE_TAG" https://github.com/limine-bootloader/limine "$DEPS/limine"
    got=$(git -C "$DEPS/limine" rev-parse HEAD)
    if [ "$got" != "$LIMINE_COMMIT" ]; then echo "Limine commit mismatch: $got" >&2; exit 1; fi
fi
make -s -C "$DEPS/limine" CC="${HOSTCC:-cc}"

# --- Fonts (SIL Open Font License) ------------------------------------------
fetch "$UBUNTU/pool/universe/f/fonts-jetbrains-mono/fonts-jetbrains-mono_2.304+ds-4_all.deb" \
    eb83c67770850473155d8ab7e1789f174a74a1ea3d477deb10be5504ba2a7770 "$CACHE/fonts-jetbrains-mono.deb"
fetch "$UBUNTU/pool/universe/f/fonts-inter/fonts-inter_4.0+ds-1_all.deb" \
    d1ca9cc3e26c347bd31977d4693bf6c371ee6b81a711e092923c8160c02e88ce "$CACHE/fonts-inter.deb"
if [ ! -f "$DEPS/fonts/.done" ]; then
    deb_extract "$CACHE/fonts-jetbrains-mono.deb" "$CACHE/x-jbmono"
    deb_extract "$CACHE/fonts-inter.deb" "$CACHE/x-inter"
    mkdir -p "$DEPS/fonts"
    cp "$CACHE/x-jbmono/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf" "$DEPS/fonts/"
    cp "$CACHE/x-jbmono/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Bold.ttf" "$DEPS/fonts/"
    for f in Inter-Regular Inter-Medium Inter-SemiBold; do
        cp "$CACHE/x-inter/usr/share/fonts/opentype/inter/$f.otf" "$DEPS/fonts/"
    done
    touch "$DEPS/fonts/.done"
fi

# --- musl libc (MIT) and BusyBox (GPL-2.0) sources ----------------------------
# Built from source by tools/build-musl.sh and tools/build-busybox.sh.
fetch "$UBUNTU/pool/universe/m/musl/musl_1.2.6.orig.tar.gz" \
    d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a "$CACHE/musl-1.2.6.tar.gz"
fetch "$UBUNTU/pool/main/b/busybox/busybox_1.37.0.orig.tar.bz2" \
    3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4 "$CACHE/busybox-1.37.0.tar.bz2"

# --- Linux UAPI headers (GPL-2.0 WITH Linux-syscall-note) ----------------------
# Needed by BusyBox and other programs that use <linux/*.h> on top of musl.
# The version from the noble release pocket stays in the archive permanently.
fetch "$UBUNTU/pool/main/l/linux/linux-libc-dev_6.8.0-31.31_amd64.deb" \
    21c631ba4da3d38d92a133e28a8a14278e1e00174ed135a20661d1e532e05ca5 "$CACHE/linux-libc-dev.deb"
if [ ! -f "$DEPS/kernel-headers/.done" ]; then
    deb_extract "$CACHE/linux-libc-dev.deb" "$CACHE/x-linux-headers"
    rm -rf "$DEPS/kernel-headers"
    mkdir -p "$DEPS/kernel-headers"
    for d in "$CACHE"/x-linux-headers/usr/include/*/; do
        name=$(basename "$d")
        case "$name" in
            x86_64-linux-gnu) cp -a "$d/asm" "$DEPS/kernel-headers/asm" ;;
            *) cp -a "$d" "$DEPS/kernel-headers/$name" ;;
        esac
    done
    rm -rf "$CACHE/x-linux-headers"
    touch "$DEPS/kernel-headers/.done"
fi

if [ -x "$ROOT/tools/fetch-thirdparty.sh" ] && [ "${SKIP_THIRDPARTY:-0}" != 1 ]; then
    "$ROOT/tools/fetch-thirdparty.sh"
fi
log "done"
