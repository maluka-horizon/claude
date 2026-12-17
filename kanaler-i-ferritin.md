# Kanaler i ferritin: trefolds- og firefoldskanalene i FTN-1 og FTN-2 fra *Caenorhabditis elegans* sammenlignet med humant H-ferritin og andre ferritiner

*Fagrapport, 17. desember 2026*

**Grunnlag og avgrensning.** Rapporten bygger på fem prosjektdokumenter: hovedrapporten «Ionekanaler i ferritin» (versjon 2) og delanalysene P0 (korrigert elektrostatikk for trefoldskanalen), P1 (ekstern geometrikontroll og ny kjøring fra tom mappe), P2 (firefoldskanalen) og P3 (motivsøk på tvers av ferritiner og sammenstilling av motiv, poreåpning og hastighet). Alle tallverdier er hentet fra disse dokumentene. Det er ikke gjort nye struktur- eller elektrostatikkberegninger. Der rapporten regner ut differanser, forhold, spenn eller ladningssummer fra rapporterte verdier, er tallene merket «avledet». Filstier og figurnavn viser til prosjektets arbeidsmappe, som ikke ligger i dette repoet.

<!-- SAMMENDRAG -->

## 1 Innledning

Ferritin lagrer jern som et ferrimineral inne i et hult proteinskall av 24 underenheter med oktaedrisk symmetri. Skallet har åtte kanaler langs trefoldsaksene og seks langs firefoldsaksene. I underenheter av H-typen oksideres Fe²⁺ til Fe³⁺ i et ferroksidasesenter. Litteraturen i materialet knytter innpassasjen av Fe²⁺ særlig til trefoldskanalene (Takahashi og Kuyucak 2003; Behera og Theil 2014; Chandramouli et al. 2016). Firefoldskanalenes funksjon er lite belyst i det samme materialet.

Rundormen *C. elegans* har to ferritiner, FTN-1 og FTN-2. Ved 48 Fe²⁺ per proteinskall oksiderer FTN-2 Fe²⁺ omtrent ti ganger raskere enn FTN-1 og med tilsvarende hastighet som humant H-kjedeferritin (HuHF), selv om ferroksidaseligandene i de to rundormproteinene er identiske (Mubarak et al. 2023). Forfatterne foreslo at en åpen kanalinngang og tettere negativ ladning fremmer raskere innpassasje av Fe²⁺ i FTN-2. Rapporten undersøker i hvilken grad strukturelle og elektrostatiske egenskaper ved kanalene kan forklare denne forskjellen.

Ni analysepunkter gjennomgås først for trefoldskanalen (del I) og deretter for firefoldskanalen (del II):

1. rester som litteraturen knytter til porestrukturen
2. radiusprofiler, flaskehalsradier og porevolum i FTN-1 og FTN-2
3. rester, ladninger og potensial langs poreaksen, med FTN-2 som utgangspunkt
4. sammenligning av de relevante restene i FTN-1 og FTN-2 ved sekvensjustering
5. definisjon av kanalmotivet
6. kartlegging av motivet på HuHF-strukturen, med tilbakekobling til punkt 5 og atskillelse av kalibrering og uavhengig test
7. sammenhengen mellom motiv og porestørrelse
8. overførbarhet til andre homooligomere ferritiner, inkludert Mucorales
9. publiserte kinetikkdata med forsøksbetingelser, med skille mellom ferroksidasjon og direkte målt ionetransport

Del III sammenstiller funnene, drøfter hvorfor de statiske beregningene ikke forklarer hastighetsforskjellen og samler det gjenstående arbeidet. Hvert analysepunkt avsluttes med en kort angivelse av hva som gjenstår.

## 2 Materiale og metoder

### 2.1 Evidensnivåer

Utsagn i resultatdelene er merket etter grunnlag (tabell 1). For hver litteraturkilde er det angitt om fulltekst eller bare sammendrag er gjennomgått (tabell 2).

**Tabell 1.** Merking av evidensnivå.

| Merke | Betydning |
|---|---|
| **[Forsøk]** | Eksperimentelle data: publiserte målinger eller deponerte strukturmodeller |
| **[Beregning]** | Beregning utført i prosjektet |
| **[Litteraturberegning]** | Beregning eller simulering publisert av andre |
| **[Hypotese]** | Forklaring som ikke er testet |
| **[Uavklart]** | Åpent spørsmål eller uoverensstemmelse i grunnlaget |

### 2.2 Litteraturgrunnlag

**Tabell 2.** Litteratur som inngår i analysen.

| Kilde | Resultat som brukes | Materiale gjennomgått |
|---|---|---|
| Mubarak et al. 2023 | Strukturer og ferroksidasjonskinetikk for FTN-1 og FTN-2 | Fulltekst fra forfatterarkiv, uten tilleggsmateriale |
| Bugg et al. 2026a (*Dalton Trans.*) | Hastighetskonstanter for HuHF og humant mitokondrieferritin; HuHF D131N mister den raske oksidasjonsfasen | Fulltekst, uten figurer og tilleggsmateriale |
| Bugg et al. 2026b (*Angew. Chem.*) | E61A påvirker frigjøringen av Fe³⁺ fra ferroksidasesenteret | Sammendrag |
| Levi et al. 1996 | Substitusjoner ved D131/E134 i HuHF gir om lag 50 % aktivitet | Sammendrag |
| Behera og Theil 2014 | Karboksylater mellom kanalutløpet og ferroksidasesenteret er nødvendige for aktivitet | Sammendrag |
| Takahashi og Kuyucak 2003 | Elektrostatiske forhold fremmer passasje av Fe²⁺ gjennom trefoldskanalen | Sammendrag |
| Chandramouli et al. 2016, 2019 | Simuleringer av Fe²⁺-translokasjon i froskeferritin | Sammendrag |

Evidensgrunnlaget for de enkelte litteraturpåstandene er registrert i `data/literature/literature_evidence.csv`.

### 2.3 Strukturer og nummerering

**Tabell 3.** Hovedstrukturer.

| PDB | Protein | Metode og oppløsning | pH | Merknader |
|---|---|---|---|---|
| 3AJO | HuHF | Røntgendiffraksjon, 1,52 Å | 9,0 | 2 M MgCl₂; referansekoordinatsystem |
| 7A6A | HuHF K86Q | Kryo-EM, 1,15 Å | 7,6 | Replikat for HuHF |
| 7USN | FTN-1 | Røntgendiffraksjon, 1,79 Å | 5,0 | Ammoniumsulfat; eneste FTN-1-struktur i analysen |
| 7URH | FTN-2 | Røntgendiffraksjon, 1,47 Å (artikkel: 1,44 Å) | 6,6 (artikkel) | Fe modellert |
| 8CU8 | FTN-2 | Kryo-EM, 1,91 Å (artikkel: 1,89 Å) | 8,0 (PDB-oppføring) | Replikat for FTN-2 |

**[Beregning]** Alle fem modellene er 24-merer med oktaedrisk symmetri. For rundormens krystallstrukturer er Cα-RMSD mot 3AJO 0,62–0,76 Å. Sekvensidentiteten med HuHF er 55 % for FTN-1 og 61 % for FTN-2.

Rester angis med *C. elegans*-nummerering når ikke annet er oppgitt. HuHF-nummeret er 4 høyere ved trefoldsposisjonene og 7 høyere ved firefoldsposisjonene, slik at for eksempel Asp127 i FTN-2 svarer til Asp131 i HuHF, og Glu166 i FTN svarer til His173 i HuHF. Krystallene ble dyrket ved ulik pH og i ulike medier, noe som kan påvirke sidekjedenes konformasjoner. Artssammenligningen omfatter i tillegg tolv andre deponerte 24-merer (avsnitt I.7, I.8 og II.8).

### 2.4 Kanalgeometri

Kanalradius ble bestemt som radien til den største kulen som får plass i hvert plan vinkelrett på kanalaksen, med faste van der Waals-radier. Flaskehalsradius er minimumet langs aksen. Metoden ble kontrollert med et tredimensjonalt søk etter bredeste vei, med syntetiske geometrier og med CAVER 3.0.3 (Chovancova et al. 2012). CAVER ble kjørt på kanal 1 i hver struktur, bare for trefoldskanalen, med sonderadius 0,4 Å, skallradius 8 Å og skalldybde 2 Å. HOLE ble ikke kjørt fordi en Windows-versjon manglet i arbeidsmiljøet. En endring av alle atomradier med ±10 % endrer flaskehalsradius i trefoldskanalen med omtrent ±0,17 Å.

Hovedverdiene for trefoldskanalen er gjennomsnitt over flere symmetrirelaterte kanaler. Hovedverdiene for firefoldskanalen er gjennomsnitt over de seks kanalene innenfor det faste intervallet z = 36,75–57,25 Å, som dekker den innsnevrede delen av HuHF-kanalen. Symmetrirelaterte kanaler er kopier fra samme modell og utgjør derfor ett strukturelt datagrunnlag, ikke uavhengige replikater. Alle radier gjelder én statisk modell, og atomene behandles som harde kuler. Som referanse for et vannmolekyl brukes en radius på om lag 1,4 Å.

### 2.5 Elektrostatikk

Ladninger og radier ble tilordnet med PDB2PQR og PARSE-parametre (Dolinsky et al. 2004; Sitkoff et al. 1994), og potensialet ble løst med APBS (Jurrus et al. 2018) for hele 24-meren. Beregningene brukte linearisert Poisson–Boltzmann-ligning, dielektrisk konstant 4 i proteinet, ionestyrke 0,15 M og 298,15 K. Metallioner ble fjernet. Forsøkene det sammenlignes med, ble utført ved 20 °C (Mubarak et al. 2023) og 25 °C (Bugg et al. 2026a).

Amidorienteringene i de deponerte strukturene ble beholdt ved at hydrogenbindingsoptimaliseringen i PDB2PQR ble slått av (`--noopt`). Standardoptimaliseringen snudde Gln130 i FTN-1, slik at referanseberegningen for FTN-1 i første versjon av analysen brukte en mindre plausibel orientering (avsnitt I.3).

Protoneringstilstandene ble satt på to måter: med pKₐ fra modellforbindelser og med PROPKA (Olsson et al. 2011). Beregningene ble gjort ved pH 6,2, som tilsvarer forsøksbetingelsene hos Mubarak et al. (2023), og ved pH 7,0. Alle His-rester ble satt manuelt til enten nøytral tilstand eller ladning +1. Med pKₐ fra modellforbindelser er det bare His som avhenger av pH i kanalintervallet, og fordi His-tilstanden ble satt manuelt, er disse resultatene identiske ved pH 6,2 og 7,0. Kombinasjonene gir til sammen åtte betingelser.

For firefoldskanalen ble det samme oppsettet brukt med aksen rotert til en firefoldsakse. Hovedresultatene for firefoldskanalen gjelder pKₐ fra modellforbindelser, pH 6,2 og nøytral His.

Løseren ble kontrollert mot Coulomb- og Debye–Hückel-løsningene for en punktladning, med avvik innenfor 5 %. Randbetingelsene sdh og mdh i APBS ga 0,02 mV forskjell. Kontrollene validerer den numeriske løsningen, ikke proteinmodellen. Figurene `fig06`–`fig08` bygger på det opprinnelige oppsettet (pH 7,0 og standard amidoptimalisering). De er beholdt for å vise bidrag fra enkeltrester, effekter av substitusjoner og snitt gjennom kanalen.

### 2.6 Motiver og artssammenligning

Motivene angis som strenger med én bokstav per posisjon i HuHF-nummerering: 118, 122, 131, 134 og 135 i trefoldskanalen, 165, 169 og 173 i firefoldskanalen og 27, 34, 61, 62, 65, 107 og 141 i ferroksidasesenteret. Tegnet `-` betyr at posisjonen ikke ble identifisert. Variable posisjoner skrives med hakeparentes, for eksempel `[S/A/G/K]`.

Strukturene ble superponert på HuHF, og hver motivposisjon ble tilordnet romlig og kontrollert mot sekvensjustering. Prosedyren for firefoldsmotivet er dokumentert i detalj (avsnitt II.5). Artssammenligningen omfatter 15 eksperimentelt bestemte 24-merer, med én kanal av hver type per struktur. Den romlige tilordningen er usikker når Cα-RMSD for hovedkjeden mot HuHF overstiger omtrent 2,5 Å.

Mucorales-sekvensene ble hentet fra UniProt (UniProt Consortium 2025) som oppføringer med Pfam-domenet PF00210. Av 58 oppføringer ble 49 sekvenser med 140–260 rester beholdt, og AlphaFold DB (Jumper et al. 2021; Varadi et al. 2024) hadde modeller for 43 av dem. Modellene ble tilpasset HuHF-24-meren én kjede om gangen, uten konformasjonsendringer. Sekvensene ble gruppert med gjennomsnittlig kobling basert på parvis sekvensidentitet, og treet ble inspisert før det ble delt i seks klynger.

### 2.7 Validering og reproduserbarhet

- Alle 13 automatiserte tester bestod.
- Sekvensjustering og strukturell superponering ga samme tilordning ved alle sammenlignede trefolds- og firefoldsposisjoner i hovedproteinene.
- Hele arbeidsflyten ble kjørt på nytt fra en tom mappe, med ny nedlasting av alle inngangsstrukturer og sekvenser. Alle trinn hadde avslutningskode 0, og kjøringen tok omtrent 3,5 timer. Av 282 sammenlignede data- og resultatfiler var 281 byte for byte identiske med arbeidsprosjektet (antallet 282 er avledet). Den avvikende filen var `caver_profiles.csv`: profilen for 3AJO hadde 725 i stedet for 726 punkter, med største avvik 0,13 Å ved z ≈ 43 Å, utenfor flaskehalsen. Flaskehalsradiene fra CAVER var identiske. Årsaken ble ikke fastslått, selv om CAVER kjøres med fast startfrø.
- Tre filer lages utenfor arbeidsflyten: `results/kinetics/kinetics_evidence.csv`, som er manuelt sammenstilt fra litteraturen, og `results/electrostatics/validation/3AJO_baseline_boundary_{mdh,sdh}.csv`, som stammer fra en separat kontroll av randbetingelsene.
- Figurer og logger inngikk ikke i sammenligningen, og installasjon fra `environment.yml` ble ikke testet.
- Tre tidligere avvik ble rettet: en manglende resultatmappe stoppet første kjøring fra tom mappe, uten at testene fanget opp feilen. Rekkefølgen på atomnavn i `bottleneck_contacts` varierte mellom kjøringer. To sammendragsfiler var ikke regenerert etter P0.

## Del I – Trefoldskanalen

### I.1 Rester som litteraturen knytter til porestrukturen

Litteraturen i materialet peker på tre grupper av rester (tabell 4).

**Karboksylatparet Asp131/Glu134 i HuHF.** **[Forsøk]** Substitusjoner ved D131 og E134 gir om lag 50 % aktivitet (Levi et al. 1996, sammendrag). I prosjektets kinetikktabell er varianten registrert som D131A/E134A. **[Forsøk]** Substitusjonen D131N fjerner én karboksylatgruppe i kanalen og eliminerer den raske oksidasjonsfasen (Bugg et al. 2026a). Dette er det tydeligste eksperimentelle holdepunktet i materialet for at kjemien i kanalen påvirker ferroksidasjonskinetikken.

**Restene som skiller rundormproteinene.** **[Forsøk]** Mubarak et al. (2023) rapporterte strukturer og kinetikk for FTN-1 og FTN-2. **[Hypotese]** Forfatterne foreslår at en åpen inngang og tettere negativ ladning fremmer raskere innpassasje av Fe²⁺ i FTN-2. **[Beregning]** I prosjektets strukturdata svarer dette til Gly118 i FTN-2 mot Glu118 i FTN-1 ved inngangen (HuHF 122) og Asp127/Glu130 i FTN-2 mot Asn127/Gln130 i FTN-1 i innsnevringen (HuHF 131/134). **[Forsøk]** Varianten FTN-2 N106V følger villtypen ved 2 s og avviker etter 10 s (Mubarak et al. 2023). **[Beregning]** Asn106 ligger 18–20 Å fra trefoldsaksen, utenfor kanalveggen, og regnes derfor ikke som en porerest.

**Karboksylater mellom kanalutløpet og ferroksidasesenteret.** **[Forsøk]** I froskeferritin er bevarte karboksylater på skallets indre overflate nødvendige for aktivitet, og substitusjonene E57A og E136A gir lavere aktivitet (Behera og Theil 2014, sammendrag). Disse restene ligger utenfor selve poren, men på veien fra kanalutløpet til det katalytiske setet.

**[Litteraturberegning]** Elektrostatiske beregninger tilsier at forholdene i trefoldskanalen fremmer passasje av Fe²⁺ (Takahashi og Kuyucak 2003, sammendrag). Simuleringer av froskeferritin antyder at translokasjonen av Fe²⁺ er en dynamisk prosess med flere ioner (Chandramouli et al. 2016, 2019, sammendrag).

**Tabell 4.** Trefoldsposisjoner og litteraturgrunnlaget for dem.

| HuHF-posisjon | FTN-posisjon | HuHF | FTN-1 | FTN-2 | Grunnlag i materialet |
|---|---|---|---|---|---|
| 118 | 114 | His | His | His | Motivposisjon; ingen egne funksjonsdata |
| 122 (inngang) | 118 | Thr | Glu | Gly | Inngangens bredde; forfatternes hypotese (Mubarak et al. 2023) |
| 131 | 127 | Asp | Asn | Asp | Levi et al. 1996; Bugg et al. 2026a (D131N); Mubarak et al. 2023 |
| 134 | 130 | Glu | Gln | Glu | Levi et al. 1996; Mubarak et al. 2023 |
| 135 | 131 | Thr | Glu | Glu | Motivposisjon; Glu131 inngår i flaskehalsen i FTN-1 |

Prosjektets trefoldsmotiv omfatter alle fem posisjonene. Litteraturen i materialet gir funksjonsdata for posisjon 131 og 134, og posisjon 122 inngår i forfatternes forklaring for rundormparet. For posisjon 118 og 135 dokumenterer materialet bare den strukturelle plasseringen.

**Gjenstår.** Fulltekstene til Levi et al. (1996) og Behera og Theil (2014) bør gjennomgås for å fastslå substitusjoner, betingelser og effektstørrelser. Det samme gjelder Takahashi og Kuyucak (2003) og Chandramouli et al. (2016, 2019). Eventuelle funksjonsdata for posisjon 118 og 135 er ikke kartlagt.

### I.2 Radiusprofiler, flaskehalsradier og porevolum

**Tabell 5.** Geometri i trefoldskanalen. Verdiene er gjennomsnitt over symmetrirelaterte kanaler.

| Struktur | Flaskehalsradius (Å) | Radius langs bredeste vei (Å) | Innskrevet volum (Å³) | Rester ved flaskehalsen |
|---|---|---|---|---|
| HuHF 3AJO | 0,97 | 0,97 | 509 | Glu134 (HuHF) |
| HuHF 7A6A | 0,64 | 0,57 | 416 | Glu134 (HuHF) |
| FTN-1 7USN | 0,61 | 0,45 | 318 | Glu131 eller Asn127 |
| FTN-2 7URH | 0,90 | 0,86 | 737 | Glu130 |
| FTN-2 8CU8 | 1,21 | 1,12 | 788 | Glu130, Asp127 |

**Inngangen.** **[Beregning]** Ved inngangen når Glu118 i FTN-1 inn til 3,3 Å fra aksen, mens Gly118 i FTN-2 ligger 6,9 Å unna. Gjennomsnittlig radius i den ytre delen av kanalen er 2,5 Å i FTN-1, 4,4 Å i FTN-2 og 3,0 Å i HuHF. Forskjellene mellom FTN-1 og FTN-2 er 3,6 Å i minste avstand til aksen og 1,9 Å i gjennomsnittsradius (avledet). Begge er langt større enn følsomheten for atomradiene og variasjonen mellom modeller av samme protein. Forskjellen ved inngangen støttes av begge FTN-2-modellene og den ene FTN-1-modellen.

**Flaskehalsen.** **[Beregning]** FTN-1 har den trangeste flaskehalsen (0,61 Å), mens FTN-2 har 0,90 Å i 7URH og 1,21 Å i 8CU8. Forskjellen mellom FTN-2 (7URH) og FTN-1 er 0,29 Å. Til sammenligning er forskjellen 0,31 Å mellom de to FTN-2-modellene og 0,33 Å mellom de to HuHF-modellene (avledet). Forskjellen mellom proteinene er altså ikke større enn forskjellen mellom to modeller av samme protein, og støtten for en reell forskjell i flaskehalsradius er svak. Modellene skiller seg i metode, pH og krystallisasjonsmedium (tabell 3), og FTN-1 er representert ved én krystallform. I alle modellene er radius langs bredeste vei lik eller litt mindre enn flaskehalsradien fra plananalysen. Det er forenlig med at en gjennomgående vei må passere hvert plan. Avstanden mellom de to målene er størst i FTN-1 (0,16 Å; avledet).

**Porevolum.** **[Beregning]** Det innskrevne volumet er 318 Å³ i FTN-1, 737–788 Å³ i FTN-2 og 416–509 Å³ i HuHF. Volumet i FTN-2 er dermed 2,3–2,5 ganger større enn i FTN-1 (avledet). Dette er forenlig med den bredere ytre delen av kanalen i FTN-2.

**Ekstern kontroll med CAVER.** Tabell 6 sammenligner CAVER 3.0.3 med prosjektets metode for kanal 1 i hver struktur.

**Tabell 6.** Flaskehalsradius i kanal 1 målt med CAVER og prosjektets egen metode.

| PDB | Protein | CAVER (Å) | Egen metode (Å) | z ved flaskehalsen, CAVER (Å) | RMSD i kjerneregionen (Å) | Gjennomsnittlig avvik, CAVER − egen metode (Å) |
|---|---|---|---|---|---|---|
| 3AJO | HuHF | 1,10 | 0,97 | 51,1 | 0,14 | +0,13 |
| 7USN | FTN-1 | 0,50 | 0,59 | 45,4 | 0,17 | +0,12 |
| 7URH | FTN-2 | 1,04 | 0,91 | 51,5 | 0,13 | +0,13 |
| 8CU8 | FTN-2 (kryo-EM) | 1,37 | 1,24 | 52,7 | 0,15 | +0,15 |

**[Beregning]** Profilene har RMSD på 0,13–0,17 Å, og CAVER gir i gjennomsnitt 0,12–0,15 Å større radier. Ved selve flaskehalsen i FTN-1 gir CAVER likevel en mindre verdi enn prosjektets metode (0,50 mot 0,59 Å). Rangeringen er den samme med begge metodene: FTN-1 < FTN-2 (7URH) < HuHF (3AJO) < FTN-2 (8CU8). Begge metodene behandler atomene som harde kuler i én statisk modell, så sammenligningen kontrollerer målemetoden og ikke den strukturelle usikkerheten. Verdiene for kanal 1 avviker med opptil 0,03 Å fra gjennomsnittene over flere kanaler (0,59 mot 0,61 Å for 7USN, 0,91 mot 0,90 Å for 7URH og 1,24 mot 1,21 Å for 8CU8; avledet).

**Følsomhet og fysisk tolkning.** **[Beregning]** Når alle atomradier endres med ±10 %, endres flaskehalsradien med omtrent ±0,17 Å. Alle flaskehalsene er trangere enn et hydrert Fe²⁺-ion. **[Hypotese]** Passasje krever derfor sidekjedebevegelser, delvis dehydrering eller begge deler.

Profilene er vist i `fig01`, `fig09` og `fig10`. CAVER-resultatene ligger i `results/geometry/caver/caver_summary.csv` og `caver_profiles.csv`.

**Gjenstår.** Flere FTN-1-strukturer, for eksempel fra andre krystallformer, kryo-EM eller krystaller nær pH 6,2, trengs for å avgjøre om forskjellen i flaskehalsradius er reell. Radiusfordelinger fra molekyldynamikk kan vise hvor ofte kanalen åpner seg. HOLE eller MOLE kan brukes som en tredje metode.

### I.3 Rester, ladninger og potensial langs poreaksen

**FTN-2 som utgangspunkt.** **[Beregning]** Inngangen til trefoldskanalen i FTN-2 dannes av Gly118-ringen (HuHF 122). Denne ringen har ingen sidekjede og ligger 6,9 Å fra aksen. Innsnevringen dannes av Asp127- og Glu130-ringene (HuHF 131 og 134). Glu130 er flaskehalsresten i 7URH (z = 51,5 Å med CAVER), mens både Glu130 og Asp127 bidrar i 8CU8 (z = 52,7 Å). Motivet omfatter i tillegg His114 (HuHF 118) og Glu131 (HuHF 135). Materialet angir ikke hvor langs aksen disse to ringene ligger.

**FTN-1 sammenlignet med FTN-2.** **[Beregning]** FTN-1 har en ladet Glu118-ring ved inngangen og de nøytrale amidringene Asn127 og Gln130 i innsnevringen. Glu131 er felles for de to rundormproteinene. Flaskehalsen i FTN-1 dannes av Glu131 eller Asn127 og ligger ved z = 45,4 Å. Den ligger dermed 6–7 Å fra flaskehalsene i FTN-2 og HuHF (z = 51,1–52,7 Å) langs aksen (avledet).

**HuHF.** **[Beregning]** HuHF har Thr122 ved inngangen og Asp131/Glu134 i innsnevringen. Glu134 danner flaskehalsen i begge HuHF-modellene.

**Tabell 7.** Nettoladning (e) i de tre ringene ved HuHF-posisjon 122, 131 og 134. Hver ring består av tre symmetrirelaterte rester.

| Ring (HuHF-posisjon) | HuHF | FTN-1 | FTN-2 |
|---|---|---|---|
| 122 (inngang) | Thr 0 | Glu −3 | Gly 0 |
| 131 | Asp −3 (PROPKA 0) | Asn 0 | Asp −3 (PROPKA 0) |
| 134 | Glu −3 (PROPKA 0) | Gln 0 | Glu −3 (PROPKA 0) |
| Sum, pKₐ fra modellforbindelser (avledet) | −6 | −3 | −6 |
| Sum, PROPKA (avledet) | 0 | −3 | 0 |

I 8CU8 predikerer PROPKA at Glu130-ringen forblir ladet (−3). Ringen ved HuHF-posisjon 135, som er Glu131 i begge rundormproteinene, inngår ikke i tabellen.

**[Beregning]** Med pKₐ fra modellforbindelser har HuHF og FTN-2 −6 e i de tre ringene, mens FTN-1 har −3 e. PROPKA predikerer at Asp- og Glu-ringene ved posisjon 131 og 134 i HuHF og FTN-2 (7URH) er nøytrale. Da forsvinner ladningsforskjellen mellom FTN-1 og FTN-2 i innsnevringen, og FTN-1 får den største negative ladningen på grunn av Glu118. Protoneringen av de nærliggende karboksylatgruppene er derfor den største uavklarte faktoren i elektrostatikken. **[Hypotese]** Bundet Fe²⁺ forventes å favorisere den ioniserte formen. Dette ble ikke beregnet.

**Amidorienteringene i FTN-1.** Orienteringen av Asn127 og Gln130 bestemmer om amidets oksygen eller nitrogen vender mot aksen, og påvirker dermed potensialet. **[Beregning]** I den deponerte strukturen donerer Gln130 NE2 en hydrogenbinding til hovedkjedeoksygenet i Ala123 (2,85–2,95 Å). Dette gir god støtte for den deponerte orienteringen. For Asn127 er avstanden fra ND2 til Glu131 OE2 3,14 Å, med vinkelen CG–ND2···O 108° og oksygenet 0,9 Å utenfor amidplanet. Dette taler for den deponerte orienteringen, men støtten er bare moderat fordi både OD1 og ND2 har kontakt med vannmolekyler og har tilsvarende B-faktorer. Standardoptimaliseringen i PDB2PQR snudde Gln130, og referanseberegningen for FTN-1 i første versjon brukte derfor den mindre plausible orienteringen. Resultatene nedenfor bygger på de deponerte orienteringene.

**Tabell 8.** Gjennomsnittlig potensial langs aksen i kanalintervallet (mV).

| Protoneringsmodell | His | pH | HuHF | FTN-1 | FTN-2 |
|---|---|---|---|---|---|
| pKₐ fra modellforbindelser | Nøytral | 6,2 og 7,0 | −474 | −652 | −706 |
| pKₐ fra modellforbindelser | +1 | 6,2 og 7,0 | −164 | −348 | −487 |
| PROPKA | Nøytral | 6,2 | −44 | −397 | −242 |
| PROPKA | +1 | 6,2 | +266 | −92 | −21 |
| PROPKA | Nøytral | 7,0 | −44 | −627 | −261 |
| PROPKA | +1 | 7,0 | +266 | −322 | −40 |

P0 angir ikke eksplisitt hvilken FTN-2-modell potensialene gjelder.

- **[Beregning]** Rangeringen av rundormproteinene avhenger av protoneringsmodellen. Med pKₐ fra modellforbindelser har FTN-2 det mest negative kanalpotensialet, mens FTN-1 har det mest negative med PROPKA ved begge pH-verdiene.
- **[Beregning]** Under alle åtte betingelser har FTN-1 mer negativt gjennomsnittspotensial enn HuHF. FTN-1 er omtrent ti ganger langsommere enn FTN-2, mens HuHF og FTN-2 har tilsvarende hastighet. Det gjennomsnittlige kanalpotensialet følger derfor ikke de rapporterte ferroksidasjonshastighetene.
- **[Beregning]** Overgangen fra pKₐ fra modellforbindelser til PROPKA gjør gjennomsnittet 430 mV mindre negativt i HuHF, 464 mV mindre negativt i FTN-2 og 255 mV mindre negativt i FTN-1 (nøytral His, pH 6,2; avledet). Protonering av His gjør gjennomsnittet 219–310 mV mindre negativt, og effekten er minst i FTN-2 (avledet). Karboksylatenes protonering er dermed den største enkeltfaktoren.
- **[Beregning]** Med PROPKA blir FTN-1 230 mV mer negativ når pH øker fra 6,2 til 7,0. FTN-2 blir 19 mV mer negativ, mens HuHF er uendret (avledet). Fordi His-tilstanden ble satt manuelt, må endringen i FTN-1 skyldes én eller flere andre titrerbare grupper med PROPKA-pKₐ mellom 6,2 og 7,0. Materialet identifiserer ikke disse gruppene.
- **[Beregning]** Potensialer på flere hundre millivolt og opp mot voltområdet ligger utenfor området der en kontinuummodell med faste ladninger gir meningsfulle energier. Uttrykket 2eφ bør derfor ikke tolkes som bindingsenergi eller energibarriere. Som illustrasjon svarer −706 mV til 2eφ ≈ −136 kJ mol⁻¹ (avledet).
- **[Beregning]** I det opprinnelige oppsettet ga Asp/Glu → Asn/Gln uten strukturell relaksasjon mindre negativt potensial, mens de omvendte substitusjonene ga mer negativt potensial. Bare retningen på endringen er vurdert.

Korrigerte potensialkurver er vist i `fig11`, og punktverdiene ligger i `results/electrostatics/profiles/*__p0_*`. Figurene `fig02`–`fig04` gjelder pH 6,2 og nøytral His.

**Gjenstår.** Protoneringen av karboksylatringene bør beregnes med kobling mellom nærliggende grupper og med Fe²⁺ til stede, for eksempel med konstant-pH-molekyldynamikk. Andre mangler er en dekomposisjon per rest i det korrigerte oppsettet, potensialprofiler med restposisjoner langs aksen og en egen tabell for 8CU8. Det gjenstår også å identifisere gruppene som gir pH-følsomheten i FTN-1 og å undersøke tettheten rundt Asn127 og Gln130 i 7USN.

### I.4 Sekvensjustering av de relevante restene

**Tabell 9.** Trefoldsposisjonene i FTN-1 og FTN-2 etter sekvensjustering mot HuHF.

| HuHF-posisjon | FTN-posisjon | HuHF | FTN-1 | FTN-2 | Forskjell mellom FTN-1 og FTN-2 | Ladning per underenhet ved full ionisering, FTN-1 / FTN-2 (avledet) |
|---|---|---|---|---|---|---|
| 118 | 114 | His | His | His | Ingen | Avhenger av His-modellen |
| 122 (inngang) | 118 | Thr | Glu | Gly | Glu ↔ Gly | −1 / 0 |
| 131 | 127 | Asp | Asn | Asp | Asn ↔ Asp | 0 / −1 |
| 134 | 130 | Glu | Gln | Glu | Gln ↔ Glu | 0 / −1 |
| 135 | 131 | Thr | Glu | Glu | Ingen | −1 / −1 |

**[Beregning]** Sekvensjustering og strukturell superponering gir samme tilordning ved alle sammenlignede trefoldsposisjoner, med forskyvningen +4 til HuHF-nummereringen. Sekvensidentiteten med HuHF er 55 % for FTN-1 og 61 % for FTN-2.

**[Beregning]** FTN-1 og FTN-2 er forskjellige i tre av de fem motivposisjonene. Ved posisjon 127 og 130 er forskjellene isostere: FTN-1 har amidene Asn og Gln, mens FTN-2 og HuHF har karboksylatene Asp og Glu. Ved inngangen (posisjon 118) har FTN-1 Glu og FTN-2 Gly, og begge skiller seg fra Thr i HuHF. Ved posisjon 131 har begge rundormproteinene Glu, mens HuHF har Thr135. His er bevart ved posisjon 114 (HuHF 118).

**[Beregning]** Ved full ionisering av Asp og Glu og nøytral His bærer motivet −2 e per underenhet i FTN-1, −3 e i FTN-2 og −2 e i HuHF. Det tilsvarer −6, −9 og −6 e per kanal (avledet). FTN-1 og HuHF har altså samme motivladning, men den er plassert ulikt. I FTN-1 sitter ladningene ved inngangen og ved posisjon 131, mens de i HuHF sitter i innsnevringen ved 131 og 134. Med pKₐ fra modellforbindelser har FTN-1 likevel 178 mV mer negativt gjennomsnittspotensial enn HuHF (tabell 8; avledet). Forskjellen må derfor skyldes plasseringen av ladningene, rester utenfor motivet eller begge deler. Materialet skiller ikke mellom disse bidragene.

**[Forsøk]** Ferroksidaseligandene er identiske i FTN-1 og FTN-2 (Mubarak et al. 2023). Prosjektets motivstreng for ferroksidasesenteret er EYEEHEQ i begge proteinene, som i HuHF (tabell 11). **[Uavklart]** Proteinene skiller seg også ved mange posisjoner utenfor kanalene. Materialet oppgir verken den parvise sekvensidentiteten mellom FTN-1 og FTN-2 eller en fullstendig liste over forskjeller nær trefoldskanalen. Asn106 i FTN-2, som er endret i varianten N106V, ligger utenfor kanalveggen (avsnitt I.1).

**Gjenstår.** Parvis identitet mellom FTN-1 og FTN-2 og en liste over forskjellige rester innenfor en fast avstand fra trefoldskanalen. Listen bør også omfatte andre skall av rester, slik at forskjeller i kanalveggen kan skilles fra forskjeller ellers i proteinet.

### I.5 Definisjon av trefoldsmotivet

**Definisjon.** Trefoldsmotivet består av de fem kanalposisjonene HuHF 118, 122, 131, 134 og 135. Det skrives som en streng med én bokstav per posisjon i denne rekkefølgen. Posisjonene tilordnes romlig etter superponering på HuHF-24-meren (3AJO) og kontrolleres mot sekvensjustering.

**Tabell 10.** Trefoldsmotivet i hovedstrukturene og strukturenes rolle i analysen.

| Struktur | Protein | Motiv (118, 122, 131, 134, 135) | Rolle |
|---|---|---|---|
| 3AJO | HuHF | HTDET | Referansekoordinatsystem og nummerering |
| 7A6A | HuHF K86Q | HTDET (samme sekvens i motivposisjonene) | Replikat, ikke uavhengig |
| 7USN | FTN-1 | HENQE | Hovedprotein |
| 7URH | FTN-2 | HGDEE | Hovedprotein |
| 8CU8 | FTN-2 | HGDEE (samme sekvens) | Replikat, ikke uavhengig |
| 3KA3, 2JD6, 1EUM | Frosk M, *P. furiosus*, *E. coli* | HTDES, AEAEW, DMNNQ | Uavhengig test (avsnitt I.8) |

**Posisjonsnivå og kjemisk nivå.** Motivet beskrives på to nivåer. Posisjonsnivået angir hvor i kanalveggen restene sitter, fra inngangen ved posisjon 122 til innsnevringen ved 131, 134 og 135. Det kjemiske nivået angir hvilke rester som sitter der. Materialet viser tre hovedtyper:

- **Karboksylattypen** har Asp131/Glu134. Den finnes i HuHF, FTN-2 og de øvrige dyre- og plantestrukturene i artssammenligningen. Innenfor denne typen varierer posisjon 122 (Thr, Ser eller Gly) og posisjon 135 (Thr, Ser eller Glu).
- **Amidtypen** har Asn131/Gln134 og finnes i FTN-1. Den kombineres med Glu både ved inngangen (122) og ved posisjon 135.
- **Typer uten karboksylatparet** finnes i kiselalgen og de prokaryote strukturene. De varierer mye.

**Kjernen i motivet.** Ut fra punkt I.1–I.4 har to deler av motivet størst vekt. Karboksylatparet ved 131/134 er den delen med eksperimentelle funksjonsdata (HuHF D131N og substitusjoner ved D131/E134). Inngangsposisjonen 122 bærer den største geometriske forskjellen mellom FTN-1 og FTN-2. Posisjon 118 er His i alle dyre- og plantestrukturene i materialet, mens posisjon 135 skiller rundormproteinene (Glu) fra HuHF (Thr).

**Kalibrering og uavhengig test.** Materialet beskriver ikke i detalj hvilke strukturer som ble brukt til å fastsette trefoldsposisjonene, i motsetning til firefoldsmotivet (avsnitt II.5). Referansekoordinatsystemet 3AJO og hovedproteinene FTN-1 og FTN-2 behandles derfor som kalibreringsgrunnlag. Replikatene 7A6A og 8CU8 gjelder de samme proteinene og regnes ikke som uavhengige. Froskeferritin (3KA3), *P. furiosus* (2JD6) og *E. coli* (1EUM) utgjør det uavhengige testsettet i den opprinnelige analysen. Motivstrengene for de øvrige strukturene i artssammenligningen er anvendelser av motivet og ikke tester av det (avsnitt I.7 og I.8). Kartleggingen på HuHF ga ikke grunn til å endre definisjonen (avsnitt I.6).

**Gjenstår.** Trefoldsposisjonene bør spesifiseres skriftlig med koordinater, tilordningsregel og kontroller, slik det er gjort for firefoldsmotivet. Spesifikasjonen bør låses før en ny uavhengig test på strukturer som ikke er brukt i utviklingen.
