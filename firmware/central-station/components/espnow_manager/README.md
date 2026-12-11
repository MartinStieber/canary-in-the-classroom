# espnow_manager

Komunikace zobrazovacího panelu se třemi čidlovými uzly přes ESP-NOW. C++ komponenta pro ESP-IDF, protokol popisuje [`let_proto.hpp`](../../../common/let_proto.hpp) a PDF specifikace ve stejné složce.

Použití: **`begin()`, `sync()`, `end()`**. Požadavky, příjem, kontrolu zpráv i skládání historie řeší třída `EspNowManager`.

Komponenta obsahuje i odeslání dat ven a hodiny panelu:

| Třída / modul | Co dělá |
|---|---|
| `EspNowManager` | komunikace s uzly přes ESP-NOW, stav uzlů v NVS |
| `CloudUploader` | připojí Wi-Fi, pošle data na server (HTTPS POST JSON), nastaví hodiny, viz [Nahrávání na server](#nahrávání-na-server) |
| `UploadSchedule` | kdy nahrávat (stav v RTC paměti, opakování po chybě) |
| `panel_clock` | systémový čas panelu, viz [Hodiny](#hodiny) |

## Rychlý start

V `CMakeLists.txt` své komponenty přidej `REQUIRES espnow_manager`.

```cpp
#include "esp_log.h"
#include "espnow_manager.hpp"

extern "C" void app_main(void)
{
    static EspNowManager espnow;                 // static: asi 2,9 kB
    static EspNowManager::recv_data data;        // static: asi 2 kB

    ESP_ERROR_CHECK(espnow.begin());

    const esp_err_t err = espnow.sync(data, LET_F_WANT_HIST);
    if (err != ESP_OK) {
        ESP_LOGE("app", "Sync failed: %s", esp_err_to_name(err));
    }

    for (size_t i = 0; i < EspNowManager::NODE_COUNT; i++) {
        if (!data.valid[i]) continue;            // uzel neodpověděl
        ESP_LOGI("app", "Node %u: %u ppm",
                 static_cast<unsigned>(i + 1), data.co2_ppm[i]);
    }

    espnow.end();                                // vypne Wi-Fi, např. před deep sleepem
}
```

## API

| Člen | Popis |
|---|---|
| `begin()` | Inicializuje NVS, Wi-Fi (STA, kanál `CHANNEL`), ESP-NOW, přijímací frontu a peery. Poprvé načte stav uzlů z NVS. |
| `sync(data, flags)` | Postupně se dotáže všech uzlů, naplní `data` a uloží změny do NVS. Blokuje. |
| `end()` | Zruší ESP-NOW, vypne Wi-Fi, smaže frontu. Volá ho i destruktor. |
| `dropPrevious(node_id, boot_id)` | Zahodí z fronty historii předchozího běhu uzlu s tímto `boot_id` (obvykle `prev_history`, tedy nejstarší), když ji potvrdil server. Další ve frontě se posune na začátek. Funguje i po `end()`. |
| `NODE_COUNT` | Počet uzlů (3). |
| `PREV_QUEUE` | Kolik historií předchozích běhů panel drží na uzel (2). |

### Flags pro `sync()`

| Hodnota | Význam |
|---|---|
| `0` | Jen aktuální měření. |
| `LET_F_WANT_HIST` | Měření a historie (uzel posílá, co panelu chybí). |
| `LET_F_FULL_RESYNC` | Měření a celá historie znovu; `LET_F_WANT_HIST` se doplní sám. |

### `recv_data`

Všechna pole se indexují `node_id - 1`.

| Pole | Obsah | Kdy platí |
|---|---|---|
| `valid` | Uzel odpověděl. | vždy |
| `co2_ppm` | CO₂ [ppm] | `valid` |
| `temp_c_x100` | Teplota × 100 [°C] | `valid` |
| `rh_x100` | Vlhkost × 100 [%] | `valid` |
| `co2_delta_15m` | Změna CO₂ za 15 min [ppm] | `valid` |
| `err_flags` | `LET_E_*` / `LET_I_*` | `valid` |
| `age_s` | Sekundy od posledního platného měření uzlu | `valid` |
| `boot_id` | `boot_id` uzlu z `RESP` | `valid` |
| `uptime_s` | Sekundy od startu uzlu (`RESP.uptime_s`) | `valid` |
| `reset_reason` | Proč uzel nastartoval (`LET_RST_*`), 0 = uzel ho neposílá | `valid` |
| `RSSI` | Síla signálu [dBm] | `valid` |
| `history_valid` | Historie byla v tomto cyklu potvrzena jako aktuální. | vždy |
| `history` | Poslední historie, kterou panel zná. | aktuální jen při `history_valid` |
| `prev_history`, `prev_boot_id`, `prev_hist_unix` | **Nejstarší** historie z fronty předchozích běhů uzlu (před restartem), kterou ještě nepotvrdil server; `boot_id` toho běhu; kdy panel viděl jeho nejnovější slot (unix, 0 = neví). Prázdná (`count` 0) = žádná. | vždy, i u uzlů, které neodpověděly |
| `prev_queued` | Kolik historií předchozích běhů čeká na server (0 až `PREV_QUEUE`). | vždy |
| `restarted` | V tomto `sync()` se zjistil restart uzlu (jiné `boot_id`) a panel měl historii jeho předchozího běhu. Aplikace podle toho nahraje hned (`UploadSchedule::expedite()`). | vždy |

- Když uzel neodpoví, hodnoty měření v `data` **zůstanou z minulého volání**. Vždy nejdřív zkontroluj `valid`.
- `valid` znamená, že přišla odpověď, ne že je měření v pořádku. To říká `err_flags`.
- Při `flags = 0` je `history_valid` vždy `false`.

## Chyby

| Funkce | Návratová hodnota | Příčina |
|---|---|---|
| `begin()` | `ESP_ERR_INVALID_STATE` | Tato nebo jiná instance už běží. |
| | `ESP_ERR_NO_MEM` | Nepodařilo se vytvořit frontu. |
| | jiná chyba ESP-IDF | Selhala inicializace NVS, sítě, Wi-Fi, ESP-NOW nebo přidání peeru. |
| `sync()` | `ESP_OK` | Cyklus proběhl, **i když neodpověděl žádný uzel**. |
| | `ESP_ERR_INVALID_STATE` | Neproběhl úspěšný `begin()`. |
| | `ESP_ERR_INVALID_ARG` | Neznámý flag. |
| | `ESP_ERR_ESPNOW_NOT_INIT` | ESP-NOW někdo mezitím ukončil. |

`begin()` při chybě uvolní vše, co stihl vytvořit, a jde ho zavolat znovu. Zařízení se samo nerestartuje; co dělat dál, rozhoduje volající.

Chyba čtení nebo zápisu stavu v NVS běh nezastaví, jen se zaloguje. Neuložený stav se zkusí zapsat při dalším `sync()`.

Neúspěch jednoho uzlu (nejde odeslat, nepřišla odpověď, neúplná historie) `sync()` nezastaví, jen se zaloguje a pokračuje se dalším.

## Logy

Všechny mají tag `EspNowManager`.

| Úroveň | Příklady |
|---|---|
| Error | selhání inicializace, odeslání nebo přidání peeru, špatné parametry |
| Warning | opakování dotazu, uzel bez odpovědi, neplatná zpráva, neúplná historie, plná fronta, smazání NVS, chyba čtení nebo zápisu stavu, zahozená historie běhu při plné frontě (`dropping history of boot`), neplatná nebo nadbytečná uložená historie |
| Info | úspěšná inicializace, načtení stavu, restart uzlu (staré a nové `boot_id`, `reset_reason`), zařazení historie do fronty `prev` (`keeping … (N in queue)`), její potvrzení serverem (`confirmed by server … (N still waiting)`), souhrn po `sync()` |
| Debug | paket od neznámého odesílatele |

Pro debug zprávy je potřeba zvýšit úroveň logování v konfiguraci projektu.

## Jak to funguje

1. `sync()` vyprázdní frontu, sestaví `REQ` s novým `req_id` a pošle ho uzlu.
2. Callback (běží ve Wi-Fi tasku) zahodí cizí odesílatele a špatné délky, zbytek vloží do fronty.
3. `sync()` čeká nejvýše 100 ms na `RESP` a po každé další zprávě (`HIST`) znovu nejvýše 100 ms. Zprávy mohou přijít v libovolném pořadí.
4. Kontroluje se MAC, hlavička, `req_id`, délka, obsah a návaznost historie.
5. Historie se spojí s uloženou a ořízne na 144 slotů. Změní se jen tehdy, když dorazila celá a navazuje.
6. Když se změní `boot_id` (restart uzlu), uložená historie se zařadí do fronty předchozích běhů (a do NVS), aby se mohla nahrát na server, nastaví se `restarted` a stahuje se nová. Viz [Restart uzlu](#restart-uzlu).

### Restart uzlu

Uzel drží historii jen v RAM, po restartu začíná znovu od slotu 1 s novým `boot_id`. Sloty, které panel stáhl, ale ještě nenahrál na server, jsou pak **jen v NVS panelu**.

1. `sync()` pozná jiné `boot_id` v `RESP`. Měl-li panel historii starého běhu, zařadí ji na konec **fronty předchozích běhů** (až `PREV_QUEUE` = 2 na uzel, NVS klíče `n<id>_prev0` a `n<id>_prev1`) a nastaví `restarted[i]`.
2. `main.cpp` (`expediteUploadAfterRestart()`) podle `restarted` zavolá `UploadSchedule::expedite()`: nahrání proběhne **ještě v tomto cyklu**, ne až za ≤ 6 h. Neplatí po chybách sítě (`failures > 0`, běží prodlužovaná pauza) a nic se nemění, když je nahrání na řadě stejně.
3. `CloudUploader` pošle **nejstarší** historii z fronty (`prev_history`) jako `"prev"`, v jednom nahrání jen jednu. Po potvrzení serverem ji `dropPrevious()` smaže a další se posune na začátek. Dokud je ve frontě co posílat, `morePending()` vrací `true` a další nahrání je hned v příštím cyklu; nakonec jde aktuální historie uzlu.
4. Když je fronta plná (uzel se restartoval potřetí dřív, než se nahrály dvě čekající historie: tři restarty v jednom nebo dvou 10min cyklech, nebo nahrání delší dobu selhává), čekající starší historie se **nepřepíšou** a zahodí se ta nejnovější (log `older histories still waiting for upload …, dropping history of boot …`). Starší data mají přednost, novější o nic nepřijdou, pokud je server už má.

Příklad: uzel se restartuje dvakrát za sebou (boot A → B → C) a mezi tím se nenahrávalo. Fronta je `[A, B]`. Cyklus 1 pošle `A`, cyklus 2 `B`, cyklus 3 aktuální historii `C`. Na serveru skončí všechny tři běhy.

Spouští se jen na nově zjištěný restart, ne na pouhou existenci `prev`: kdyby server `prev` opakovaně odmítal, panel by jinak nahrával každý cyklus a vybíjel baterii.

Důvod restartu (`RESP.reset_reason`) a dobu běhu (`uptime_s`) panel posílá na server, ten z nich skládá okno **Diagnostika** na dashboardu.

### Opakování

Když od uzlu nedorazí vše požadované, panel pošle **tentýž `REQ`** (stejné `req_id` i ostatní pole) znovu, celkem nejvýše třikrát. Uzel na něj podle specifikace odpoví stejně jako poprvé.

- Co dorazilo v dřívějších pokusech, zůstává. Stačí, aby se doplnily chybějící zprávy.
- Pokud po třech pokusech přišel `RESP`, ale ne celá historie, `valid` je `true` a `history_valid` je `false`.
- Hodnoty jsou v konstantách `PACKET_TIMEOUT_MS` a `MAX_ATTEMPTS` v [`espnow_manager.hpp`](espnow_manager.hpp).

Nedostupný uzel zdrží `sync()` asi o 0,3 s. Teoretické maximum, když zprávy chodí pomalu a neúplně, je zhruba 1,2 s na uzel.

## Uložený stav (NVS)

Aby panel po probuzení nestahoval celou historii znovu, ukládá se do NVS v namespace `espnow_mgr`:

| Klíč | Obsah | Kdy se zapisuje |
|---|---|---|
| `n1_state` až `n3_state` | `boot_id`, `have_seq`, historie, čas posledního rozšíření historie, MAC uzlu a verze formátu (316 B; verze 1 bez času, 312 B, se načte taky) | na konci `sync()`, jen když se stav uzlu změnil |
| `n1_req` až `n3_req` | `request_id` | před každým odesláním `REQ` |
| `n1_prev0`, `n1_prev1` až `n3_prev0`, `n3_prev1` | fronta historií předchozích běhů uzlu, `prev0` = nejstarší (`boot_id`, sloty, kdy ji panel naposledy viděl, MAC, verze `PREV_VERSION` = 2), každá 312 B | po restartu uzlu a po potvrzení serverem; prázdná pozice se smaže |
| `n1_prev` až `n3_prev` | starý formát (verze 1, jen jedna historie) | už se nezapisuje: po aktualizaci firmwaru se při startu převezme na začátek fronty a při dalším zápisu fronty smaže |

- `request_id` se ukládá proto, že na zopakované `req_id` uzel podle specifikace odpoví stejně jako minule.
- Stav se čte jen při prvním `begin()` objektu. Potom platí kopie v RAM.
- Uložený stav se ignoruje, když nesedí velikost, verze (`STATE_VERSION`) nebo MAC uzlu, nebo si údaje o historii odporují.
- Po restartu uzlu (jiný `boot_id`) se jeho historie zařadí do fronty `n<id>_prev0/1` a nová se stáhne od začátku. `CloudUploader` historie z fronty nahraje jako `"prev"` (první hned v tomto cyklu, další v následujících) a po potvrzení serverem se smažou (`dropPrevious()`). Při plné frontě se zahodí nejnovější historie (viz [Restart uzlu](#restart-uzlu)).
- Fronta se zapisuje po pozicích od nejstarší. Kdyby zápis přerušil výpadek napájení, zůstane v NVS nanejvýš stejná historie dvakrát; při načtení se duplicita vynechá a fronta se uloží znovu. Neplatná pozice (MAC, verze, velikost) se ignoruje.
- Vymazat stav jde přes `pio run -t erase`, po kterém je potřeba firmware znovu nahrát. Samotnou historii obnoví i `sync()` s `LET_F_FULL_RESYNC`.
- Opotřebení flash: při probuzení jednou za 10 minut vychází hrubý odhad na desítky let.

## Pravidla a omezení

- **Jen jedna aktivní instance.**
- **Není thread-safe.** `begin()`, `sync()` a `end()` volej z jednoho tasku.
- **Zásobník:** objekt (asi 2,9 kB) i `recv_data` (asi 2 kB) deklaruj jako `static`. Samotný `sync()` si bere asi 1,1 kB a hlavní task má ve výchozím nastavení 3584 B.
- **Historie z NVS může být stará**, třeba po delším vypnutí panelu. Za aktuální ji považuj jen při `history_valid`.
- **NVS:** pokud `nvs_flash_init()` hlásí plný oddíl nebo jinou verzi, `begin()` ho **smaže**, včetně dat jiných částí aplikace. Stav uzlů se pak stáhne znovu.
- `end()` ponechává inicializované NVS, `esp_netif` a výchozí event loop, protože jsou sdílené.
- `end()` vypíná Wi-Fi. `CloudUploader::upload()` volej až po `end()`, Wi-Fi si zapne a vypne sám.
- **MAC adresy uzlů** se berou z `NODE_1_MAC` až `NODE_3_MAC` v `let_proto.hpp`. Musí odpovídat skutečným deskám.

## Struktura

```
espnow_manager/
├── CMakeLists.txt
├── espnow_manager.hpp/.cpp   třída EspNowManager: ESP-NOW, synchronizace, stav uzlů v NVS
├── cloud_uploader.hpp/.cpp   CloudUploader a UploadSchedule: Wi-Fi, HTTPS, potvrzení v NVS
├── cloud_payload.hpp/.cpp    sestavení JSON a čtení odpovědi (bez ESP-IDF, jde testovat na PC)
├── panel_clock.hpp/.cpp      systémový čas panelu
├── secrets.example.h         šablona přihlašovacích údajů (v gitu)
└── secrets.h                 skutečné údaje (mimo git, vytvoří se při buildu)
```

## Nahrávání na server

Formát zpráv určuje [`common/cloud_proto.hpp`](../../../common/cloud_proto.hpp) (klíče, limity, HTTP kódy), `cloud_payload` a `cloud_uploader` ho includují. Význam polí a návrh serveru popisuje kapitola „Cloud (Cloudflare): návrh“ v README `central-station`, server je v [`server-dashboard`](../../../server-dashboard/). Tady je jen strana panelu.

### Nastavení

Při prvním buildu se `secrets.h` vytvoří z [`secrets.example.h`](secrets.example.h). Údaje doplň **jen do `secrets.h`**, ten je v `.gitignore` (repo je veřejné):

```c
#define CLOUD_WIFI_SSID     "nazev-site"
#define CLOUD_WIFI_PASSWORD "heslo"          /* "" = otevřená síť */
#define CLOUD_URL           "https://canary.<účet>.workers.dev/v1/ingest"
#define CLOUD_TOKEN         "..."            /* Authorization: Bearer <token> */
```

Prázdné `CLOUD_WIFI_SSID` nebo `CLOUD_URL` nahrávání vypne. Podporované sítě: WPA2/WPA3 Personal a otevřené, **ne** WPA2-Enterprise.

### Použití

```cpp
static CloudUploader uploader;               // static: asi 6 kB
RTC_DATA_ATTR static UploadSchedule plan;    // přežije deep sleep; samé nuly = nahrát hned

if (restartDetected) plan.expedite();       // volitelně: nahrát už v tomto cyklu
plan.tick();                                 // jednou za cyklus
if (plan.due()) {
    cloud::PanelStatus panel;                // baterie, počítadla, verze firmwaru ...
    const auto result = uploader.upload(rx, synced, panel, plan.nodeMask());
    plan.onResult(result, 36);               // běžně další za 36 cyklů (6 h)
}
```

`upload()` blokuje (typicky jednotky sekund, pojistka 60 s). Síť a TLS běží v pomocném tasku s 10 kB zásobníku, takže hlavní task nepotřebuje větší zásobník.

### API

| Člen | Popis |
|---|---|
| `CloudUploader::configured()` | `true`, když `secrets.h` má SSID i URL. |
| `CloudUploader::language()` | Jazyk panelu z NVS (poslední `"lang"` ze serveru), bez uložené hodnoty `Lang::Cs`. |
| `upload(rx, synced, panel, nodeMask)` | Sestaví dávku, připojí Wi-Fi, pošle ji a zpracuje odpověď (ack, hodiny, jazyk). Vrací `Result`. |
| `previousConfirmed(idx)` | Po `upload()`: server má celou nejstarší historii předchozího běhu uzlu (`prev_history`), aplikace zavolá `EspNowManager::dropPrevious()`. |
| `morePending()` | Po `upload()`: místo aktuální historie některého uzlu šla `"prev"`, nebo ve frontě předchozích běhů čeká další. Aktuální historie (a zbytek fronty) čeká na příští cyklus. |
| `lastHttpStatus()`, `lastServerUnix()` | Pro log a ladění. |
| `resultName(result)` | Text výsledku pro log. |
| `UploadSchedule::tick()`, `due()`, `nodeMask()`, `onResult()` | Plánování, viz výše a tabulka níže. |
| `UploadSchedule::expedite()` | Přesune běžné nahrání na nejbližší `tick()` (před `tick()` = v tomto cyklu). Nic nemění, když je nahrání na řadě stejně nebo po chybách běží prodlužovaná pauza. Vrací `true`, když přesunul. |
| `cloud::buildIngestJson()`, `cloud::parseIngestResponse()`, `cloud::resetReasonName()` | Bez ESP-IDF (`cloud_payload`): JSON požadavku, čtení odpovědi, `LET_RST_*` → text (`CLOUD_RST_*`). |

### Co se posílá

- Za každý uzel aktuální měření, `uptime_s` a `reset_reason` (text podle `CLOUD_RST_*`, jen když ho uzel poslal), nebo `"online": false`, když neodpověděl.
- Historie jen u uzlů s `history_valid` (server bere poslední slot jako „teď“) a jen sloty, které server ještě nepotvrdil.
- Potvrzení (`ack`: `boot_id` + `last_seq`) se ukládá do NVS, namespace `cloud`, klíče `n1_up` až `n3_up`. Po restartu uzlu (jiné `boot_id`) se posílá jeho nová historie celá.
- Plná dávka (3 × 144 slotů) má kolem 3,5 kB, buffer 5 kB.

### Výsledky a plánování

| `Result` | Kdy | `UploadSchedule` |
|---|---|---|
| `Ok` | HTTP 200 a `"ok": true` | další za běžný interval (v režimu po jednom uzlu další uzel hned v příštím cyklu) |
| `Retry` | Wi-Fi, síť, timeout, 429, 5xx, nečitelná odpověď | za 2, 4, 8 … cyklů, nejvýš za interval |
| `Rejected` | 400, 401, 403, `"ok": false` | za běžný interval (opakování nepomůže) |
| `TooLarge` | 413, nebo se dávka nevešla do bufferu | další cykly po jednom uzlu |
| `NotConfigured` | prázdné údaje v `secrets.h` | za běžný interval |

Mimo `onResult()` řeší aplikace (`main.cpp`) ještě tři věci: po resetu (ne po deep sleepu) je `UploadSchedule` nulová, takže se nahrává hned; po zjištěném restartu uzlu (`recv_data::restarted`) zavolá `expedite()` před `tick()`, takže se nahrává v tomto cyklu; a když `morePending()` vrátí `true` (posílala se historie `"prev"` nebo ve frontě čeká další), zavolá `expedite()` po nahrání, takže další je v příštím cyklu. Fronta dvou předchozích běhů se tak vyprázdní ve dvou cyklech po sobě a aktuální historie jde ve třetím. Úplný seznam případů, kdy panel nahrává dřív než za 6 h, je v [README panelu](../../README.md#kdy-nahrávat).

Za cyklus proběhne nejvýš jeden pokus. Timeouty: připojení k Wi-Fi 10 s, každá HTTP operace 10 s.

## Hodiny

Panel nemá vlastní hodiny s baterií. Čas drží RTC čipu: běží i v deep sleepu a přežije softwarový reset, **ne úplné odpojení napájení**.

- Čas se nastaví ze `server_unix` po každém úspěšném nahrání (`panel_clock::set()`, zaloguje i drift od minulé synchronizace).
- `panel_clock::now()` vrací 0, dokud čas není platný (před 1. 1. 2024). `isValid()` se ptá na totéž.
- `floorToSlot()` zaokrouhlí čas dolů na 10 minut, stejně jako server při výpočtu časů slotů.
- `lastSyncUnix()` vrátí čas poslední synchronizace (0 = od zapnutí žádná), `isValidUnix()` ověří, že je hodnota v rozumném rozsahu (2024 až 2100).
- Aplikace (`main.cpp`) nahrává hned po zapnutí, a dokud čas neplatí, ještě před překreslením displeje, aby se čas ukázal už v prvním cyklu.
