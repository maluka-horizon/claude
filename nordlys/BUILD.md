# Bygging og installasjon

## Krav til byggemaskinen

Testet på Ubuntu 24.04 (x86-64). Pakker:

```bash
sudo apt-get install clang lld llvm gcc gcc-multilib g++ make python3 curl bzip2 xz-utils \
    dpkg-dev mingw-w64 qemu-system-x86 ovmf xorriso mtools
```

| Verktøy | Brukes til |
|---|---|
| clang/clang++ 18, ld.lld, llvm-ar/objcopy/strip | kjernen og brukerlandet (primær kompilator) |
| gcc 13 + gcc-multilib | `libgcc.a` for 64- og 32-bit brukerprogrammer, vertverktøy |
| mingw-w64 | Windows-testprogrammer (milepæl 6) |
| xorriso, mtools | ISO- og diskbilde |
| qemu-system-x86, ovmf | kjøring og automatiske tester |

## Avhengigheter

`make deps` (= `tools/fetch-deps.sh`) laster ned alt som ikke ligger i
repoet, og kontrollerer hver fil mot en fastlåst SHA-256 (Limine mot en
git-commit). Nedlastingene havner i `deps/cache/` og gjenbrukes.

| Komponent | Versjon | Kilde | Lisens |
|---|---|---|---|
| Limine | v11.4.1 (binærgren) | github.com/limine-bootloader/limine | BSD-2-Clause |
| musl | 1.2.6 | Ubuntu-arkivet (orig.tar.gz) | MIT |
| BusyBox | 1.37.0 | Ubuntu-arkivet (orig.tar.bz2) | GPL-2.0 |
| Linux UAPI-hoder | 6.8.0-31 | Ubuntu-arkivet (`linux-libc-dev`) | GPL-2.0 WITH Linux-syscall-note |
| JetBrains Mono, Inter | 2.304, 4.0 | Ubuntu-arkivet | SIL OFL 1.1 |

## Bygging

```bash
make deps
make -j"$(nproc)"        # = make iso img
```

Viktige mål:

| Mål | Resultat |
|---|---|
| `make kernel` | `build/nordlys.elf` |
| `make toolchain` | musl for x86_64 og i386 + kompilatorinnpakningene `build/toolchain/bin/{x86_64,i386}-nordlys-cc` |
| `make guest-tests` | testprogrammene i `build/tests/out/` |
| `make iso` / `make img` | `build/nordlys.iso` (BIOS+UEFI-hybrid) / `build/nordlys.img` (rå disk: MBR + FAT32-systempartisjon, BIOS+UEFI) |
| `make run`, `make run-uefi` | starter ISO-en i QEMU (referansekonfigurasjon: q35, 4 vCPU, 4 GiB) |
| `make test` | hele QEMU-testsuiten, resultater i `build/test-results/` |
| `make clean` / `make distclean` | sletter `build/` / også `deps/` |

`V=1` viser kommandolinjene. `QEMU_ARGS=...` og `TEST_ARGS=...` sendes videre
til `tools/run-qemu.sh` og `tests/run_tests.py`.

### Native programmer

`build/toolchain/bin/x86_64-nordlys-cc` er en innpakning rundt clang som
kompilerer mot musl, lenker statisk og legger til ELF-notatet `Nordlys` (som
får kjernen til å gi programmet den native personligheten). Den forstår
`-c/-S/-E`, `-r`, `-nostdlib`, `-nostartfiles` og `-nodefaultlibs` som gcc.

```bash
build/toolchain/bin/x86_64-nordlys-cc -O2 -o hei hei.c
```

## Reproduserbarhet

- Alle eksterne kilder er fastlåst med sjekksum; ingen «siste versjon»-oppslag.
- `-ffile-prefix-map` fjerner byggekatalogen fra objektfilene, `-fno-ident`
  fjerner kompilatorstrenger, og BusyBox bygges med `SOURCE_DATE_EPOCH` og
  `KCONFIG_NOTIMESTAMP`.
- Bygge-ID-en i kjernen er git-commiten (`BUILD_ID`), ikke et tidsstempel.
- Kjente kilder til variasjon: verktøykjedeversjonen (clang 18 forutsettes) og
  xorriso-metadata i ISO-en.

## Installasjon og kjøring

### QEMU (anbefalt)

```bash
tools/run-qemu.sh                     # ISO, BIOS, vindu
tools/run-qemu.sh --uefi --img build/nordlys.img
tools/run-qemu.sh --headless --serial stdio --cmdline "nodesktop"
```

KVM brukes automatisk når `/dev/kvm` er skrivbar, ellers TCG.
Seriekonsollen og skjermkonsollen deler terminal, så skallet kan brukes fra
begge. Kjernekommandolinjen kan utvides med `--cmdline` (via `fw_cfg`):

| Parameter | Virkning |
|---|---|
| `nordlys.test[=t_a,t_b]` | init kjører gjestetestene og slår av maskinen |
| `nordlys.keep` | ikke slå av etter testene |
| `init=/sti` | annet init-program |
| `selftest` | kjernens egne selvtester ved oppstart |
| `noinit` | stopp etter kjerneoppstart (feilsøking) |

### Annen virtualisering eller ekte maskinvare

`build/nordlys.img` er et rått diskbilde (MBR, én FAT32 EFI-systempartisjon) med både BIOS- og
UEFI-oppstart. Det kan skrives til en USB-pinne (`dd if=build/nordlys.img
of=/dev/sdX bs=4M conv=fsync` — sjekk enhetsnavnet nøye) eller konverteres for
VirtualBox (`VBoxManage convertfromraw build/nordlys.img nordlys.vdi`).
Bare QEMU er testet. Kjernen har drivere for PS/2-tastatur og -mus, seriell
port, framebuffer (GOP/VBE via Limine), APIC/IOAPIC, HPET og ACPI; på maskiner
uten disse fungerer den ikke ennå.

### Feilsøking

- `echo t > /proc/sysrq-trigger` skriver alle tråder (tilstand, ventested,
  systemkall, kjernestakk) til konsollen; `m` gir minneoversikt.
  Adressene oversettes med `llvm-addr2line -f -e build/nordlys.elf <adr>`.
- QEMU med `-- -gdb tcp::1234` og `gdb build/nordlys.elf` (`target remote :1234`).
