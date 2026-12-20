# Åpne oppgaver og kjente begrensninger

## Neste steg

1. Bekrefte at hele testsuiten består i GitHub Actions (KVM) etter
   SYSRET-rettelsen.
2. Milepæl 6: PE-laster (`winload`) og Win32-delmengde; ≥ 3 Win64-
   konsollprogrammer og ≥ 1 Win32 GUI-program.
3. AF_UNIX-sokler og framebuffer-enhet for brukerrom (forutsetning for
   skrivebordet), så milepæl 7.

## Kjente begrensninger

- Rotfilsystemet ligger i RAM (tmpfs fra initrd); endringer forsvinner ved
  omstart. Ingen blokkenhetsdrivere.
- Ingen nettverksstabel: `socket()` gir `EAFNOSUPPORT`.
- Ingen inotify, SysV IPC (`shmget` osv.) eller POSIX-tidtakere (`timer_create`).
- `ITIMER_VIRTUAL`/`ITIMER_PROF` er ikke støttet (bare `ITIMER_REAL`).
- `ptrace` gir `EPERM`; `rseq` gir `ENOSYS` (glibc tåler det).
- Utvidede attributter støttes ikke (`EOPNOTSUPP`).
- a.out: delte biblioteker (`uselib`) støttes ikke, og setuid/setgid-biter
  på a.out-filer gir ingen ekstra rettigheter.
- i386: `sendmsg`/`recvmsg` og andre sokkelkall gjennom `socketcall` som
  trenger strukturkonvertering, gir feil (det finnes ingen sokler ennå);
  `ipc()` (SysV IPC) gir `ENOSYS`.
- Filposisjonslåser (`fcntl(F_SETLK)`) og `flock` er ikke-operasjoner.
- `/dev/fb0` har ingen driver ennå.
- Kjernen er ikke-preemptiv; lange kjerneoperasjoner kan gi forsinkelser for
  andre tråder på samme CPU.
- Én global kjøre-kø-lås; skalerer godt nok for 4 CPU-er, ikke for mange flere.
- Bare testet i QEMU (q35). Ekte maskinvare uten PS/2, 16550 eller ACPI virker
  ikke.
- ARM64 er ikke påbegynt.

## Tekniske notater

- `arch_prctl(ARCH_GET_FS/GS)` bør lese MSR-en direkte i stedet for
  lagret verdi.
- Varsling av forelderen ved stopp/fortsett leser `p->parent` uten
  `g_tree_lock` (kort kappløp ved samtidig omforeldring).
- Kompilatoradvarsler om ubrukte konstanter i `sys_poll.cpp`, `procfs.cpp`
  og `exec.cpp`.
