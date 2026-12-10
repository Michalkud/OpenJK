# Progress tracking and in-game bug reports: design

Status: approved by the user on 2026-12-10.

## Why
The two brothers will play-test the co-op build over the internet. When something goes wrong they need to say so
without leaving the game, and whoever fixes it needs to see what led up to it.

## What the player gets
- **Setup > Game Options > "Track game progress"**: off by default, remembered. While on, each machine records its
  game every few seconds: level, both players' position, health and weapons, objectives, deaths, saves and loads.
- **F8, or "Report a bug" in the Esc menu**: a small window over the game. Pick one of six kinds (stuck; door or
  lift; enemy or character; my player; we see different things; something else), optionally type a line, Send.
- Works for both players. The guest's report travels over the co-op connection to the host's Mac.
- Each report is a card on the bug board: screenshot, kind, text, who, level, tracking of the last minutes, log tail.

## Rules
- Co-op does not pause behind menus. So the screenshot and the game state are taken when the window opens, before it
  is drawn, and two clicks are enough to send. Cancel deletes what was taken.
- Reports work with tracking off, without the history, and while playing alone.
- Nothing goes online: files on each machine and the co-op connection only.
- Recording and reporting must never disturb play: no hitch, no flood of the reliable channel, no crash when a file
  cannot be written or the partner leaves halfway.
- F8 must not take over a key the player has bound to something else.

## Approaches considered
- **In the game (chosen):** no leaving the game, and the link already reaches the Mac.
- A web page on the Mac: the brother's PC cannot reach the Mac, and you must leave the game.
- A key that only saves a screenshot: no description, so nothing says what was wrong.

## Left to the builder (Claude's calls)
- Both players need the new build and the same zz_coop.pk3.
- Non-goals: sending anything to the internet, voice, video.
