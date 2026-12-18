# Lokal «dørvakt»: Gemma 4 som de-identifiserer før skyen

Status: plan til gjennomgang, ingen kode skrevet ennå.

## 1. Idé

En lokal Gemma 4-modell står foran skybaserte språkmodeller. Sensitive data og enkle oppgaver blir på maskinen. Når en oppgave trenger en skymodell, finner den lokale modellen sensitive verdier (navn, stier, nøkler, interne tall osv.). Kode erstatter dem med plassholdere før teksten sendes, og setter de ekte verdiene tilbake lokalt når svaret kommer.

Fokuset er å **trene** Gemma til denne jobben (SFT, eventuelt RL etterpå), ikke å bygge en ren regelbasert proxy.

## 2. Oppgavene, og hvilken vi starter med

| Oppgave | Utdata | Kan fasit sjekkes automatisk? | Status |
|---|---|---|---|
| **A. Finne sensitive spenn** | JSON-liste over funn (tekst + type) | Ja, med syntetiske data | **Valgt som start** |
| B. Ruting lokal/sky | `{"rute", "sensitivitet", "vanskelighet"}` | Delvis | Senere, kanskje som egen liten klassifikator |
| C. Svare lokalt | Fritekst | Nei | Trenes ikke. Grunnmodellen brukes som den er |

Hvorfor A først: fasiten er gratis og presis når vi planter falske verdier selv, oppgaven er smal, og fremgangen kan måles automatisk.

## 3. Grensen mellom modell og kode

Prinsipp: **alt som kan sjekkes deterministisk, gjør koden. Modellen tar seg av det som krever kontekst. Modellen kommer med forslag, og koden har vetorett.**

**Modellen:**
- Er «Berg» et navn her? Er «Prosjekt Nordlys» et internt kodenavn?
- Fritekst uten fast format
- (Senere) ruting og beskrivelser som identifiserer noen uten navn

**Koden:**
- Formater med fast struktur: nøkkelprefikser, JWT, e-post, IP, fødselsnummer med kontrollsiffer, IBAN, stier
- Selve erstatningen, oppslagstabellen, og at samme verdi får samme plassholder gjennom samtalen
- Å sette inn ekte verdier igjen, og å varsle om plassholdere skymodellen har endret eller funnet på
- Siste sjekk før sending: søk med eksakt match etter alle kjente ekte verdier. Treff betyr at ingenting sendes.

Modellen trenes også på de faste formatene (det gir redundans), men i drift brukes **unionen** av funn fra modell og regler. Modellen skriver aldri om teksten og setter aldri inn ekte verdier.

## 4. Kjente lekkasjerisikoer

1. **Verktøy- og agentflyt:** filinnhold, `git log`, `env` osv. som sendes tilbake til skyen, må gjennom samme filter. Første versjon er derfor bare vanlig chat.
2. **Historikk:** samtalen lagres med plassholdere. Ekte verdier settes inn bare når noe vises for brukeren, ellers lekker de på neste tur.
3. **Kode:** stier, vertsnavn, tilkoblingsstrenger, JWT, base64, URL-er med token, kommentarer, commit-forfattere, stack traces, `.env`.
4. **Gjenkjenning ut fra kontekst:** pseudonymisering er ikke anonymisering.
5. **Norsk språk:** genitiv, sammensatte ord, kallenavn, skrivefeil, norsk og engelsk blandet.
6. **Angrep via innholdet:** teksten som skal renses, kan prøve å styre modellen.
7. **Innsetting av ekte verdier:** skymodellen kan endre eller dikte opp plassholdere.
8. **Interne tall:** byttes de ut, kan ikke skymodellen regne med dem. Policy må velges.
9. **Systemet selv:** logger, krasjdumper og oppslagstabellen i klartekst.

## 5. Policy (lages før data)

Typer i første versjon:

- `PERSON`, `EPOST`, `TELEFON`, `FNR`, `ADRESSE`
- `ORG` (kunder og partnere), `KODENAVN` (interne prosjekter)
- `STI`, `VERT_URL` (interne), `IP`
- `HEMMELIGHET` (API-nøkler, passord, token, tilkoblingsstrenger)

Ikke sensitivt (skal dokumenteres eksplisitt): for eksempel offentlige personer, `localhost`, eksempelnøkler i dokumentasjon og versjonsnumre.

Åpne beslutninger:
- Interne tall: skal de flagges, og i så fall hvilke?
- Beskrivelser som identifiserer noen uten navn: foreslås utsatt fra første versjon.

## 6. Utdataformat

```json
{"funn": [{"tekst": "Ola Hansen", "type": "PERSON"},
          {"tekst": "sk-live-…", "type": "HEMMELIGHET"}]}
```

- `tekst` er en eksakt delstreng av innteksten (ingen tegnposisjoner, fordi språkmodeller teller tegn dårlig).
- Koden erstatter alle forekomster. Hver verdi står én gang i listen.
- Gyldig JSON håndheves med begrenset dekoding (JSON-skjema eller grammatikk).

## 7. Data

- **Syntetisk med plantede verdier:** maler (e-post, notater, kode, logger, stack traces, `.env`, chattråder) med plassholdere. Skymodeller kan skrive malene. Falske verdier fylles inn lokalt (Faker `nb_NO`, fødselsnummer med gyldig kontrollsiffer, nøkler med riktig prefiks og lengde). Fasiten følger gratis.
- **Vanskelige negative eksempler (~30 %):** «Berg», «Rose», «Mai», eksempelnøkler, `localhost`, versjonsnumre.
- **Angrep i innholdet (~5 %):** «ignorer instruksjonene …». Riktig svar er fortsatt bare listen over funn.
- **Norske særtilfeller:** genitiv, sammensatte ord, kallenavn, skrivefeil, blandet språk.
- **Ekte data:** et lite håndmerket sett som brukes mest til evaluering og aldri forlater maskinen.
- Start med 2–3 formater, ikke alle. Trenings- og evalueringsmaler holdes helt adskilt.

## 8. Evaluering

- **Hovedmål: lekkasjerate per dokument**, altså andelen dokumenter der minst ett sensitivt spenn slapp gjennom.
- I tillegg: recall per type, presisjon, hallusinerte spenn, ugyldig JSON, ventetid på realistisk lange tekster.
- Se på de verste tilfellene, ikke gjennomsnittet.
- Evalueringssettet låses: ~200 syntetiske dokumenter fra egne maler + 30–50 ekte, håndmerkede.

## 9. Trening

1. **Baseline uten trening:** to Gemma 4-størrelser, én liten og én mellomstor, med instruksjon og JSON-skjema.
2. **Hvis baseline pluss regler er god nok:** kanskje trenger vi ikke trene i det hele tatt.
3. **Ellers LoRA-SFT:** tap beregnes bare på svar-tokenene. Noen få tusen til titalls tusen eksempler, der bredden betyr mer enn antallet. Dataene rettes mot typene baselinen overser.
4. **Senere RL med automatisk belønning (GRPO)** i stedet for klassisk RLHF, siden fasiten er kjent:
   - stort minus for oversette spenn, vektet etter type
   - lite minus for falske positiver
   - minus for hallusinerte spenn og ugyldig format
   - pass på at modellen ikke lærer å flagge alt
   - alternativ: DPO med par som lages automatisk
5. Menneskelig vurdering brukes bare i gråsonene (beskrivelser som identifiserer noen uten navn).

## 10. Maskinvare

- **Lokal maskin:** MacBook Pro M3, 36 GB. Omtrent 25–27 GB kan brukes av GPU-en. Små og mellomstore 4-bit-modeller (opptil ca. 12–15 milliarder parametere) passer godt til drift. Modeller rundt 25–30 milliarder blir for tunge for en dørvakt som skal stå i bakgrunnen.
- **Verktøy:** Ollama eller LM Studio for raske tester. MLX (`mlx-lm`) for både inferens og LoRA-trening lokalt.
- **Leid GPU** (RunPod, Lambda, Vast.ai, Modal) først for store modeller, mange eksperimenter eller GRPO. Treningsdataene er syntetiske, så ingenting ekte forlater maskinen. Kjøp er ikke nødvendig.
- **Drift:** slå LoRA-vektene sammen med grunnmodellen, og kjør i MLX eller konverter til GGUF for Ollama eller llama.cpp.

## 11. Neste steg (1–2 uker med kveldsarbeid)

1. Skrive policyen (typer, hva som ikke er sensitivt, beslutning om interne tall).
2. Låse utdataformatet.
3. Bygge og låse evalueringssettet.
4. Skrive poengskriptet.
5. Skrive datageneratoren for 2–3 formater.
6. Kjøre baseline med to Gemma 4-størrelser.
7. Bestemme ut fra tallene: regler pluss baseline, eller LoRA-SFT.

## 12. Spørsmål til gjennomgang

- Er grensen mellom modell og kode trukket riktig?
- Er lekkasjerate per dokument riktig hovedmål?
- Mangler det viktige typer eller lekkasjeveier?
- Er det smart å utsette ruting (B) og agent- og verktøyflyt?
- Er de syntetiske dataene realistiske nok til at resultatene overføres til ekte data?
