# server-dashboard

Server pro data z panelu: **Cloudflare Worker + D1 (SQLite)**.

**Dashboard: https://canary.huhahuh.workers.dev** · panel posílá na `https://canary.huhahuh.workers.dev/v1/ingest`
 Přijímá dávky z panelu ([`central-station`](../central-station/)), ukládá je, vystavuje export pro analýzu a dashboard „Kanárek ve třídě“.

> **Stav (k 2026-12-11):** Worker, schéma, dashboard a testy jsou hotové (`wrangler dev`, 67 testů) a server běžel během reálného nasazení 4.–10. 12. 2026. Nasazuje se automaticky z `main` přes GitHub Actions (viz [Nasazení](#nasazení-na-cloudflare)); D1 databáze v Cloudflare existuje. Otevřené otázky: [`DECISIONS.md`](../../DECISIONS.md) body 2, 3, 5 a 7, plus [Rozhodnout s týmem](#rozhodnout-s-týmem) níže.

```
 uzly ──ESP-NOW──► panel ──HTTPS POST (JSON)──► Worker ──► D1
                     ▲                            │
                     └── ok, server_unix, ack ◄───┤
                                                  ├── GET /v1/export (CSV/JSON) ──► analýza
                                                  └── GET /  (dashboard, statické soubory)
```

## Rychlý start (lokálně, bez hardwaru)

Potřeba je **Node.js 22.12+** (např. `sudo apt install nodejs npm` v novějším Ubuntu, nebo přes [nvm](https://github.com/nvm-sh/nvm): `nvm install --lts`).

```sh
cd firmware/server-dashboard
npm install
cp .dev.vars.example .dev.vars     # lokální token panelu: INGEST_TOKEN=dev-token
npm run db:migrate                 # vytvoří tabulky v lokální D1 (.wrangler/state)
npm run db:demo                    # 30 dní ukázkových dat (rozvrh, přestávky, větrání, restart uzlu)
npm run dev                        # http://localhost:8787
```

Dashboard: **http://localhost:8787**

Další užitečné příkazy:

| Příkaz | Co dělá |
|---|---|
| `npm run simulate` | Chová se jako panel: pošle 6 h dat, zpracuje `ack`, stav drží v `.wrangler/sim-state.json`. Přepínače: `--slots 6`, `--offline 2`, `--restart 3`, `--lose` (odpověď „se ztratí“), `--url`, `--token`. |
| `npm test` | Testy Workeru přímo v runtime Workers s lokální D1 (vitest + `@cloudflare/vitest-plugin`). |
| `npm run typecheck` | Vygeneruje typy z `wrangler.toml` a zkontroluje TypeScript. |
| `npm run db:reset` | Smaže lokální databázi a vytvoří prázdné tabulky. |

Ruční test přes curl:

```sh
curl -s http://localhost:8787/v1/ingest \
  -H "Authorization: Bearer dev-token" -H "Content-Type: application/json" \
  -d '{"v":1,"team":1,"panel":{"cycle":1,"exch_ok":0,"exch_fail":0},
       "nodes":[{"node_id":1,"boot_id":"A1B2C3D4","rssi":-60,"err":0,
                 "last":{"co2":800,"t_x100":2200,"rh_x100":4000,"d15":0,"age_s":2},
                 "hist":{"first_seq":1,"co2":[780,800]}}]}'
```

## Nasazení na Cloudflare

**Automaticky přes GitHub Actions** ([`.github/workflows/server-dashboard.yml`](../../.github/workflows/server-dashboard.yml)):

| Událost | Co se stane |
|---|---|
| pull request se změnou v `firmware/server-dashboard/` nebo `cloud_proto.hpp` | typecheck + testy |
| push do `main` (stejné cesty) | typecheck + testy → migrace D1 (`--remote`) → `wrangler deploy` → kontrola `/v1/health` |
| ručně (Actions → Server (Cloudflare) → Run workflow) | totéž jako push |

Když testy neprojdou, nic se nenasadí. Adresa nasazení je v souhrnu běhu a v GitHubu pod **Environments → cloudflare**.

D1 databáze `canary` už existuje (id ve `wrangler.toml`, region WEUR). GitHub secrets, které workflow potřebuje (Settings → Secrets and variables → Actions):

| Secret | Odkud |
|---|---|
| `CLOUDFLARE_API_TOKEN` | Cloudflare → Manage account → Account API tokens → Create Token → šablona **Edit Cloudflare Workers**, přidat oprávnění **Account · D1 · Edit** |
| `CLOUDFLARE_ACCOUNT_ID` | Cloudflare dashboard, Workers & Pages → vpravo „Account ID“ |
| `INGEST_TOKEN` | náhodný řetězec (`openssl rand -hex 24`), stejný jako `CLOUD_TOKEN` v `secrets.h` panelu |

Změna tokenu panelu: přepsat secret `INGEST_TOKEN` a spustit workflow ručně (deploy ho nahraje spolu s kódem), potom nový token do `secrets.h`.

**Ručně z počítače** (když je potřeba, např. první test bez CI): `npx wrangler login`, potom `npm run deploy` (migrace + deploy) a `npx wrangler secret put INGEST_TOKEN`. Logy běžícího Workeru: `npx wrangler tail`, nebo v Cloudflare dashboardu Workers → canary → Observability.

Test nasazeného serveru: `npm run simulate -- --url https://canary.huhahuh.workers.dev --token <INGEST_TOKEN>`. Simulovaná data potom smazat: `npx wrangler d1 execute canary --remote --command "DELETE FROM samples; DELETE FROM panel_status; DELETE FROM node_status; DELETE FROM node_boots;"`.

> **Pozor:** `npm run db:demo` pracuje jen s **lokální** databází (`--local`). Do produkční databáze ukázková data nepatří.

## Kontrakt s firmwarem

Formát zpráv je v **[`firmware/common/cloud_proto.hpp`](../common/cloud_proto.hpp)**, jediný zdroj pravdy. Worker ho zrcadlí v **[`src/proto.ts`](src/proto.ts)** se stejnými názvy bez prefixu `CLOUD_`.

- Hlavička a `proto.ts` se mění **ve stejném pull requestu**.
- Nekompatibilní změna = zvýšit `CLOUD_FORMAT_VERSION` a přidat novou verzi do `SUPPORTED_VERSIONS` v `proto.ts` (starou chvíli nechat, panely se aktualizují ručně).
- Nové nepovinné pole verzi zvyšovat nemusí, server neznámé klíče ignoruje.

### Co Worker dělá s `POST /v1/ingest`

1. Ověří `Authorization: Bearer <INGEST_TOKEN>` (porovnání v konstantním čase), jinak **401**.
2. Tělo nad 8192 B odmítne s **413** (hlídá `Content-Length` i skutečně přečtené bajty).
3. Neplatný JSON **400 `bad_json`**, neznámé `v` **400 `bad_version`**, špatné schéma **400 `bad_schema`**. Chybová odpověď navíc nese `detail` s cestou k poli (např. `nodes[0].hist.co2[3]: očekáváno celé číslo 0..65535`). Panel ho ignoruje, při ladění přes curl pomůže.
4. Tým mimo `ALLOWED_TEAMS` **403 `forbidden`**.
5. Čas slotů: `ts(seq) = floor10(server_now) − (last_seq − seq) × 600`. Když už je uložený slot stejné řady (`boot_id`) a navázaný čas se od odhadu liší nejvýš o slot, navazuje se na něj (bez duplicit a mezer na hranici dávek). Hodnota `0` v historii se ukládá jako `NULL`.
   - `"prev"` (historie předchozího běhu uzlu po jeho restartu, viz `cloud_proto.hpp`) se ukládá pod svým `boot_id`. Čas vždy navazuje na už uložené sloty té řady, bez nich `floor10(server_now − age_s)`. `ack` uzlu pak potvrzuje `"prev"`.
6. Sloty jednoho uzlu jdou **jedním SQL příkazem** (`INSERT OR IGNORE … SELECT … FROM json_each(?)`). D1 povoluje max. 100 parametrů na dotaz, takže 144 hodnot po jedné by se nevešlo. Sloty, stav uzlů a starty uzlů se zapíšou v jedné transakci.
   - **Starty uzlů** (`node_boots`, jeden řádek za `boot_id`, pro okno Diagnostika): z každé řady slotů (`hist` i `prev`) odhad času startu `ts(last_seq) − last_seq × 600` (±10 min, `boot_ts_src = 'slots'`), z každého uzlu, který odpověděl, přesný čas `server_now − uptime_s` (`'uptime'`) a `reset_reason`. Čas z uptime má přednost před odhadem ze slotů a první hodnota se už nepřepisuje; důvod restartu platí první známý.
7. Vrátí `ok`, `server_unix`, `ack` (uzly, jejichž historie je uložená nebo už byla), `inserted`, `duplicates`.

Opakované odeslání téže dávky je bezpečné (test `opakované odeslání je bezpečné`).

## API

| Endpoint | Autorizace | Co vrací |
|---|---|---|
| `POST /v1/ingest` | `INGEST_TOKEN` | viz výše |
| `GET /v1/export?node=1,2&from=&to=&format=csv\|json&iso=1` | veřejné | Sloty `ts,node_id,boot_id,seq,co2` (podle `cloud_proto.hpp`). Navíc: `node` vynechat = všechny uzly, `format=json`, `iso=1` přidá sloupec `time` (UTC). Bez `from` = všechno, nejvýš 400 dní zpět. |
| `GET /v1/summary` | veřejné | Poslední stav panelu a uzlů, poslední slot, názvy učeben (dashboard) |
| `GET /v1/series?node=&from=&to=&bucket=600` | veřejné | Průběh CO₂ po uzlech, `bucket` = průměrování v s (násobek 600) |
| `GET /v1/status?from=&to=` | veřejné | Historie nahrání (baterie, počty slotů) a stavu uzlů (RSSI, chyby, `boot_id`) |
| `GET /v1/boots?node=&from=&to=` | veřejné | Starty uzlů (okno Diagnostika), výchozí rozsah 90 dní: `boots` = `{ node_id, boot_id, ts, ts_src, reset_reason, first_seen, last_seen }` seřazené podle `ts`; `ts_src` = `uptime` (přesné), `slots` (±10 min) nebo `seen` (čas startu neznámý, `ts` = kdy o něm server poprvé slyšel). `before` = poslední start každého uzlu před `from` (na dobu předchozího běhu), `rooms` = názvy učeben. Do rozpočtu čtení se nepočítá (tabulka je malá). |
| `GET /v1/settings` | veřejné | Jazyk panelu: `{ panel_lang: { lang, requested_at, sent_at, status } }`, `null` = nenastaveno. Je i v `/v1/summary` jako `settings`. |
| `PUT /v1/settings` | `ADMIN_TOKEN` | Tělo `{ "panel_lang": "cs" \| "en" }`, změní jazyk panelu |
| `GET /v1/health` | žádná | `{ ok, public_read }`, bez databáze |

### Jazyk

- **Dashboard** (cs/en): ikona ozubeného kola vpravo nahoře. Drží se jen v `localStorage` prohlížeče, mění se hned. Texty jsou v `public/js/i18n.js`, statické texty v `index.html` mají atributy `data-i18n*`. Názvy učeben se nepřekládají (jsou z `ROOM_NAMES`).
- **Panel**: ve stejném dialogu, uložení chce `ADMIN_TOKEN` (`INGEST_TOKEN` nestačí, viz Bezpečnost). Server drží nastavení v tabulce `panel_settings` a posílá `"lang"` v **každé** úspěšné odpovědi na ingest (když se odpověď ztratí nebo panel přijde o NVS, dorovná se příště). Panel jazyk zpět nehlásí. Stavy: `pending` = panel ho dostane při příští synchronizaci (dashboard ukáže odhad času), `sent` = odesláno, na displeji do 10 min. Bez nastavení server jazyk neposílá a panel kreslí česky.

`/v1/series` a `/v1/export` mají společný denní rozpočet přečtených řádků D1 (`DAILY_READ_BUDGET` v [`src/budget.ts`](src/budget.ts), 2 M ze 5 M free limitu, tabulka `read_budget`). Po jeho vyčerpání vrací `429 rate_limited` s `Retry-After` do půlnoci UTC; ingest a summary dál fungují.

Čtení je veřejné (`PUBLIC_READ = "1"`), zapisovat jde jen s `INGEST_TOKEN`. Kdyby se čtení někdy zamklo (`PUBLIC_READ = "0"`), čtecí endpointy chtějí `READ_TOKEN` (nebo `INGEST_TOKEN`) a dashboard si o token řekne. Všechny časy jsou unixové sekundy (UTC).

## Konfigurace (`wrangler.toml` → `[vars]`)

| Proměnná | Výchozí | Význam |
|---|---|---|
| `ALLOWED_TEAMS` | `"1"` | `LET_TEAM_ID`, za které smí panel zapisovat (pojistka proti datům s cizím `team_id`) |
| `DASHBOARD_TEAM` | `"1"` | Který tým dashboard zobrazuje |
| `PUBLIC_READ` | `"1"` | dashboard a export bez přihlášení; `"0"` = jen s `READ_TOKEN` |
| `ROOM_NAMES` | `SE3.142`, `SE3.146`, `SE3.147` | JSON `{"1":"SE3.142",…}`, stejné jako `kRoomNames` v `main.cpp` panelu (panel názvy neposílá). Bez nastavení „Učebna N“. |
| `UPLOAD_INTERVAL_S` | `21600` | Jak často panel nahrává (dashboard podle toho hlídá, jestli se neztratil) |

Tajemství `INGEST_TOKEN`, volitelně `ADMIN_TOKEN` (změna jazyka panelu z dashboardu, bez něj jazyk změnit nejde) a `READ_TOKEN` (jen pro zamčený režim): produkce přes GitHub secrets (workflow je nahraje při deployi) nebo `wrangler secret put`, lokálně `.dev.vars` (v `.gitignore`).

## Schéma D1

Je v [`migrations/`](migrations/) (místo plánovaného `schema.sql`; migrace umí wrangler aplikovat postupně a pamatuje si, které už proběhly). Vychází z návrhu v [README panelu](../central-station/README.md#schéma-d1-návrh). Změna schématu = nový soubor `000N_*.sql`, starý se nemění.

| Migrace | Tabulka | Obsah |
|---|---|---|
| `0001_init.sql` | `samples` | 10min sloty: `(team, node_id, boot_id, seq)` → `ts`, `co2` (`NULL` = slot bez měření) |
| | `panel_status` | jeden řádek za nahrání: baterie, počítadla, `fw`, `reset_reason` panelu, navíc `nodes_online`, `inserted`, `duplicates` |
| | `node_status` | stav každého uzlu při každém nahrání (online, RSSI, chyby, poslední měření) |
| `0002_panel_lang.sql` | `panel_settings` | jazyk panelu nastavený na dashboardu |
| `0003_read_budget.sql` | `read_budget` | denní počet přečtených řádků pro series a export |
| `0004_node_boots.sql` | `node_boots` | starty uzlů: `boot_ts` + `boot_ts_src` (`uptime` / `slots`), `reset_reason`, `first_seen`, `last_seen`. Migrace doplní i dosavadní běhy ze `samples` a `node_status` (čas odhadem ze slotů, důvod neznámý). |

## Dashboard

Statické soubory v `public/` (HTML, CSS, ES moduly, **bez build kroku a bez knihoven**). Upravit se dají přímo, `npm run dev` změny hned ukáže. Cloudflare je servíruje sám, Worker běží jen pro `/v1/*`.

| Sekce | Obsah |
|---|---|
| **Přehled** | Karty učeben ve stejných barvách jako e-ink (bílá / žlutá VYVĚTRAT / červená NAD LIMITEM / šrafovaná BEZ DAT), poslední CO₂, trend, teplota, vlhkost, signál, chyby čidla, graf 24 h. Částice v pozadí karty houstnou s CO₂. |
| **Filtr** | 24 h / 7 dní / 30 dní / vše / vlastní data, „jen vyučování“ (po–pá 7:30–15:30), výběr učeben. Platí pro graf i analýzu, ukládá se do adresy (dá se sdílet odkaz). |
| **Průběh** | Graf s pásmy 1000/1500 ppm, kurzor s hodnotami všech učeben, přiblížení tažením (dvojklik zpět), šipky na klávesnici, tabulka hodinových průměrů. |
| **Analýza** | Automatické postřehy z dat, souhrn (průměr, medián, 95. percentil, maximum, čas nad 1000/1500, nejdelší úsek nad limitem, počet vyvětrání, pokrytí daty), podíl času v pásmech, seznam epizod nad limitem a vyvětrání (klik = přiblížit v grafu), týdenní profil (den × hodina). |
| **Systém** | Baterie panelu a **odhad výdrže z trendu** (pro srovnání: naměřená spotřeba panelu dává ≈ 167 dní, viz [Energetická bilance](../central-station/README.md#energetická-bilance)), úspěšnost výměn s uzly, dostupnost a restarty uzlů, log nahrání. |
| **Export** | CSV/JSON ke stažení, ukázky pro Python, curl a Excel. |
| **Nastavení** (ozubené kolo) | Jazyk dashboardu a panelu, tlačítko **Otevřít diagnostiku**. |
| **Diagnostika** (okno z Nastavení) | Restarty uzlů z `/v1/boots`: souhrn po učebnách (počet restartů, z toho pádů, poslední start a důvod), časová osa (učebna × čas, tvar a barva značky podle skupiny důvodu: pád/watchdog, napájení, reset tlačítkem/USB/software, neznámý), tabulka všech startů s důvodem, dobou předchozího běhu a `boot_id`. Rozsah 7/30/90 dní/rok. Kód v `public/js/diagnostics.js`. |

**Kanárek:** sedí na kartě, která potřebuje pozornost, a občas přeletí. Nálada podle vzduchu: zpívá (v pořádku), ovívá se (vyvětrat), točí se mu hlava (nad limitem), spí (žádná čerstvá data). Po kliknutí cvrlikne a řekne, co se děje. Dá se vypnout ikonou v hlavičce, respektuje „omezit animace“ v systému.

Přístupnost: světlý i tmavý motiv, barvy učeben ověřené na barvoslepost, stav nikdy jen barvou (vždy i text), graf ovladatelný klávesnicí a s tabulkovou alternativou.

**Čerstvost dat:** panel posílá dávku jen jednou za ~6 h (dřív jen výjimečně, třeba po resetu, viz [Kdy nahrávat](../central-station/README.md#kdy-nahrávat)), takže karty ukazují stav z poslední dávky, ne „živě“. Proto je u každé karty čas měření a v hlavičce indikátor: zelená = v pořádku, žlutá = panel se opozdil, červená = přes 24 h ticho (uzly drží jen 24 h historie, data se začínají ztrácet).

## Struktura

```
server-dashboard/
├── wrangler.toml          Worker, D1 (binding DB), statické soubory, [vars]
├── migrations/            schéma D1
├── src/
│   ├── index.ts           routování
│   ├── proto.ts           zrcadlo common/cloud_proto.hpp
│   ├── validate.ts        kontrola těla ingest
│   ├── ingest.ts          POST /v1/ingest: časy slotů, zápis, ack
│   ├── read.ts            summary, series, status, boots, export
│   ├── settings.ts        GET/PUT /v1/settings (jazyk panelu)
│   ├── budget.ts          denní rozpočet čtení D1
│   ├── http.ts            odpovědi, tokeny, konfigurace
│   └── env.d.ts           typy tajemství
├── public/                dashboard
│   ├── index.html, app.css, _headers (CSP), favicon.svg, 404.html
│   └── js/                main (aplikace), chart (SVG grafy), stats (analýza),
│                          settings (dialog Nastavení), diagnostics (okno Diagnostika),
│                          i18n (texty cs/en), canary (kanárek), air (částice), api, util
├── scripts/
│   ├── seed-demo.mjs      ukázková data do lokální D1
│   └── simulate-panel.mjs simulace panelu
└── test/                  testy (vitest v runtime Workers)
```

## Limity free plánu

| Limit | Hodnota | Spotřeba projektu |
|---|---|---|
| Požadavky na Worker | 100 000 / den | panel 4 / den, dashboard 5 na načtení + 1 za 2 min při otevřené záložce |
| D1 zapsané řádky | 100 000 / den | ~1 000 / den (432 slotů + 16 řádků stavu, i se zápisy do indexů) |
| D1 přečtené řádky | 5 M / den | ~5 000 na načtení dashboardu (7 dní); dotazy jdou přes index; series + export nejvýš 2 M / den (`read_budget`) |
| D1 velikost | 5 GB | rok dat ≈ desítky MB |
| Statické soubory | neomezeně | nepočítají se do požadavků Workeru |

Od 1. 9. 2026 D1 na free plánu po překročení denního limitu vrací chyby až do půlnoci UTC. Panel to bere jako 5xx a zkusí to znovu.

## Bezpečnost

- Repo je veřejné: tokeny jen přes `wrangler secret` a `.dev.vars`.
- Dashboard a export jsou veřejné (rozhodnutí týmu, data jsou jen CO₂, teplota a vlhkost v učebnách). Zápis jen s `INGEST_TOKEN` (test), token se porovnává v konstantním čase.
- Změna nastavení (`PUT /v1/settings`) jen s `ADMIN_TOKEN`; čtecí token ani `INGEST_TOKEN` nestačí (na sdíleném počítači by v prohlížeči zůstal token pro zápis dat). Dashboard drží token jen v `sessionStorage` (do zavření karty).
- Veřejné čtení nemůže vyčerpat denní limit D1 a tím vyřadit ingest: series a export mají denní rozpočet (viz API).
- Dashboard: přísná CSP (`public/_headers`), žádné inline skripty ani styly, data ze serveru se vkládají jen jako text.
- V zamčeném režimu jde sdílet odkaz s tokenem `https://…/#token=…` (fragment se na server neposílá, stránka si ho uloží a z adresy smaže). Používat jen `READ_TOKEN`, nikdy `INGEST_TOKEN`.

## Rozhodnout s týmem

- [x] **Veřejný dashboard:** ano (`PUBLIC_READ = "1"`), 2026-11-28.
- [x] **Názvy učeben** v `ROOM_NAMES` (stejné jako `kRoomNames` v `main.cpp`), 2026-12-03.
- [ ] **Jak dlouho držet data** (teď navždy; ~40 MB za rok, takže to nespěchá).
- [ ] Vlastní doména místo `*.workers.dev`? (Kdyby IoT síť `workers.dev` blokovala, DECISIONS bod 5.)

## TODO

- [x] `wrangler.toml`, schéma, `src/proto.ts`
- [x] `/v1/ingest` s validací a testy (duplicity, restart uzlu, `ack`, chyby 400/401/403/413/405)
- [x] `/v1/export` (CSV, JSON)
- [x] Dashboard
- [x] Automatické nasazení z GitHubu, D1 databáze.
- [x] GitHub secrets a první nasazení (https://canary.huhahuh.workers.dev).
- [x] Diagnostika restartů uzlů (`node_boots`, `/v1/boots`, okno v Nastavení).
- [x] Panel nahrával z místa nasazení na `*.workers.dev` (4.–10. 12. 2026).
- [ ] Skutečná data z panelu chodí od 2. 12. 2026: zkontrolovat časy slotů proti hodinám (±10 min).
