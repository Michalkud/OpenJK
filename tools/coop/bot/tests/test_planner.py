import json
import os
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import planner  # noqa: E402


class World:
    """bsp.BSP stand-in: a floor at z 0 everywhere except a pit for x > 5000."""

    walls = ()      # (x0, x1, y0, y1): solid boxes from floor to ceiling

    def stand(self, x, y, z, maxdrop=400):
        if x > 5000 or z - maxdrop > 0 or self.solid((x, y, 40)):
            return None
        return 24

    def solid(self, p):
        return any(x0 <= p[0] <= x1 and y0 <= p[1] <= y1 for x0, x1, y0, y1 in self.walls)


ENTS = [
    {"num": 0, "classname": "player", "isClient": 1, "origin": [0, 0, 24], "center": [0, 0, 32], "size": [34, 34, 66]},
    {"num": 50, "classname": "func_door", "targetname": "bigdoor", "target": "", "center": [400, 0, 64],
     "size": [16, 128, 128], "eType": 4, "origin": [0, 0, 0]},
    {"num": 60, "classname": "target_relay", "targetname": "relay1", "target": "bigdoor", "center": [0, 0, 0],
     "size": [0, 0, 0], "origin": [10, 10, 10]},
    {"num": 61, "classname": "func_usable", "targetname": "", "target": "relay1", "center": [200, 300, 48],
     "size": [8, 32, 32], "eType": 4, "origin": [0, 0, 0]},
    {"num": 70, "classname": "func_plat", "targetname": "lift", "target": "", "center": [-300, 0, 0],
     "size": [128, 128, 16], "eType": 4, "origin": [0, 0, 0]},
    {"num": 80, "classname": "NPC_Imperial", "targetname": "officer", "target": "", "center": [0, 0, 0],
     "size": [0, 0, 0], "origin": [100, 100, 24], "health": 40, "npcType": "imperial", "isClient": 1,
     "message": "key1"},
    {"num": 90, "classname": "ammo_blaster", "center": [0, 0, 0], "size": [0, 0, 0], "origin": [50, 50, 24]},
    {"num": 91, "classname": "trigger_multiple", "target": "x", "spawnflags": 0, "center": [20, 20, 20],
     "size": [64, 64, 64]},
    {"num": 99, "classname": "func_usable", "target": "far", "center": [9000, 9000, 0], "size": [8, 8, 8], "eType": 4},
]


def ctx(**extra):
    offered = planner.actionable(ENTS, [[0, 0, 24]], {50: 9}, {61})
    base = {"map": "testmap", "trigger": "the route step failed", "task_id": "t2", "task_text": "t2: open the big door",
            "task_at": [500, 0, 24], "tasks": [{"id": "t1", "title": "walk in", "status": "done"},
                                               {"id": "t2", "title": "open the big door", "status": "doing"}],
            "ents": ENTS, "offered": offered, "chain": ["#61 func_usable: func_usable #61 -> target_relay #60"],
            "bots": {"host": {"origin": [0, 0, 24], "health": 100, "blockDoor": {"num": 50, "verdict": 9,
                     "targetname": "bigdoor", "words": "closed: a switch, trigger or script elsewhere opens it"},
                              "goal": {"status": "blocked", "point": [500, 0, 24]},
                              "objectives": [{"id": 3, "status": 0}]},
                     "guest": {"origin": [30, 30, 24], "health": 0, "goal": {"status": "none"}}},
            "events": [f"12:00:{i:02d} event {i}" for i in range(25)], "walkthrough": ["1. Press the switch."],
            "sides": ["host", "guest"], "stalled": "host", "key": "t2|step|door50:9|0,0,0",
            "attempts": ["goto #50 -> failed"], "remembered": []}
    base.update(extra)
    return base


class PromptTest(unittest.TestCase):
    def test_sections_and_marks(self):
        text = planner.build_prompt(ctx())
        for part in ("LEVEL:", "STALLED TASK:", "t2: open the big door", "tried: goto #50 -> failed", "BOTS:",
                     "host: at 0 0 24", "guest:", "DEAD", "blocked by door #50", "WHAT OPENS THE BLOCKING DOOR",
                     "#61 func_usable", "opens the blocking door", "t2 [doing]", "<== STALLED", "LAST EVENTS",
                     "WALKTHROUGH", "Press the switch", "game objectives"):
            self.assertIn(part, text, part)
        self.assertNotIn("ammo_blaster", text)          # not actionable
        self.assertNotIn("#99", text)                   # 1500+ away and not in the chain
        self.assertNotIn("#91", text)                   # a walk-in trigger
        self.assertIn("#80 NPC_Imperial 'officer'", text)   # an NPC is a client too, and it carries a key
        self.assertIn("carries key 'key1'", text)

    def test_budget(self):
        big = ctx(walkthrough=[f"line {i} " + "x" * 200 for i in range(40)],
                  events=[f"event {i} " + "y" * 140 for i in range(30)])
        text = planner.build_prompt(big, limit=5000)
        self.assertLessEqual(len(text), 5000)
        self.assertIn("STALLED TASK", text)
        self.assertIn("event 29", text)                 # the newest events stay

    def test_door_chain_through_relay(self):
        chain = planner.door_chain(ENTS, 50)
        self.assertEqual([e["num"] for e, _ in chain], [61])
        self.assertIn("target_relay #60", chain[0][1])
        self.assertEqual(planner.door_chain(ENTS, 70), [])      # nothing targets the lift

    def test_spoken_thinking(self):
        text = 'Thinking: The door at (400.5, 0, 64) is closed. Switch #61 opens it.\n{"action": "use"}'
        said = planner.spoken(text)
        self.assertNotIn("{", said)
        self.assertNotIn("400", said)
        self.assertIn("entity 61", said)
        self.assertTrue(said.startswith("The door"))

    def test_walkthrough_is_the_fixed_head(self):
        text = planner.build_prompt(ctx())
        self.assertTrue(text.startswith("WALKTHROUGH:\n1. Press the switch.\n\n"))
        head = planner.prompt_head(text)
        self.assertEqual(text[:head], "WALKTHROUGH:\n1. Press the switch.\n\n")
        self.assertEqual(planner.prompt_head(planner.build_prompt(ctx(walkthrough=[]))), 0)

    def test_stand_spot_nearest_bot_in_sight(self):
        world = World()
        # a panel at x 200: the nearest ring around it, the spot nearest the bot (which stands at x 0)
        spot = planner.stand_spot(world, [200, 0, 40], near=[0, 0, 24], rings=(40,))
        self.assertEqual(spot, [160, 0, 24])
        # a wall between the panel and the west side: the spot is on the side it can be seen from
        world.walls = ((170, 175, -200, 200),)
        spot = planner.stand_spot(world, [200, 0, 40], near=[0, 0, 24], rings=(40,))
        self.assertGreater(spot[0], 175)
        # a floor far below the thing is not a place to press it from
        self.assertIsNone(planner.stand_spot(World(), [0, 0, 400], rings=(0, 40)))

    def test_walkthrough_lines(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(f"{d}/walkthrough")
            open(f"{d}/walkthrough/m.md", "w").write("# m\n## Steps\n1. Do a.\n2. Do b.\n## Sources\n- http://x\n")
            self.assertEqual(planner.walkthrough_lines("m", d), ["1. Do a.", "2. Do b."])
            self.assertEqual(planner.walkthrough_lines("none", d), [])


class ValidateTest(unittest.TestCase):
    def check(self, answer, **extra):
        return planner.validate(answer, ctx(**extra), World())

    def test_use_switch(self):
        plan, error = self.check({"action": "use", "target": "#61", "who": "host", "reason": "opens it"})
        self.assertIsNone(error)
        self.assertEqual((plan["action"], plan["ent"], plan["sig"]), ("use", 61, "use #61"))
        self.assertEqual(plan["look"], [200, 300, 48])
        self.assertEqual(plan["point"][2], 24)

    def test_targetname_and_missing(self):
        plan, error = self.check({"action": "goto", "target": "officer"})
        self.assertEqual(plan["ent"], 80)
        self.assertEqual(plan["who"], "host")           # the stalled bot by default
        self.assertIsNone(self.check({"action": "use", "target": "#12345"})[0])
        self.assertIn("not one", self.check({"action": "use", "target": "#12345"})[1])

    def test_reused_number(self):
        offered = [dict(i) for i in ctx()["offered"]]
        for i in offered:
            if i["num"] == 61:
                i["class"] = "func_button"
        plan, error = self.check({"action": "use", "target": "#61"}, offered=offered)
        self.assertIsNone(plan)
        self.assertIn("now a func_usable", error)

    def test_standable(self):
        self.assertIsNotNone(self.check({"action": "goto", "target": "100 100 24"})[0])
        plan, error = self.check({"action": "goto", "target": "6000 0 24"})
        self.assertIsNone(plan)
        self.assertIn("not a place a player can stand", error)

    def test_ride(self):
        plan, error = self.check({"action": "ride", "target": "#70", "off": "-300 200 24"})
        self.assertIsNone(error)
        self.assertEqual(plan["sig"], "ride #70")
        self.assertIn("not a mover", self.check({"action": "ride", "target": "#80"})[1])

    def test_no_cheats(self):
        for answer in ({"action": "goto", "target": "setviewpos 1 2 3"}, {"action": "use", "target": "noclip"},
                       {"action": "teleport", "target": "#61"}, {"action": "wait", "target": "god"},
                       {"action": "use", "target": "#61", "cmd": "give all"}):
            plan, error = self.check(answer)
            self.assertIsNone(plan, answer)

    def test_wait_forms(self):
        self.assertEqual(self.check({"action": "wait", "seconds": 10})[0]["seconds"], 10)
        self.assertEqual(self.check({"action": "wait", "target": "objective 3"})[0]["until"],
                         {"type": "objective", "id": 3})
        self.assertEqual(self.check({"action": "wait", "target": "door 50"})[0]["until"], {"type": "door", "num": 50})
        self.assertIsNone(self.check({"action": "wait", "seconds": 600})[0])

    def test_skip_task_is_the_last_resort(self):
        plan, error = self.check({"action": "skip_task", "reason": "too hard"}, failed_actions=1)
        self.assertIsNone(plan)
        self.assertIn("skip_task is the last resort: allowed after 2 failed actions for this task (1 so far", error)
        self.assertIsNotNone(self.check({"action": "skip_task"}, failed_actions=2)[0])
        self.assertIn("Refused until two other actions", planner.SYSTEM)

    def test_swap_skip_person(self):
        self.assertEqual(self.check({"action": "swap"})[0]["who"], "guest")
        self.assertEqual(self.check({"action": "skip_task", "reason": "optional"})[0]["sig"], "skip_task")
        plan = self.check({"action": "needs_person", "note": "a key no bot can get"})[0]
        self.assertEqual(plan["note"], "a key no bot can get")
        self.assertIsNone(self.check({"action": "fly"})[0])

    def test_no_repeat(self):
        plan, error = self.check({"action": "use", "target": "#61"}, no_repeat=["use #61"])
        self.assertIsNone(plan)
        self.assertIn("already tried", error)
        self.assertIsNotNone(self.check({"action": "goto", "target": "#80"}, no_repeat=["use #61"])[0])

    def test_parse_answer(self):
        thinking, answer, error = planner.parse_answer('The switch opens it.\n{"action": "use", "target": "#61"}')
        self.assertEqual(answer["target"], "#61")
        self.assertEqual(thinking, "The switch opens it.")
        self.assertEqual(planner.parse_answer("no json here")[2], "no JSON object in the answer")


class MemoryTest(unittest.TestCase):
    def test_remember_order(self):
        store = {}
        planner.remember(store, "k", "use #61", True, {"action": "use", "target": "#61"})
        planner.remember(store, "k", "use #61", True)
        planner.remember(store, "k", "goto #50", True)
        planner.remember(store, "k", "wait 10", False)
        self.assertEqual(planner.remembered(store, "k"), ["use #61", "goto #50"])
        self.assertEqual(planner.remembered(store, "k", tried=["use #61"]), ["goto #50"])
        self.assertEqual(planner.remembered(store, "other"), [])
        self.assertEqual(store["k"]["actions"]["use #61"]["answer"]["target"], "#61")

    def test_merge_deltas(self):
        disk = {"k": {"actions": {"use #61": {"ok": 5, "fail": 1}}, "history": [{"sig": "x"}]}}
        before = {"k": {"actions": {"use #61": {"ok": 1, "fail": 0}}, "history": []}}
        after = json.loads(json.dumps(before))
        planner.remember(after, "k", "use #61", True)
        planner.remember(after, "k2", "wait 5", False)
        merged = planner.merge_memory(disk, before, after)
        self.assertEqual(merged["k"]["actions"]["use #61"], {"ok": 6, "fail": 1})
        self.assertEqual(len(merged["k"]["history"]), 2)
        self.assertEqual(merged["k2"]["actions"]["wait 5"], {"ok": 0, "fail": 1})

    def test_situation_key(self):
        # the same whatever asked (the stall watch or the walk): both learn into one key
        sit = planner.situation({"origin": [300, -10, 24], "blockDoor": {"num": 50, "verdict": 9}})
        self.assertEqual(sit, "door50:9|1,-1,0")
        self.assertEqual(planner.memory_key("t2", sit), "t2|door50:9|1,-1,0")


class RateLimitTest(unittest.TestCase):
    def test_gap(self):
        t = [100.0]
        rate = planner.RateLimit(30, lambda: t[0])
        self.assertTrue(rate.ready())
        rate.mark()
        t[0] += 29
        self.assertFalse(rate.ready())
        self.assertAlmostEqual(rate.wait_left(), 1)
        t[0] += 1
        self.assertTrue(rate.ready())


# ---------------------------------------------------------------- a fake supervisor and a fake model server

class Side:
    def __init__(self, name, origin):
        self.name, self.state, self.sent, self.shortcuts = name, {
            "origin": origin, "health": 100, "inCamera": 0, "goal": {"status": "blocked"}, "doors": [[50, 9, 0, 0]],
            "blockDoor": {"num": 50, "verdict": 9, "targetname": "bigdoor", "words": "elsewhere"}}, [], 0

    def send(self, command):
        self.sent.append(command)

    def origin(self):
        return self.state["origin"]


class Sup:
    def __init__(self, clock):
        self.clock = clock
        self.map, self.route, self.step_index, self.step_text = "testmap", {"kind": "route", "steps": [
            {"do": "goto", "at": [500, 0, 24], "text": "through the big door"}]}, 0, "through the big door"
        self.host, self.guest = Side("host", [0, 0, 24]), Side("guest", [30, 30, 24])
        self.sides = [self.host, self.guest]
        self.events, self.decisions, self.in_case, self.walk_sides, self.run_id = [], [], set(), [], "run1"
        self.gos = []

    def left_map(self):
        return False

    def event(self, text, kind="info"):
        self.events.append({"at": "2026-12-08 12:00:00", "text": text, "kind": kind})

    def log_decision(self, record):
        self.decisions.append(record)

    def dump_ents(self, side, name):
        return ENTS

    def world(self):
        return World()

    def wait(self, seconds):
        self.clock[0] += seconds

    def wait_for(self, condition, timeout):
        end = self.clock[0] + timeout
        while self.clock[0] < end:
            if condition():
                return True
            self.clock[0] += 0.25
            threading.Event().wait(0.002)
        return condition()

    def go(self, sides, point, radius, timeout, allow_shortcut=True):
        self.gos.append((tuple(s.name for s in sides), list(point), allow_shortcut))
        for s in sides:
            s.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
        return True

    def near(self, side, point, radius):
        return False

    def condition(self, until):
        return True

    def run_step(self, step):
        return True


class FakeModel(BaseHTTPRequestHandler):
    answers = []
    prompts = []

    def log_message(self, *a):
        pass

    def do_POST(self):
        row = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        FakeModel.prompts.append(row)
        text = FakeModel.answers.pop(0)
        self.send_response(200)
        self.end_headers()
        for k in range(0, len(text), 7):
            self.wfile.write((json.dumps({"delta": text[k:k + 7]}) + "\n").encode())
        self.wfile.write((json.dumps({"done": True, "text": text, "prompt_tokens": 900, "tokens": 40,
                                      "model": "fake/served-model"}) + "\n").encode())


class PlannerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.saved = (planner.LIVE, planner.MEMORY_DIR, planner.TASKS_DIR, planner.URL)
        planner.LIVE = f"{self.tmp.name}/live.json"
        planner.MEMORY_DIR = f"{self.tmp.name}/planner"
        planner.TASKS_DIR = f"{self.tmp.name}/tasks"
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), FakeModel)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        planner.URL = f"http://127.0.0.1:{self.server.server_port}"
        FakeModel.answers, FakeModel.prompts = [], []
        self.t = [1000.0]
        self.sup = Sup(self.t)

    def tearDown(self):
        self.server.shutdown()
        planner.LIVE, planner.MEMORY_DIR, planner.TASKS_DIR, planner.URL = self.saved
        self.tmp.cleanup()

    def make(self):
        p = planner.Planner(self.sup, ask=lambda s, pr, cb: planner.ask_model(s, pr, cb, url=planner.URL),
                            clock=lambda: self.t[0])
        self.sup.planner = p
        return p

    def test_streams_and_asks_again_once(self):
        FakeModel.answers = ['The door is shut. {"action": "use", "target": "#4444"}',
                             'Switch sixty one opens it.\n{"action": "use", "target": "#61", "reason": "opens door"}']
        p = self.make()
        ok = p.after_step(self.sup.route["steps"][0], False, 0)
        self.assertTrue(ok)
        self.assertEqual(len(FakeModel.prompts), 2)
        self.assertIn("INVALID", FakeModel.prompts[1]["prompt"])
        self.assertLessEqual(FakeModel.prompts[0]["temperature"], 0.3)
        sent = self.sup.host.sent
        self.assertIn("bot_tap use 200", sent)
        self.assertEqual(self.sup.gos[0][2], False)                     # never a shortcut walk
        self.assertTrue(all(c.split()[0] in planner.ALLOWED_COMMANDS for s in self.sup.sides for c in s.sent))
        self.assertTrue(any("planner: use #61 (opens door) -> worked" in e["text"] for e in self.sup.events))
        live = json.load(open(planner.LIVE))["planner"]
        self.assertEqual((live["task"], live["action"], live["result"]), ("step1", "use #61", "worked"))
        self.assertIn("Switch sixty one", live["thinking"])
        self.assertGreater(live["seq"], 2)
        # the memory: next time the same stall takes the remembered action, without the model
        mem = json.load(open(f"{planner.MEMORY_DIR}/testmap.json"))
        key = next(iter(mem))
        self.assertEqual(mem[key]["actions"]["use #61"]["ok"], 1)
        p2 = self.make()
        self.t[0] += 100
        self.assertTrue(p2.after_step(self.sup.route["steps"][0], False, 0))
        self.assertEqual(len(FakeModel.prompts), 2)
        self.assertEqual(p2.stats["remembered"], 1)

    def test_decisions_log_for_training(self):
        FakeModel.answers = ['The panel opens it.\n{"action": "use", "target": "#61", "reason": "panel"}']
        os.makedirs(f"{planner.TASKS_DIR}/walkthrough")
        open(f"{planner.TASKS_DIR}/walkthrough/testmap.md", "w").write("## Steps\n1. Press the panel.\n")
        p = self.make()
        p.after_step(self.sup.route["steps"][0], False, 0)
        rows = [json.loads(l) for l in open(f"{planner.MEMORY_DIR}/decisions.jsonl")]
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertIn("WALKTHROUGH", row["prompt"])
        self.assertIn('"action": "use"', row["answer"])
        self.assertTrue(row["answer"].startswith("The panel opens it."))
        self.assertEqual((row["action"], row["outcome"], row["map"]), ("use #61", "worked", "testmap"))
        self.assertEqual(row["model"], "fake/served-model")     # the model that answered, not the default name
        self.assertIn("prefix_chars", FakeModel.prompts[0])
        self.assertGreater(FakeModel.prompts[0]["prefix_chars"], 0)

    def test_walk_chain_scores_every_action(self):
        # first the officer (the key), then the panel; the walk then goes on: both actions worked
        FakeModel.answers = ['Get the key first.\n{"action": "goto", "target": "#80", "reason": "key"}',
                             'Now the panel.\n{"action": "use", "target": "#61", "reason": "panel"}']
        p = self.make()
        walks = []

        def go(sides, point, radius, timeout, allow_shortcut=True):
            walks.append((list(point), allow_shortcut))
            self.assertFalse(allow_shortcut)
            return list(point) == [500, 0, 24] and len(FakeModel.prompts) == 2
        self.sup.go = go
        self.assertTrue(p.before_shortcut(self.sup.host, [500, 0, 24], 48, "blocked"))
        self.assertEqual(len(FakeModel.prompts), 2)
        self.assertIn("goto #80 -> done, still cannot walk on", FakeModel.prompts[1]["prompt"])
        mem = json.load(open(f"{planner.MEMORY_DIR}/testmap.json"))
        actions = next(iter(mem.values()))["actions"]
        self.assertEqual((actions["goto #80"]["ok"], actions["use #61"]["ok"]), (1, 1))
        self.assertFalse(p.before_shortcut(self.sup.host, [500, 0, 24], 48, "blocked"))     # one case per walk

    def test_two_invalid_answers_fall_back(self):
        FakeModel.answers = ["no idea", '{"action": "goto", "target": "setviewpos 1 2 3"}']
        p = self.make()
        self.assertFalse(p.after_step(self.sup.route["steps"][0], False, 0))
        self.assertEqual(self.sup.gos, [])
        self.assertEqual(p.stats["fallback"], 1)
        self.assertEqual(json.load(open(planner.LIVE))["planner"]["result"], "fallback")

    def test_service_down_falls_back(self):
        p = planner.Planner(self.sup, ask=lambda s, pr, cb: planner.ask_model(s, pr, cb, url="http://127.0.0.1:9"),
                            clock=lambda: self.t[0])
        self.assertFalse(p.after_step(self.sup.route["steps"][0], False, 0))
        self.assertTrue(any("does not answer" in e["text"] for e in self.sup.events))

    def test_stall_rate_limit(self):
        asked = []

        def ask(system, prompt, on_text):
            asked.append(prompt)
            return '{"action": "wait", "seconds": %d, "reason": "door is moving"}' % (4 + len(asked)), {}
        p = planner.Planner(self.sup, ask=ask, clock=lambda: self.t[0])
        p.tick()
        self.t[0] += 59
        p.tick()
        self.assertIsNone(p.pending)                    # not yet 60 s
        self.t[0] += 2
        p.tick()
        self.assertIsNotNone(p.pending)
        p.pending["done"].wait(2)
        p.tick()                                        # runs the answer: wait 5 s
        self.assertIsNotNone(p.outcome)
        for _ in range(4):                              # the step never moves: one more ask, after 30 s at the least
            self.t[0] += 61
            p.tick()
            if p.pending:
                p.pending["done"].wait(2)
                p.tick()
        self.assertEqual(len(asked), 2)                 # 2 stall asks per step at most
        self.assertGreaterEqual(p.stats["failed"], 1)
        # a dead bot or a cutscene stops the clock
        self.sup.step_index = 5
        p2 = planner.Planner(self.sup, ask=ask, clock=lambda: self.t[0])
        self.sup.guest.state["inCamera"] = 1
        for _ in range(5):
            self.t[0] += 30
            p2.tick()
        self.assertIsNone(p2.pending)

    def test_send_whitelist(self):
        p = self.make()
        for bad in ("setviewpos 1 2 3 0", "noclip", "use door1", "god", "bot_link 1 2 3 0 0 9"):
            with self.assertRaises(ValueError):
                p.send(self.sup.host, bad)

    def test_tasks_file_names_the_task(self):
        os.makedirs(planner.TASKS_DIR)
        json.dump({"map": "testmap", "tasks": [{"id": "t1", "title": "walk", "kind": "walk"},
                                               {"id": "t2", "title": "open the door", "kind": "use"}]},
                  open(f"{planner.TASKS_DIR}/testmap.json", "w"))
        json.dump({"pid": os.getpid(), "tasks": {"map": "testmap", "items": [{"id": "t1", "status": "done"}]}},
                  open(planner.LIVE, "w"))
        p = self.make()
        task_id, text, at, tasks = p.task_for({"do": "use"})
        # a step without a task (a hand route): the step itself, not the first task not done; the list still comes
        self.assertEqual((task_id, text), ("step1", "step1: use - through the big door"))
        self.assertEqual([t["status"] for t in tasks], ["done", "todo"])
        json.dump({"pid": os.getpid(), "tasks": {"map": "testmap", "items": [{"id": "t1", "status": "done"},
                                                                             {"id": "t2", "status": "doing"}]}},
                  open(planner.LIVE, "w"))
        p.tasks_cache = (0, None)
        self.assertEqual(p.task_for({"do": "use"})[0], "t2")
        self.assertEqual(p.task_for({"do": "use", "task": "t1"})[0], "t1")

    def test_live_keeps_supervisor_fields(self):
        json.dump({"pid": os.getpid(), "map": "testmap", "step": 3}, open(planner.LIVE, "w"))
        p = self.make()
        p.publish(thinking="I think so.")
        data = json.load(open(planner.LIVE))
        self.assertEqual((data["map"], data["step"], data["planner"]["thinking"]), ("testmap", 3, "I think so."))


# ---------------------------------------------------------------- reachability and do_task_first

# a corridor with door 50 across it at x 400 (as in ENTS), and a side room off waypoint 1
GRAPH = [
    {"node": 0, "origin": [0, 0, 24], "edges": [1]},
    {"node": 1, "origin": [200, 0, 24], "edges": [0, 2, 4]},
    {"node": 2, "origin": [600, 0, 24], "edges": [1, 3]},      # behind door 50
    {"node": 3, "origin": [800, 0, 24], "edges": [2]},
    {"node": 4, "origin": [200, 600, 24], "edges": [1]},
]
DOOR50 = {50: ENTS[1]}


def reach_ctx(**extra):
    reach = {"ents": {61: {"host": "yes", "guest": "yes"}, 70: {"host": "no (behind door #50)",
                                                               "guest": "no (behind door #50)"},
                      80: {"host": "yes", "guest": "no (behind door #50)"}},
             "tasks": {"t2": {"host": "no (behind door #50)"}, "t3": {"host": "yes", "guest": "yes"},
                       "t4": {"host": "no (behind door #50)"}, "t5": {"host": "unknown"}}}
    tasks = [{"id": "t1", "title": "walk in", "status": "done"},
             {"id": "t2", "title": "open the big door", "status": "doing"},
             {"id": "t3", "title": "ride the lift", "status": "todo"},
             {"id": "t4", "title": "press the far switch", "status": "todo"},
             {"id": "t5", "title": "somewhere", "status": "todo"}]
    return ctx(**dict(dict(reach=reach, tasks=tasks, route_tasks=["t1", "t2", "t3", "t4", "t5"]), **extra))


class ReachTest(unittest.TestCase):
    def test_behind_the_door_yes_and_unknown(self):
        table = planner.reach_table(GRAPH, DOOR50, {50}, {"host": 0, "guest": 4},
                                    {"far": [800, 0, 24], "side": [200, 590, 24], "nowhere": [5000, 5000, 0]})
        self.assertEqual(table["far"], {"host": "no (behind door #50)", "guest": "no (behind door #50)"})
        self.assertEqual(table["side"], {"host": "yes", "guest": "yes"})
        self.assertEqual(table["nowhere"], {"host": "unknown", "guest": "unknown"})
        # the door open (not in the blocking set): the far end is reachable
        self.assertEqual(planner.reach_table(GRAPH, DOOR50, set(), {"host": 0}, {"far": [800, 0, 24]})["far"],
                         {"host": "yes"})

    def test_waypoint_of_a_place_needs_a_clear_line(self):
        world = World()
        world.walls = ((480, 520, -64, 64),)        # a wall between the place and its nearest waypoint (2)
        self.assertEqual(planner.nearest_node(GRAPH, [430, 0, 24]), 2)
        self.assertEqual(planner.nearest_node(GRAPH, [430, 0, 24], world), 1)
        self.assertIsNone(planner.nearest_node(GRAPH, [3000, 0, 24]))

    def test_a_door_is_reachable_from_its_own_side(self):
        # door 50's centre is as near waypoint 2 (behind it) as waypoint 1 (this side): this side counts
        table = planner.reach_table(GRAPH, DOOR50, {50}, {"host": 0}, {"door": [400, 0, 64], "bad": {"x": 1}})
        self.assertEqual(table["door"], {"host": "yes"})
        self.assertEqual(table["bad"], {"host": "unknown"})

    def test_a_place_across_a_barrier_from_its_waypoint(self):
        # a switch just past door 50: its nearest waypoint (1) is on this side, across the door: not reached from there
        table = planner.reach_table(GRAPH, DOOR50, {50}, {"host": 0}, {"switch": [430, 0, 24]})
        self.assertEqual(table["switch"], {"host": "no (behind door #50)"})
        field = {"num": 66, "classname": "func_usable", "targetname": "field1", "center": [400, 0, 64],
                 "size": [16, 128, 128], "contents": 1}
        self.assertEqual(planner.barriers([field, dict(field, num=67, contents=0)]), {66: "barrier #66 'field1'"})
        table = planner.reach_table(GRAPH, {66: field}, planner.barriers([field]), {"host": 0}, {"far": [800, 0, 24]})
        self.assertEqual(table["far"], {"host": "no (behind barrier #66 'field1')"})

    def test_best_over_a_lifts_stops(self):
        self.assertEqual(planner.best_reach([{"host": "unknown", "guest": "no (behind door #5)"},
                                             {"host": "yes", "guest": "unknown"}]),
                         {"host": "yes", "guest": "no (behind door #5)"})
        self.assertEqual(planner.best_reach([{"host": "unknown"}]), {"host": "unknown"})

    def test_words(self):
        self.assertEqual(planner.reach_words({"host": "yes", "guest": "yes"}), "yes")
        self.assertEqual(planner.reach_words({"host": "yes", "guest": "no (behind door #50)"}),
                         "guest no (behind door #50), host yes")
        self.assertEqual(planner.reach_words({"host": "unknown"}), "")
        self.assertEqual(planner.reach_words(None), "")

    def test_prompt_marks_entities_and_open_tasks(self):
        text = planner.build_prompt(reach_ctx())
        self.assertIn("#70 func_plat 'lift' at -300 0 0, 301 away, reach: no (behind door #50)", text)
        self.assertIn("#61 func_usable -> relay1 at 200 300 48, 361 away, reach: yes (opens the blocking door)", text)
        self.assertIn("reach: guest no (behind door #50), host yes (imperial alive", text)
        self.assertIn("t3 [todo] : ride the lift, reach: yes", text)
        self.assertIn("t2 [doing] : open the big door, reach: no (behind door #50) <== STALLED", text)
        self.assertNotIn("t1 [done] : walk in, reach", text)
        self.assertIn("t5 [todo] : somewhere, reach: unknown", text)     # said: do_task_first needs a yes
        self.assertIn("do_task_first", planner.SYSTEM)


GLASS = {"num": 95, "classname": "func_glass", "targetname": "window", "center": [400, 300, 64],
         "size": [8, 128, 96], "contents": 1, "eType": 4, "model": "*9"}


class BreakableTest(unittest.TestCase):
    """A shutter or window the player shoots: a wall for the reach while intact, nothing once broken; fire at it."""

    def test_behind_intact_glass_then_passable(self):
        graph = GRAPH + [{"node": 5, "origin": [600, 300, 24], "edges": [6, 3]},     # round through the window
                         {"node": 6, "origin": [200, 300, 24], "edges": [5, 1]}]
        graph[1] = dict(graph[1], edges=graph[1]["edges"] + [6])
        blockers = {50: "door #50", **planner.breakables([GLASS])}
        self.assertEqual(blockers, {50: "door #50", 95: "breakable glass #95"})
        ents = {50: ENTS[1], 95: GLASS}
        far = {"far": [800, 0, 24]}
        self.assertEqual(planner.reach_table(graph, ents, blockers, {"host": 0}, far)["far"],
                         {"host": "no (behind door #50 or breakable glass #95)"})
        broken = dict(GLASS, contents=0)
        self.assertEqual(planner.breakables([broken]), {})
        self.assertEqual(planner.reach_table(graph, {50: ENTS[1]}, {50: "door #50"}, {"host": 0}, far)["far"],
                         {"host": "yes"})

    def check(self, answer):
        return planner.validate(answer, ctx(ents=ENTS + [GLASS, dict(GLASS, num=96, contents=0)]), World())

    def test_fire_at_crates_and_breakable_models(self):
        crate = {"num": 86, "classname": "misc_exploding_crate", "center": [300, 100, 32], "size": [50, 50, 66],
                 "origin": [300, 100, 0], "contents": 33121, "health": 40}
        model = {"num": 146, "classname": "misc_model_breakable", "center": [300, -100, 64], "size": [26, 27, 259],
                 "origin": [300, -100, -28], "contents": 33121}
        ents = ENTS + [crate, model, dict(crate, num=87, contents=0)]
        for num in (86, 146):
            plan, error = planner.validate({"action": "fire", "target": f"#{num}"}, ctx(ents=ents), World())
            self.assertIsNone(error, num)
            self.assertEqual(plan["sig"], f"fire #{num}")
        self.assertIn("broken already", planner.validate({"action": "fire", "target": "#87"}, ctx(ents=ents),
                                                        World())[1])
        # gone from the dump (broken and freed): not there any more
        self.assertIn("not one", planner.validate({"action": "fire", "target": "#88"}, ctx(ents=ents), World())[1])
        offered = planner.actionable(ents, [[0, 0, 24]])
        self.assertEqual({i["num"]: i.get("note") for i in offered if i["num"] in (86, 87, 146)},
                         {86: "intact: fire at it to break it", 146: "intact: fire at it to break it"})
        # crates are not walls for the reach: only brushes are
        self.assertEqual(planner.breakables([crate, model]), {})

    def test_fire_only_at_an_intact_breakable(self):
        plan, error = self.check({"action": "fire", "target": "#95", "reason": "the window is in the way"})
        self.assertIsNone(error)
        self.assertEqual((plan["sig"], plan["ent"], plan["look"]), ("fire #95", 95, [400, 300, 64]))
        self.assertIn("fire only at a breakable", self.check({"action": "fire", "target": "#61"})[1])
        self.assertIn("broken already", self.check({"action": "fire", "target": "#96"})[1])
        self.assertIn("fire: shoot breakable", planner.SYSTEM)
        offered = planner.actionable(ENTS + [GLASS], [[0, 0, 24]])
        self.assertIn("intact: fire at it", next(i for i in offered if i["num"] == 95)["note"])


class DoTaskFirstValidateTest(unittest.TestCase):
    def check(self, answer, **extra):
        return planner.validate(answer, reach_ctx(**extra), World())

    def test_reachable_task(self):
        plan, error = self.check({"action": "do_task_first", "target": "t3", "reason": "the lift leads round"})
        self.assertIsNone(error)
        self.assertEqual((plan["task"], plan["who"], plan["sig"]), ("t3", "both", "do_task_first t3"))

    def test_rejected(self):
        for target, words in (("t9", "not one"), ("t2", "stalled task itself"), ("t1", "done already"),
                              ("t4", "not reachable on foot now for both bots (no (behind door #50))"),
                              ("t5", "not reachable on foot now for both bots (unknown)")):
            plan, error = self.check({"action": "do_task_first", "target": target})
            self.assertIsNone(plan, target)
            self.assertIn(words, error)
        plan, error = self.check({"action": "do_task_first", "target": "t3"}, route_tasks=["t2"])
        self.assertIn("the route has no steps for t3", error)

    def test_unknown_task_gets_one_walk_search(self):
        asked = []
        found = lambda point: asked.append(point) or point == [1, 2, 3]       # noqa: E731
        plan, error = self.check({"action": "do_task_first", "target": "t5"}, task_points={"t5": [[1, 2, 3]]},
                                 walk_check=found)
        self.assertIsNone(error)
        self.assertEqual(plan["reach"], "a walk off the waypoints")
        plan, error = self.check({"action": "do_task_first", "target": "t5"}, task_points={"t5": [[9, 9, 9]]},
                                 walk_check=found)
        self.assertIn("not reachable on foot now for both bots (unknown)", error)
        # behind a known door: no search, the door is the answer
        asked.clear()
        plan, error = self.check({"action": "do_task_first", "target": "t4"}, task_points={"t4": [[1, 2, 3]]},
                                 walk_check=found)
        self.assertIsNone(plan)
        self.assertEqual(asked, [])

    def test_every_living_bot_must_reach_it(self):
        both_alive = dict(reach_ctx()["bots"])
        both_alive["guest"] = dict(both_alive["guest"], health=100)
        reach = reach_ctx()["reach"]
        reach["tasks"]["t3"] = {"host": "yes", "guest": "no (behind door #50)"}
        plan, error = self.check({"action": "do_task_first", "target": "t3"}, bots=both_alive, reach=reach)
        self.assertIn("for both bots (guest no (behind door #50), host yes)", error)
        # the guest is dead (reach_ctx's own): the host alone counts
        self.assertIsNotNone(self.check({"action": "do_task_first", "target": "t3"}, reach=reach)[0])

    def test_from_the_stall_watch_it_is_kept_for_later(self):
        plan, error = self.check({"action": "do_task_first", "target": "t3"}, detour_ok=False)
        self.assertTrue(plan["deferred"])
        self.assertIn("a do_task_first starts when this walk gives up", planner.build_prompt(reach_ctx(detour_ok=False)))

    def test_unreachable_entity_is_refused(self):
        plan, error = self.check({"action": "ride", "target": "#70", "off": "-300 0 24"})
        self.assertIsNone(plan)
        self.assertIn("#70 is not reachable on foot now (no (behind door #50))", error)
        self.assertIsNotNone(self.check({"action": "use", "target": "#61"})[0])
        # one bot can get there: fine for both, or for that one; not for the other alone
        self.assertIsNotNone(self.check({"action": "goto", "target": "#80", "who": "both"})[0])
        self.assertIsNotNone(self.check({"action": "goto", "target": "#80", "who": "host"})[0])
        self.assertIsNone(self.check({"action": "goto", "target": "#80", "who": "guest"})[0])

    def test_wait_door_only_for_the_door_in_the_way(self):
        self.assertIsNotNone(self.check({"action": "wait", "target": "door 50"})[0])
        plan, error = planner.validate({"action": "wait", "target": "door 70"}, ctx(), World())
        self.assertIsNone(plan)
        self.assertIn("door #70 is not the door in the way (that is #50)", error)
        # a door the task list names: by its entity or its targetname
        tasks = [{"id": "t2", "title": "ride the lift up", "status": "doing", "ent": {"num": 70}}]
        self.assertIsNotNone(planner.validate({"action": "wait", "target": "door 70"}, ctx(tasks=tasks), World())[0])
        tasks = [{"id": "t2", "title": "wait for lift", "status": "doing"}]
        self.assertIsNotNone(planner.validate({"action": "wait", "target": "door 70"}, ctx(tasks=tasks), World())[0])


class DetourTest(PlannerTest):
    """do_task_first through the planner: the reachability comes from the planner's own dump, the detour runs the
    route's steps of the other task (and the ones between), then the stalled step runs again."""

    def route(self):
        self.sup.route = {"kind": "route", "steps": [
            {"do": "goto", "at": [800, 0, 24], "task": "t2", "text": "through the big door"},
            {"do": "goto", "at": [200, 590, 24], "task": "t3", "text": "to the lift"},
            {"do": "ride", "mover": 70, "off": [800, 0, 24], "task": "t3", "text": "ride the lift"},
            {"do": "use", "at": [800, 0, 24], "task": "t2", "text": "the far switch"},
            {"do": "goto", "at": [200, 590, 24], "task": "t4", "text": "after"}]}
        self.sup.run_dir = self.tmp.name
        with open(f"{self.tmp.name}/planner-host.jsonl", "w") as f:
            for n in GRAPH:
                f.write(json.dumps(n) + "\n")
        os.makedirs(planner.TASKS_DIR, exist_ok=True)
        json.dump({"map": "testmap", "tasks": [{"id": "t2", "title": "open the big door", "kind": "use"},
                                               {"id": "t3", "title": "ride the lift", "kind": "ride"},
                                               {"id": "t4", "title": "after", "kind": "walk"}]},
                  open(f"{planner.TASKS_DIR}/testmap.json", "w"))
        ran = []
        self.sup.run_step = lambda step: ran.append((self.sup.step_index, step["text"])) or True
        return ran

    def test_detour_then_the_stalled_step_again(self):
        ran = self.route()
        FakeModel.answers = ['The far side is behind the door. The lift goes round.\n'
                             '{"action": "do_task_first", "target": "t3", "reason": "the lift leads behind the door"}']
        p = self.make()
        self.assertTrue(p.after_step(self.sup.route["steps"][0], False, 0))
        prompt = FakeModel.prompts[0]["prompt"]
        self.assertIn("t3 [todo] ride: ride the lift, reach: yes", prompt)
        self.assertEqual(p.task_points([{"id": "t3", "status": "todo"}], ENTS), {"t3": [[200, 590, 24]]})
        ride = [{"do": "ride", "mover": "70", "off": [800, 0, 24], "task": "t9"}]
        self.sup.route["steps"] += ride
        self.assertEqual(p.task_points([{"id": "t9", "status": "todo"}], ENTS), {"t9": [[800, 0, 24], [-300, 0, 0]]})
        self.sup.route["steps"].remove(ride[0])
        self.assertIn("t2 [todo] use: open the big door, reach: no (behind door #50) <== STALLED", prompt)
        # steps 2 and 3 (t3), not step 4 (the stalled task's own), then step 1 again; step index put back
        self.assertEqual(ran, [(1, "to the lift"), (2, "ride the lift"), (0, "through the big door")])
        self.assertEqual(self.sup.steps_done_early, {1, 2})
        self.assertEqual(self.sup.step_index, 0)
        self.assertTrue(any("planner: do_task_first t3 (the lift leads behind the door) -> worked" in e["text"]
                            for e in self.sup.events),
                        [e["text"] for e in self.sup.events])

    def test_fire_sends_the_shoot_commands(self):
        p = self.make()
        self.sup.dump_ents = lambda side, name: ENTS + [dict(GLASS, contents=0)]
        ok = p.fire([self.sup.host], {"point": [380, 200, 24], "look": [400, 300, 64], "ent": 95})
        self.assertTrue(ok)
        self.assertEqual(self.sup.host.sent[1:], ["bot_fight 0", "bot_look 400 300 64", "bot_tap attack 2000",
                                                  "bot_look off", "bot_fight 1"])
        self.sup.dump_ents = lambda side, name: ENTS + [GLASS]
        self.assertFalse(p.fire([self.sup.host], {"point": [380, 200, 24], "look": [400, 300, 64], "ent": 95}))

    def test_detour_takes_needed_tasks_only_and_walks_on_foot(self):
        ran = self.route()
        self.sup.route["steps"][1:1] = [{"do": "goto", "at": [200, 0, 24], "task": "t8", "text": "elsewhere"},
                                        {"do": "use", "at": [200, 0, 24], "task": "t7", "text": "lift trigger",
                                         "fallback": "lift_relay"}]
        seen = []
        self.sup.task_shortcuts = 3
        self.sup.run_step = lambda step: seen.append((step["text"], "fallback" in step,
                                                     getattr(self.sup, "no_shortcuts", False))) or True
        tasks = [{"id": "t2", "status": "doing"}, {"id": "t3", "status": "todo", "needs": ["t7"]},
                 {"id": "t7", "status": "todo"}, {"id": "t8", "status": "todo"}]
        p = self.make()
        self.assertTrue(p.detour("t3", {"task_id": "t2", "tasks": tasks}))
        # t3 and the t7 it needs, in route order; not t8 between them, not the stalled t2's own step
        self.assertEqual(seen, [("lift trigger", False, True), ("to the lift", False, True),
                                ("ride the lift", False, True)])
        self.assertEqual(self.sup.steps_done_early, {2, 3, 4})
        self.assertFalse(self.sup.no_shortcuts)
        self.assertEqual(self.sup.task_shortcuts, 3)
        # a planned jump is not on foot: the detour stops, nothing is marked
        self.sup.steps_done_early = set()
        self.sup.route["steps"][3] = {"do": "jump", "at": [200, 590, 24], "task": "t3", "text": "jump"}
        seen.clear()
        self.assertFalse(p.detour("t3", {"task_id": "t2", "tasks": tasks}))
        self.assertEqual(self.sup.steps_done_early, set())

    def test_stall_watch_detour_waits_for_the_walk_to_give_up(self):
        ran = self.route()
        FakeModel.answers = ['Round by the lift.\n{"action": "do_task_first", "target": "t3", "reason": "lift"}']
        p = self.make()
        p.stall_map, p.stall_sig, p.stall_since = "testmap", p.progress_sig(), self.t[0] - 100
        p.tick()                                    # the stall watch asks
        p.pending["thread"].join(5)
        p.tick()                                    # the answer: kept, nothing run mid-walk
        self.assertEqual(ran, [])
        self.assertEqual(p.deferred["plan"]["sig"], "do_task_first t3")
        self.sup.near = lambda side, point, radius: True
        self.assertTrue(p.before_shortcut(self.sup.host, [800, 0, 24], 24, "stuck"))   # the walk gave up: run it
        self.assertEqual(ran, [(1, "to the lift"), (2, "ride the lift")])
        self.assertEqual(len(FakeModel.prompts), 1)
        self.assertIsNone(p.deferred)

    def test_stall_watch_detour_dropped_when_the_step_goes_on(self):
        self.route()
        FakeModel.answers = ['Round by the lift.\n{"action": "do_task_first", "target": "t3", "reason": "lift"}']
        p = self.make()
        p.stall_map, p.stall_sig, p.stall_since = "testmap", p.progress_sig(), self.t[0] - 100
        p.tick()
        p.pending["thread"].join(5)
        p.tick()
        self.sup.step_index = 3
        p.tick()
        self.assertIsNone(p.deferred)
        self.assertTrue(any("not needed" in e["text"] for e in self.sup.events))
        rows = [json.loads(l) for l in open(f"{planner.MEMORY_DIR}/decisions.jsonl")]
        self.assertEqual(rows[-1]["outcome"], "not needed")

    def test_detour_fails_on_an_optional_walk_that_failed(self):
        ran = self.route()
        for step in self.sup.route["steps"]:
            step["optional"] = True         # a task route: every step optional
        self.sup.run_step = lambda step: ran.append(step["text"]) or step["do"] != "goto"
        p = self.make()
        self.assertFalse(p.detour("t3", {"task_id": "t2"}))
        self.assertEqual(ran, ["to the lift"])

    def test_failed_actions_counted_once_each(self):
        p = self.make()
        p.attempts["t2"] = ["use #61 -> done, still cannot walk on", "use #61 -> failed", "wait 10 -> failed",
                            "use #61 then wait 10 -> failed", "swap -> worked", "goto #70 -> skipped"]
        self.assertEqual(p.failed_actions("t2"), 2)
        self.assertEqual(p.failed_actions("t9"), 0)

    def test_unknown_tasks_get_a_walk_search_before_the_ask(self):
        p = self.make()
        searched = []
        c = reach_ctx(task_points={"t5": [[5000, 0, 24]], "t3": [[200, 590, 24]]},
                      walk_check=lambda point: searched.append(point) or point[0] == 5000)
        c["bots"]["guest"]["health"] = 100
        p.resolve_unknown(c)
        self.assertEqual(searched, [[5000, 0, 24]])          # only the unknown one; t3 is known already
        self.assertEqual(c["reach"]["tasks"]["t5"], {"host": "yes", "guest": "yes"})
        self.assertIn("t5 [todo] : somewhere, reach: yes", planner.build_prompt(c))
        c = reach_ctx(task_points={"t5": [[5000, 0, 24]]}, walk_check=lambda point: False)
        p.resolve_unknown(c)
        self.assertEqual(c["reach"]["tasks"]["t5"], {"host": "no (no walk found)"})
        self.assertIn("not reachable on foot now", planner.validate({"action": "do_task_first", "target": "t5"}, c,
                                                                     World())[1])

    def test_detour_legs_on_foot_only(self):
        ran = self.route()
        steps = self.sup.route["steps"]
        steps[1] = {"do": "leg", "how": "gap", "from": [0, 0, 24], "to": [200, 590, 24], "task": "t3", "text": "gap"}
        p = self.make()
        self.assertFalse(p.detour("t3", {"task_id": "t2"}))
        self.assertEqual(ran, [])                       # a gap leg is a planned jump: not run
        # a drop leg the game would not walk off: run, but its planned jump stops the detour
        steps[1] = {"do": "leg", "how": "drop", "from": [0, 0, 24], "to": [200, 590, 24], "task": "t3", "text": "drop"}

        def run(step):
            self.sup.host.jumps = getattr(self.sup.host, "jumps", 0) + 1
            return True
        self.sup.run_step = run
        self.assertFalse(p.detour("t3", {"task_id": "t2"}))
        self.assertEqual(getattr(self.sup, "steps_done_early", set()), set())

    def test_detour_stops_at_a_failed_step(self):
        ran = self.route()
        self.sup.run_step = lambda step: ran.append(step["text"]) or step["text"] != "to the lift"
        p = self.make()
        ok = p.detour("t3", {"task_id": "t2"})
        self.assertFalse(ok)
        self.assertEqual(ran, ["to the lift"])
        self.assertEqual(getattr(self.sup, "steps_done_early", set()), set())

    def test_play_map_skips_steps_done_early(self):
        import types
        sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        import supervisor
        steps = [{"do": "goto", "at": [0, 0, 0], "text": str(i)} for i in range(4)]
        ran = []
        sup = types.SimpleNamespace(
            map="m", wait_for=lambda *a: True, wait=lambda s: None, route=None, maps_done=[],
            args=types.SimpleNamespace(from_checkpoint=None, roam_cap=600), record_start=lambda: None,
            event=lambda *a, **k: None, host=types.SimpleNamespace(shortcuts=0, state={"map": "m"}),
            guest=types.SimpleNamespace(shortcuts=0), sides=[], bug=lambda *a: None, save_map_result=lambda *a: None)
        sup.load_route = lambda: {"map": "m", "kind": "route", "steps": steps}
        sup.run_step = lambda step: ran.append(step["text"]) or True

        def after_step(step, ok, index):
            if index == 0:
                sup.steps_done_early.add(2)     # as a detour would
            return ok
        sup.planner = types.SimpleNamespace(after_step=after_step)
        supervisor.Supervisor.play_map(sup)
        self.assertEqual(ran, ["0", "1", "3"])


if __name__ == "__main__":
    unittest.main()
