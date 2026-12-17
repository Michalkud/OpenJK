# Jedi Academy – coop pro 2 hráče

Kampaň Jedi Academy ve dvou přes síť (od yavin1 po konec). Je to stejný coop engine jako u Jedi Outcast (`code/coop`),
herní část je v `code/game/g_coop*.cpp`.

## Sestavení z repozitáře

Herní data v repozitáři nejsou: každý hráč potřebuje vlastní Jedi Academy (Steam / GOG) a sestavené soubory
zkopíruje do její složky `GameData` (tam, kde je `base\assets0.pk3`). Oba hráči musí mít build ze stejného commitu.

**Windows (Visual Studio 2022, CMake):**

```
powershell -ExecutionPolicy Bypass -File scripts/coop/build-ja.ps1
```

Výsledek je `dist\JACoop`. Jeho obsah zkopírujte do `GameData`.

**macOS** (`brew install cmake ninja sdl2`, pro Windows build navíc `mingw-w64`):

```
scripts/coop/build-ja.sh          # Mac app: install-ja/JediAcademy/openjk_sp.arm64.app
scripts/coop/build-ja.sh win      # Windows x64 křížově: dist/JACoop-Win64.zip
scripts/coop/build-ja.sh all      # obojí
```

**Tlačítko COOP v hlavním menu** je v `base/zz_coop.pk3`. Obsahuje upravené menu hry, proto ho každý sestaví ze své
hry (potřebuje Python 3): nastavte `JA_GAMEDATA` na svou složku `GameData` před sestavením
(PowerShell: `$env:JA_GAMEDATA = "C:\...\GameData"`, Mac: `JA_GAMEDATA=... scripts/coop/build-ja.sh`).
Ručně: `python tools/ja/make_zz_coop.py <GameData>/base <GameData>/base/zz_coop.pk3`.

V menu COOP: NOVA HRA (hostitel, obtížnost a postava jako v běžné nové hře), NACIST HRU, PRIPOJIT (IP hostitele),
NAJIT V LAN, ODPOJIT. Druhý hráč hraje postavu a meč ze své poslední nové hry.

## Hraní

| Kdo | Windows | Mac / konzole |
|---|---|---|
| Hostitel | `host-coop.bat` (nová hra od yavin1) | `coop_host`, pak `map yavin1` |
| Druhý hráč | `join-coop.bat` a zadat IP hostitele | `coop_connect IP` (konzole: Shift + ~) |

UDP port 29170 (`coop_port`). Přes internet: Tailscale / ZeroTier, nebo přesměrovat UDP 29170 na hostiteli.

Druhý hráč hraje vlastní postavu (model, barvy a meč ze svého nastavení), vlastní body Síly, zbraně a styl meče
si vybírá sám na stejných obrazovkách jako hostitel. Misi vybírá hostitel. Ukládá jen hostitel.

## Testy

Rychlý test celé kampaně (headless, oba hráči): `python3 tools/ja/smoke.py <app> --drive both`,
viz `docs/coop/ja-testing.md`.
