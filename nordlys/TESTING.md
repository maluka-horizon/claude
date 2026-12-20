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
| `guest` | ISO, BIOS (SeaBIOS) | init kjører `/system/tests/runner`, som kjører alle `t_*`-programmene (64- og 32-bits, `t_linux`, `t_aout`) med tidsavbrudd; slår av maskinen |
| `uefi` | IMG, UEFI (OVMF) | `t_file` og `t_mem`, ACPI-avslåing |
| `shell` | ISO, BIOS | innloggingsskallet styres over seriekonsollen: 14 kommandotrinn og `poweroff` |

### Gjestetestene (`tests/guest`)

Statisk lenkede native programmer (musl), bygd med `x86_64-nordlys-cc`. De
samme kildene bygges også med `i386-nordlys-cc` som `t_*32` og kjører da som
32-bits Linux-programmer (`int 0x80`, Linux i386-personligheten):

| Program | Dekker |
|---|---|
| `t_mem` | brk, malloc, 64 MiB demand paging, mmap/munmap/mprotect, MAP_FIXED, mremap, fil-avbildninger, COW-isolasjon etter fork, delt anonymt minne, stabelvekst, SIGSEGV for kjerneadresser og NULL, EFAULT, ugyldig brukerramme fra `sigreturn` gir SIGSEGV (ikke kjernepanikk) |
| `t_proc` | fork/wait-status, 24 samtidige prosesser, execve med argv/miljø, vfork, signaler (håndterere, maskering, sigsuspend, SIGCHLD, alarm med og uten SA_RESTART, SIGPIPE, stopp/fortsett/drep), sesjoner og prosessgrupper, rlimits, rusage |
| `t_file` | opprette/skrive/lese/søke, hull, ftruncate, O_APPEND, dup/fcntl, delte filposisjoner, rename/link/symlink/readdir/rmdir, /proc og /dev, statfs, rør og FIFO-er |
| `t_thread` | 8 pthreads × 20 000 mutex-økninger, atomiske operasjoner, betingelsesvariabler, TLS, pthread_exit, pthread_kill, prosessrettede signaler |
| `t_time` | klokker, nanosleep-presisjon, poll/select med frister og vekking på tvers av prosesser, epoll (LT/ET/MOD/DEL), eventfd, timerfd, signalfd, setitimer |
| `t_tty` | PTY-par, kanonisk modus med ekko og sletting, rå modus, vindusstørrelse, kontrollerende terminal og ^C → SIGINT |

To skalltester kjører uendrede programmer fra andre kilder:

| Program | Dekker |
|---|---|
| `t_linux` | binærer fra Ubuntu 24.04 (fastlåst med SHA-256 i `tools/fetch-thirdparty.sh`): **statiske x86-64** BusyBox, sash, zsh, bash og e2fsck; **dynamiske x86-64** (glibc `ld-linux-x86-64.so.2`) hello, dash, jq, bc, tree, figlet, age-keygen og age (Go med cgo, kryptering og dekryptering); **i386** statisk BusyBox og bash og dynamisk dash (`ld-linux.so.2`); fire ABI-er samtidig (x86-64 statisk og dynamisk, i386, native) — 23 sjekker |
| `t_aout` | et frittstående i386-program bygd i alle fire a.out-formatene (OMAGIC, NMAGIC, ZMAGIC, QMAGIC med `tools/mkaout.py`): stakkoppsett, data, bss, brk, getpid; `ENOEXEC` for en avkortet fil; a.out og ELF samtidig — 10 sjekker |

Hver test skriver `not ok: fil:linje: uttrykk` for hver feilet sjekk og til
slutt `<navn>: N checks passed, M failed`. Testløperen skriver
`TEST <navn> PASS|FAIL <detalj> <ms>ms`. Henger en test i mer enn 120 s, ber
løperen kjernen om en tråddump (`/proc/sysrq-trigger`) og dreper testens
prosessgruppe.

## Testkonfigurasjon

| | Verdi |
|---|---|
| Vert (lokalt) | Ubuntu 24.04.5 i container, 4 kjerner, 15 GiB RAM, uten KVM |
| Vert (GitHub Actions) | `ubuntu-24.04`-løper med KVM og `-cpu host` (siste kjøringer: AMD EPYC 7763) |
| Emulator | QEMU 8.2.2, `-machine q35 -smp 4 -m 4G`; TCG med `-cpu max` lokalt, KVM når tilgjengelig |
| Fastvare | SeaBIOS (QEMU) og OVMF (Ubuntu-pakken `ovmf`) |
| Referanse i spesifikasjonen | VM med 4 kjerner og 4 GB RAM — samme antall vCPU-er og samme minne |

## Siste resultater (20. desember 2026, commit `9624b8a`, TCG)

| Suite | Resultat |
|---|---|
| `guest` | 17/17: oppstart, init, `t_file` (134 sjekker), `t_mem` (59), `t_proc` (47), `t_thread` (64), `t_time` (47), `t_tty` (19), de samme som i386-programmer `t_file32` (134), `t_mem32` (57), `t_proc32` (47), `t_thread32` (64), `t_time32` (47), `t_tty32` (19), `t_linux` (23), `t_aout` (10), avslåing — 771 sjekker |
| `uefi` | 5/5 |
| `shell` | 16/16 |

Målinger fra samme kjøring:

| Mål | Målt | Krav |
|---|---|---|
| Kjernebilde (`nordlys.elf`, med feilsøkingsinfo) | 2,3 MB | ≤ 16 MB |
| ISO / diskbilde | 37,9 MB / 66 MB (initrd 33 MB, hvorav Ubuntu-testprogrammene og -bibliotekene ca. 30 MB) | ≤ 256 MB |
| Fra QEMU-start til init kjører (BIOS, TCG) | ca. 3,4 s | ≤ 15 s |
| Fra QEMU-start til init kjører (UEFI, TCG) | ca. 5,4 s | ≤ 15 s |
| Minne i bruk etter alle gjestetestene | ca. 69 MB (rotfilsystemet i RAM utgjør ca. 33 MB av dette) | ≤ 512 MB i tomgang |
| Skrivebord 60 FPS i 1080p | ikke målt (skrivebord mangler) | ≥ 60 FPS |
| 72 timers kontinuerlig drift | ikke kjørt | uten krasj |

### Feil som bare viste seg med KVM

De første kjøringene i GitHub Actions (KVM på AMD EPYC) stoppet med dobbel
feil i kjernen idet init startet, mens alt besto under TCG. Seriell-loggen
(som `run_tests.py` nå skriver ut ved feil) viste årsaken: STAR-MSR-en var
programmert med SYSRET-selektor `0x18`. Intel tvinger SS.RPL til 3 ved
SYSRET, AMD gjør ikke det, så brukerens SS ble `0x20`, og første `iretq`
tilbake til brukermodus feilet etter `swapgs`. QEMUs TCG emulerer
Intel-varianten. Rettet i `674a6ec`; samtidig ble alle kjerneinnganger robuste
mot feil GS-tilstand, og en feilende `iretq` gir nå SIGSEGV for prosessen i
stedet for kjernepanikk. Kjøringen etter rettelsen besto 36 av 38: `t_file`
hang av og til i `open()` av en FIFO. En leser ventet på «det finnes en
skriver nå», men skriveren rakk å åpne, skrive og lukke før leseren så
etter. Nå teller FIFO-en åpninger (som Linux' `r_counter`/`w_counter`), og
`t_file` gjentar åpningen 200 ganger; med den gamle koden henger testen da
også lokalt. For hver feilet gjestetest skriver `run_tests.py` hele
utdataen, inkludert kjernens tråddump ved tidsavbrudd.

## Akseptansekriterier

| Kriterium | Status |
|---|---|
| Oppstart i QEMU | **oppfylt** (BIOS/ISO og UEFI/IMG) |
| Korrekt minnehåndtering og prosessisolasjon | **oppfylt** for det som testes i `t_mem`/`t_proc` |
| Samtidige prosesser | **oppfylt** (24 samtidige prosesser, 8 tråder) |
| Fillesing og -skriving | **oppfylt** (tmpfs; ikke persistent lagring) |
| ≥ 5 statisk lenkede ELF-programmer | **oppfylt**: 5 uavhengig kompilerte x86-64-programmer fra Ubuntu (BusyBox, sash, zsh, bash, e2fsck) og 2 i386-programmer, i tillegg til egne (`t_linux`) |
| ≥ 3 dynamisk lenkede ELF-programmer | **oppfylt**: 8 x86-64-programmer fra Ubuntu med glibc `ld.so` (hello, dash, jq, bc, tree, figlet, age, age-keygen) og i386-dash (`t_linux`) |
| ≥ 3 Win64-konsollprogrammer | **mangler** (milepæl 6) |
| ≥ 1 Win32 GUI-program | **mangler** (milepæl 6–7) |
| Samtidig kjøring av PE, ELF og native | **mangler** (milepæl 8) |
| Ressursbruk, ytelse og stabilitet | **delvis**: størrelse, oppstartstid og minne målt; FPS og 72-timerstest gjenstår |
