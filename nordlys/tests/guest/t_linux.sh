#!/bin/sh
# Runs unmodified Linux programs from Ubuntu 24.04 (see tools/fetch-thirdparty.sh)
# and checks their output: statically and dynamically linked x86-64 programs,
# i386 programs, and several of them at the same time.
L=/opt/linux/bin
L32=/opt/linux/bin32
pass=0
fail=0
T=/tmp/t_linux.$$
mkdir -p "$T"

# check <description> <expected> <command...>: the output (stdout+stderr) must
# equal <expected> exactly.
check() {
    desc=$1 want=$2
    shift 2
    got=$("$@" 2>&1)
    if [ "$got" = "$want" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf '  not ok: %s: expected [%s] got [%s] (exit %s)\n' "$desc" "$want" "$(echo "$got" | head -5)" "$?"
    fi
}

# check_grep <description> <regex> <command...>: some output line must match.
check_grep() {
    desc=$1 rx=$2
    shift 2
    got=$("$@" 2>&1)
    if echo "$got" | grep -Eq "$rx"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf '  not ok: %s: no line matching /%s/ in [%s]\n' "$desc" "$rx" "$(echo "$got" | head -5)"
    fi
}

section() { echo "  section: $1"; }

if [ ! -d "$L" ]; then
    echo "  not ok: $L missing (run tools/fetch-thirdparty.sh before building the image)"
    echo "  t_linux: 0 checks passed, 1 failed"
    exit 1
fi

section "static x86-64 (glibc)"
check "busybox echo" "hello-static" $L/busybox echo hello-static
check "busybox sh arithmetic" "42" $L/busybox sh -c 'echo $((6*7))'
check "busybox uname under Linux personality" "Linux" $L/busybox uname -s
check "busybox sort" "a b c" sh -c "printf 'c\nb\na\n' | $L/busybox sort | $L/busybox xargs"
check "sash builtin" "sash-ok" $L/sash -c "-echo sash-ok"
check "zsh arrays" "3 5" $L/zsh-static -c 'a=(x y z); print -r -- ${#a} ${ZSH_VERSION%%.*}'
check "bash arrays" "3 5" $L/bash-static -c 'x=(a b c); echo ${#x[@]} ${BASH_VERSINFO[0]}'
check "bash subshells and pipes" "6" $L/bash-static -c 'seq 1 3 | while read n; do s=$((s+n)); echo $s; done | tail -1'
check_grep "e2fsck version" "^e2fsck 1\.47\.0" $L/e2fsck.static -V

section "dynamic x86-64 (glibc ld.so)"
check "hello" "Hello, world!" $L/hello
check "dash" "dash-42" $L/dash -c 'echo dash-$((6*7))'
check "jq" "6" sh -c "echo '{\"a\":[1,2,3]}' | $L/jq '.a | add'"
check "bc big numbers" "18446744073709551616" sh -c "echo '2^64' | $L/bc"
check_grep "tree" "^[0-9]+ directories, [0-9]+ files$" $L/tree /opt/linux
check_grep "figlet" "^ *_ " $L/figlet -f standard Nordlys
$L/age-keygen -o "$T/key" >/dev/null 2>&1
check_grep "age-keygen (Go runtime)" "^AGE-SECRET-KEY-1" cat "$T/key"
pub=$($L/age-keygen -y "$T/key" 2>&1)
check "age encrypt + decrypt" "hemmelig" sh -c "echo hemmelig | $L/age -r '$pub' | $L/age -d -i '$T/key'"

section "i386"
check "busybox32 echo" "hello-i386" $L32/busybox echo hello-i386
check "busybox32 sh arithmetic" "42" $L32/busybox sh -c 'echo $((6*7))'
check "busybox32 file I/O" "linje" sh -c "$L32/busybox sh -c 'echo linje > $T/f32; cat $T/f32'"
check "bash32" "3" $L32/bash-static -c 'x=(a b c); echo ${#x[@]}'
check "dash32 (dynamic, ld-linux.so.2)" "dash32-42" $L32/dash -c 'echo dash32-$((6*7))'

section "concurrent programs of different ABIs"
(
    $L/bash-static -c 'for i in 1 2 3 4 5; do echo $i; done' >"$T/c1" &
    $L32/busybox sh -c 'i=0; while [ $i -lt 5 ]; do i=$((i+1)); echo $i; done' >"$T/c2" &
    $L/dash -c 'echo 1; echo 2; echo 3; echo 4; echo 5' >"$T/c3" &
    /bin/sh -c 'seq 1 5' >"$T/c4" &
    wait
)
check "four concurrent ABIs" "15 15 15 15" sh -c "for f in $T/c1 $T/c2 $T/c3 $T/c4; do awk '{s+=\$1} END {printf \"%d \", s}' \$f; done | sed 's/ \$//'"

rm -rf "$T"
echo "  t_linux: $pass checks passed, $fail failed"
[ "$fail" -eq 0 ]
