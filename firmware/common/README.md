# common

Sdílené definice protokolů:

- ESP-NOW mezi panelem ([`central-station`](../central-station/)) a čidlovými uzly ([`sensor-node`](../sensor-node/)): `let_proto.hpp`, popisuje ho zbytek tohoto README.
- HTTP mezi panelem a serverem ([`server-dashboard`](../server-dashboard/)): `cloud_proto.hpp`, viz [Protokol panel ↔ server](#protokol-panel--server).

| Soubor | Obsah |
|---|---|
| [`let_proto.hpp`](let_proto.hpp) | Struktury zpráv a konstanty. Includují ho oba firmwary (`#include "let_proto.hpp"`), `static_assert` zastaví překlad, kdyby se změnila velikost struktur. |
| [`cloud_proto.hpp`](cloud_proto.hpp) | Formát zpráv panel ↔ server: cesty, hlavičky, klíče JSON, limity, HTTP kódy. Includuje ho panel, server ho zrcadlí v `src/proto.ts`. |
| `Specifikace zpráv ESP-NOW panel ↔ uzel.pdf` | Specifikace: význam polí, pravidla pro uzel, příklady zpráv po bajtech. V PDF se hlavička ještě jmenuje `let_proto.h` a chybí v ní `CHANNEL` a MAC adresy. |

Tento README shrnuje, jak si panel a uzel povídají. Formát zpráv určují `let_proto.hpp` a PDF.

## Základy

| | Panel | Uzel |
|---|---|---|
| `node_id` | 0 | 1 až 3 (učebna) |
| Role | vždy začíná komunikaci | jen odpovídá na platný `REQ` |
| Napájení | baterie, většinu času spí | USB, běží pořád |

- Wi-Fi v režimu **STA bez připojení k AP**, pevný **kanál 1** (`CHANNEL`).
- ESP-NOW **bez šifrování**.
- Oba si druhou stranu přidají jako peer (`esp_now_add_peer`) hned při startu.
- Vícebajtové hodnoty jsou **little-endian**.
- Přijatá data se kopírují do struktury přes `memcpy`, ukazatel se nepřetypovává.

### MAC adresy

V `let_proto.hpp` jsou jako `NODE_0_MAC` až `NODE_3_MAC`. `NODE_1_MAC` až `NODE_3_MAC` patří uzlům, `NODE_0_MAC` odpovídá `node_id` 0, tedy panelu.

> **Před prvním testem:** současné hodnoty vypadají jako zástupné. Přečtěte skutečné MAC z desek (např. `esp_read_mac(mac, ESP_MAC_WIFI_STA)`) a doplňte je do hlavičky i do PDF.

## Průběh komunikace

Panel se ptá uzlů **po jednom** (1, 2, 3).

```mermaid
sequenceDiagram
    participant P as Panel
    participant U as Uzel
    P->>U: REQ (req_id, flags, known_boot_id, have_seq)
    U->>P: RESP (aktuální hodnoty, hist_last_seq, hist_chunks)
    opt hist_chunks >= 1
        U->>P: HIST 0
    end
    opt hist_chunks == 2
        U->>P: HIST 1
    end
```

## Zprávy

| Typ | Směr | Délka |
|---|---|---|
| `REQ` (0x01) | panel → uzel | 18 B |
| `RESP` (0x02) | uzel → panel | 38 B |
| `HIST` (0x03) | uzel → panel | 20 + 2·n B (max. 220 B) |

Délku `HIST` počítejte přes `LET_HIST_LEN(n)`, ne přes `sizeof`.

### Společná hlavička (8 B)

| Pole | Význam |
|---|---|
| `magic` | `0x4C54` („LT“, na lince `54 4C`) |
| `version` | `LET_VERSION` (1) |
| `type` | typ zprávy |
| `team_id` | `LET_TEAM_ID` (1) |
| `node_id` | v `REQ` cílový uzel, v `RESP` a `HIST` odesílající uzel |
| `req_id` | panel ho zvyšuje s každým novým dotazem, uzel ho zkopíruje do `RESP` i `HIST` |

### REQ

| Pole | Význam |
|---|---|
| `flags` | `LET_F_WANT_HIST`: poslat historii; `LET_F_FULL_RESYNC`: poslat celou historii |
| `reserved` | 0 |
| `known_boot_id` | `boot_id` uzlu, který panel zná; 0 = nezná |
| `have_seq` | poslední slot historie, který panel má; 0 = žádný |

Panel s `LET_F_FULL_RESYNC` vždy posílá i `LET_F_WANT_HIST`.

### RESP

| Pole | Význam |
|---|---|
| `boot_id` | náhodné číslo ze startu uzlu (`esp_random()`), **nikdy 0** |
| `uptime_s` | sekundy od startu uzlu |
| `unix_time` | skutečný čas, pokud ho uzel zná; jinak 0 |
| `co2_ppm` | poslední platné CO₂ [ppm] |
| `temp_c_x100` | teplota × 100 [°C] |
| `rh_x100` | vlhkost × 100 [%] |
| `co2_delta_15m` | CO₂ nyní minus CO₂ před 15 min [ppm] |
| `age_s` | sekundy od posledního platného měření |
| `err_flags` | viz níže; 0 = v pořádku |
| `hist_last_seq` | číslo nejnovějšího uzavřeného 10min slotu; 0 = zatím žádný |
| `hist_chunks` | počet následujících zpráv `HIST` (0 až 2) |
| `reserved` | 0 |

| Bit `err_flags` | Konstanta | Kdy ho uzel nastaví |
|---|---|---|
| 0 | `LET_E_SENSOR_NO_RESP` | SCD41 neodpovídá na I²C |
| 1 | `LET_E_CRC` | data ze SCD41 mají špatné CRC |
| 2 | `LET_E_NOT_READY` | od startu zatím žádné platné měření |
| 3 | `LET_E_OUT_OF_RANGE` | CO₂ < 300 nebo > 5000 ppm |
| 4 | `LET_E_STALE` | `age_s` > 60 |
| 5 | `LET_I_HIST_PARTIAL` | historie má méně než 144 slotů (informace, ne chyba) |

### HIST

| Pole | Význam |
|---|---|
| `boot_id` | stejné jako v `RESP` |
| `first_seq` | číslo slotu první hodnoty v této zprávě |
| `count` | počet hodnot, 1 až 100 |
| `chunk_idx` | pořadí zprávy, od 0 |
| `chunk_total` | počet zpráv `HIST` (= `hist_chunks`) |
| `reserved` | 0 |
| `co2_avg[count]` | 10min průměry [ppm], nejstarší první; 0 = slot bez platného měření |

## Historie

Uzel drží posledních **144 slotů po 10 minutách** (24 h). Sloty se číslují od **1** a číslo roste o 1. Po restartu uzel začíná znovu a má nové `boot_id`.

### Co uzel pošle

| Situace | Odeslané sloty |
|---|---|
| bez `LET_F_WANT_HIST` | nic (`hist_chunks` = 0) |
| `known_boot_id` sedí, bez `FULL_RESYNC`, `have_seq` ≤ `hist_last_seq` | `have_seq + 1` až `hist_last_seq`, nejvýše posledních 144 |
| jiné nebo nulové `known_boot_id`, `FULL_RESYNC`, nebo `have_seq` > `hist_last_seq` | celá dostupná historie, tj. posledních `min(hist_last_seq, 144)` |
| nic nechybí nebo ještě žádný slot není | nic (`hist_chunks` = 0) |

Počet zpráv je `ceil(n / 100)`. První nese nejstarších 100 hodnot, druhá zbytek.

### Příklad

Uzel běží déle než 24 h a má `hist_last_seq` = 500.

1. Panel ho ještě nezná (`known_boot_id` = 0). Uzel pošle `HIST 0` (`first_seq` 357, 100 hodnot) a `HIST 1` (`first_seq` 457, 44 hodnot).
2. Za 10 minut se panel ptá s `have_seq` = 500, uzel má 501. Pošle jednu zprávu s `first_seq` 501 a jednou hodnotou.
3. Pokud se mezitím nic nezměnilo, uzel odpoví jen `RESP` s `hist_chunks` = 0.

## Pravidla pro uzel

### Kdy je REQ platný

Musí platit vše, jinak uzel zprávu **tiše zahodí**:

1. délka je 18 B,
2. `magic`, `version` a `type` = `REQ` sedí,
3. `team_id` je náš tým,
4. `node_id` je vlastní ID uzlu,
5. MAC odesílatele je MAC našeho panelu.

### Jak odpovědět

1. V přijímacím callbacku `REQ` jen zkopírovat do fronty. Callback běží ve Wi-Fi tasku a nesmí blokovat.
2. Z vlastního tasku **hned** poslat `RESP` s posledními hodnotami z paměti. Nečekat na dokončení měření.
3. Hned potom poslat zprávy `HIST` v pořadí 0, 1. Další až po callbacku odeslání té předchozí.
4. Když přijde **stejný `req_id` znovu**, odpovědět **úplně stejně** jako poprvé, i když mezitím vzniklo nové měření nebo slot. Je proto potřeba si poslední odpověď uložit.

## Chování panelu

Implementace je v komponentě [`espnow_manager`](../central-station/components/espnow_manager/).

### Časování a opakování

- Na `RESP` čeká nejvýše **100 ms**, po každé další zprávě znovu nejvýše 100 ms na tu následující.
- Když nedorazí vše požadované, pošle **bajt po bajtu stejný `REQ`** znovu. Celkem nejvýše **3 pokusy**.
- Zprávy z dřívějších pokusů si nechává, takže pořadí `RESP` a `HIST` nerozhoduje.
- `req_id` si panel vede pro každý uzel zvlášť a ukládá ho do NVS. Po smazání NVS začne znovu od 1.

### Co panel kontroluje

Zprávu, která neprojde, zahodí:

| Zpráva | Podmínky |
|---|---|
| všechny | MAC uzlu, `magic`, `version`, `team_id`, `node_id`, `req_id` aktuálního dotazu |
| `RESP` | délka 38 B, `boot_id` ≠ 0, `hist_chunks` ≤ 2, `reserved` = 0 |
| `HIST` | délka `LET_HIST_LEN(count)`, `count` 1 až 100, `chunk_total` 1 až 2 a shodný s `hist_chunks`, `chunk_idx` < `chunk_total`, `boot_id` shodné s `RESP`, `first_seq` ≠ 0, `reserved` = 0 |

Historii přijme, jen když dorazily všechny části, sloty na sebe **navazují bez mezer** a poslední z nich je `hist_last_seq`. Jinak si nechá starou a při dalším cyklu se zeptá se stejným `have_seq`.

### Restart a výpadky

| Situace | Co udělá panel |
|---|---|
| nové `boot_id` | zahodí historii uzlu a přijme novou |
| uzel neodpoví ani na třetí pokus | označí ho za nedostupný a pokračuje dalším |
| přišel `RESP`, ale ne celá historie | aktuální hodnoty použije, historii ne |
| panel spal nebo se restartoval | pokračuje s `boot_id`, `have_seq` a historií z NVS |

## Co ověřit při prvním propojení

- [ ] Skutečné MAC adresy v `let_proto.hpp`.
- [ ] Stejný kanál a `team_id` na obou stranách (kanál ještě potvrdit s druhým týmem).
- [ ] Uzel stihne `RESP` do 100 ms a mezi zprávami `HIST` nedělá delší pauzy.
- [ ] Opakovaný `req_id` vrací stejnou odpověď.
- [ ] Celá historie (2 zprávy) i přírůstek (1 zpráva).
- [ ] Restart uzlu: nové `boot_id` a historie od začátku.

## Změny protokolu

Obě strany musí používat stejnou verzi. Při změně formátu zvyš `LET_VERSION`, uprav PDF, `let_proto.hpp` i tento README a dej vědět druhé straně (pull request).

## Protokol panel ↔ server

Panel posílá `POST /v1/ingest` s JSON (stav panelu, poslední měření uzlů, nepotvrzené sloty historie) a dostane `ok`, `server_unix` a `ack`. Úplný formát s příkladem je v komentáři [`cloud_proto.hpp`](cloud_proto.hpp), podrobnosti a důvody v [README panelu](../central-station/README.md#struktury-zpráv).

- Verze `CLOUD_FORMAT_VERSION` je nezávislá na `LET_VERSION`.
- Panel používá konstanty přímo (`cloud_payload.cpp`, `cloud_uploader.cpp`). Worker v TypeScriptu je zrcadlí v [`server-dashboard/src/proto.ts`](../server-dashboard/).
- Při změně upravit hlavičku i `proto.ts` ve stejném pull requestu, u nekompatibilní změny zvýšit `CLOUD_FORMAT_VERSION`.
