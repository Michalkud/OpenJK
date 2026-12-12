# Audit co-op a bot forku: změny a replikace

Stav k 12. 12. 2026, větev `bot`. Živá verze s komentáři: https://claude.ai/artifact/VdNrbbjr4oMwEtWW3kKpnf

## Shrnutí

Větev `bot` přidává nad OpenJK zhruba 31 000 řádků vlastního kódu: co-op kampaně Jedi Outcast pro dva hráče a testovacího bota. Přibalená knihovna Recast & Detour má dalších 19 000 řádků.

- **Model:** žádný autoritativní server. Každý stroj simuluje, co vlastní, a posílá to partnerovi. Hostitel vlastní mapu, NPC, skripty, savy a čas, host vlastní svého hráče, své střely a NPC, která s ním bojují.
- **Replikace:** snapshoty oběma směry (surové struktury, delta, 8 000 B na paket), configstringy od hostitele a 53 spolehlivých příkazů (44 herních `g`, 9 enginových) pro jednorázové události.
- **Bot** je testovací řidič, ne náhradní partner. Vyplňuje usercmd jako člověk, takže replikaci neobchází. Řídí ho externí supervizor, který v repozitáři není.
- **Hlavní rizika:** tiše zahozené jednorázové příkazy při plné frontě, nehlídané rozložení `playerState_t` mezi Macem a Windows, pravděpodobně rozbitý build JA SP enginu a úplná důvěra ve vstup od partnera.

## Rozsah auditu

Audit pokrývá vše, co větev `bot` přidává nad upstream OpenJK: 357 commitů (303 běžných, 54 merge) od 12. 10. 2026 do 12. 12. 2026. Základem je poslední upstream commit `260c59c2` (29. 9. 2026, „[CG] Fix cg_fovViewModel…“).

| Údaj | Hodnota |
| --- | --- |
| Repozitář | `origin` = github.com/Michalkud/OpenJK, větev `bot` (lokální `main` neexistuje) |
| Změněné soubory | 226 |
| Řádky | +50 033 / −553 |
| Z toho Recast & Detour v1.6.0 (`lib/recastnavigation`) | 31 souborů, +18 927 řádků (převzatá knihovna, zlib) |
| Vlastní kód forku | cca 31 000 řádků |
| Autoři | Michal Kudrnac 301 commitů, xhn11 56 commitů |

Zkoumán byl rozdíl `260c59c2..bot`, zdrojové soubory v `code/coop`, `codeJK2/game/g_coop*`, upravené soubory hry a enginu, testy v `tests/coop` a dokumentace v `docs/coop`. Kód nebyl spouštěn ani kompilován, závěry vycházejí z četby kódu a historie commitů.

## Co se změnilo

Fork dělá z kampaně Jedi Outcast (`codeJK2`) kooperaci pro dva hráče přes vlastní UDP spojení a přidává bota s navigací. Multiplayer (`codemp`) zůstal beze změny. Většina kódu je v nových souborech, do původních souborů hry a enginu fork zasahuje cílenými háčky.

| Oblast | Kde | Řádky (+) | Co přináší |
| --- | --- | --- | --- |
| Jádro co-opu v enginu | `code/coop` (bez navigace) | cca 5 500 | spojení, spolehlivá fronta, snapshoty, configstringy, relace, verze protokolu, hlášení chyb |
| Jádro co-opu ve hře | `codeJK2/game/g_coop*.cpp` (bez bota) | cca 6 500 | vlastnictví entit, repliky, herní příkazy, migrace NPC, Jan/Luke, smrt a respawn, cutscény |
| Bot a navigace | `g_coop_bot*`, `g_coop_path`, `g_coop_nav`, `coop_navmesh`, `coop_navgeom`, `coop_move`, `coop_path`, `coop_door` | cca 9 500 | bot, navmesh, plánování cest, pohyb, vyproštění ze zaseknutí |
| Recast & Detour v1.6.0 | `lib/recastnavigation` | 18 927 | převzatá knihovna navmeshů (zlib) |
| Háčky v původní hře | 46 souborů v `codeJK2` | +2 332 / −522 | největší `wp_saber`, `cg_view`, `g_target`, `g_items`, `Q3_Interface`, `cg_ents`, `g_mover` |
| Háčky v enginu | 24 souborů v `code`, `shared` | +383 / −31 | `sv_*`, `net_chan`, `net_ip`, zvuk, renderer, SDL okno |
| Testy | `tests/coop` | 3 773 | 28 souborů jednotkových testů bez závislostí |
| Skripty a menu | `scripts/coop` | 1 315 | build, balíček, spouštění dvojice, menu COOP a hlášení chyb |
| Dokumentace | `docs` | 1 538 | README pro hráče, checklist, audit „jeden hráč“, návrhy a plány |

Vývoj proběhl ve dvou vlnách. Ve dnech 12.–14. 10. 2026 vzniklo 86 commitů: milníky M4 (snapshoty oběma směry, loutka partnera) a M5–M11 (interakce, migrace NPC, Jan/Luke, cutscény, respawn, savy, menu). Ve dnech 7.–12. 12. 2026 přibylo 217 commitů: opravy co-opu, 30 commitů `bot:` a 54 merge větví `fix-*` a `feat-*` do `bot`.

Drobné změny mimo co-op: renderování na Macu ve fullscreenu v nativním Retina rozlišení (`7d0902c5`) a streamovaný MP3 jako smyčka se přeskočí s varováním místo pádu hry (`e844e360`). Dva merge byly vráceny: `unstick/selftest` (`7ca5edcc`) a `fix-droid` (`03175f21`).

## Síťová architektura

Co-op nemá autoritativní server. Každý stroj simuluje entity, které vlastní, a partnerovi posílá jejich stav. Mapové entity a NPC patří výchozí hostiteli, co stroj za hry sám vytvoří (střely, dočasné entity), patří jemu. Akce na cizí entitě (zásah, použití, sebrání) se posílá vlastníkovi jako herní příkaz `g`.

```mermaid
flowchart LR
    subgraph H["Hostitel (Kyle)"]
        H0["ent 0: Kyle, simuluje hostitel<br/>ent 1: loutka druhého hráče<br/>mapové entity, dveře, skripty<br/>NPC (výchozí vlastník)<br/>save, autosave, přechody map<br/>configstringy, čas hry"]
    end
    subgraph G["Host (Jan / Luke)"]
        G0["ent 0: druhý hráč, simuluje host<br/>ent 1: loutka Kyla<br/>repliky světa hostitele<br/>převzatá NPC, vlastní střely<br/>mapu načítá podle hostitele<br/>hodiny jdou podle snapshotů"]
    end
    H0 == "snapshoty: svět a Kyle, každý frame" ==> G0
    G0 == "snapshoty: hráč 2 a jeho entity" ==> H0
    H0 -- "configstringy, verzované s potvrzením" --> G0
    H0 -- "coop_map, svcmd (cp, ct, cts, st)" --> G0
    H0 <-- "g příkazy: hit, use, pickup, npc… (44)" --> G0
    G0 -- "coop_ready, coop_savereq, bugpart" --> H0
```

Transport: UDP 29170, vlastní netchan s fragmenty 1200 B, spolehlivá fronta 128 příkazů, paket každých 33 ms.

Snapshot nese surové `entityState_t`, `playerState_t` a `coopEntExtra_t` (360 B), kódované delta proti poslednímu potvrzenému snímku. Rozpočet je 8 000 B na paket (`coop_snapshotBytes`), okno 32 snímků. Odesílatel prohazuje čísla entit 0 a 1, takže příjemce je použije, jak přijdou. Hostitel posílá všechny configstringy kromě serverinfo, systeminfo, `CS_AMBIENT_SET` a `CS_PLAYERS`.

| Fáze spojení | Co se děje |
| --- | --- |
| Připojení | host posílá `coopConnect` s výzvou, jménem, heslem a verzí každou 1 s, limit 15 s |
| Kontrola | hostitel ověří `COOP_PROTOCOL` = 11 (přesná shoda), heslo (prostý text), obsazenost a odpoví `coopAccept` |
| Hledání v LAN | `coop_find` vysílá broadcast `coopDiscover`, hostitelé odpovídají jménem, mapou a verzí |
| Načítání mapy | `loading`/`loaded` prodlouží timeout na 120 s, jinak `coop_timeout` 20 s |
| Pád spojení | hostitel se vrací do naslouchání, host obnoví svou obtížnost a odpojí se do menu |

## Co se replikuje

Replikace má tři cesty: snapshoty průběžně nesou stav vlastněných entit, configstringy jdou od hostitele a spolehlivé příkazy nesou jednorázové události. Herních příkazů `g` je 44, enginových 9. Příkaz se posílá jen tehdy, když je partner v mapě.

| Oblast | Jak se přenáší | Směr | Pravidlo |
| --- | --- | --- | --- |
| Hráči: pohyb, animace, zbraň, zdraví | snapshot vlastní entity 0 (`entityState_t` + `playerState_t`) | oba | každý simuluje svého hráče, partner je loutka na entitě 1; vržený meč jde v `coopEntExtra_t` |
| Mapové entity, dveře, výtahy | snapshot + `coopEntExtra_t` (zdraví, flagy, kolize, počty portalů, zvuky podle jména) | hostitel → host | host přehrává pohyb lokálně a novou trajektorii převezme až při začátku dalšího pohybu |
| Střely, výbuchy, dočasné efekty | snapshot + efektová pole v `coopEntExtra_t` | vlastník → partner | paprsek min se převádí na `pos4` |
| Trosky, exploze modelů, sklo | `fxchunks`, `fxexplode`, `fxglass` | kde se to rozbilo → partner | přenáší se událost, ne stav |
| NPC | snapshot od vlastníka; předání `npcst`, `npcgive`, `npctaken`, `npcreq`, `npcclaim` | oba | hostitel rozhoduje každých 200 ms: NPC bojující s druhým hráčem běží u hosta, skriptovaná, spojenecká, mrtvá a NPC v cutscéně u hostitele; hystereze 2 s; smrt vždy na hostiteli (`npcdie`) |
| Zásah, použití, Síla na cizí entitě | `hit`, `use`, `fthrow`, `mtrick` | nevlastník → vlastník | výsledek použije vlastník; `use` jen od hosta k hostiteli |
| Předměty | `pickup`, `sgive`, `drop`, `dropgone` | oba | zbraně každý hráč zvlášť, munice a zdraví tomu, kdo je sebere první, holokrony vždy Kylovi |
| Klíče | `keygive`, `keytake`, `keyset` | oba | klíč dostanou oba hráči, zámek ho bere oběma |
| Spouštěče | `trig` (zapnuto/vypnuto, změny znovu každé 2 s) | hostitel → host | logické spouštěče běží jen u hostitele; `trigger_push`, `trigger_teleport` a `trigger_hurt` každý lokálně |
| Vnímání AI | `alert` (zvuk, zrak), nejvýš jednou za 100 ms | oba | AI partnera slyší a vidí loutku |
| Skripty na Kylovi | `kset` | hostitel → host | povolený seznam: zámky, nesmrtelnost, zdraví, zbraně, Síla, teleport, cíle mise; host ICARUS nespouští |
| Postava druhého hráče | `p2char`, `p2force` (při změně, každých 500 ms) | hostitel → host | Jan bez meče a Síly, Luke má Kylovu Sílu (+ `coop_lukeForceBonus`) |
| Výbava a cíle mise | `p2state` (každých 5 s), `p2need`, `p2restore`, `objs` | oba | hostitel drží výbavu hosta a ukládá ji do savu |
| Cutscény | `cam` (každé volání kamery), `cam req`, `skipreq` | hostitel → host | přeskočení: stisk od obou, nebo dvojitý stisk hostitele do 1,5 s |
| Kulomety, věže, kamery, droidi | `claimed`, `busy`, `release`, `drive`, `undrive` | oba | entita patří tomu, kdo ji použil, druhý uvidí „Obsazeno“ |
| Mapa a přechody | `coop_map`, `coop_ready` | oba | host načte stejnou mapu na obtížnosti hostitele; při přechodu si nese vlastní výbavu |
| Save | `coop_savereq` | host → hostitel | ukládá jen hostitel; chunk `COP2` nese výbavu hosta (4 × 256 B), navigační poznámky a počty portalů |
| Texty na obrazovce | `svcmd` jen `cp`, `ct`, `cts`, `st` | hostitel → host | `print` a `chat` se nepřeposílají |
| Čas | `serverTime` v hlavičce snapshotu | hostitel → host | vyhlazení 5 % na snapshot, extrapolace nejvýš 250 ms, skok při odchylce nad 500 ms, host sleduje zpomalení |
| Pohled partnera | pozice očí v hlavičce snapshotu | oba | přidává entity z PVS partnera do lokálního snapshotu |
| Statistiky | `killed`, `secret` | hostitel → host | zabití a tajemství se počítají oběma |
| Hlášení chyb | `bugpart` (části po 440 B) | host → hostitel | ukládá se do `bugreports/` u hostitele, nic se neodesílá mimo hru |

## Co se nereplikuje

Některé věci si každý stroj řídí sám. Některé jsou záměrně lokální, některé jsou mezery. Moduly `revive`, `standin`, `skip`, `door`, `mover`, `deathcam`, `path`, `puppet`, `navmesh` a `navgeom` v `code/coop` síťovou vrstvu nevolají vůbec. Co potřebují od partnera, dostanou ze snapshotů nebo z příkazů `g`.

| Co | Proč nebo co místo toho | Typ |
| --- | --- | --- |
| Configstringy serverinfo, systeminfo, `CS_AMBIENT_SET`, `CS_PLAYERS` | každý stroj má vlastní | záměr |
| Entity s `EF_PERMANENT`, nepropojené nebo `SVF_NOCLIENT` bez klienta | neposílají se, jako ve vanilla snapshotu | záměr |
| Čepele mečů, cílové entity NPC | každý stroj má vlastní kopii, pointer `saberModel` se před odesláním nuluje | záměr |
| Odhozené zbraně NPC (`COOP_OWNER_LOCAL`) | každý stroj má spárovanou kopii, sebrání hlásí `dropgone` | záměr |
| Fyzikální spouštěče (push, teleport, hurt) pro vlastní entity | běží lokálně | záměr |
| ICARUS skripty a dynamická hudba na hostovi | host je nespouští, skripty běží u hostitele a na Kyla se zrcadlí `kset` | záměr |
| Hodnota `timescale` | host ji odvozuje z měření rychlosti hodin hostitele | záměr |
| Výbava hosta při přechodu mapy | nese ji lokálně `maptransition` | záměr |
| Death cam, vodicí čára, navmesh | jen lokální zobrazení | záměr |
| `moverState` dveří | host (a bot na hostovi) stav odhaduje z polohy | mezera |
| `taskID` a stav ICARUS při předání NPC | zůstávají u hostitele | mezera |
| AI stav NPC, která běží u hosta, v savu | hostitel ukládá stav z posledního předání, aktuální je jen poloha a zdraví | mezera |
| Kdo sebral kterou zbraň, spárované dropy, obsazené kulomety a řízení droidů | nejsou v savu | mezera |
| Pole `triggerEnabled` v `coopEntExtra_t` | posílá se, ale nic ho nečte (stejný bit nese `svFlags`) | mrtvé pole |

Kód, který pořád bere entitu 0 jako „hráče“: `Seeker_FollowPlayer` (`AI_Seeker.cpp:405-460`), `spotlight_think` (`g_turret.cpp:1807-1810`, `target2` spustí jen hráč hostitele) a tři místa v `AI_Jedi.cpp` (2180, 2311, 5201). V `AI_Jedi` to vadí jen tehdy, když hostitel simuluje NPC, jehož nepřítelem je loutka. Dokument `docs/coop/player-audit.md` je v tomhle zastaralý: vlastnictví kulometů, věží a kamer už hotové je, `AI_Sentry` a `AI_Remote` entitu 0 nepoužívají a soubor `g_emplaced.cpp` neexistuje.

## Bot

Bot je testovací řidič pro bezobslužné testování co-opu, ne náhrada za chybějícího hráče. Řídí entitu 0 na hostiteli i na hostovi, takže dva boti mohou hrát kampaň bez lidí (`g_coop_bot.cpp:10-13`). O tom, kam jít, nerozhoduje: čte to externí supervizor `tools/bot`, který v repozitáři není a nikdy nebyl.

| Otázka | Zjištění |
| --- | --- |
| Jak ovládá hráče | Přepíše usercmd (pohyb, tlačítka, zbraň, úhly) přes export `Bot_UserCmd` volaný z `cl_input.cpp:712`. Dál jde vše stejnou cestou jako u člověka, replikace se nemění. |
| Posílá co-op příkazy? | Ne. Jediné `SendConsoleCommand` (`g_coop_bot.cpp:3836`) spouští lokálně text z příkazového souboru. |
| Čte stav partnera? | Ano, replikovanou loutku `G_PlayerNum(1)`: uhýbání na výtahu, přepínače dveří, stavový soubor. |
| Dveře na hostovi | Stav odvozuje z polohy, protože `moverState` se nereplikuje (`:320`). |
| Navigace | Graf NPC waypointů a vlastní odkazy (přikrčení, seskok, skok, jízda) změřené tracemi při startu levelu, k tomu naučené chůze. Recast navmesh bot nepoužívá, slouží vodicí čáře (H) a zobrazení sítě (N). |
| Boj a překážky | Míří od ústí hlavně s předstihem, tiskne přepínače, jezdí na výtahu po jednom, vyhýbá se drtičům a propastem. Při zaseknutí zkouší úkrok, use, skok a nový plán, po 9 s hlásí „stuck“. |
| Výstupy | Stavový JSON každých 250 ms (poloha, zdraví, zbraně, Síla, cíl, nepřátelé, otisk NPC, moverů a cílů pro porovnání obou strojů). `r_streamFile` ukládá snímky jako JPEG, `s_streamPort` posílá zvuk jako PCM na lokální UDP (na Windows jen prázdná funkce). |

Ovládání: cvary `bot_enable` (výchozí 0), `bot_stateFile`, `bot_cmdFile`, `bot_fight` a další, příkazy `bot_goto`, `bot_straight`, `bot_ride`, `bot_look`, `bot_tap`, `bot_stop`, `bot_weapon`, `bot_link`, `bot_badlink`, `bot_links` a `bot_dump`. Žádný z nich není chráněn jako cheat.

Historie: 30 commitů `bot:` ze 7.–9. 12. 2026, další práce na botovi přišla pod prefixem `coop:` (soubory bota mění celkem 49 commitů). Od 7. 12. je `bot` integrační větev, do které se slučují větve `fix-*`. Návrh unstick počítá s tím, že kód bota bude bez dozoru měnit jazykový model a slučovat ho po automatické kontrole. Tahle cesta na větvi už běžela (`cc2ee81b`, vráceno v `7ca5edcc`).

Co bot mění v běžné hře:

- Game API má nový export `Bot_UserCmd`, klient ho volá každý frame.
- Háčky v `G_Damage`, `FireWeapon`, `InitGame` a `G_RunFrame` se volají i bez bota.
- Vodicí čára v normálním co-opu staví odkazy bota. Na dobu traců přitom odpojí až 1 024 pevných entit a v témže framu je vrátí (`g_coop_botlinks.cpp:419-435`).
- Navmesh se staví při startu levelu ve vlákně a ukládá do `coopnav/<mapa>-<hash>-v<verze>.nav` v domovské složce. Staré soubory nikdo neuklidí.
- Odměna za přeskočení yavin_temple už nedává žádnou Sílu (`g_coop_life.cpp:1213`, commit `ba2fe2da`). Kód to zdůvodňuje tím, že startovní skript levelu Sílu nuluje, změna ale přišla v commitu o testovací výbavě.

## Rizika a doporučení

Největší riziko pro hru je tiše ztracený jednorázový příkaz, pro build nehlídané rozložení struktur mezi platformami. Bezpečnostní nedostatky jsou přijatelné pro hru dvou přátel, ne pro veřejně dostupného hostitele. Rizika jsou seřazena od nejzávažnějšího. Nic z toho nebylo ověřeno za běhu ani kompilací.

| # | Riziko | Kde | Dopad |
| --- | --- | --- | --- |
| 1 | Jednorázové příkazy se při plné frontě (méně než 4 ze 128 slotů) zahodí jen se záznamem v logu. `G_CoopSend` nic nevrací a znovu se posílá jen `trig`. | `g_coop.cpp:252`, `coop_session.cpp:120-129` | ztracený `p2char` (příznak se nastaví před odesláním, `g_coop_p2.cpp:600`), `objs`, `pickup`, klíče, `cam disable`; ztracený `npcgive`/`npctaken` nechá NPC zamrzlé ve stavu předávání bez timeoutu |
| 2 | `entityState_t` a `playerState_t` se posílají surově, hlídá se jen dělitelnost 4. `playerState_t` obsahuje pointer. Při rozdílné velikosti projde handshake a snapshoty se pak tiše ignorují. | `coop_shared.h:52-55`, `coop_snapshot.cpp:353-360` | 32bitový build proti 64bitovému Macu se spojí, ale partner se nikdy neobjeví; stejná velikost s jiným rozložením projde úplně |
| 3 | `cl_input.cpp` volá `ge->Bot_UserCmd` bez `#ifdef JK2_MODE`, pole existuje jen pro JK2. | `cl_input.cpp:712`, `code/game/g_public.h:456-465` | pravděpodobně rozbitý build JA SP enginu, který je ve výchozím nastavení zapnutý (`BuildSPEngine` ON) |
| 4 | Příjemce věří partnerovi. `coop_map` vkládá název mapy a cíl spawnu do konzole bez kontroly, `coop_savereq` nefiltruje nový řádek, `svcmd` má povolený seznam jen u odesílatele, `hit` nekontroluje příznaky poškození, `npcgive` přetypuje čísla na funkce (neznámá hodnota = `ERR_DROP`), řetězce v `coopEntExtra_t` nemusí končit nulou. | `coop_session.cpp:221-223, 297-309`, `g_coop_act.cpp:115-118`, `g_coop_npc.cpp:724-745` | zlomyslný partner může spustit příkazy konzole nebo shodit hru |
| 5 | Heslo jde v prostém textu, ve výchozím stavu žádné není, port naslouchá na všech rozhraních, `coopDisconnect` se přijme bez výzvy. | `coop_link.cpp:460, 514-515, 700, 736` | kdokoli v síti se může připojit jako host nebo spojení ukončit |
| 6 | Příkazový soubor bota se čte i s `bot_enable 0` (testuje se pointer cvaru, ne hodnota) a spouští se bez filtru. `bot_dump` a `bot_links` zapisují na libovolnou cestu mimo sandbox. Cvary bota nejsou chráněné jako cheat. | `g_coop_bot.cpp:3836-3843, 4106, 4126` | kdo nastaví `bot_cmdFile`, spouští příkazy; `bot_enable 1` je aimbot pro kohokoli |
| 7 | `rename()` na existující soubor na Windows selže, návratová hodnota se nekontroluje. | `g_coop_bot.cpp:3812`, `tr_backend.cpp:1567` | stavový soubor bota a stream snímků se na Windows po prvním zápisu neaktualizují |
| 8 | `hit`, `use`, `mtrick` a `npcdie` nekontrolují, jestli slot entity mezitím nedostala jiná entita (`fthrow` to kontroluje). | `g_coop_act.cpp:109, 148, 1551`, `g_coop_npc.cpp:1129` | zásah nebo použití dopadne na špatnou entitu |
| 9 | Spárované odhozené zbraně přežijí odchod partnera. | `g_coop.cpp:90`, `g_coop_act.cpp:190` | host, který se znovu připojí, je nevidí |
| 10 | „Skriptované“ NPC se pozná jen podle `IsRunning()`, které je false, když skript čeká na úkol. | `g_coop_npc.cpp:801`, `g_coop_p2.cpp:833-840` | skript hostitele může uvíznout na NPC, které běží u hosta (neověřeno) |
| 11 | Supervizor bota `tools/bot` v repozitáři chybí, 4 183 řádků bota nemá testy a CI co-op testy nespouští (`BuildCoopTests` je ve výchozím stavu OFF). | `CMakeLists.txt:55`, `.github/workflows/build.yml` | testování botem nejde z repozitáře zopakovat |

Doporučení podle priority:

1. Spolehlivé doručení jednorázových příkazů: vracet výsledek z `G_CoopSend`, příznaky jako `g_coopP2Sent` nastavovat až po úspěšném odeslání a přidat timeout k předávání NPC.
2. Zařadit velikosti a offsety `entityState_t` a `playerState_t` do `static_assert` a velikosti struktur poslat už v handshaku, aby nekompatibilní build byl odmítnut s hláškou.
3. Obalit volání `Bot_UserCmd` v `cl_input.cpp` do `#ifdef JK2_MODE` a ověřit build JA SP.
4. Validovat vstup od partnera: názvy map a savů jen z bezpečných znaků, povolený seznam `svcmd` i u příjemce, rozsahy u `hit` a `npcgive`, ukončení řetězců nulou.
5. Příkazový soubor bota číst jen při `bot_enable` != 0, cvary bota označit jako cheat a na Windows před `rename()` smazat cílový soubor.
6. Zapnout `BuildCoopTests` v CI a aktualizovat `docs/coop/player-audit.md`.
