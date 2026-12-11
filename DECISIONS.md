# Rozhodnutí k probrání s týmem

Seznam věcí, které nejdou rozhodnout jednou osobou a ovlivňují víc částí projektu (panel, uzly, cloud, hodnocení). U každé je shrnutí, varianty s plusy a minusy, návrh a prázdné místo pro výsledek.

Postup: na schůzce projít bod po bodu, do řádku **Rozhodnuto** napsat výsledek a datum, stav změnit na `rozhodnuto`. Co se rozhodlo, se pak propíše do README dané složky.

Čísla spotřeby jsou **odhad, neměřeno** (předpoklady v [`firmware/central-station/README.md`](firmware/central-station/README.md), kapitola "Energetická bilance"). Základ: baterie 4000 mAh, využitelných ~3400 mAh, 144 cyklů denně po 10 min. Po změření je potřeba čísla přepsat.

| # | Téma | Vlastník | Stav |
|---|---|---|---|
| 1 | Jak často překreslovat displej | panel | implementováno C, potvrdit |
| 2 | Jak často nahrávat na cloud | panel + cloud | implementováno (6 h), potvrdit |
| 3 | Zdroj času na panelu | panel + cloud | implementováno (RTC + sync), potvrdit |
| 4 | ESP-NOW: kanál a šifrování | panel + uzly + druhý tým | kanál 1 koordinovaný, bez šifrování (nasazeno) |
| 5 | Přístup do sítě a cloud | panel + cloud | Cloudflare Worker + D1, v nasazení funguje |
| 6 | Chování při nízké baterii | panel | implementováno (dál po 10 min), potvrdit |
| 7 | Přesnost časů slotů | panel + cloud + uzly | navrženo (±10 min stačí) |

---

## 1. Jak často překreslovat displej

Displej je ~77 % spotřeby panelu (12 až 20 s na jedno překreslení, jen plné obnovení). V kódu je od 2026-11-29 **varianta C**: každý 3. cyklus (30 min) a dřív při změně kategorie (s hysterezí 50 ppm), jazyka nebo hodin, trend změnu nevyvolá (`kRedrawEveryCycles` v `main.cpp`). Zadání připouští překreslovat jen při změně kategorie nebo trendu, ale data nesmí být starší než 30 min a plné překreslení musí být aspoň jednou za 24 h (kvůli ghostingu).

| Varianta | Odhad výdrže | Pro | Proti |
|---|---|---|---|
| A: každý cyklus (10 min) | ~105 dní | nejjednodušší, data na displeji nejvýš 10 min stará | největší spotřeba, nejvíc opotřebení |
| B: každý 2. cyklus (20 min) + okamžitě při změně kategorie | ~170 dní | splní limit 30 min s rezervou, polovina spotřeby | logika změny kategorie navíc |
| C: každý 3. cyklus (30 min) + při změně kategorie | ~210 dní | nejdelší výdrž při zachování pravidla "nejvýš 30 min" | těsně na hraně limitu, data před překreslením skoro 30 min stará |
| D: jen při změně kategorie + 1× za 24 h | stovky dní | minimální spotřeba | porušuje limit 30 min stáří dat, pozná se "zaseknutý" panel |

Co rozhodnout navíc: jestli se čte "změna kategorie" i pro trend (CO₂ roste/klesá) a jak velký hysterezní rozdíl (aby displej neblikal na hranici 1000 ppm).

**Návrh:** B, s možností přejít na C, pokud měření ukáže, že baterie nestačí.
**Implementováno:** C (přechod na B = změnit `kRedrawEveryCycles` na 2).
**Naměřeno (2026-12-02):** s C ≈ 20,3 mAh/den, tedy ≈ 167 dní; při překreslení v každém cyklu ≈ 74 dní. Odhady v tabulce jsou starší a počítaly s jinou spotřebou; podrobně v [README panelu](firmware/central-station/README.md#energetická-bilance).
**Rozhodnuto:** …

## 2. Jak často nahrávat na cloud

Uzly drží historii 24 h, takže mezi dvěma úspěšnými nahráními nesmí uplynout 24 h. Jedno nahrání (Wi-Fi, TLS, POST) je odhadem 0,2 mAh (rozsah 0,1 až 0,42 mAh).

| Varianta | Odhad výdrže | Pro | Proti |
|---|---|---|---|
| každých 10 min | ~57 dní | data na cloudu skoro živě | téměř půlí baterii, spousta Wi-Fi připojení |
| každou hodinu | ~95 dní | rozumné zpoždění | zbytečně časté pro analýzu po hodinách |
| každých 6 h (**návrh**) | ~105 dní | spotřeba skoro nezávislá na uploadu, prostor pro opakování po výpadku | data na cloudu mají zpoždění do 6 h |
| každých 12 až 24 h | ~106 dní | nejlevnější | zbývá málo času na opakování, při výpadku sítě hrozí ztráta dat z uzlu |

**Návrh:** 6 h (`kUploadEveryCycles` = 36), ladit podle měření.
**Implementováno:** 6 h. Dřív jen po resetu panelu (hned), po chybě (za 2, 4, 8 … cyklů), po restartu uzlu (historie starého běhu hned v tomto cyklu, aktuální v příštím; panel drží frontu až 2 předchozích běhů na uzel a posílá je po jedné) a po 413 (po jednom uzlu v příštích cyklech). Podrobně v [README panelu](firmware/central-station/README.md#kdy-nahrávat).
**Rozhodnuto:** …

## 3. Zdroj času na panelu

Uzly ani panel nemají reálný čas. Server vrací `server_unix` a panel jím srovná hodiny.

| Varianta | Pro | Proti |
|---|---|---|
| 1: bez hodin, relativní osa (`−24 h … teď`) | nejjednodušší, nepotřebuje nic navíc | v grafu není čas, jen "před x hodinami" |
| 2: RTC hodiny + srovnání při každém nahrání (**návrh**) | stejná spotřeba jako 1, popisky času v grafu, drift jen pár sekund za 6 h | po úplném odpojení napájení čas chybí do prvního nahrání |
| 3: nahrávání každý cyklus kvůli času | vždy čerstvý čas | půlí baterii a přesnost popisků je stejná (omezuje ji zrnitost slotů) |

**Návrh:** varianta 2.
**Implementováno:** varianta 2 (`panel_clock`).
**Rozhodnuto:** …

## 4. ESP-NOW: kanál a šifrování

Teď `CHANNEL` = 1 a bez šifrování (`peerInfo.encrypt = false`). Kanál je daný tím, že panel potřebuje i Wi-Fi, ESP-NOW musí běžet na stejném kanálu jako přístupový bod. Je potřeba domluvit s druhým týmem, který používá stejný protokol.

| Varianta | Pro | Proti |
|---|---|---|
| bez šifrování (teď) | funguje hned, jednodušší ladění | kdokoli v dosahu může číst a podvrhovat data, ruší se s druhým týmem |
| šifrování s PMK/LMK klíči | data nejde podvrhnout, oddělené týmy | sdílené klíče v repu nebo v konfiguraci, limit počtu šifrovaných peerů |
| odlišné kanály pro týmy | menší rušení | panel by musel měnit kanál při nahrávání, koordinace s druhým týmem |

Stejný problém je v `team_id` v protokolu (teď 1): ověřit, že druhý tým nemá stejné.

**Rozhodnuto:** …

## 5. Přístup do sítě a cloud

V učebnách je speciální IoT síť. Nevíme: typ zabezpečení, jestli se registrují MAC adresy, jestli je povolený odchozí provoz na port 443 (`*.workers.dev`).

| Varianta | Pro | Proti |
|---|---|---|
| Cloudflare Worker + D1 přes HTTPS (**návrh**) | JSON ladíme přes `curl`, SQL pro analýzu, zdarma | závisí na tom, jestli síť pustí ven |
| MQTT broker | běžné pro IoT | další služba k provozu, TLS a knihovna na panelu |
| jen lokální (bez cloudu) | nezávislé na síti | nesplní analýzu v čase a sdílení dat |

Co udělat: zjistit u správce sítě a ověřit z panelu. Do té doby psát Worker a testovat přes `curl`.

**Rozhodnuto:** …

## 6. Chování při nízké baterii

Teď se po podpětí (3,40 V) panel dál budí každých 10 min jen kvůli měření baterie, návrat při 3,60 V.

| Varianta | Pro | Proti |
|---|---|---|
| dál po 10 min (teď) | rychlý návrat po nabití | zbytečná spotřeba při vybité baterii |
| delší spánek (např. 1 h) | šetří poslední zbytky | po nabití se panel probudí se zpožděním |
| zobrazit "vybitá baterie" a neprobouzet se | jednoznačné pro uživatele | bez nabíjení se nedá obnovit, vyžaduje ruční zásah |

Co navíc rozhodnout: jestli při nízké baterii nahrávat (návrh: ne). V kódu se nahrává jen při baterii aspoň 3,60 V (`kUploadMinBatteryV`).

**Rozhodnuto:** …

## 7. Přesnost časů slotů

Specifikace neříká, kdy se slot uzavírá. Server proto počítá čas slotu jako `floor10(server_now) − (last_seq − seq) × 600`, takže chyba je nejvýš jeden slot (±10 min).

| Varianta | Pro | Proti |
|---|---|---|
| nechat ±10 min (**návrh**) | nic se nemění v `common`, stačí pro analýzu po hodinách | nejnovější slot nemusí být přesně "teď" |
| uzel posílá reálný čas | přesné časy | uzly by potřebovaly čas, změna kontraktu v `common` |

**Rozhodnuto:** …
