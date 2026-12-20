# Åpne oppgaver og kjente begrensninger

## Neste steg

1. Milepæl 5: `PT_INTERP`/glibc, tredjepartsbinærer fra Ubuntu (statiske og
   dynamiske), i386-programmer, a.out-laster.
2. Milepæl 6: PE-laster og Win32-delmengde.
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
- a.out-binærer gjenkjennes, men lastes ikke (`ENOEXEC`).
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
