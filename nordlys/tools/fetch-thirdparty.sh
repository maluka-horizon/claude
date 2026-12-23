#!/usr/bin/env bash
# Fetches unmodified, independently compiled Linux programs and libraries from
# the Ubuntu 24.04 ("noble") release pocket, which never changes, and stages
# them under deps/thirdparty/rootfs for the system image:
#
#   /opt/linux/bin     x86-64 programs (glibc static and dynamic)
#   /opt/linux/bin32   i386 programs
#   /usr/lib/{x86_64,i386}-linux-gnu, /usr/lib64, /usr/lib   glibc and libraries
#   /opt/linux/share/doc/<package>/copyright   licence texts
#
# Every package is pinned by its SHA-256 from the noble Packages index. The
# matching sources are at the same version under
# http://archive.ubuntu.com/ubuntu/pool/.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEPS=${DEPS:-$ROOT/deps}
UBUNTU=${UBUNTU_MIRROR:-http://archive.ubuntu.com/ubuntu}
CACHE="$DEPS/cache/debs"
OUT="$DEPS/thirdparty"
mkdir -p "$CACHE"

log() { echo "[fetch-thirdparty] $*"; }

PACKAGES=(
    # Statically linked (glibc), x86-64
    "busybox-static:amd64 pool/main/b/busybox/busybox-static_1.36.1-6ubuntu3_amd64.deb 9936a597976a42088f977bfb204b84f02615feb42bb732ff1fdb8bef5b5c13f4"
    "sash:amd64 pool/universe/s/sash/sash_3.8-5_amd64.deb 319ea56ad77d34279f878170c3b35a33dad1070e87aeefa222bbb78643f113df"
    "zsh-static:amd64 pool/universe/z/zsh/zsh-static_5.9-6ubuntu2_amd64.deb 055c6df1ee8cf934ff52a7992c7d93364cd2aec1c5dafb139843b34469db32ad"
    "bash-static:amd64 pool/universe/b/bash/bash-static_5.2.21-2ubuntu4_amd64.deb 684691928e746a29d4b97c3b58069666a3cdd73104c90b217501f5c1ae7cbd64"
    "e2fsck-static:amd64 pool/universe/e/e2fsprogs/e2fsck-static_1.47.0-2.4~exp1ubuntu4_amd64.deb 81b2c99294a9987e7bb71f3da5dc48363c9b1928fb758655f930e0cdda7d3f67"
    # glibc and dynamically linked programs, x86-64
    "libc6:amd64 pool/main/g/glibc/libc6_2.39-0ubuntu8_amd64.deb af36c7ac770770fe3d3c10e85d6bc538e76e57570ba7db7d397fb9f654783ef3"
    "libgcc-s1:amd64 pool/main/g/gcc-14/libgcc-s1_14-20240412-0ubuntu1_amd64.deb a39efdcaa2245f026dc3254ce14fcff255fc430a17064632b6ba7c5da974a912"
    "hello:amd64 pool/main/h/hello/hello_2.10-3build1_amd64.deb e68cf4365b7aa9c4e2af4af6eee1710d6f967059b7b4af62786e8870d7366333"
    "dash:amd64 pool/main/d/dash/dash_0.5.12-6ubuntu5_amd64.deb e97728d8deaa51300255f0572bbd68b9549e0894a184c056dc420fc4e0ba0781"
    "tree:amd64 pool/universe/t/tree/tree_2.1.1-2ubuntu3_amd64.deb 6164d7cb4a384de578d004a59054b01dbb65d332ab82697a85bdcd07a8b969d5"
    "figlet:amd64 pool/universe/f/figlet/figlet_2.2.5-3_amd64.deb 029a54c786ebfe32fd60f00d188925cf243cf8b2647ffd597335a547faffed61"
    "jq:amd64 pool/main/j/jq/jq_1.7.1-3build1_amd64.deb 36276dcac711c742776377001886f5a72293391446b5d5e7646541336f2234aa"
    "libjq1:amd64 pool/main/j/jq/libjq1_1.7.1-3build1_amd64.deb aaecde9f29e7485de2e6bb12f1d322b6da7bee5a63914c40b599bce517ef3938"
    "libonig5:amd64 pool/main/libo/libonig/libonig5_6.9.9-1build1_amd64.deb 605f42287d2bcb6c84f5a02377c7cd777090c5e857259a4030a571989f19dde2"
    "bc:amd64 pool/main/b/bc/bc_1.07.1-3ubuntu4_amd64.deb cb85d5929476088533b3c5e1db2de5ab4593a69fa54243710f762197dbaea60d"
    "libreadline8t64:amd64 pool/main/r/readline/libreadline8t64_8.2-4build1_amd64.deb 563977a16df03b611f5239cc1e9a0426e86479fcc616b5c9e200ea32063119e5"
    "libtinfo6:amd64 pool/main/n/ncurses/libtinfo6_6.4+20240113-1ubuntu2_amd64.deb 53e1e1753729d04cf65b05e6e58abe06e2bb76cc07eff0e1b2a638a638ca209b"
    "age:amd64 pool/universe/a/age/age_1.1.1-1build1_amd64.deb f92afaa609a255a6b3da1ba5a8cd792dff1334f8efdcad924e1d9429d32cb15d"
    # i386
    "busybox-static:i386 pool/main/b/busybox/busybox-static_1.36.1-6ubuntu3_i386.deb 490e003b198a43f251387b86ebde6c607ca1477169fd15fc0a222ded7b48ba95"
    "bash-static:i386 pool/universe/b/bash/bash-static_5.2.21-2ubuntu4_i386.deb 220e48a5810deae1508e60f5216d7ad0c336ffcf3d27fdaa05fc355bba9586a4"
    "dash:i386 pool/main/d/dash/dash_0.5.12-6ubuntu5_i386.deb 9e6dc9323dcaf62e1619daf72133b3eaeafdeff03db86a0c94c765d1423ac68a"
    "libc6:i386 pool/main/g/glibc/libc6_2.39-0ubuntu8_i386.deb 8928db539155135cc6943677d6ee158fe6380653188716e16daf9de7094e6476"
    "libgcc-s1:i386 pool/main/g/gcc-14/libgcc-s1_14-20240412-0ubuntu1_i386.deb 43cb16a9a1cbfcb90d86aeb445a1ab7ba60bd6d0acd44679ffad1c0dee11b10e"
)

fetch() {
    local url=$1 sha=$2 out=$3
    if [ -f "$out" ] && echo "$sha  $out" | sha256sum -c --quiet - >/dev/null 2>&1; then return 0; fi
    log "downloading $(basename "$out")"
    local tries=0
    until curl -fsSL -o "$out.tmp" "$url"; do
        tries=$((tries + 1))
        if [ $tries -ge 4 ]; then echo "download failed: $url" >&2; exit 1; fi
        sleep $((tries * 2))
    done
    if ! echo "$sha  $out.tmp" | sha256sum -c --quiet - >/dev/null 2>&1; then
        echo "checksum mismatch for $url" >&2
        rm -f "$out.tmp"
        exit 1
    fi
    mv "$out.tmp" "$out"
}

extract() {  # deb dir
    rm -rf "$2"
    mkdir -p "$2"
    if command -v dpkg-deb >/dev/null; then
        dpkg-deb -x "$1" "$2"
    else
        (cd "$2" && ar x "$1" && tar xf data.tar.* && rm -f data.tar.* control.tar.* debian-binary)
    fi
}

STAMP_WANT=$(printf '%s\n' "${PACKAGES[@]}" | sha256sum | cut -d' ' -f1)
if [ -f "$OUT/.stamp" ] && [ "$(cat "$OUT/.stamp")" = "$STAMP_WANT" ]; then
    log "up to date"
    exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT/x"
for entry in "${PACKAGES[@]}"; do
    read -r id path sha <<<"$entry"
    deb="$CACHE/$(basename "$path")"
    fetch "$UBUNTU/$path" "$sha" "$deb"
    extract "$deb" "$OUT/x/${id/:/-}"
done

R="$OUT/rootfs"
X="$OUT/x"
mkdir -p "$R/opt/linux/bin" "$R/opt/linux/bin32" "$R/opt/linux/share/doc" \
    "$R/usr/lib/x86_64-linux-gnu" "$R/usr/lib/i386-linux-gnu" "$R/usr/lib64" "$R/usr/share/figlet"

# Libraries (symlinks preserved). Only what the programs above need.
copy_libs() {  # src-dir dst-dir pattern...
    local src=$1 dst=$2
    shift 2
    for pat in "$@"; do
        for f in "$src"/$pat; do
            [ -e "$f" ] || [ -L "$f" ] || { echo "missing $f" >&2; exit 1; }
            cp -a "$f" "$dst/"
        done
    done
}
copy_libs "$X/libc6-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" \
    ld-linux-x86-64.so.2 libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 libresolv.so.2 \
    libnss_files.so.2 libnss_dns.so.2
cp -a "$X/libc6-amd64/usr/lib64/ld-linux-x86-64.so.2" "$R/usr/lib64/"
copy_libs "$X/libgcc-s1-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" libgcc_s.so.1
copy_libs "$X/libjq1-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" 'libjq.so.1*'
copy_libs "$X/libonig5-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" 'libonig.so.5*'
copy_libs "$X/libreadline8t64-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" 'libreadline.so.8*' 'libhistory.so.8*'
copy_libs "$X/libtinfo6-amd64/usr/lib/x86_64-linux-gnu" "$R/usr/lib/x86_64-linux-gnu" 'libtinfo.so.6*'
copy_libs "$X/libc6-i386/usr/lib/i386-linux-gnu" "$R/usr/lib/i386-linux-gnu" \
    ld-linux.so.2 libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0
cp -a "$X/libc6-i386/usr/lib/ld-linux.so.2" "$R/usr/lib/"
copy_libs "$X/libgcc-s1-i386/usr/lib/i386-linux-gnu" "$R/usr/lib/i386-linux-gnu" libgcc_s.so.1

# Programs.
B="$R/opt/linux/bin"
cp "$X/busybox-static-amd64/usr/bin/busybox" "$B/busybox"
cp "$X/sash-amd64/bin/sash" "$B/sash"
cp "$X/zsh-static-amd64/bin/zsh-static" "$B/zsh-static"
cp "$X/bash-static-amd64/usr/bin/bash-static" "$B/bash-static"
cp "$X/e2fsck-static-amd64/usr/sbin/e2fsck.static" "$B/e2fsck.static"
cp "$X/hello-amd64/usr/bin/hello" "$B/hello"
cp "$X/dash-amd64/usr/bin/dash" "$B/dash"
cp "$X/tree-amd64/usr/bin/tree" "$B/tree"
cp "$X/figlet-amd64/usr/bin/figlet-figlet" "$B/figlet"
cp "$X/figlet-amd64/usr/share/figlet/standard.flf" "$X/figlet-amd64/usr/share/figlet/small.flf" "$R/usr/share/figlet/"
cp "$X/jq-amd64/usr/bin/jq" "$B/jq"
cp "$X/bc-amd64/usr/bin/bc" "$B/bc"
cp "$X/age-amd64/usr/bin/age" "$X/age-amd64/usr/bin/age-keygen" "$B/"
B32="$R/opt/linux/bin32"
cp "$X/busybox-static-i386/usr/bin/busybox" "$B32/busybox"
cp "$X/bash-static-i386/usr/bin/bash-static" "$B32/bash-static"
cp "$X/dash-i386/usr/bin/dash" "$B32/dash"

# Licence texts of everything staged.
for d in "$X"/*; do
    name=$(basename "$d")
    pkg=${name%-amd64}
    pkg=${pkg%-i386}
    for c in "$d"/usr/share/doc/*/copyright; do
        [ -f "$c" ] || continue
        mkdir -p "$R/opt/linux/share/doc/$pkg"
        cp "$c" "$R/opt/linux/share/doc/$pkg/copyright"
    done
done
cat >"$R/opt/linux/README" <<'EOF'
Unmodified programs and libraries from Ubuntu 24.04 (noble), used to test
Nordlys' Linux compatibility. Versions and checksums: tools/fetch-thirdparty.sh
in the Nordlys source tree. Sources: http://archive.ubuntu.com/ubuntu/pool/
(same package versions). Licence texts: /opt/linux/share/doc/<package>/.
EOF

rm -rf "$X"
echo "$STAMP_WANT" >"$OUT/.stamp"
log "staged $(du -sh "$R" | cut -f1) in $R"
