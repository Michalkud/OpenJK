# Progress tracking and bug reports: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An option that records the game while two brothers play, and a window to report a bug from inside the game.

**Architecture:** The game module builds one JSON line about the players and hands it to the engine (new import
`Coop_Track`). The engine keeps the last minutes of those lines and of the console in memory, makes a report out of
them and the menu's picture, writes it to disk, and the guest's engine also sends it to the host in small reliable
commands. The bug board reads the host's report folders.

**Tech Stack:** C++ (OpenJK JK2SP, code/coop + codeJK2/game), JK2 .menu scripts in zz_coop.pk3, Python (tools/bot).

**Spec:** docs/superpowers/specs/2026-12-10-bug-report-design.md

## Global Constraints
- Tracking is off by default and remembered: `coop_track "0"` CVAR_ARCHIVE. A sample every 2000 ms.
- F8 is bound to `coop_report` only when F8 has no binding and no key has `coop_report`.
- The picture and state are taken before the window is drawn. Cancel writes nothing.
- Nothing leaves the machines except over the co-op link.
- Guest transfer: at most one 480-byte part every 50 ms, and only with more than 96 free reliable slots.
- Everything from the partner is untrusted: id `[A-Za-z0-9-]{1,40}`, part 0..3, size at most 262144, offsets in order.
- Both machines need the same build: GAME_API_VERSION 16 -> 17.
- jedi-coop rule: tests are written with the code and all run once at the end.

## Review Focus
- The link drops halfway through the guest's report: it is sent again from the start of its current part.
- A text with quotes, backslashes or Czech letters: report.json still parses.
- F8 in the main menu, during a load or with the window already open: nothing breaks, no second report.
- The report id from the partner contains "../": refused, nothing written.
- The disk refuses a file: the game says so and goes on.

---

### Task 1: pure helpers
**Files:** Create code/coop/coop_bug.h, code/coop/coop_bug.cpp, tests/coop/test_bug.cpp; modify both CMakeLists.
**Produces:**
```cpp
struct coopTail_t { char text[32768]; int len; };
void CoopTail_Add( coopTail_t *t, const char *s );              // drops whole old lines to make room
bool CoopBug_SafeId( const char *id );
int  CoopBug_Json( const char *in, char *out, int size );       // escaped, no quotes round it; bytes >= 128 as \u00XX
void CoopBug_Hex( const unsigned char *in, int len, char *out );
struct coopBugRx_t { char id[41]; int part, size, got; unsigned char data[COOP_BUG_MAX_PART]; };
int  CoopBugRx_Part( coopBugRx_t *rx, const char *id, int part, int size, int off, const char *hex );  // 0 refused, 1 taken, 2 part complete
```
- [ ] Tests: the tail keeps only whole lines and the newest; ids "../x", "" and 41 chars refused; `a"b\` + newline + byte 0xE1 escapes to `a\"b\\\u000aá`; a part in two pieces completes; offset out of order, size 262145, part 4 and odd hex are refused; offset 0 starts again.
- [ ] Implement and commit.

### Task 2: the engine
**Files:** Create code/coop/coop_report.cpp; modify coop_public.h, coop_link.cpp (Init, Frame, reliable "bugpart"), common.cpp (Com_Printf), sv_game.cpp and both g_public.h (import `void (*Coop_Track)( const char *line, int now )`).
**Produces:** commands `coop_report` (takes picture and state, opens "coopReportMenu"), `coop_report_send`; cvars `coop_track`, `ui_bugKind` (1..6), `ui_bugText`; files `bugreports/<id>/{shot.jpg,track.jsonl,log.txt,report.json}`, report.json last; `progress/<start>.jsonl` while tracking.
- [ ] Implement, build and commit.

### Task 3: the game's line
**Files:** Create codeJK2/game/g_coop_track.cpp; modify g_svcmds.cpp (`coop_state`), the per-frame caller, CMake.
**Produces:** `{"ev":"","t":..,"map":"..","me":{"o":[x,y,z],"h":..,"a":..,"w":..},"pa":{..}|null,"cam":0,"obj":[[id,status]]}`; `ev` is "", "start", "died", "alive", "partner died", "partner alive", "objectives", "save" or "now".
- [ ] Implement, build and commit.

### Task 4: the menus
**Files:** Create scripts/coop/ui/coopreport.menu; modify tools/xhn11/make_zz_coop.py (adds it, the option to ui/setup.menu and ui/ingamesetup.menu from assets2 at y=331, the button to ui/ingame.menu).
- [ ] Implement, build the pk3 into the scratchpad, check each edited menu is balanced.

### Task 5: the board
**Files:** tools/bot/kanban.py, kanban.html, tests/test_reports.py.
- [ ] Test: a report folder gives one card (kind, text, who, picture, log); a folder without report.json, or with a broken one, gives none.
- [ ] Implement (live files: patch, py_compile, os.replace).

### Task 6: check it
- [ ] A headless pair in a scratch install: the guest reports, the host's folder gets all four files and the picture opens; the link is cut halfway once; solo report; F8 bound; the menu loads without parse errors.
- [ ] Unit suite once, one Fable review.
