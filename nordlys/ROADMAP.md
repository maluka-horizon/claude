# Veikart

| # | Milepæl | Status |
|---|---|---|
| 1 | Utviklingsmiljø og reproduserbart byggesystem | ferdig |
| 2 | Oppstartbar kjerne og grunnleggende maskinvarestøtte | ferdig |
| 3 | Minnestyring, prosesser og systemkall | ferdig |
| 4 | Filsystem, terminal og grunnleggende brukerland | nesten ferdig |
| 5 | ELF-lasting og Linux-kompatibilitet | i hovedsak ferdig (se under) |
| 6 | PE-lasting og Windows-kompatibilitet | neste |
| 7 | Grafisk skrivebordsmiljø | ikke påbegynt (konsoll-grafikk og fonter finnes) |
| 8 | Integrasjon og samtidig kjøring av flere ABI-er | ikke påbegynt |
| 9 | Optimalisering, stabilitetstesting og feilretting | løpende |
| 10 | Endelig dokumentasjon og levering | løpende |

## 4 — Filsystem, terminal, brukerland

- [x] VFS, tmpfs, procfs, sysfs, devfs, initrd, rør, FIFO
- [x] TTY-linjedisiplin, PTY, kontrollerende terminal, jobbkontroll
- [x] musl-verktøykjede, BusyBox, init, innloggingsskall
- [x] automatisk testsuite i QEMU (BIOS, UEFI, skall)
- [ ] AF_UNIX-sokler (trengs av skrivebordet og mange programmer)
- [ ] blokkenhet (virtio-blk / AHCI) og persistent filsystem (ext2)

## 5 — Linux-kompatibilitet

- [x] `PT_INTERP`: glibc `ld.so` lastes av kjernen; 8 dynamisk lenkede programmer fra Ubuntu (≥ 3 kreves)
- [x] 5 uavhengig kompilerte statiske programmer fra Ubuntu (≥ 5 kreves)
- [x] ELF32 (i386) statisk og dynamisk; alle gjestetestene også som i386-programmer
- [x] a.out-laster (OMAGIC, NMAGIC, ZMAGIC, QMAGIC)
- [x] manglende systemkall som programmene avdekket (i386-laget, robust_list, futex_time64 m.fl.)
- [ ] `sendmsg`/`recvmsg` for i386 (venter på sokler), SysV IPC, `uselib`
- [ ] flere og større programmer (f.eks. Python, coreutils dynamisk) når AF_UNIX og blokkenhet finnes

## 6 — Windows-kompatibilitet

- [ ] PE32+/PE32-laster i brukerrom, `execve` av `.exe`
- [ ] ntdll/kernel32/msvcrt-delmengde, SEH, tråder, TLS-tilbakekall
- [ ] ≥ 3 Win64-konsollprogrammer (egne og uavhengig kompilerte)
- [ ] user32/gdi32-delmengde koblet til skrivebordet; ≥ 1 Win32 GUI-program

## 7 — Skrivebord

- [ ] framebuffer- og inndataenheter for brukerrom, skjermtjener med delt minne
- [ ] kompositor med skadesporing, avrundede hjørner, gjennomsiktighet, temaer
- [ ] oppgavelinje, programmeny, snapping, virtuelle skrivebord
- [ ] terminal, filbehandler, innstillinger, oppgavebehandler

## 8–10 — Integrasjon, stabilitet, levering

- [ ] samtidig kjøring av PE, ELF og native programmer i én test
- [ ] FPS-måling i 1080p, minne i tomgang, oppstartstid med KVM
- [ ] 72 timers stabilitetskjøring
- [ ] nettverksstabel (virtio-net + lwIP)
- [ ] endelig dokumentasjon, Pull Request klar for gjennomgang
