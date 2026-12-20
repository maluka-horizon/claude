# Arkitektur

Dette dokumentet beskriver hvordan Nordlys er bygd opp, hvilke valg som er
tatt og hvorfor, og hvor løsningen avviker fra den opprinnelige
spesifikasjonen. Deler som ennå bare er planlagt er merket **(plan)**.

## 1. Overblikk

```
 brukerprosesser   native (musl)   Linux ELF   Windows PE (plan: winload + Win32-DLL-er)
                        │              │              │
                        └──── Linux x86-64 systemkall-ABI (SYSCALL) ──── i386: int 0x80
 ───────────────────────────────────────────────────────────────────────────────────────
 kjerne   systemkalllag (sys/, abi/linux)   personligheter   signaler   exec (ELF, a.out*)
          prosesser/tråder (proc/)   planlegger + tidtakere (sched/)   futex
          VFS (fs/): tmpfs, procfs, sysfs, devfs, rør, initrd   tty/pty   evdev
          minne (mm/): buddy, slab, paging, adresserom med COW og demand paging
          arch/x86_64: GDT/IDT, APIC/IOAPIC, SMP, TSC/HPET, SYSCALL-MSR-er
          drivere: 16550, PS/2, framebuffer-konsoll, ACPI
```

Kjernen er monolittisk og ikke-preemptiv (trådbytte bare i `schedule()`), men
kjører fullt SMP. Drivere og filsystemer registrerer seg gjennom små
grensesnitt (`register_chrdev`, `register_filesystem`, avbruddsvektorer), slik
at nye kan legges til uten å endre kjernen ellers.

## 2. Språk og verktøy

- **Kjernen** er skrevet i frittstående C++23 (`-ffreestanding -fno-exceptions
  -fno-rtti -mno-red-zone -mcmodel=kernel -mgeneral-regs-only`) med eget
  standardbibliotek `nstd` (Vector, String, HashMap, IntrusiveList, RefPtr).
  Uten unntak og RTTI blir feilstiene eksplisitte (negative errno-verdier),
  og kjernen blir liten (1,9 MB med feilsøkingsinfo).
- **Brukerlandet** er C, bygd med clang mot musl og lenket statisk. Det er et
  bevisst avvik fra «C++ som primærspråk» for brukerland: BusyBox og musl kan
  gjenbrukes uendret. Nye brukerprogrammer (skrivebordet) skrives i C++.
- clang/LLVM er primær verktøykjede; gcc brukes bare for `libgcc.a` og
  vertverktøy.

## 3. Oppstart

Limine (v11.4.1) laster kjernen og initrd fra ISO eller diskbilde, både via
BIOS og UEFI. Kjernen ligger i øvre halvdel (`0xffffffff80000000`) og bruker
Limines HHDM-avbildning av fysisk minne. Kommandolinjen kan utvides gjennom
QEMU `fw_cfg` (`opt/nordlys/cmdline`), noe testsuiten bruker.

Rekkefølge: seriell logg → fysisk minne → sidetabeller → heap → CPU-funksjoner
→ framebuffer-konsoll → ACPI (MADT, HPET, MCFG, FADT) → LAPIC/IOAPIC →
TSC-kalibrering mot HPET → APIC-tidtaker → øvrige CPU-er → kjernetråden
`kinit` → initrd pakkes ut → enheter, tty, inndata → systemkalltabeller → VFS
→ `/sbin/init`.

## 4. Minne

- **Fysisk:** buddy-allokator over Limines minnekart. Hver side har en
  32-byte `Page` med referansetelling (COW og delte avbildninger).
  Oppstartslasterens minne tas tilbake etter oppstart.
- **Sidetabeller:** fire nivåer, NX og globale sider, 1 GiB-sider i
  direkteavbildningen. Kjernestabler og `vmalloc` ligger fra
  `0xffffc00000000000` med vaktsider.
- **Heap:** slab-klasser på 16–2048 byte (beskrivelsen ligger i `Page`),
  større allokeringer går til buddy-allokatoren.
- **Brukeradresserom:** VMA-liste per prosess, sider lages ved første
  berøring (demand paging), `fork` deler sidene som kopier-ved-skriving,
  fil-avbildninger (delte og private), `mremap`, `brk`, voksende stabel.
  Kjerneadresser og NULL gir SIGSEGV; ugyldige pekere i systemkall gir
  `EFAULT` via feilrettingstabell i `uaccess.S`.

## 5. Planlegging, tid og venting

- Én global kjøre-kø med tre prioritetsnivåer (interaktiv, normal,
  bakgrunn), rundgang innen nivået, tidsskiver på 10 ms. Kjernen er
  ikke-preemptiv; en tråd byttes ut når den blokkerer, gir fra seg CPU-en
  eller på vei tilbake til brukermodus når skiven er brukt opp.
- Hver CPU har en tomgangstråd (`hlt`); vekking av en annen CPU skjer med IPI.
- Tidtakere er per CPU, sortert etter frist, på LAPIC-tidtakeren i
  engangsmodus («tickless» i tomgang). TSC er tidskilden.
- Venting bruker `prepare_to_wait/finish_wait` og `wait_event(kø, betingelse,
  avbrytbar, frist)`; i tillegg mutexer og spinlåser (billett-låser med
  deadlock-deteksjon). Lastgjennomsnitt beregnes som i Linux.

## 6. Prosesser, tråder og signaler

- `Process` (trådgruppe: adresserom, fildeskriptorer, signalhåndterere,
  identitet) og `Thread` (registre, kjernestabel, signalmaske) er adskilt.
  `clone` følger Linux' flagg, så både `fork`, `vfork` og pthreads fungerer.
  PID-er og TID-er deler navnerom. Sesjoner, prosessgrupper og kontrollerende
  terminal følger POSIX.
- Signaler følger Linux: 64 signaler, tråd- og prosessrettede ventende sett,
  `sigaction`-flagg, rammer for x86-64 og i386, `sigaltstack`, omstart av
  avbrutte kall (`ERESTARTSYS`/`ERESTARTNOHAND`/`restart_syscall`),
  stopp/fortsett med varsling av forelderen, `signalfd`, `sigtimedwait`.
  Prosessor-unntak blir signaler (`proc/traps.cpp`).
- `/proc/sysrq-trigger` (`t`, `w`, `m`, `b`, `o`, `c`) gir tråddump,
  minneoversikt og av/omstart for feilsøking.

## 7. Systemkall og personligheter

Nordlys' **native ABI er Linux' x86-64-systemkall-ABI** (samme numre,
strukturer og semantikk). Begrunnelse: musl, BusyBox og annen fri programvare
kan brukes uendret, og Linux-kompatibilitet blir en del av kjernen i stedet for
et eget lag. 32-bit Linux-programmer bruker `int 0x80` med i386-tabellen
(`abi/linux/compat32.cpp`) og egne signalrammer.

Hver tråd har en **personlighet** som velges ved `execve` ut fra binærformatet:

| Binær | Personlighet | Forskjell i dag |
|---|---|---|
| ELF64 med notatet `Nordlys` | `Native` | `uname` gir `Nordlys` |
| annen ELF64 | `Linux64` | `uname` gir `Linux 6.8.0-nordlys` |
| ELF32 (i386) | `Linux32` | `int 0x80`, 32-bit signalrammer |
| PE32+/PE32 **(plan)** | `Win64`/`Win32` | startes via brukerromslasteren `winload` |

## 8. Filsystemer og enheter

- **VFS:** stier (montering + katalogoppføring), inoder med operasjoner,
  referansetalte `File`-objekter, fildeskriptortabell med `O_CLOEXEC`,
  monteringstabell.
- **Rotfilsystemet** er tmpfs. Initrd-formatet `NLRD1` (`tools/mkinitrd.py`)
  legger hver fil på egne 4 KiB-sider, så kjernen kan overta sidene direkte
  uten kopiering.
- **procfs** (Linux-kompatible filer for prosesser, minne, CPU osv.),
  **sysfs** (CPU-topologi), **devfs** (`null`, `zero`, `full`, `random`,
  `urandom`, `tty*`, `ttyS*`, `console`, `ptmx`, `pts/*`, `input/event*`;
  noden `fb0` finnes, men framebuffer-driveren for brukerrom er ikke skrevet ennå).
- **TTY:** linjedisiplin med kanonisk modus, ekko, signaltaster og
  vindusstørrelse. Konsollen deler terminal mellom framebuffer/tastatur og
  serieporten. PTY-par via `/dev/ptmx` og `/dev/pts`.
- **Drivere:** 16550 seriell (avbruddsdrevet), PS/2 tastatur og mus (med
  hjul), tastaturoppsett `no` og `us`, framebuffer-konsoll med JetBrains Mono
  forhåndsrendret ved bygging, ACPI (S5-avslåing, omstart), HPET, LAPIC/IOAPIC.

## 9. Brukerland

- `x86_64-nordlys-cc` / `i386-nordlys-cc`: clang + musl 1.2.6, statisk lenket,
  med ELF-notatet `Nordlys`.
- BusyBox 1.37.0 (ash, coreutils, findutils, ps, top, vi, …) med én lenke per
  verktøy.
- `init` (pid 1): kjører `/etc/rc.boot`, starter innloggingsskallet og starter
  det på nytt, plukker opp foreldreløse prosesser, slår av ved
  `SIGUSR1/SIGUSR2/SIGTERM` (som BusyBox' `halt/poweroff/reboot` sender), og
  kjører testene i testmodus.

## 10. Planlagt: Linux-kompatibilitet (milepæl 5)

- Dynamisk lenking: kjernen laster `PT_INTERP` (glibc `ld-linux-x86-64.so.2`)
  ved siden av programmet og gir den full auxv. glibc-bibliotekene hentes som
  fastlåste Ubuntu-pakker. vDSO er ikke nødvendig (glibc faller tilbake til
  systemkall).
- i386-programmer (ELF32, statiske og dynamiske) og a.out (OMAGIC, NMAGIC,
  ZMAGIC, QMAGIC) gjennom `Linux32`-personligheten.
- Testing med uavhengig kompilerte binærer fra Ubuntu-arkivet.

## 11. Planlagt: Windows-kompatibilitet (milepæl 6)

- En **PE-laster i brukerrom** (`/usr/lib/nordlys/winload`, native program)
  avbilder PE32+/PE32-filer, utfører relokering, løser importer, setter opp
  TEB/PEB (GS-basen) og hopper til inngangspunktet. Kjernen kjenner igjen PE
  ved `execve` og starter lasteren, så `./program.exe` fungerer direkte.
- **Win32-API-et** implementeres som Nordlys' egne PE-DLL-er (ntdll, kernel32,
  msvcrt/ucrtbase, user32, gdi32, advapi32 m.fl.), bygd med clang for
  `x86_64-w64-mingw32`, som snakker med kjernen gjennom den native
  systemkall-ABI-en. Unntak (SEH) bruker `.pdata/.xdata`-avvikling, tråder
  bruker `clone`. 32-bit PE kjøres i 32-bit kodesegment.
- **Hvorfor ikke Wine:** en fullstendig Wine-installasjon er langt større enn
  bildebudsjettet på 256 MB, krever en X11- eller Wayland-tjener og wineserver,
  og bygger på glibc. Deler av Wine (LGPL-2.1) kan likevel gjenbrukes senere
  der det lønner seg, med lisensvilkårene overholdt.

## 12. Planlagt: grafisk skrivebord (milepæl 7)

- En skjermtjener/kompositor i brukerrom eier `/dev/fb0` og
  `/dev/input/event*`. Klienter tegner i delt minne og varsler tjeneren over en
  lokal sokkel. Komposisjonen gjøres i programvare med skadesporing, slik at
  bare endrede områder tegnes på nytt (nødvendig for 60 FPS i 1080p).
- Skall: oppgavelinje, programmeny, vindusflislegging (snapping), virtuelle
  skrivebord, lyst/mørkt tema med avrundede hjørner og gjennomsiktighet.
  Programmer: filbehandler, terminal (PTY), innstillinger, oppgavebehandler.
- Win32-GUI-programmer får vinduer gjennom user32/gdi32 på samme protokoll.

## 13. Avvik fra spesifikasjonen

| Spesifikasjon | Nordlys | Begrunnelse |
|---|---|---|
| C++20/23 som primærspråk | Kjernen i C++23; brukerland i C (musl, BusyBox) | gjenbruk av velprøvd fri programvare |
| Eget systemkall-ABI underforstått | Native ABI = Linux x86-64 | Linux-kompatibilitet uten oversettelseslag |
| Persistent filsystem | Ikke ennå: rotfilsystemet ligger i RAM | prioritert etter kompatibilitet og skrivebord |
| Nettverksstabel | Ikke ennå (lwIP vurdert) | samme |
| ARM64 | Ikke påbegynt | x86-64 først, slik spesifikasjonen tillater |
