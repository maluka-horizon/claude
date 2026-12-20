# Testing

## Prinsipp

Alle resultater kommer fra det gjestesystemet faktisk skriver ut. Testene
kjører i Nordlys under QEMU; vertsiden bare starter maskinen, sender inndata
over seriekonsollen og leser utdata. Ingenting er hardkodet eller simulert.
Gjestetestene er i tillegg kjørt direkte på Linux for å kontrollere at de
tester Linux-semantikk riktig (de feiler der bare på de to bevisst
Nordlys-spesifikke sjekkene: `uname` og stien til testprogrammet).

## Kjøring

```bash
make test                                   # alle suiter
python3 tests/run_tests.py --suite guest    # én suite: guest | uefi | shell
python3 tests/run_tests.py --suite guest --tests t_proc,t_mem
```

Resultater skrives til `build/test-results/`:
`results.json` (maskinlesbart, med målinger), `summary.md` og
`serial-<suite>.log` (rå konsollutskrift). I GitHub Actions lastes de opp som
artefakten `nordlys-test-results`, og oppsummeringen vises på kjøringen.

## Suiter

| Suite | Bilde og fastvare | Innhold |
|---|---|---|
| `guest` | ISO, BIOS (SeaBIOS) | init kjører `/system/tests/runner`, som kjører alle `t_*`-programmene med tidsavbrudd; slår av maskinen |
| `uefi` | IMG, UEFI (OVMF) | `t_file` og `t_mem`, ACPI-avslåing |
| `shell` | ISO, BIOS | innloggingsskallet styres over seriekonsollen: 14 kommandotrinn og `poweroff` |

### Gjestetestene (`tests/guest`)

Statisk lenkede native programmer (musl), bygd med `x86_64-nordlys-cc`:

| Program | Dekker |
|---|---|
| `t_mem` | brk, malloc, 64 MiB demand paging, mmap/munmap/mprotect, MAP_FIXED, mremap, fil-avbildninger, COW-isolasjon etter fork, delt anonymt minne, stabelvekst, SIGSEGV for kjerneadresser og NULL, EFAULT |
| `t_proc` | fork/wait-status, 24 samtidige prosesser, execve med argv/miljø, vfork, signaler (håndterere, maskering, sigsuspend, SIGCHLD, alarm med og uten SA_RESTART, SIGPIPE, stopp/fortsett/drep), sesjoner og prosessgrupper, rlimits, rusage |
| `t_file` | opprette/skrive/lese/søke, hull, ftruncate, O_APPEND, dup/fcntl, delte filposisjoner, rename/link/symlink/readdir/rmdir, /proc og /dev, statfs, rør og FIFO-er |
| `t_thread` | 8 pthreads × 20 000 mutex-økninger, atomiske operasjoner, betingelsesvariabler, TLS, pthread_exit, pthread_kill, prosessrettede signaler |
| `t_time` | klokker, nanosleep-presisjon, poll/select med frister og vekking på tvers av prosesser, epoll (LT/ET/MOD/DEL), eventfd, timerfd, signalfd, setitimer |
| `t_tty` | PTY-par, kanonisk modus med ekko og sletting, rå modus, vindusstørrelse, kontrollerende terminal og ^C → SIGINT |

Hver test skriver `not ok: fil:linje: uttrykk` for hver feilet sjekk og til
slutt `<navn>: N checks passed, M failed`. Testløperen skriver
`TEST <navn> PASS|FAIL <detalj> <ms>ms`. Henger en test i mer enn 120 s, ber
løperen kjernen om en tråddump (`/proc/sysrq-trigger`) og dreper testens
prosessgruppe.

## Testkonfigurasjon

| | Verdi |
|---|---|
| Vert | Ubuntu 24.04.5 i container, 4 kjerner, 15 GiB RAM, uten KVM |
| Emulator | QEMU 8.2.2, `-machine q35 -smp 4 -m 4G`, TCG (KVM brukes når tilgjengelig) |
| Fastvare | SeaBIOS (QEMU) og OVMF (Ubuntu-pakken `ovmf`) |
| Referanse i spesifikasjonen | VM med 4 kjerner og 4 GB RAM — samme antall vCPU-er og samme minne |

## Siste resultater (20. desember 2026, commit `0a66eff`, TCG)

| Suite | Resultat |
|---|---|
| `guest` | 9/9: oppstart, init, `t_file` (134 sjekker), `t_mem` (57), `t_proc` (47), `t_thread` (64), `t_time` (47), `t_tty` (19), avslåing |
| `uefi` | 5/5 |
| `shell` | 16/16 |

Målinger fra samme kjøring:

| Mål | Målt | Krav |
|---|---|---|
| Kjernebilde (`nordlys.elf`, med feilsøkingsinfo) | 1,98 MB | ≤ 16 MB |
| ISO / diskbilde | 6,5 MB / 66 MB | ≤ 256 MB |
| Fra QEMU-start til init kjører (BIOS, TCG) | ca. 2,9 s | ≤ 15 s |
| Fra QEMU-start til init kjører (UEFI, TCG) | ca. 5,1 s | ≤ 15 s |
| Minne i bruk etter alle gjestetestene | ca. 38 MB | ≤ 512 MB i tomgang |
| Skrivebord 60 FPS i 1080p | ikke målt (skrivebord mangler) | ≥ 60 FPS |
| 72 timers kontinuerlig drift | ikke kjørt | uten krasj |

## Akseptansekriterier

| Kriterium | Status |
|---|---|
| Oppstart i QEMU | **oppfylt** (BIOS/ISO og UEFI/IMG) |
| Korrekt minnehåndtering og prosessisolasjon | **oppfylt** for det som testes i `t_mem`/`t_proc` |
| Samtidige prosesser | **oppfylt** (24 samtidige prosesser, 8 tråder) |
| Fillesing og -skriving | **oppfylt** (tmpfs; ikke persistent lagring) |
| ≥ 5 statisk lenkede ELF-programmer | **delvis**: BusyBox, init og 7 testprogrammer er statiske ELF64, men bygd her; uavhengig kompilerte tredjepartsbinærer gjenstår (milepæl 5) |
| ≥ 3 dynamisk lenkede ELF-programmer | **mangler** (milepæl 5) |
| ≥ 3 Win64-konsollprogrammer | **mangler** (milepæl 6) |
| ≥ 1 Win32 GUI-program | **mangler** (milepæl 6–7) |
| Samtidig kjøring av PE, ELF og native | **mangler** (milepæl 8) |
| Ressursbruk, ytelse og stabilitet | **delvis**: størrelse, oppstartstid og minne målt; FPS og 72-timerstest gjenstår |
