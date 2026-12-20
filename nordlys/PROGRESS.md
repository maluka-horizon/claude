# Fremdrift

Logg over hva som er gjort og verifisert, nyeste først. Formålet er at arbeidet
kan tas opp igjen fra en ny økt: les også [TODO.md](TODO.md).

## 20. desember 2026

**Brukerland og automatisk testing (milepæl 3 ferdig, milepæl 4 i hovedsak).**

- musl 1.2.6 bygges for x86_64 og i386 (`tools/build-musl.sh`);
  kompilatorinnpakningen `nordlys-cc` lenker statisk og merker binærene.
- BusyBox 1.37.0 bygges med innpakningen (`tools/build-busybox.sh`,
  `userland/busybox/config.frag`).
- Eget `init` med testmodus, skall, opprydding og ordnet avslåing.
- Seks gjestetestprogrammer og en testløper; `tests/run_tests.py` med suitene
  guest (BIOS/ISO), uefi (OVMF/IMG) og shell.
- Feil funnet av testene og rettet i kjernen:
  - init-trådens første kjerneramme lå oppå TrapFrame-en øverst på
    stabelen → hopp til adresse 0 ved oppstart av init
  - stopp/fortsett av et barn økte ikke `child_events`, så `wait4(WUNTRACED)`
    sov videre
  - et signal med standardhandling «ignorer» som ventes på i
    `rt_sigtimedwait` ble forkastet (mangler `real_blocked` som i Linux)
- `/proc/sysrq-trigger` med tråddump (tilstand, ventested, systemkall,
  kjernestabel) til feilsøking.
- GitHub Actions-arbeidsflyt `.github/workflows/nordlys.yml`.
- **Verifisert:** 30/30 testresultater i de tre suitene, 368/368 gjestesjekker.

## Tidligere økter (19.–20. desember 2026)

- **Milepæl 1:** byggesystem med fastlåste avhengigheter, ISO/IMG, QEMU-skript.
- **Milepæl 2:** Limine-oppstart (BIOS og UEFI), GDT/IDT, buddy- og
  slab-allokator, sidetabeller, ACPI, LAPIC/IOAPIC, HPET/TSC, SMP med 4 CPU-er,
  seriell logg, framebuffer-konsoll med forhåndsrendret font, PS/2.
- **Milepæl 3:** planlegger, tidtakere, ventekøer, mutexer, prosesstabell,
  adresserom med COW og demand paging, ELF-lasting, signaler, VFS, tty/pty og
  Linux-systemkalllaget (227 numre for x86-64, i386-tabell via `int 0x80`).
  Kjernens selvtester ved oppstart (`selftest`).
