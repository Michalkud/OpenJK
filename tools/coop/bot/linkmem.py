"""Memory of the bots' extra links per level (the movement plan, Task 7): links learnt from walks and how often
each link was crossed or failed. Kept in bot-state/links/<map>.json as {"from-to": {"kind", "need", "ok", "fail", "at"}},
sent to a bot as `bot_link` commands when its level starts, and merged back from its state's "linkStats"."""


def lines(memory):
    """The bot_link commands for a level's memory, or ["bot_link none"] when there is none."""
    out = []
    for key, link in sorted((memory or {}).items(), key=lambda kv: [int(n) for n in kv[0].split("-")]):
        a, b = key.split("-")
        out.append(f"bot_link {a} {b} {link['kind']} {link.get('need', 0)} {link.get('ok', 0)} {link.get('fail', 0)}")
    return out or ["bot_link none"]


def table(stats):
    """{"from-to": {...}} from a state's linkStats [[from, to, kind, need, ok, fail, source], ...]."""
    return {f"{a}-{b}": {"kind": kind, "need": need, "ok": ok, "fail": fail}
            for a, b, kind, need, ok, fail, _source in stats or []}


DAY = 86400


def decay(memory, now):
    """Links not tried for a day have their counts halved for each whole day: a link given up (CoopMove_LinkDropped)
    is tried again some day, by the whole fleet. "at" is the clock: when a bot last changed the link's counts (merge),
    moved on by the days already taken off; a link with no clock starts one now."""
    out = {}
    for key, link in (memory or {}).items():
        link = dict(link)
        at = link.get("at")
        if at is None:
            link["at"] = now
        elif now - at >= DAY:
            days = int((now - at) // DAY)
            for count in ("ok", "fail"):
                link[count] = link.get(count, 0) >> days
            link["at"] = at + days * DAY
        out[key] = link
    return out


def merge(memory, before, after, now=None):
    """Applies only what this bot changed between two of its tables to the shared memory: other bots' pairs write
    their own changes. Counts move by this bot's difference (another bot may have added walks meanwhile); kind and
    need are taken from this bot when it changed the link. now: the changed links' clock (decay) is set to it."""
    out = {k: dict(v) for k, v in (memory or {}).items()}
    for key in (before or {}).keys() | (after or {}).keys():
        old, new = (before or {}).get(key), (after or {}).get(key)
        if new is None or old == new:
            continue
        mem = out.setdefault(key, {"kind": new["kind"], "need": new.get("need", 0), "ok": 0, "fail": 0})
        mem["kind"], mem["need"] = new["kind"], new.get("need", 0)
        for count in ("ok", "fail"):
            mem[count] = max(0, mem.get(count, 0) + new.get(count, 0) - (old or {}).get(count, 0))
        if now is not None:
            mem["at"] = now
    return out
