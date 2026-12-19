#!/usr/bin/env python3
"""Bygger «Effektiv altruisme – en lærebok» fra HTML-kildene til PDF.

Bruk:  python bygg.py [utfil.pdf]

Krever WeasyPrint (pip install weasyprint) og skriftene Inter og Source Serif 4.
Source Serif 4 lastes ned fra Google Fonts til mappen fonter/ hvis den mangler.
Inter må være installert på systemet (https://rsms.me/inter/).
"""
import html
import os
import re
import sys
import urllib.request
from pathlib import Path

ROT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROT))
from figurer import FIGURER  # noqa: E402

TITTEL = "Effektiv altruisme – en lærebok"
NNBSP = "\u202f"  # smalt, hardt mellomrom


# ------------------------------------------------------------------ skrifter
def hent_skrifter():
    mappe = ROT / "fonter"
    mappe.mkdir(exist_ok=True)
    trengs = ["SourceSerif4-400.ttf", "SourceSerif4-400i.ttf", "SourceSerif4-600.ttf",
              "SourceSerif4-600i.ttf", "SourceSerif4-700.ttf"]
    if all((mappe / f).exists() for f in trengs):
        return
    url = ("https://fonts.googleapis.com/css2?family=Source+Serif+4:ital,opsz,wght@"
           "0,8..60,400;0,8..60,600;0,8..60,700;1,8..60,400;1,8..60,600&display=swap")
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/4.0"})
    css = urllib.request.urlopen(req, timeout=30).read().decode()
    for m in re.finditer(r"font-style:\s*(\w+);\s*font-weight:\s*(\d+);.*?src:\s*url\((https://[^)]+)\)", css, re.S):
        stil, vekt, kilde = m.groups()
        navn = f"SourceSerif4-{vekt}{'i' if stil == 'italic' else ''}.ttf"
        (mappe / navn).write_bytes(urllib.request.urlopen(kilde, timeout=60).read())
        print("lastet ned", navn)


# --------------------------------------------------------------- hjelpere
def slug(s):
    s = s.lower()
    for a, b in [("æ", "ae"), ("ø", "o"), ("å", "a"), ("é", "e")]:
        s = s.replace(a, b)
    s = re.sub(r"<[^>]+>", "", s)
    s = re.sub(r"[^a-z0-9]+", "-", s).strip("-")
    return s[:48]


def ren_tekst(s):
    return html.unescape(re.sub(r"<[^>]+>", "", s)).strip()


def typografi(doc):
    """Harde mellomrom i tall (610 000, 10 %) – bare i tekst, ikke i tagger/attributter."""
    deler = re.split(r"(<[^>]+>)", doc)
    i_svg = False
    for i, d in enumerate(deler):
        if d.startswith("<"):
            if d.startswith("<svg"):
                i_svg = True
            elif d.startswith("</svg"):
                i_svg = False
            continue
        if i_svg or not d.strip():
            continue
        forrige = None
        while forrige != d:
            forrige = d
            d = re.sub(r"(\d) (\d{3})(?!\d)", rf"\1{NNBSP}\2", d)
        d = re.sub(r"(\d) %", rf"\1{NNBSP}%", d)
        d = re.sub(r"(\d) (kr|kroner|USD|dollar|millioner|milliarder|år|uker|timer|ganger|liv|laks|dyr)\b", "\\1\u00a0\\2", d)
        d = re.sub(r"\b(s\.|nr\.|kap\.) (\d)", "\\1\u00a0\\2", d)
        d = re.sub(r"§ (\d)", "§\u00a0\\1", d)
        deler[i] = d
    return "".join(deler)


# ------------------------------------------------------------------ bygging
def bygg(utfil):
    kilder = sorted((ROT / "kapitler").glob("*.html"))
    doc = "\n".join(k.read_text(encoding="utf-8") for k in kilder)

    # 1) Figurer (SVG)
    def sett_inn_svg(m):
        navn = m.group(1)
        return FIGURER[navn]()
    doc = re.sub(r"<!--SVG:([\w-]+)-->", sett_inn_svg, doc)

    etiketter = {}      # id -> (type, nummer)
    innhold = []        # (nivå, id, nummer, tittel)
    kap = 0

    # 2) Del-sider: samle tittel og tekst, fylles ut etter at kapitlene er nummerert
    deler = []

    def merk_del(m):
        attrs, kropp = m.group(1), m.group(2)
        rom = re.search(r'data-del="([^"]+)"', attrs).group(1)
        tittel = re.search(r'data-tittel="([^"]+)"', attrs).group(1)
        did = f"del-{rom.lower()}"
        deler.append({"rom": rom, "tittel": tittel, "id": did, "kapitler": []})
        return f'<section class="del" id="{did}"><!--DEL:{rom}-->{kropp}</section>'
    doc = re.sub(r'<section class="del"([^>]*)>(.*?)</section>', merk_del, doc, flags=re.S)

    # 3) Kapitler, avsnitt, figurer, tabeller og oppgaver
    biter = re.split(r'(<section class="(?:kapittel|bakstoff|forstoff)"[^>]*>)', doc)
    ut = [biter[0]]
    aktiv_del = None
    sist_del = None
    for i in range(1, len(biter), 2):
        start, kropp = biter[i], biter[i + 1]
        # finn hvilken del vi er i (siste del-markør før denne biten)
        for m in re.finditer(r"<!--DEL:([IVX]+)-->", ut[-1] if ut else ""):
            aktiv_del = m.group(1)
        klasse = re.search(r'class="(\w+)"', start).group(1)
        sid = re.search(r'id="([^"]+)"', start).group(1)
        tittel = re.search(r'data-tittel="([^"]+)"', start).group(1)
        if klasse == "kapittel":
            kap += 1
            etiketter[sid] = ("kapittel", str(kap))
            if aktiv_del and aktiv_del != sist_del:
                d = next(d for d in deler if d["rom"] == aktiv_del)
                innhold.append(("del", d["id"], d["rom"], d["tittel"]))
                sist_del = aktiv_del
            innhold.append(("kap", sid, str(kap), tittel))
            for d in deler:
                if d["rom"] == aktiv_del:
                    d["kapitler"].append((kap, sid, tittel))
            topp = (f'<header class="kap-topp"><div class="kap-nr" style="string-set: kapnr \'Kapittel {kap}\'">'
                    f'<span class="ord">Kapittel</span><span class="tall">{kap}</span></div>'
                    f'<h1 id="{sid}-h" style="bookmark-label: \'{kap}  {html.escape(tittel)}\'">{tittel}</h1>')
            m = re.match(r'\s*(<p class="ingress">.*?</p>)', kropp, re.S)
            if m:
                topp += m.group(1)
                kropp = kropp[m.end():]
            topp += "</header>"
            kropp = topp + kropp

            # avsnitt (h2) utenom oppgaveoverskriften
            sek = 0

            def nummerer_h2(m):
                nonlocal sek
                attrs, tekst = m.group(1), m.group(2)
                if 'class="unr"' in attrs:
                    return m.group(0)
                sek += 1
                nr = f"{kap}.{sek}"
                hid = re.search(r'id="([^"]+)"', attrs)
                hid = hid.group(1) if hid else f"k{kap}-{slug(tekst)}"
                etiketter[hid] = ("avsnitt", nr)
                innhold.append(("sek", hid, nr, ren_tekst(tekst)))
                return (f'<h2 id="{hid}" style="bookmark-label: \'{nr}  {html.escape(ren_tekst(tekst))}\'">'
                        f'<span class="nr">{nr}</span>{tekst}</h2>')
            kropp = re.sub(r"<h2([^>]*)>(.*?)</h2>", nummerer_h2, kropp, flags=re.S)

            fig = tab = 0

            def nummerer_figur(m):
                nonlocal fig, tab
                attrs, kropp_f = m.group(1), m.group(2)
                fid = re.search(r'id="([^"]+)"', attrs)
                if "tabell" in attrs:
                    tab += 1
                    nr, ord_ = f"{kap}.{tab}", "Tabell"
                else:
                    fig += 1
                    nr, ord_ = f"{kap}.{fig}", "Figur"
                if fid:
                    etiketter[fid.group(1)] = (ord_.lower(), nr)
                kropp_f = kropp_f.replace("<figcaption>", f'<figcaption><span class="fnr">{ord_} {nr}</span>', 1)
                return f"<figure{attrs}>{kropp_f}</figure>"
            kropp = re.sub(r"<figure([^>]*)>(.*?)</figure>", nummerer_figur, kropp, flags=re.S)

            onr = 0

            def nummerer_oppgave(mm):
                nonlocal onr
                onr += 1
                attrs = mm.group(1)
                oid = re.search(r'id="([^"]+)"', attrs)
                if oid:
                    etiketter[oid.group(1)] = ("oppgave", f"{kap}.{onr}")
                return f'<li class="o"{attrs}><span class="onr">{kap}.{onr}</span>'
            kropp = re.sub(r'<li class="o"([^>]*)>', nummerer_oppgave, kropp)
        else:
            innhold.append(("bak" if klasse == "bakstoff" else "for", sid, "", tittel))
            topp = (f'<h1 id="{sid}-h" class="tom-kapnr" style="string-set: kaptittel \'{html.escape(tittel)}\', '
                    f'kapnr \'\'">{tittel}</h1>')
            kropp = topp + kropp
        ut.append(start)
        ut.append(kropp)
    doc = "".join(ut)

    # 4) Del-sider
    for d in deler:
        liste = "".join(
            f'<li><span class="knr">{k}</span><a href="#{sid}-h">{t}</a></li>' for k, sid, t in d["kapitler"])
        topp = (f'<!--SVG:del-{d["rom"]}--><div class="del-innhold"><div class="del-nr">Del {d["rom"]}</div>'
                f'<h1 class="del-tittel" id="{d["id"]}-h" style="string-set: kaptittel \'\', kapnr \'\'">{d["tittel"]}</h1>')
        doc = doc.replace(f'<!--DEL:{d["rom"]}-->', topp, 1)
        doc = doc.replace(f'<!--DELKAP:{d["rom"]}-->', f'<ul class="del-kapitler">{liste}</ul></div>', 1)
    doc = re.sub(r"<!--SVG:([\w-]+)-->", sett_inn_svg, doc)

    # 5) Innholdsfortegnelse
    toc = []
    for niva, iid, nr, t in innhold:
        if niva == "del":
            toc.append(f'<div class="t-del">Del {nr} · {t}</div>')
        elif niva == "kap":
            toc.append(f'<a class="t-kap" href="#{iid}-h"><span class="knr">{nr}</span>{t}</a>')
        elif niva == "sek":
            toc.append(f'<a class="t-sek" href="#{iid}"><span class="snr">{nr}</span>{t}</a>')
        elif niva == "bak":
            toc.append(f'<a class="t-bak" href="#{iid}-h">{t}</a>')
    doc = doc.replace("<!--INNHOLD-->", "\n".join(toc))

    # 6) Kryssreferanser
    def ref(m):
        attrs, mal = m.group(1), m.group(2)
        mal_id = mal.lstrip("#")
        if mal_id not in etiketter:
            if os.environ.get("UTKAST"):
                return '<span class="ref">??</span>'
            raise SystemExit(f"Ukjent kryssreferanse: {mal}")
        typ, nr = etiketter[mal_id]
        tekst = f"{typ} {nr}"
        if "stor" in attrs:
            tekst = tekst[0].upper() + tekst[1:]
        href = f"#{mal_id}-h" if typ == "kapittel" else mal
        return f'<a class="ref" href="{href}">{tekst}</a>'
    doc = re.sub(r'<a class="ref([^"]*)" href="([^"]+)"></a>', ref, doc)

    # kapittel-id-er i siderefs peker på overskriften
    doc = re.sub(r'<a class="sideref" href="#(kap-[^"]+)"></a>',
                 lambda m: f'<a class="sideref" href="#{m.group(1)}-h"></a>' if m.group(1) in etiketter else m.group(0),
                 doc)

    doc = typografi(doc)

    mal = (ROT / "mal.html").read_text(encoding="utf-8")
    full = mal.replace("<!--DOKUMENT-->", doc)
    (ROT / "bygg").mkdir(exist_ok=True)
    (ROT / "bygg" / "bok.html").write_text(full, encoding="utf-8")

    # kontroll: alle lenker skal ha mål
    ider = set(re.findall(r'id="([^"]+)"', full))
    mangler = sorted({h for h in re.findall(r'href="#([^"]+)"', full) if h not in ider})
    if mangler and not os.environ.get("UTKAST"):
        raise SystemExit(f"Lenker uten mål: {mangler}")

    import weasyprint
    weasyprint.HTML(string=full, base_url=str(ROT)).write_pdf(
        utfil, pdf_variant=None, uncompressed_pdf=False, presentational_hints=True)
    print("skrev", utfil)


if __name__ == "__main__":
    hent_skrifter()
    bygg(sys.argv[1] if len(sys.argv) > 1 else str(ROT / "bygg" / "effektiv-altruisme-laerebok.pdf"))
