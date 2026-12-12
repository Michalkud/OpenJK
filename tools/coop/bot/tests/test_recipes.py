import glob
import json
import os
import shutil
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import common  # noqa: E402
import recipes  # noqa: E402
import reciperunner  # noqa: E402

FAKE_CLAUDE = f"{HERE}/fake_recipe_claude.py"
FAKE_SUP = f"{HERE}/fake_supervisor.py"

TASK = {"id": "t6", "title": "Press use at the switch for sec door1", "kind": "use",
        "ent": {"num": 368, "index": 560, "classname": "trigger_multiple", "targetname": None}}
OLD = [{"do": "use", "who": "host", "at": [-112, -312, 56], "look": [-112, -376, 52], "task": "t6",
        "text": "Press the switch BROKEN", "until": {"type": "ent", "num": 293, "flag_clear": 16}}]
ROUTE = {"map": "kejim_base", "steps": [
    {"do": "wait", "until": {"type": "camera_off"}, "task": "t1", "text": "intro"},
    {"do": "goto", "at": [1, 2, 3], "task": "t4", "text": "to the panel"},
    OLD[0],
    {"do": "goto", "at": [4, 5, 6], "task": "t7", "text": "to the lift"}]}
GOOD = [{"do": "goto", "at": [-200, -300, 24], "noshortcut": True, "text": "to the troopers' corridor"},
        {"do": "wait", "until": {"type": "enemies_dead", "within": 700}, "timeout": 40, "text": "the troopers dead"},
        {"do": "use", "who": "host", "at": [-112, -312, 56], "look": [-112, -376, 52], "text": "press it, fixed",
         "until": {"type": "ent", "num": 293, "flag_clear": 16}}]


def row(task, action, run="20261208-122202-1", outcome="failed"):
    return {"map": "kejim_base", "task": task, "action": action, "outcome": outcome, "run": run}


class TriggerTest(unittest.TestCase):
    def test_three_failed_runs_from_ledger_and_memory(self):
        ledger = recipes.note_run({}, {"last": {"run": "20261208-100000-1", "items": [{"id": "t6", "status": "failed"}]}})
        ledger = recipes.note_run(ledger, {"last": {"run": "20261208-110000-2", "items": [{"id": "t6", "status": "skipped"}]}})
        ledger = recipes.note_run(ledger, {"last": {"run": "20261208-113000-5", "items": [{"id": "t6", "status": "done"}]}})
        self.assertIsNone(recipes.trigger("kejim_base", "t6", ledger))
        memory = {"t6|door293:7|0,-3,0": {"actions": {}, "history": [{"sig": "use #368", "ok": False,
                                                                       "run": "20261208-120000-3"}]},
                  "t8|door318:7|0,0,0": {"actions": {}, "history": [{"sig": "swap", "ok": False, "run": "x"}]}}
        why = recipes.trigger("kejim_base", "t6", ledger, memory)
        self.assertIn("failed in 3 runs", why)
        # the same run twice counts once; a worked action is no failure
        memory["t6|door293:7|0,-1,0"] = {"history": [{"sig": "use #368", "ok": False, "run": "20261208-120000-3"},
                                                    {"sig": "swap", "ok": True, "run": "20261208-130000-4"}]}
        self.assertEqual(len(recipes.fail_runs("t6", ledger, memory)), 3)
        self.assertIsNone(recipes.trigger("kejim_base", "t8", ledger, memory))

    def test_the_ledger_keeps_the_last_look_of_each_run(self):
        ledger = recipes.note_run({}, {"last": {"run": "r1", "items": [{"id": "t6", "status": "doing"}]}})
        ledger = recipes.note_run(ledger, {"last": {"run": "r1", "items": [{"id": "t6", "status": "failed"}]}})
        self.assertEqual(ledger, {"r1": {"t6": "failed"}})

    def test_needs_person_starts_a_job(self):
        rows = [row("t6", "use #368"), row("t6", "needs_person", outcome="needs a person")]
        self.assertIn("needs_person", recipes.trigger("kejim_base", "t6", rows=rows))
        self.assertIsNone(recipes.trigger("kejim_base", "t8", rows=rows))
        self.assertIsNone(recipes.trigger("kejim_post", "t6", rows=[dict(r, map="kejim_base") for r in rows[:1]]))

    def test_one_open_job_per_task_and_the_limit(self):
        rows = [row("t6", "needs_person", run="20261208-130000-9", outcome="needs a person")]
        open_job = {"a": {"id": "a", "map": "kejim_base", "task": "t6", "state": "proving", "started": "x"}}
        self.assertIsNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=open_job))
        other = {"a": dict(open_job["a"], task="t7")}
        self.assertIsNotNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=other))
        spent = {n: {"id": n, "map": "kejim_base", "task": "t6", "state": "failed", "started": "2026-12-08 09:00:00",
                     "ended": "2026-12-08 09:10:00"} for n in ("a", "b")}
        self.assertIsNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=spent))
        # a job Claude never ran does not count
        spent["b"]["spent"] = False
        self.assertIsNotNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=spent))

    def test_only_evidence_after_the_last_job(self):
        rows = [row("t6", "needs_person", run="20261208-080000-1", outcome="needs a person")]
        done = {"a": {"id": "a", "map": "kejim_base", "task": "t6", "state": "failed", "started": "2026-12-08 09:00:00",
                      "ended": "2026-12-08 09:10:00"}}
        self.assertIsNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=done))
        rows.append(row("t6", "needs_person", run="20261208-100000-2", outcome="needs a person"))
        self.assertIsNotNone(recipes.trigger("kejim_base", "t6", rows=rows, all_jobs=done))

    def test_candidates_in_task_order(self):
        rows = [row("t8", "needs_person", outcome="needs a person"), row("t6", "needs_person", outcome="needs a person")]
        doc = {"tasks": [{"id": "t6"}, {"id": "t7"}, {"id": "t8"}]}
        self.assertEqual([t for t, _ in recipes.candidates("kejim_base", doc, rows=rows)], ["t6", "t8"])


class LimitsTest(unittest.TestCase):
    def test_hold_and_pause(self):
        now = time.time()
        self.assertTrue(recipes.can_start({}, now))
        self.assertFalse(recipes.can_start({"hold": {"why": "a person"}}, now))
        self.assertFalse(recipes.can_start({"pause_until": now + 60}, now))

    def test_brake_after_three_that_put_nothing_live(self):
        def job(n, state, **kw):
            return {"id": f"j{n}", "map": "m", "task": f"t{n}", "state": state, "started": f"2026-12-08 0{n}:00:00",
                    "ended": "x", **kw}
        jobs = {f"j{n}": job(n, s) for n, s in enumerate(("failed", "needs person", "failed"), 1)}
        self.assertEqual(recipes.brake(jobs), ["j1", "j2", "j3"])
        self.assertIsNone(recipes.brake(jobs, counted=["j1", "j2", "j3"]))
        jobs["j2"]["state"] = "live"
        self.assertIsNone(recipes.brake(jobs))
        jobs["j2"] = job(2, "failed", spent=False)      # Claude unavailable: not counted
        self.assertIsNone(recipes.brake(jobs))

    def test_job_ids(self):
        self.assertEqual(recipes.job_id("kejim_base", "t6"), "kejim_base-t6")
        self.assertEqual(recipes.job_id("kejim_base", "t6", ["kejim_base-t6"]), "kejim_base-t6-2")


class PatchTest(unittest.TestCase):
    def test_good_steps_pass(self):
        self.assertEqual(recipes.validate_steps(GOOD, "t6", OLD), [])

    def test_refuses_teleports_and_cheats(self):
        cases = [
            {"do": "jump", "at": [1, 2, 3]},
            {"do": "fire", "target": "sec1"},
            {"do": "skip"},
            {"do": "use", "at": [1, 2, 3], "fallback": "sec1"},
            {"do": "console", "cmd": "setviewpos 1 2 3 0"},
            {"do": "console", "cmd": "noclip"},
            {"do": "console", "cmd": "use sec1"},
            {"do": "console", "cmd": "bot_look 1 2 3; god"},
            {"do": "console", "cmd": "give all"},
            {"do": "goto", "at": [1, 2, 3], "cmd": "coop_skiplevel"},
            {"do": "checkpoint", "name": "here"},
            {"do": "exit", "at": [1, 2, 3]},
        ]
        for bad in cases:
            errors = recipes.validate_steps(GOOD + [dict(bad, text="x")], "t6", OLD)
            self.assertTrue(errors, bad)

    def test_only_this_task_and_its_untils_kept(self):
        self.assertTrue(recipes.validate_steps([dict(GOOD[0], task="t7")] + GOOD[1:], "t6", OLD))
        self.assertTrue(recipes.validate_steps(GOOD[:2], "t6", OLD))      # the door check dropped
        self.assertTrue(recipes.validate_steps([], "t6", OLD))
        self.assertTrue(recipes.validate_steps([{"do": "goto"}], "t6", []))

    def test_apply_patch_replaces_in_place(self):
        route, first, last = recipes.apply_patch(ROUTE, "t6", GOOD)
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t6", "t6", "t6", "t7"])
        self.assertEqual((first, last), (2, 4))
        self.assertEqual(ROUTE["steps"][2], OLD[0])            # the input is not changed
        route, first, last = recipes.apply_patch(ROUTE, "t5", GOOD[:1], after_task="t4")
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t5", "t6", "t7"])
        self.assertEqual((first, last), (2, 2))

    def test_proof_route_cuts_after_the_task_and_dumps_before_it(self):
        route, first, last = recipes.proof_route(ROUTE, "t6", dump="/x/dump.jsonl")
        self.assertEqual(len(route["steps"]), 4)
        self.assertEqual(route["steps"][2]["cmd"], "bot_dump /x/dump.jsonl")
        self.assertEqual((first, last), (3, 3))
        route, first, last = recipes.proof_route(ROUTE, "t6")
        self.assertEqual((len(route["steps"]), first, last), (3, 2, 2))
        with self.assertRaises(ValueError):
            recipes.proof_route(ROUTE, "t9")

    def test_same_task(self):
        self.assertTrue(recipes.same_task(TASK, dict(TASK, at=[0, 0, 0], ent=dict(TASK["ent"], num=999))))
        self.assertFalse(recipes.same_task(TASK, dict(TASK, title="something else")))
        self.assertFalse(recipes.same_task(TASK, None))

    def test_recipe_actions(self):
        good = [{"action": "goto", "target": "-200 -300 24"}, {"action": "use", "target": "#368", "who": "host"}]
        self.assertEqual(recipes.validate_recipe(good, {368}), [])
        self.assertTrue(recipes.validate_recipe(good, {1}))
        self.assertTrue(recipes.validate_recipe([{"action": "skip_task"}]))
        self.assertTrue(recipes.validate_recipe([{"action": "goto", "target": "setviewpos 1 2 3"}]))
        self.assertTrue(recipes.validate_recipe([{"action": "use", "target": "#5", "cmd": "noclip"}]))

    def test_seeded_memory_is_replayed_in_order(self):
        import planner
        memory = {"t6|door293:7|0,-3,0": {"actions": {"use #368": {"ok": 0, "fail": 2}}, "history": []},
                  "t8|x": {"actions": {}, "history": []}}
        actions = [{"action": "wait", "target": "door 293", "seconds": 20}, {"action": "use", "target": "#368"}]
        out = recipes.seed_memory(memory, "t6", list(memory), actions, "job1")
        self.assertEqual(planner.remembered(out, "t6|door293:7|0,-3,0"), ["wait door 293", "use #368"])
        self.assertEqual(out["t8|x"], memory["t8|x"])
        self.assertEqual(out["t6|door293:7|0,-3,0"]["actions"]["use #368"]["recipe"], "job1")
        # the shape survives the planner's own merge
        merged = planner.merge_memory(out, {}, {})
        self.assertEqual(merged["t6|door293:7|0,-3,0"]["actions"]["use #368"]["answer"], {"action": "use", "target": "#368"})


class ReorderTest(unittest.TestCase):
    DOC = {"tasks": [{"id": "t1"}, {"id": "t4"}, dict(TASK, needs=["t4"]), {"id": "t7", "needs": ["t4", "t6"]}]}

    def test_move_after_and_drop_the_needs(self):
        answer = {"kind": "reorder", "task": "t6", "after": "t7", "needs": {"t7": ["t4"], "t6": ["t4", "t7"]}}
        self.assertEqual(recipes.validate_reorder(answer, self.DOC, ROUTE), [])
        route, doc, first, last = recipes.apply_reorder(ROUTE, self.DOC, "t6", "t7", None, answer["needs"])
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t7", "t6"])
        self.assertEqual((first, last), (3, 3))
        self.assertEqual([t["id"] for t in doc["tasks"]], ["t1", "t4", "t7", "t6"])
        self.assertEqual(doc["tasks"][2]["needs"], ["t4"])
        self.assertEqual(doc["tasks"][3]["needs"], ["t4", "t7"])
        route, _, first, last = recipes.apply_reorder(ROUTE, self.DOC, "t6", "t7", GOOD, None)
        self.assertEqual(([s["task"] for s in route["steps"]], first, last), (["t1", "t4", "t7"] + ["t6"] * 3, 3, 5))

    def test_refuses_more_than_a_move(self):
        base = {"kind": "reorder", "task": "t6", "after": "t7"}
        bad = [dict(base, after="t6"), dict(base, after="t9"), dict(base, needs={"t7": ["t1"]}),
               dict(base, needs={"t7": []}), dict(base, needs={"t6": ["t6"]}), dict(base, extra=1),
               dict(base, steps=[{"do": "jump", "at": [1, 2, 3]}])]
        for answer in bad:
            self.assertTrue(recipes.validate_reorder(answer, self.DOC, ROUTE), answer)

    def test_refuses_leaving_a_task_that_needs_it_before_it(self):
        # t7 needs t6: moving t6 after t7 without dropping that need leaves t7 before what it needs
        errors = recipes.validate_reorder({"kind": "reorder", "task": "t6", "after": "t7"}, self.DOC, ROUTE)
        self.assertTrue(any("would come before t6" in e for e in errors), errors)


class ProofTest(unittest.TestCase):
    TEXTS = ["task list", "step 1/4: intro", "step 2/4: to the panel", "SHORTCUT host: jumps to [1, 2, 3]",
             "step 3/4: press it", "host: arrived", "step 4/4: lift", "map kejim_base: failed"]

    def test_done_on_foot(self):
        self.assertEqual(recipes.proof_passed(self.TEXTS, "done", 2, 2, 4), (True, "the task was done on foot"))

    def test_a_shortcut_in_the_window_fails(self):
        texts = self.TEXTS[:5] + ["SHORTCUT: pressing did nothing, firing 'sec1' directly"] + self.TEXTS[5:]
        ok, why = recipes.proof_passed(texts, "done", 2, 2, 4)
        self.assertFalse(ok)
        self.assertIn("not on foot", why)
        for bad in ("PLANNED JUMP host: to [1, 2, 3]", "RESUME: step 3 failed"):
            self.assertFalse(recipes.proof_passed(self.TEXTS[:5] + [bad] + self.TEXTS[5:], "done", 2, 2, 4)[0])

    def test_status_and_reach(self):
        self.assertFalse(recipes.proof_passed(self.TEXTS, "skipped", 2, 2, 4)[0])
        self.assertFalse(recipes.proof_passed(self.TEXTS, "failed", 2, 2, 4)[0])
        self.assertFalse(recipes.proof_passed(self.TEXTS[:3], "done", 2, 2, 4)[0])
        # the last step of the route: the window ends at the map result
        self.assertTrue(recipes.proof_passed(self.TEXTS, "done", 3, 3, 4)[0])

    DOC = {"tasks": [{"id": "t1"}, {"id": "t2", "needs": ["t1"]}, {"id": "t3"}, {"id": "t4", "needs": ["t2"]},
                     {"id": "t5", "needs": ["t4", "t9"]}]}
    ROUTE5 = {"steps": [{"do": "wait", "task": "t1"}, {"do": "goto", "task": "t2"}, {"do": "goto", "task": "t3"},
                        {"do": "use", "task": "t4"}, {"do": "use", "task": "t5"}]}
    ON_FOOT = ["step 1/5: a", "step 2/5: b", "step 3/5: c", "step 4/5: d", "step 5/5: e", "map m: failed"]

    def test_prerequisites_through_the_needs(self):
        self.assertEqual(recipes.prerequisites(self.DOC, "t5"), ["t4", "t2", "t1"])     # t9 is not in the list
        self.assertEqual(recipes.prerequisites(self.DOC, "t3"), [])
        self.assertEqual(recipes.prerequisites(self.DOC, "t3", extra=("t2",)), ["t2", "t1"])
        loop = {"tasks": [{"id": "a", "needs": ["b"]}, {"id": "b", "needs": ["a"]}]}
        self.assertEqual(recipes.prerequisites(loop, "a"), ["b"])

    def test_a_teleported_prerequisite_makes_the_proof_invalid(self):
        pre = recipes.prerequisites(self.DOC, "t5")
        statuses = {"t1": "done", "t2": "done", "t3": "done", "t4": "done", "t5": "done"}
        args = (4, 4, 5, self.ROUTE5)
        self.assertEqual(recipes.proof_passed(self.ON_FOOT, "done", *args, statuses, pre),
                         (True, "the task was done on foot"))
        # a shortcut during t2's own step (t5 needs t4 needs t2)
        texts = self.ON_FOOT[:2] + ["SHORTCUT host: jumps to [1, 2, 3]"] + self.ON_FOOT[2:]
        self.assertEqual(recipes.proof_passed(texts, "done", *args, statuses, pre),
                         (False, "proof invalid: prerequisite t2 was teleported"))
        # skipped in the progress (an until met only after a shortcut)
        self.assertEqual(recipes.proof_passed(self.ON_FOOT, "done", *args, dict(statuses, t4="skipped"), pre),
                         (False, "proof invalid: prerequisite t4 was teleported"))
        # the first one on the route is named
        texts = self.ON_FOOT[:1] + ["RESUME: x"] + self.ON_FOOT[1:3] + ["PLANNED JUMP host"] + self.ON_FOOT[3:]
        self.assertIn("prerequisite t1 ", recipes.proof_passed(texts, "done", *args, statuses, pre)[1])

    def test_a_teleport_in_a_task_it_does_not_need_is_fine(self):
        pre = recipes.prerequisites(self.DOC, "t5")
        texts = self.ON_FOOT[:3] + ["SHORTCUT host: jumps to [1, 2, 3]"] + self.ON_FOOT[3:]     # during t3
        statuses = {"t3": "skipped", "t5": "done"}
        self.assertTrue(recipes.proof_passed(texts, "done", 4, 4, 5, self.ROUTE5, statuses, pre)[0])

    def test_verdict(self):
        self.assertEqual(recipes.verdict("ok\nVERDICT: merge"), "merge")
        self.assertEqual(recipes.verdict("VERDICT: do not merge"), "do not merge")
        self.assertIsNone(recipes.verdict("looks fine"))

    def test_answer(self):
        self.assertEqual(recipes.parse_answer('{"kind": "route", "steps": []}')[0]["kind"], "route")
        self.assertIsNotNone(recipes.parse_answer("nope")[1])
        self.assertIsNotNone(recipes.parse_answer('{"kind": "teleport"}')[1])


class RunnerTest(unittest.TestCase):
    """reciperunner with the fake Claude and the fake supervisor, in a scratch state folder and tasks folder."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.saved = {}
        state = f"{self.tmp}/state"
        tasks = f"{self.tmp}/tasks"
        routes = f"{self.tmp}/routes"
        for d in (state, tasks, routes, f"{tasks}/walkthrough", f"{self.tmp}/app/fake.app"):
            os.makedirs(d)
        with open(f"{self.tmp}/app/fake.app/binary", "w") as f:
            f.write("x")
        self.patch(common, STATE_DIR=state, JOURNAL=f"{state}/journal.jsonl", STATUS=f"{state}/status.json")
        self.patch(reciperunner, STATE_DIR=state, TASKS_DIR=tasks, ROUTES_DIR=routes,
                   RECIPES=f"{state}/planner/recipes", JOBS_DIR=f"{state}/planner/recipes/jobs",
                   LEDGER_DIR=f"{state}/planner/recipes/ledger", LIVE_DIR=f"{state}/planner/recipes/live",
                   DAY=f"{state}/planner/recipes-day.json", PID_FILE=f"{state}/planner/recipes/running.json",
                   RUN_LOCK=f"{self.tmp}/helper-run.lock")
        self.patch(reciperunner, fingerprint=lambda *a: {"routes/": "same"})
        self.state, self.tasks = state, tasks
        common.write_json(f"{tasks}/kejim_base.json", {"map": "kejim_base", "tasks": [
            {"id": "t1", "title": "intro", "kind": "cutscene"}, {"id": "t4", "title": "panel", "kind": "use"},
            dict(TASK, needs=["t4"]), {"id": "t7", "title": "lift", "kind": "touch", "needs": ["t4", "t6"]}]})
        common.write_json(f"{tasks}/kejim_base.route.json", ROUTE)
        with open(f"{tasks}/walkthrough/kejim_base.md", "w") as f:
            f.write("# kejim_base\nPress the switch after the troopers.\n")
        os.makedirs(f"{state}/planner")
        with open(f"{state}/planner/decisions.jsonl", "w") as f:
            f.write(json.dumps(row("t6", "use #368")) + "\n" + json.dumps(row("t8", "swap")) + "\n")
        self.env = dict(os.environ)

    def tearDown(self):
        for (mod, name), value in self.saved.items():
            setattr(mod, name, value)
        os.environ.clear()
        os.environ.update(self.env)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def patch(self, mod, **values):
        for name, value in values.items():
            self.saved.setdefault((mod, name), getattr(mod, name))
            setattr(mod, name, value)

    def main(self, *extra, answer=None, verdict=None, shortcut=False, final=None):
        os.environ["FAKE_ANSWER"] = json.dumps(answer or {"kind": "route", "task": "t6", "steps": GOOD, "note": "x"})
        os.environ["FAKE_VERDICT"] = verdict or "VERDICT: merge"
        os.environ.pop("FAKE_SUP_SHORTCUT", None)
        if "FAKE_SUP_SHORTCUT_TASKS" not in os.environ:
            os.environ["FAKE_SUP_SHORTCUT_TASKS"] = ""
        if shortcut:
            os.environ["FAKE_SUP_SHORTCUT"] = "1"
        if final:
            os.environ["FAKE_SUP_FINAL"] = final
        return reciperunner.main(["run", "--claude", FAKE_CLAUDE, "--supervisor", FAKE_SUP, "--app",
                                  f"{self.tmp}/app/fake.app", "--source-state", self.state, "--live-state", self.state,
                                  "--port", "29800", "--task", "kejim_base:t6", *extra])

    def job(self):
        return common.read_json(f"{self.state}/planner/recipes/jobs/kejim_base-t6.json")

    def status(self):
        return common.read_json(f"{self.state}/tasks/kejim_base.recipes.json")["tasks"]["t6"]

    def journal(self):
        return [json.loads(line)["text"] for line in open(f"{self.state}/journal.jsonl")]

    def test_the_trigger_is_needed_without_force(self):
        self.assertEqual(self.main(), 1)
        self.assertIsNone(self.job())

    def test_a_good_answer_goes_live(self):
        self.assertEqual(self.main("--force", "--no-full"), 0)
        job = self.job()
        self.assertEqual(job["state"], "live")
        self.assertEqual([p["passed"] for p in job["proofs"]], [True, True])
        self.assertEqual([c["name"] for c in job["calls"]], ["opus", "review"])
        self.assertTrue(job["proof_before"]["why"].startswith("the task ended failed"))
        route = common.read_json(f"{self.tasks}/kejim_base.route.json")
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t6", "t6", "t6", "t7"])
        self.assertEqual(self.status()["status"], "live")
        self.assertEqual(common.read_json(f"{self.state}/planner/recipes/live/kejim_base.json")["t6"]["steps"], GOOD)
        texts = self.journal()
        for word in ("starts", "reproducing", "opus", "proof run 1", "proof run 2", "review", "live"):
            self.assertTrue(any(word in t for t in texts), word)
        # the input folder
        inp = f"{self.state}/planner/recipes/jobs/kejim_base-t6/input"
        for name in ("decisions.jsonl", "planner-memory.json", "tasks.json", "progress.json", "route.json",
                     "task-steps.json", "walkthrough.md", "route-format.md", "events.jsonl", "host-near.log",
                     "guest-near.log", "ents.jsonl"):
            self.assertTrue(os.path.exists(f"{inp}/{name}"), name)
        self.assertEqual(open(f"{inp}/decisions.jsonl").read().count("\n"), 1)
        self.assertNotIn("Attempting write of chunk", open(f"{inp}/host-near.log").read())
        brief = open(f"{self.state}/planner/recipes/jobs/kejim_base-t6/brief.md").read()
        self.assertIn("reciperunner.py try", brief)
        self.assertIn("input/ents.jsonl", brief)

    def test_a_teleport_is_refused_before_any_proof(self):
        bad = {"kind": "route", "task": "t6", "steps": GOOD[:2] + [{"do": "jump", "at": [1, 2, 3], "text": "x"}] + GOOD[2:]}
        self.assertEqual(self.main("--force", answer=bad), 1)
        job = self.job()
        self.assertEqual(job["state"], "failed")
        self.assertIn("fails the checks", job["why"])
        self.assertEqual(job["proofs"], [])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)
        self.assertEqual(self.status()["status"], "failed")

    def test_a_proof_with_a_shortcut_fails(self):
        os.environ["FAKE_SUP_SHORTCUT_TASKS"] = "t6"            # in the task's own steps only
        self.assertEqual(self.main("--force"), 1)
        self.assertIn("not on foot", self.job()["why"])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)

    def test_a_job_stops_before_opus_when_a_prerequisite_was_teleported(self):
        os.environ["FAKE_SUP_SHORTCUT_TASKS"] = "t4"            # t6 needs t4
        self.assertEqual(self.main("--force"), 1)
        job = self.job()
        self.assertEqual((job["state"], job["spent"], job["calls"]), ("failed", False, []))
        self.assertIn("proof invalid: prerequisite t4 was teleported", job["why"])
        self.assertIn("proof invalid: prerequisite t4 was teleported", self.status()["why"])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)

    def test_a_proof_on_a_teleported_prerequisite_fails_and_is_not_reviewed(self):
        with open(f"{self.tmp}/answer.json", "w") as f:
            json.dump({"kind": "route", "task": "t6", "steps": GOOD}, f)
        os.environ["FAKE_SUP_SHORTCUT_TASKS"] = "t4"
        self.assertEqual(self.main("--force", "--no-full", "--answer", f"{self.tmp}/answer.json"), 1)
        job = self.job()
        self.assertEqual(job["state"], "failed")
        self.assertEqual(job["prereqs"], ["t4"])
        self.assertEqual(len(job["proofs"]), 1)
        self.assertEqual(job["proofs"][0]["why"], "proof invalid: prerequisite t4 was teleported")
        self.assertEqual(job["calls"], [])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)
        # a teleport in a task t6 does not need (t1) proves as before
        os.environ["FAKE_SUP_SHORTCUT_TASKS"] = "t1"
        self.patch(reciperunner, all_jobs=lambda: {})
        os.rename(f"{reciperunner.JOBS_DIR}/kejim_base-t6.json", f"{self.tmp}/old-job.json")
        shutil.rmtree(f"{reciperunner.JOBS_DIR}/kejim_base-t6")
        self.assertEqual(self.main("--force", "--no-full", "--answer", f"{self.tmp}/answer.json"), 0)
        self.assertEqual(self.job()["state"], "live")

    def test_a_reorder_proof_also_needs_the_task_it_moves_after_on_foot(self):
        # t6 moved after t7 with its need on t4 dropped: t7 (and t7's needs) must still be on foot
        answer = {"kind": "reorder", "task": "t6", "after": "t7", "needs": {"t7": ["t4"], "t6": []}, "steps": GOOD}
        with open(f"{self.tmp}/answer.json", "w") as f:
            json.dump(answer, f)
        os.environ["FAKE_SUP_SHORTCUT_TASKS"] = "t7"
        self.assertEqual(self.main("--force", "--no-full", "--answer", f"{self.tmp}/answer.json"), 1)
        job = self.job()
        self.assertEqual(job["prereqs"], ["t7", "t4"])
        self.assertIn("proof invalid: prerequisite t7 was teleported", job["why"])

    def test_fable_says_no(self):
        self.assertEqual(self.main("--force", verdict="VERDICT: do not merge"), 1)
        self.assertEqual(self.job()["state"], "failed")
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)

    def test_a_note_ends_as_needs_person(self):
        self.assertEqual(self.main("--force", answer={"kind": "bug", "task": "t6", "note": "door 293 desync"}), 1)
        self.assertEqual(self.job()["state"], "needs person")
        self.assertEqual(self.status()["status"], "needs person")

    def test_a_task_the_draft_passes_spends_nothing(self):
        common.write_json(f"{self.tasks}/kejim_base.route.json",
                          dict(ROUTE, steps=[dict(s, text="ok") for s in ROUTE["steps"]]))
        self.assertEqual(self.main("--force"), 1)
        job = self.job()
        self.assertEqual((job["state"], job["spent"], job["calls"]), ("not reproducible", False, []))

    def test_go_live_stops_when_taskgen_changed_the_task(self):
        real = reciperunner.RecipeJob.review

        def review(job, answer, proofs, before):
            common.write_json(f"{self.tasks}/kejim_base.json", {"map": "kejim_base", "tasks": [
                dict(TASK, title="Something else now")]})
            return real(job, answer, proofs, before)
        self.patch(reciperunner.RecipeJob, review=review)
        self.assertEqual(self.main("--force"), 1)
        self.assertIn("changed while the job ran", self.job()["why"])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)

    def test_go_live_onto_a_regenerated_route_when_the_steps_before_the_task_are_the_same(self):
        real = reciperunner.RecipeJob.review
        moved = dict(ROUTE, steps=ROUTE["steps"][:2] + [dict(OLD[0], at=[-112, -290, 56])] + ROUTE["steps"][3:]
                     + [{"do": "goto", "at": [7, 8, 9], "task": "t9"}])

        def review(job, answer, proofs, before):
            common.write_json(f"{self.tasks}/kejim_base.route.json", moved)
            return real(job, answer, proofs, before)
        self.patch(reciperunner.RecipeJob, review=review)
        self.assertEqual(self.main("--force", "--no-full"), 0)
        route = common.read_json(f"{self.tasks}/kejim_base.route.json")
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t6", "t6", "t6", "t7", "t9"])

        moved["steps"][1] = dict(moved["steps"][1], at=[9, 9, 9])
        shutil.rmtree(reciperunner.JOBS_DIR)
        common.write_json(f"{self.tasks}/kejim_base.route.json", ROUTE)
        self.assertEqual(self.main("--force", "--no-full"), 1)
        self.assertIn("route before the task changed", self.job()["why"])

    def test_the_full_run_copies_to_routes_when_it_reaches_the_next_map(self):
        self.assertEqual(self.main("--force", final="reached artus_mine"), 0)
        self.assertTrue(self.job()["full"]["copied"])
        self.assertEqual(len(common.read_json(f"{self.tmp}/routes/kejim_base.json")["steps"]), 6)

    def test_a_planner_recipe_is_proved_with_the_planner_and_goes_into_its_memory(self):
        common.write_json(f"{self.state}/planner/kejim_base.json",
                          {"t6|door293:7|0,-3,0": {"actions": {"use #368": {"ok": 0, "fail": 1}}, "history": []}})
        answer = {"kind": "recipe", "task": "t6", "actions": [{"action": "use", "target": "#368", "who": "host"}]}
        # the fake supervisor fails a BROKEN step whatever the planner does: the proof fails, nothing goes live
        self.assertEqual(self.main("--force", answer=answer), 1)
        self.assertIn("proof run 1", self.job()["why"])
        out = open(f"{self.state}/planner/recipes/jobs/kejim_base-t6/proof1/supervisor.out").read()
        self.assertIn("planner", out)
        seeded = common.read_json(f"{self.state}/planner/recipes/jobs/kejim_base-t6/proof1/state/planner/kejim_base.json")
        self.assertEqual(seeded["t6|door293:7|0,-3,0"]["actions"]["use #368"]["recipe"], "kejim_base-t6")

    def test_hold_brake_and_one_open_job(self):
        common.write_json(f"{self.state}/planner/recipes-day.json", {"hold": {"why": "a person"}})
        with open(f"{self.state}/planner/decisions.jsonl", "a") as f:
            f.write(json.dumps(row("t6", "needs_person", outcome="needs a person")) + "\n")
        self.assertEqual(reciperunner.main(["run", "--source-state", self.state, "--claude", FAKE_CLAUDE]), 1)
        self.assertIsNone(self.job())
        common.write_json(f"{self.state}/planner/recipes-day.json", {})
        os.makedirs(reciperunner.JOBS_DIR, exist_ok=True)
        for n in range(3):
            common.write_json(f"{reciperunner.JOBS_DIR}/old{n}.json", {
                "id": f"old{n}", "map": "kejim_base", "task": f"t{20 + n}", "state": "failed",
                "started": f"2026-12-08 0{n}:00:00", "ended": "2026-12-08 09:00:00"})
        self.assertEqual(reciperunner.main(["run", "--source-state", self.state, "--claude", FAKE_CLAUDE]), 1)
        self.assertIn("hold", common.read_json(f"{self.state}/planner/recipes-day.json"))
        common.write_json(f"{reciperunner.JOBS_DIR}/open.json", {"id": "open", "map": "kejim_base", "task": "t6",
                                                                 "state": "running", "started": "x"})
        self.assertEqual(self.main("--force"), 1)
        self.assertIsNone(self.job())

    def test_every_run_waits_for_the_shared_helper_run_lock(self):
        import threading
        held = threading.Event()

        def hold():
            with common.locked(reciperunner.RUN_LOCK):
                held.set()
                time.sleep(1.5)
        thread = threading.Thread(target=hold)
        thread.start()
        held.wait()
        started = time.time()
        result = reciperunner.headless_run(f"{self.tmp}/run", ROUTE, "kejim_base", 29800, f"{self.tmp}/app/fake.app",
                                           1, supervisor=FAKE_SUP)
        thread.join()
        self.assertGreater(time.time() - started, 1.0)
        self.assertTrue(result["run"])

    def test_a_hand_written_reorder_is_proved_and_goes_live_in_the_route_and_the_task_list(self):
        answer = {"kind": "reorder", "task": "t6", "after": "t7", "needs": {"t7": ["t4"]},
                  "steps": GOOD, "note": "after the lift, from the west"}
        with open(f"{self.tmp}/answer.json", "w") as f:
            json.dump(answer, f)
        os.environ["FAKE_ANSWER"] = "{}"
        self.assertEqual(self.main("--force", "--no-full", "--answer", f"{self.tmp}/answer.json"), 0)
        job = self.job()
        self.assertEqual((job["state"], job["answer_by"], job["spent"]), ("live", "hand", False))
        self.assertEqual([c["name"] for c in job["calls"]], ["review"])        # no Opus, no reproduction
        self.assertNotIn("proof_before", job)
        route = common.read_json(f"{self.tasks}/kejim_base.route.json")
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t7", "t6", "t6", "t6"])
        doc = common.read_json(f"{self.tasks}/kejim_base.json")
        self.assertEqual([t["id"] for t in doc["tasks"]], ["t1", "t4", "t7", "t6"])
        self.assertEqual(doc["tasks"][2]["needs"], ["t4"])
        live = common.read_json(f"{self.state}/planner/recipes/live/kejim_base.json")["t6"]
        self.assertEqual((live["kind"], live["after"], live["needs"]), ("reorder", "t7", {"t7": ["t4"]}))

    def test_try_runs_a_reorder(self):
        self.assertEqual(self.main("--force", "--no-full"), 0)
        folder = f"{reciperunner.JOBS_DIR}/kejim_base-t6"
        common.write_json(f"{folder}/answer.json", {"kind": "reorder", "task": "t6", "after": "t7",
                                                     "needs": {"t7": ["t4"]}, "steps": GOOD})
        common.write_json(f"{self.tasks}/kejim_base.json", common.read_json(f"{folder}/base-tasks.json"))
        args = ["try", folder, "--supervisor", FAKE_SUP, "--app", f"{self.tmp}/app/fake.app"]
        self.assertEqual(reciperunner.main(args), 0)
        route = common.read_json(f"{folder}/try1/route.json")
        self.assertEqual([s["task"] for s in route["steps"]], ["t1", "t4", "t7", "t6", "t6", "t6"])

    def test_prove_the_draft_reports_every_task_on_the_way(self):
        os.environ["FAKE_SUP_SHORTCUT"] = "1"
        code = reciperunner.main(["prove", "--task", "kejim_base:t4", "--supervisor", FAKE_SUP, "--app",
                                  f"{self.tmp}/app/fake.app", "--source-state", self.state])
        self.assertEqual(code, 1)
        folder = glob.glob(f"{self.state}/planner/recipes/proofs/kejim_base-t4-*")[0]
        results = common.read_json(f"{folder}/results.json")
        self.assertEqual(len(results), 2)
        self.assertEqual([t[0] for t in results[0]["tasks"]], ["t1", "t4"])
        self.assertFalse(results[0]["tasks"][1][2])
        self.assertEqual(common.read_json(f"{self.tasks}/kejim_base.route.json"), ROUTE)     # nothing written

    def test_try_gives_up_when_the_run_lock_is_busy(self):
        import threading
        self.patch(reciperunner, TRY_LOCK_WAIT=1)
        self.assertEqual(self.main("--force", "--no-full"), 0)
        folder = f"{reciperunner.JOBS_DIR}/kejim_base-t6"
        held, done = threading.Event(), threading.Event()

        def hold():
            with common.locked(reciperunner.RUN_LOCK):
                held.set()
                done.wait(10)
        thread = threading.Thread(target=hold)
        thread.start()
        held.wait()
        args = ["try", folder, "--supervisor", FAKE_SUP, "--app", f"{self.tmp}/app/fake.app"]
        self.assertEqual(reciperunner.main(args), 3)
        done.set()
        thread.join()
        self.assertEqual(reciperunner.main(args), 0)

    def test_a_job_whose_runner_died_is_closed(self):
        os.makedirs(reciperunner.JOBS_DIR)
        common.write_json(f"{reciperunner.JOBS_DIR}/x.json", {"id": "x", "map": "kejim_base", "task": "t6",
                                                              "state": "proving", "started": "x", "runner_pid": 999999,
                                                              "calls": [{"name": "opus", "error": None}]})
        job = reciperunner.all_jobs()["x"]
        self.assertEqual((job["state"], job["spent"]), ("failed", True))
        self.assertEqual(self.status()["status"], "failed")

    def test_a_recipe_needs_a_situation_the_planner_met(self):
        answer = {"kind": "recipe", "task": "t6", "actions": [{"action": "use", "target": "#368"}]}
        self.assertEqual(self.main("--force", answer=answer), 1)
        self.assertIn("no situation", self.job()["why"])

    def test_scan_marks_the_ledger(self):
        common.write_json(f"{self.state}/tasks/kejim_base.json", {"last": {"run": "20261208-140000-1", "items": [
            {"id": "t6", "status": "failed"}]}})
        reciperunner.scan(self.state)
        ledger = common.read_json(f"{self.state}/planner/recipes/ledger/kejim_base.json")
        self.assertEqual(ledger, {"20261208-140000-1": {"t6": "failed"}})


if __name__ == "__main__":
    unittest.main()
