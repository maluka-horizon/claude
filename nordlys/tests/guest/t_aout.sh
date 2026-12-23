#!/bin/sh
# a.out executables: the same freestanding i386 program as Linux/i386
# QMAGIC, ZMAGIC, NMAGIC and OMAGIC files. Each run checks the a.out stack
# layout, data, bss, brk and its output; the program exits non-zero when one
# of its own checks fails.
D=/system/tests/aout
pass=0
fail=0

check() {  # check <description> <expected> <actual>
    if [ "$2" = "$3" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "  not ok: $1: expected '$2', got '$3'"
    fi
}

for k in qmagic zmagic nmagic omagic; do
    out=$(AOUT_TEST=nordlys "$D/hello.$k" en "to tre" 2>&1)
    st=$?
    check "$k exit status" 0 "$st"
    check "$k output" "aout-hello argc=3 en to tre env=nordlys layout=ok data=ok bss=ok brk=ok pid=ok" "$out"
done

# A truncated a.out file is not executable (ENOEXEC). env(1) execs it
# directly, without a shell's ENOEXEC fallback to sh.
head -c 100 "$D/hello.qmagic" > /tmp/trunc.aout
chmod +x /tmp/trunc.aout
msg=$(env /tmp/trunc.aout 2>&1)
st=$?
case "$msg" in *"format error"*) msg=enoexec ;; esac
check "truncated a.out is rejected" "126 enoexec" "$st $msg"
rm -f /tmp/trunc.aout

# a.out and ELF programs side by side.
"$D/hello.qmagic" x > /tmp/aout1 &
p1=$!
/bin/echo elf-native > /tmp/aout2 &
p2=$!
wait $p1
s1=$?
wait $p2
check "a.out next to ELF" "0 aout-hello argc=2 x env=- layout=ok data=ok bss=ok brk=ok pid=ok elf-native" \
    "$s1 $(cat /tmp/aout1) $(cat /tmp/aout2)"
rm -f /tmp/aout1 /tmp/aout2

echo "  t_aout: $pass checks passed, $fail failed"
[ "$fail" -eq 0 ]
