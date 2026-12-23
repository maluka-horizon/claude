# Nordlys OS

Nordlys er et selvstendig, oppstartbart operativsystem for x86-64 med
Unix-semantikk, skrevet primært i C++23 (kjernen) og C (brukerland). Målet er
et moderne skrivebord og integrert binærkompatibilitet med Linux- og
Windows-programmer, uten separat installasjon av noen av dem.

> **Status (20. desember 2026):** milepæl 1–3 er ferdige og verifisert,
> milepæl 4 (filsystem, terminal, brukerland) er i hovedsak på plass, og
> milepæl 5 (Linux-kompatibilitet) er i hovedsak ferdig: uendrede binærer fra
> Ubuntu 24.04 kjører — 5 statisk og 8 dynamisk lenkede x86-64-programmer
> (glibc `ld.so`), i386-programmer (statiske og dynamiske) og a.out-programmer
> i alle fire varianter. Nordlys starter fra ISO (BIOS) og diskbilde (UEFI) i
> QEMU, kjører et BusyBox-skall og består alle 771 automatiske gjestesjekker.
> Windows-programmer og det grafiske skrivebordet er **ikke** ferdige ennå.
> Se [PROGRESS.md](PROGRESS.md) og tabellen under.

## Hurtigstart

```bash
make deps          # henter fastlåste avhengigheter (sjekksum-verifisert)
make -j"$(nproc)"  # bygger kjerne, brukerland, initrd, ISO og IMG
make run           # starter ISO-en i QEMU (BIOS); make run-uefi for UEFI
make test          # automatisk testsuite i QEMU
```

Detaljer om verktøy, reproduserbarhet og installasjon står i
[BUILD.md](BUILD.md). Teststrategi og resultater står i [TESTING.md](TESTING.md).

## Funksjonsstatus

Kategorier: **verifisert** (implementert og dekket av automatiske tester),
**implementert** (finnes, men ikke testet automatisk), **delvis** og **mangler**.

| Område | Status | Merknad |
|---|---|---|
| UEFI- og BIOS-oppstart (Limine), QEMU | verifisert | ISO via BIOS, IMG via OVMF |
| SMP (4 CPU-er), APIC/IOAPIC, HPET/TSC, ACPI av/omstart | verifisert | |
| Fysisk/virtuelt minne, demand paging, COW-fork, mmap/mremap/mprotect | verifisert | `t_mem` |
| Prosesser, tråder (clone/futex), signaler, jobbkontroll | verifisert | `t_proc`, `t_thread` |
| Tidtakere, poll/select/epoll, eventfd/timerfd/signalfd | verifisert | `t_time` |
| VFS: tmpfs, procfs, sysfs, devfs, initrd, rør/FIFO | verifisert | `t_file` |
| TTY/PTY, linjedisiplin, kontrollerende terminal | verifisert | `t_tty`, skalltest |
| Linux x86-64-systemkall (227 numre) | verifisert for testet delmengde | |
| Innebygd brukerland: musl + BusyBox 1.37 (ash, coreutils m.m.) | verifisert | skalltest over seriekonsoll |
| i386-programmer (ELF32, `int 0x80`) | verifisert | alle gjestetestene også bygd for i386 (`t_*32`, 368 sjekker); egne konverteringer for 32-bits strukturer (`abi/linux/sys32.cpp`) |
| a.out (OMAGIC, NMAGIC, ZMAGIC, QMAGIC) | verifisert | `t_aout`; delte a.out-biblioteker (`uselib`) støttes ikke |
| Linux-binærer fra tredjepart, statiske | verifisert | `t_linux`: BusyBox, sash, zsh, bash og e2fsck fra Ubuntu 24.04 (glibc, statisk); i386: BusyBox, bash |
| Dynamisk lenking (glibc `ld.so`) | verifisert | `t_linux`: hello, dash, jq, bc, tree, figlet, age og age-keygen (Go med cgo); i386: dash |
| PE32/PE32+-laster, Win32-API | mangler | milepæl 6 |
| Grafisk skrivebord (kompositor, oppgavelinje, programmer) | mangler | milepæl 7 (fontrendering og framebuffer-konsoll finnes) |
| Nettverksstabel, AF_UNIX | mangler | sokkelkall gir `EAFNOSUPPORT` |
| Persistent disk-filsystem | mangler | rotfilsystemet er tmpfs fylt fra initrd |

## Katalogstruktur

| Katalog | Innhold |
|---|---|
| `kernel/` | kjernen (C++23, frittstående): `arch/x86_64`, `mm`, `sched`, `proc`, `fs`, `drivers`, `exec`, `sys`, `abi/linux` |
| `lib/` | `nstd` (beholdere, strenger, formatering) brukt av kjernen |
| `userland/` | init, BusyBox-konfigurasjon, ELF-notatet for native programmer |
| `rootfs/` | statiske filer i rotfilsystemet (`/etc`) |
| `tests/` | gjestetester (`tests/guest`, kjøres i Nordlys) og QEMU-testsuiten |
| `tools/` | bygg- og bildeverktøy, QEMU-oppstart |
| `boot/` | Limine-konfigurasjon |
| `third_party/` | vendrede hoder (Limine-protokoll, stb) |

## Dokumentasjon

- [ARCHITECTURE.md](ARCHITECTURE.md) — arkitektur og begrunnede valg, avvik fra spesifikasjonen
- [BUILD.md](BUILD.md) — bygging, reproduserbarhet og installasjonsveiledning
- [TESTING.md](TESTING.md) — teststrategi, testkonfigurasjon og resultater
- [ROADMAP.md](ROADMAP.md) — milepæler
- [PROGRESS.md](PROGRESS.md) — fremdriftslogg
- [TODO.md](TODO.md) — åpne oppgaver og kjente begrensninger

## Lisenser

Nordlys' egen kode er laget for dette repoet. Tredjepartskomponenter beholder
sine lisenser: Limine (BSD-2-Clause), musl (MIT), BusyBox (GPL-2.0, bygges fra
uendret kildekode med konfigurasjonen i `userland/busybox/config.frag`), Linux
UAPI-hoder (GPL-2.0 WITH Linux-syscall-note), stb (MIT/Public Domain),
JetBrains Mono og Inter (SIL OFL 1.1). Kildene hentes fastlåst med sjekksum av
`tools/fetch-deps.sh`. Ubuntu-programmene som brukes i kompatibilitetstestene
(`tools/fetch-thirdparty.sh`) er uendrede binærpakker med egne lisenser
(blant annet GPL-2.0/3.0, LGPL-2.1, MIT og BSD); lisenstekstene følger med i
bildet under `/opt/linux/share/doc/<pakke>/copyright`, og kildene finnes i
Ubuntu-arkivet for de samme versjonene.
