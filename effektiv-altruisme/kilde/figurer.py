"""SVG-figurer til «Effektiv altruisme – en lærebok».

Alle figurer tegnes i millimeter (viewBox i mm), slik at skriftstørrelser
kan regnes direkte: 1 pt = 0,3528 mm.
"""
import math

PT = 0.3528  # mm per punkt

BLEKK = "#1c2229"
BLEKK2 = "#5a6470"
MARINE = "#0e3d7e"
BLAA = "#257de0"          # kategorisk spor 1 / sekvensiell 450
BLAA_LYS = "#edf4fd"
BLAA_STREK = "#b6d5f8"
ORANSJE = "#f47230"
ORANSJE_MORK = "#a8481a"
AKSE = "#c2c2c2"
GRID = "#e7e7e7"
SANS = "Inter, sans-serif"


def _svg(w, h, innhold, klasse=""):
    k = f' class="{klasse}"' if klasse else ""
    return (f'<svg xmlns="http://www.w3.org/2000/svg"{k} width="{w}mm" height="{h}mm" '
            f'viewBox="0 0 {w} {h}" font-family="{SANS}">{innhold}</svg>')


def _tekst(x, y, s, pt=7.4, vekt=400, farge=BLEKK, anker="start", ekstra=""):
    return (f'<text x="{x:.2f}" y="{y:.2f}" font-size="{pt*PT:.3f}" font-weight="{vekt}" '
            f'fill="{farge}" text-anchor="{anker}" {ekstra}>{s}</text>')


# ---------------------------------------------------------------- omslag
def omslag():
    """Konsentriske ringer: den moralske sirkelen som utvides."""
    cx, cy = 156, 236
    radier = [10, 22, 35, 49, 64, 80, 97]
    deler = []
    for i, r in enumerate(radier):
        op = 0.62 - i * 0.07
        deler.append(f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="#ffffff" '
                     f'stroke-opacity="{op:.2f}" stroke-width="0.35"/>')
    # prikker på ringene: flere jo lenger ut
    import random
    rnd = random.Random(7)
    for i, r in enumerate(radier[1:], start=1):
        n = 2 + i * 2
        start = rnd.uniform(0, 360)
        for k in range(n):
            a = math.radians(start + k * 360 / n + rnd.uniform(-12, 12))
            x, y = cx + r * math.cos(a), cy + r * math.sin(a)
            op = 0.9 - i * 0.08
            deler.append(f'<circle cx="{x:.2f}" cy="{y:.2f}" r="1.05" fill="#ffffff" fill-opacity="{op:.2f}"/>')
    # én fremhevet prikk ytterst
    a = math.radians(-128)
    deler.append(f'<circle cx="{cx + radier[-1]*math.cos(a):.2f}" cy="{cy + radier[-1]*math.sin(a):.2f}" '
                 f'r="2.1" fill="{ORANSJE}"/>')
    deler.append(f'<circle cx="{cx}" cy="{cy}" r="3.2" fill="{ORANSJE}"/>')
    return _svg(210, 297, "".join(deler), "omslag-kunst")


def del_kunst(romertall):
    """Bakgrunn for del-sidene: stort, svakt romertall og ringer."""
    deler = []
    cx, cy = 210, 0
    for i, r in enumerate([28, 46, 64, 82]):
        deler.append(f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="#ffffff" '
                     f'stroke-opacity="{0.28 - i*0.05:.2f}" stroke-width="0.35"/>')
    return _svg(210, 297, "".join(deler), "del-kunst")


# ---------------------------------------------------------- moralsk sirkel
def moralsk_sirkel():
    w, h = 158, 86
    cx, cy = 79, 82
    radier = [12, 22, 32, 42, 52, 62, 72]
    farger = ["#0e3d7e", "#1757ac", "#2370cd", "#257de0", "#519ced", "#6aabf1", "#84b9f3"]
    tekstfarge = ["#ffffff"] * 4 + ["#0b0b0b"] * 3
    etiketter = ["Meg selv", "Familie og venner", "Lokalsamfunnet", "Landet mitt",
                 "Alle mennesker i dag", "Framtidige generasjoner", "Dyr som kan føle"]
    deler = []
    for r, f in reversed(list(zip(radier, farger))):
        deler.append(f'<path d="M {cx - r} {cy} A {r} {r} 0 0 1 {cx + r} {cy} Z" fill="{f}" '
                     f'stroke="#ffffff" stroke-width="0.6"/>')
    forrige = 0
    for r, s, tf in zip(radier, etiketter, tekstfarge):
        midt = (forrige + r) / 2 if forrige else r * 0.48
        y = cy - midt + 1.4
        deler.append(_tekst(cx, y, s, pt=7.3, vekt=600 if forrige == 0 else 500, farge=tf, anker="middle"))
        forrige = r
    # grunnlinje
    deler.append(f'<line x1="{cx-76}" y1="{cy+0.3}" x2="{cx+76}" y2="{cy+0.3}" stroke="{AKSE}" stroke-width="0.25"/>')
    return _svg(w, h, "".join(deler))


# ------------------------------------------------------- GiveWell-søylene
def givewell():
    """Kostnad per reddet liv, GiveWells fire toppanbefalinger (gjennomsnitt 2022–2024)."""
    rader = [
        ("Helen Keller Intl", "Vitamin A-tilskudd", 3500),
        ("Malaria Consortium", "Forebyggende malariamedisin (SMC)", 4000),
        ("New Incentives", "Insentiver til barnevaksinasjon", 4500),
        ("Against Malaria Foundation", "Myggnett med insektmiddel", 5500),
    ]
    w = 158
    x0, x1 = 66.0, 146.0          # søyleområde
    maks = 6000
    topp = 9.0
    radh = 12.0
    tykk = 5.6
    h = topp + radh * len(rader) + 3
    deler = [_tekst(x0, 4.6, "Anslått kostnad per reddet liv, USD", pt=7.2, vekt=500, farge=BLEKK2)]
    for i, (navn, prog, verdi) in enumerate(rader):
        yc = topp + radh * i + radh / 2
        deler.append(_tekst(0, yc - 0.6, navn, pt=8.0, vekt=600, farge=BLEKK))
        deler.append(_tekst(0, yc + 3.1, prog, pt=7.0, vekt=400, farge=BLEKK2))
        lengde = (x1 - x0) * verdi / maks
        y = yc - tykk / 2
        r = 1.05
        # firkantet ved grunnlinjen, avrundet ende
        d = (f"M {x0} {y} H {x0 + lengde - r} A {r} {r} 0 0 1 {x0 + lengde} {y + r} "
             f"V {y + tykk - r} A {r} {r} 0 0 1 {x0 + lengde - r} {y + tykk} H {x0} Z")
        deler.append(f'<path d="{d}" fill="{BLAA}"/>')
        tall = f"{verdi:,}".replace(",", "\u202f")
        deler.append(_tekst(x0 + lengde + 2.0, yc + 1.15, tall, pt=8.0, vekt=600, farge=BLEKK))
    deler.append(f'<line x1="{x0}" y1="{topp - 1}" x2="{x0}" y2="{topp + radh*len(rader) + 1}" '
                 f'stroke="{AKSE}" stroke-width="0.3"/>')
    return _svg(w, round(h, 1), "".join(deler))


# ------------------------------------------------------------ ITN-figur
def itn():
    w, h = 158, 74
    boksb, boksh = 42.0, 40.0
    gap = (w - 3 * boksb) / 2
    faktorer = [
        ("Omfang", "Scale", ["Hvor mye godt gjør", "det å løse problemet?"]),
        ("Forsømthet", "Neglectedness", ["Hvor lite innsats brukes", "på problemet i dag?"]),
        ("Løsbarhet", "Tractability", ["Hvor mye av problemet", "løses med mer innsats?"]),
    ]
    deler = []
    for i, (navn, eng, linjer) in enumerate(faktorer):
        x = i * (boksb + gap)
        deler.append(f'<rect x="{x}" y="0" width="{boksb}" height="{boksh}" rx="2" fill="{BLAA_LYS}"/>')
        deler.append(f'<rect x="{x}" y="0" width="{boksb}" height="1.4" rx="0.7" fill="{BLAA}"/>')
        deler.append(_tekst(x + boksb / 2, 11.5, navn, pt=11.5, vekt=700, farge=MARINE, anker="middle"))
        deler.append(_tekst(x + boksb / 2, 16.6, eng, pt=7.0, vekt=500, farge=BLEKK2, anker="middle",
                            ekstra='font-style="italic"'))
        for j, l in enumerate(linjer):
            deler.append(_tekst(x + boksb / 2, 25.5 + j * 4.2, l, pt=7.6, vekt=400, farge=BLEKK, anker="middle"))
        if i < 2:
            gx = x + boksb + gap / 2
            deler.append(_tekst(gx, boksh / 2 + 3.2, "×", pt=20, vekt=600, farge=ORANSJE, anker="middle"))
    # resultat
    y = boksh + 12
    deler.append(_tekst(w / 2, y - 4.2, "=", pt=17, vekt=600, farge=ORANSJE, anker="middle"))
    deler.append(f'<rect x="0" y="{y}" width="{w}" height="18" rx="2" fill="{MARINE}"/>')
    deler.append(_tekst(w / 2, y + 7.6, "Hvor mye godt gjør én ekstra krone eller arbeidstime?",
                        pt=9.6, vekt=600, farge="#ffffff", anker="middle"))
    deler.append(_tekst(w / 2, y + 12.9, "Et problem må score rimelig godt på alle tre faktorene for å være lovende.",
                        pt=7.4, vekt=400, farge="#cfe2fb", anker="middle"))
    return _svg(w, round(y + 18 + 0.5, 1), "".join(deler))


# --------------------------------------------------- avtagende avkastning
def avtagende():
    w, h = 158, 76
    px0, px1 = 12.0, 150.0
    py0, py1 = 10.0, 60.0     # topp, bunn
    xmaks = 10.0

    def f(x):
        return math.log(1 + x) / math.log(1 + xmaks)

    def X(x):
        return px0 + x / xmaks * (px1 - px0)

    def Y(y):
        return py1 - y * (py1 - py0)

    deler = []
    # akser
    deler.append(f'<line x1="{px0}" y1="{py1}" x2="{px1 + 2}" y2="{py1}" stroke="{AKSE}" stroke-width="0.3"/>')
    deler.append(f'<line x1="{px0}" y1="{py1}" x2="{px0}" y2="{py0 - 4}" stroke="{AKSE}" stroke-width="0.3"/>')
    deler.append(_tekst(px0 + 1.5, py0 - 2.2, "Samlet framgang", pt=7.2, vekt=500, farge=BLEKK2))
    deler.append(_tekst(px1 + 2, h - 1.2, "Ressurser som allerede brukes på problemet →", pt=7.2, vekt=500,
                        farge=BLEKK2, anker="end"))
    # markerte intervaller
    for (a, b, etikett) in [(0.5, 1.5, "Stor framgang"), (7.5, 8.5, "Liten framgang")]:
        xa, xb = X(a), X(b)
        ya, yb = Y(f(a)), Y(f(b))
        deler.append(f'<rect x="{xa:.2f}" y="{yb:.2f}" width="{xb - xa:.2f}" height="{py1 - yb:.2f}" '
                     f'fill="{BLAA}" fill-opacity="0.10"/>')
        deler.append(f'<line x1="{xa:.2f}" y1="{ya:.2f}" x2="{xb:.2f}" y2="{ya:.2f}" stroke="{BLEKK2}" stroke-width="0.3"/>')
        deler.append(f'<line x1="{xb:.2f}" y1="{ya:.2f}" x2="{xb:.2f}" y2="{yb:.2f}" stroke="{ORANSJE}" '
                     f'stroke-width="1.1" stroke-linecap="round"/>')
        deler.append(_tekst(xb + 2.2, (ya + yb) / 2 + 1.1, etikett, pt=7.4, vekt=600, farge=BLEKK))
        # klamme under aksen
        yk = py1 + 2.4
        deler.append(f'<path d="M {xa:.2f} {yk - 0.9} V {yk} H {xb:.2f} V {yk - 0.9}" fill="none" '
                     f'stroke="{BLEKK2}" stroke-width="0.3"/>')
        deler.append(_tekst((xa + xb) / 2, yk + 3.6, "Samme ekstra", pt=6.8, farge=BLEKK2, anker="middle"))
        deler.append(_tekst((xa + xb) / 2, yk + 6.3, "innsats", pt=6.8, farge=BLEKK2, anker="middle"))
    # kurven
    pkt = " ".join(f"{X(x):.2f},{Y(f(x)):.2f}" for x in [i / 20 for i in range(0, 201)])
    deler.append(f'<polyline points="{pkt}" fill="none" stroke="{BLAA}" stroke-width="0.6" '
                 f'stroke-linejoin="round" stroke-linecap="round"/>')
    return _svg(w, h, "".join(deler))


# ------------------------------------------------- dyr slaktet per dag
def dyr_per_dag():
    """Landdyr slaktet for kjøtt per dag i verden (millioner). Kilde: Our World in Data / FAO."""
    rader = [
        ("Kyllinger", 200, "over 200 mill."),
        ("Ender", 11.8, "11,8 mill."),
        ("Griser", 3.8, "3,8 mill."),
        ("Sauer", 1.7, "1,7 mill."),
        ("Geiter", 1.4, "1,4 mill."),
        ("Storfe", 0.9, "0,9 mill."),
    ]
    w = 158
    x0, x1 = 24.0, 128.0
    maks = 200
    topp = 8.0
    radh = 8.2
    tykk = 4.6
    h = topp + radh * len(rader) + 2
    deler = [_tekst(x0, 4.2, "Antall slaktet per dag, millioner", pt=7.2, vekt=500, farge=BLEKK2)]
    for i, (navn, verdi, etikett) in enumerate(rader):
        yc = topp + radh * i + radh / 2
        deler.append(_tekst(0, yc + 1.15, navn, pt=8.0, vekt=600, farge=BLEKK))
        lengde = (x1 - x0) * verdi / maks
        y = yc - tykk / 2
        r = 1.05
        if lengde > 2 * r:
            d = (f"M {x0} {y} H {x0 + lengde - r:.2f} A {r} {r} 0 0 1 {x0 + lengde:.2f} {y + r} "
                 f"V {y + tykk - r} A {r} {r} 0 0 1 {x0 + lengde - r:.2f} {y + tykk} H {x0} Z")
            deler.append(f'<path d="{d}" fill="{BLAA}"/>')
        else:
            deler.append(f'<rect x="{x0}" y="{y}" width="{max(lengde, 0.5):.2f}" height="{tykk}" fill="{BLAA}"/>')
        deler.append(_tekst(x0 + max(lengde, 0.5) + 2.0, yc + 1.15, etikett, pt=8.0, vekt=600, farge=BLEKK))
    deler.append(f'<line x1="{x0}" y1="{topp - 1}" x2="{x0}" y2="{topp + radh*len(rader) + 1}" '
                 f'stroke="{AKSE}" stroke-width="0.3"/>')
    return _svg(w, round(h, 1), "".join(deler))


# ------------------------------------------- fortid, nåtid og framtid
def framtid():
    """Arealer i riktig forhold: alle som har levd, alle som lever, mulige framtidige mennesker."""
    w, h = 158, 74
    side = 66.0                      # framtid: 10 000 «dagens befolkninger»
    bx, by = w - side, 4.0
    enhet = side / 100               # én dagens befolkning (8 mrd.) = enhet x enhet
    fortid_side = enhet * math.sqrt(109 / 8)
    deler = []
    # stor rute med 10 x 10 blokker
    deler.append(f'<rect x="{bx}" y="{by}" width="{side}" height="{side}" fill="#cfe2fb"/>')
    for k in range(1, 10):
        x = bx + k * side / 10
        y = by + k * side / 10
        deler.append(f'<line x1="{x:.2f}" y1="{by}" x2="{x:.2f}" y2="{by + side}" stroke="#ffffff" stroke-width="0.25"/>')
        deler.append(f'<line x1="{bx}" y1="{y:.2f}" x2="{bx + side}" y2="{y:.2f}" stroke="#ffffff" stroke-width="0.25"/>')
    deler.append(_tekst(bx + 3, by + 7.5, "Mulige framtidige mennesker", pt=8.4, vekt=700, farge=MARINE))
    deler.append(_tekst(bx + 3, by + 11.8, "ca. 80 000 milliarder", pt=8.0, vekt=500, farge=MARINE))
    deler.append(_tekst(bx + 3, by + side - 3.4, "Hver blokk = 100 × dagens befolkning", pt=6.8, vekt=500, farge=MARINE))
    # fortid og nåtid, plassert til venstre for den store ruten, på samme grunnlinje
    gl = by + side
    fx = bx - 16
    nx = bx - 6
    deler.append(f'<rect x="{fx:.2f}" y="{gl - fortid_side:.2f}" width="{fortid_side:.2f}" height="{fortid_side:.2f}" fill="{MARINE}"/>')
    deler.append(f'<rect x="{nx:.2f}" y="{gl - enhet:.2f}" width="{enhet:.2f}" height="{enhet:.2f}" fill="{ORANSJE}"/>')
    # etiketter med ledelinjer (nåtid øverst, fortid under, så linjene ikke krysser)
    ty_n, ty_f = 30.0, 50.0
    fcx = fx + fortid_side / 2
    ncx = nx + enhet / 2
    deler.append(f'<circle cx="{ncx:.2f}" cy="{gl - enhet / 2:.2f}" r="1.9" fill="none" stroke="{ORANSJE}" stroke-width="0.35"/>')
    deler.append(_tekst(0, ty_n, "Alle som lever i dag", pt=8.0, vekt=600, farge=BLEKK))
    deler.append(_tekst(0, ty_n + 4.2, "ca. 8 milliarder", pt=7.6, vekt=400, farge=BLEKK2))
    deler.append(_tekst(0, ty_f, "Alle som har levd før oss", pt=8.0, vekt=600, farge=BLEKK))
    deler.append(_tekst(0, ty_f + 4.2, "ca. 109 milliarder", pt=7.6, vekt=400, farge=BLEKK2))
    deler.append(f'<path d="M 34 {ty_n - 1.2} H {ncx:.2f} V {gl - enhet / 2 - 2.3:.2f}" fill="none" stroke="{BLEKK2}" stroke-width="0.25"/>')
    deler.append(f'<path d="M 42 {ty_f - 1.2} H {fcx:.2f} V {gl - fortid_side - 1.0:.2f}" fill="none" stroke="{BLEKK2}" stroke-width="0.25"/>')
    return _svg(w, h, "".join(deler))


FIGURER = {
    "omslag": omslag,
    "moralsk-sirkel": moralsk_sirkel,
    "givewell": givewell,
    "itn": itn,
    "avtagende": avtagende,
    "dyr-per-dag": dyr_per_dag,
    "framtid": framtid,
}
for _r in ["I", "II", "III", "IV"]:
    FIGURER[f"del-{_r}"] = (lambda r=_r: del_kunst(r))
