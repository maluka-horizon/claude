# Fremdrift

Logg over hva som er gjort og verifisert, nyeste først. Formålet er at arbeidet
kan tas opp igjen fra en ny økt: les også [TODO.md](TODO.md).

## 20. desember 2026 (forts.)

**Linux-kompatibilitet (milepæl 5 i hovedsak ferdig) og første grønne vei mot CI.**

- i386-laget (`abi/linux/sys32.cpp`): rundt 150 kall videresendes direkte,
  resten konverterer 32-bits strukturer via et per-tråd-kjernevindu.
  Alle seks gjestetestene bygges også som i386-programmer (`t_*32`).
- Ubuntu 24.04-binærer fastlåst med SHA-256 (`tools/fetch-thirdparty.sh`),
  med sammenslått `/usr` i rotfilsystemet. `t_linux`: 5 statiske og 8
  dynamiske x86-64-programmer, i386 statisk og dynamisk, fire ABI-er samtidig.
- a.out-laster for OMAGIC, NMAGIC, ZMAGIC og QMAGIC (`exec/aout.cpp`) med
  `tools/mkaout.py` og `t_aout`.
- Feil funnet og rettet:
  - et adresserom ble frigitt mens en søskentråd fortsatt hadde det lastet på
    en annen CPU (Go-programmet `age` avslørte det ved avslutning)
  - `robust_list` med i386-oppsett (12 byte) ble ikke ryddet ved trådslutt
  - STAR-MSR-en hadde SYSRET-selektor uten RPL 3; på AMD ga det brukerens SS
    `0x20` og dobbel feil i kjernen ved første `iretq` — bare synlig med KVM
    i GitHub Actions, aldri under TCG (se TESTING.md)
  - en `iretq` som feiler på en ugyldig brukerramme (f.eks. ikke-kanonisk RIP
    fra `sigreturn`) ga kjernepanikk; nå SIGSEGV for prosessen
  - blokkerende `open()` av en FIFO kunne vente for alltid hvis motparten
    rakk å åpne og lukke først (også bare synlig med KVM; nå med
    åpningstellere som i Linux og en stresstest i `t_file`)
- `run_tests.py` skriver de siste seriell-linjene ved feil, slik at
  CI-feil kan diagnostiseres uten artefaktene.
- **Verifisert (TCG):** 38/38 testresultater, 771/771 gjestesjekker.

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
