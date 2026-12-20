#!/usr/bin/env bash
# Builds musl libc with clang for the native Nordlys userland.
#   build-musl.sh <arch: x86_64|i386> <source-tarball> <work-dir> <sysroot-out>
# The sysroot gets usr/include, usr/lib (crt*.o, libc.a, libc.so) and
# lib/ld-musl-<arch>.so.1.
set -euo pipefail
ARCH=$1
TARBALL=$(realpath "$2")
WORK=$(realpath -m "$3")
OUT=$(realpath -m "$4")
case "$ARCH" in
    x86_64) TRIPLE=x86_64-linux-musl; LIBGCC=$(gcc -print-libgcc-file-name) ;;
    i386) TRIPLE=i386-linux-musl; LIBGCC=$(gcc -m32 -print-libgcc-file-name) ;;
    *) echo "unknown arch $ARCH" >&2; exit 1 ;;
esac
rm -rf "$WORK" "$OUT"
mkdir -p "$WORK" "$OUT"
tar -xzf "$TARBALL" -C "$WORK" --strip-components=1
cd "$WORK"
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1700000000}
CC="clang --target=$TRIPLE" AR=llvm-ar RANLIB=llvm-ranlib \
    CFLAGS="-O2 -ffile-prefix-map=$WORK=musl" LIBCC="$LIBGCC" \
    ./configure --prefix=/usr --syslibdir=/lib --target="$ARCH" --disable-wrapper >configure.log 2>&1 || {
    cat configure.log >&2
    exit 1
}
make -s -j"$(nproc)" >build.log 2>&1 || { tail -50 build.log >&2; exit 1; }
make -s DESTDIR="$OUT" install >install.log 2>&1 || { tail -50 install.log >&2; exit 1; }
echo "musl $ARCH -> $OUT"
