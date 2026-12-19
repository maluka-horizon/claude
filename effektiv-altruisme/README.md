# Effektiv altruisme – en lærebok

En norsk lærebok (78 sider, A4) om effektiv altruisme: hva det er, hvor ideene kommer fra, hvilke verktøy som brukes, de tre store problemområdene, hvordan man kan gi og velge karriere, og hvilken kritikk bevegelsen har møtt.

**[📄 Last ned PDF-en](effektiv-altruisme-laerebok.pdf)**

Boka er skrevet for elever i videregående skole, studenter og andre nysgjerrige, og krever ingen forkunnskaper. Hvert kapittel har læringsmål, faktabokser, eksempler, tankeeksperimenter, diskusjonsspørsmål, sammendrag og oppgaver (Forstå, Regn og Drøft). Bakerst finnes ordliste, løsningsforslag og kildeliste.

## Innhold

**Del I – Grunnlaget**

1. Hva er effektiv altruisme?
2. Røtter og historie
3. Verktøykassa: å sammenligne måter å hjelpe på
4. Å velge problem: omfang, forsømthet og løsbarhet

**Del II – Hovedområdene**

5. Global helse og fattigdom
6. Dyrs velferd
7. Langsiktighet og eksistensiell risiko

**Del III – Fra tanke til handling**

8. Å gi effektivt (med norske regler for skattefradrag)
9. Karriere: 80 000 timer

**Del IV – Kritikk og veien videre**

10. Kritikk og debatt
11. Effektiv altruisme i Norge og veien videre

Ordliste · Løsningsforslag · Kilder og videre lesning

## Om tallene

Tall og andre faktaopplysninger er kontrollert mot kildene bakerst i boka og gjelder per desember 2026. Kostnadsanslag, skatteregler og navn på organisasjoner endrer seg, så sjekk gjerne kildene før du bruker tallene videre. Teksten er skrevet med hjelp av Claude, en KI-assistent fra Anthropic.

## Bygge PDF-en selv

Boka er skrevet i HTML og satt med CSS for trykk ([WeasyPrint](https://weasyprint.org/)). Figurene tegnes som SVG i `kilde/figurer.py`.

```bash
pip install weasyprint
```

```bash
python kilde/bygg.py
```

PDF-en havner i `kilde/bygg/`. Skriften Inter må være installert på maskinen. Source Serif 4 lastes ned fra Google Fonts automatisk første gang.

| Fil | Innhold |
|---|---|
| `kilde/kapitler/*.html` | Teksten, ett kapittel per fil |
| `kilde/stil.css` | Sideoppsett og typografi |
| `kilde/figurer.py` | Figurer og diagrammer (SVG) |
| `kilde/bygg.py` | Nummererer kapitler, figurer og oppgaver, lager innholdsfortegnelse og kryssreferanser, og skriver PDF |
