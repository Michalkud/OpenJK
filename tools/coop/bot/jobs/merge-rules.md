# Merging into `bot` and refreshing bot-app

Everyone who merges into `bot` (`~/jedi-coop/wt/bot`) or refreshes `~/jedi-coop/bot-app` takes the same lock first:
`bot-state/merge.lock`, through `common.locked` (Python: `with common.locked(f"{STATE_DIR}/merge.lock"):`; the
lock file is `merge.lock.lock`). The autopilot and person-driven sessions (Claude) both do.

- The autopilot merges a reviewed Opus unstick fix only while holding the lock and only when
  `git -C wt/bot status --porcelain` is empty. It never waits on the lock: when someone else holds it, or wt/bot has
  uncommitted changes, the job stays "ready to merge" and the reason is logged once an hour in autopilot.log.
- It merges with `git merge --no-ff` (a merge commit a revert can name), builds wt/bot/build and runs CoopTests. On
  any failure it goes back with `git reset --hard <the commit before>`: safe only because the tree was clean and
  the lock is held.
- Refreshing bot-app: stop the autopilot's children and wait until `pgrep -f "jedi-coop/bot-app/"` is empty;
  `cmake --install wt/bot/build --prefix bot-app`; `codesign --force --deep -s - bot-app/JediOutcast/openjo_sp.arm64.app`;
  `rm -rf bot-app/JediOutcast/openjo_sp-headless.app`; restart (the autopilot's next loop does).
- A merged fix is watched for 30 run-hours; worse by half in stucks or crashes per run-hour: `git revert -m 1` of
  the merge, under the same lock, then the same refresh. A job file with `"force": "revert"` is reverted at once.
- Restarting the autopilot (launchctl bootout + bootstrap) also happens under the lock.
- Nothing is ever pushed.
