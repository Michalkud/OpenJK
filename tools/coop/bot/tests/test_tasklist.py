"""tasklist.py and the supervisor's task hooks: step status, background done checks, the live block and the progress
file (last run and best)."""
import json
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import tasklist  # noqa: E402

DOC = {"map": "kejim_base", "tasks": [
    {"id": "t1", "title": "Watch the cutscene", "kind": "cutscene"},
    {"id": "t2", "title": "Use the panel", "kind": "use", "done": {"type": "ent", "num": 294, "flag_clear": 16}},
    {"id": "t3", "title": "Objective", "kind": "objective", "done": {"type": "objective", "id": 2, "status": 1}},
    {"id": "t4", "title": "Kill", "kind": "kill", "done": {"type": "enemies_dead"}},
]}
STEPS = [{"do": "wait", "task": "t1", "until": {"type": "camera_off"}},
         {"do": "goto", "task": "t2", "optional": True},
         {"do": "use", "task": "t2", "until": {"type": "ent", "num": 294, "flag_clear": 16}},
         {"do": "wait", "task": "t3", "optional": True}]


class Steps(unittest.TestCase):
    def setUp(self):
        self.p = tasklist.Progress(DOC, "run1")
        self.p.set_route(STEPS)

    def status(self, tid):
        return self.p.items[tid]["status"]

    def test_doing_then_done_when_the_until_holds(self):
        self.p.step_started(0, STEPS[0])
        self.assertEqual(self.status("t1"), "doing")
        self.p.step_ended(0, STEPS[0], True)
        self.assertEqual(self.status("t1"), "done")

    def test_an_optional_walk_on_the_way_does_not_fail_the_task(self):
        self.p.step_started(1, STEPS[1])
        self.p.step_ended(1, STEPS[1], False)
        self.assertEqual(self.status("t2"), "doing")
        self.p.step_ended(1, STEPS[1], True)            # a walk without until that is not the last step: not done
        self.assertEqual(self.status("t2"), "doing")
        self.p.step_ended(2, STEPS[2], False)
        self.assertEqual(self.status("t2"), "failed")
        self.p.step_ended(2, STEPS[2], True)            # the planner ran it again: done after all
        self.assertEqual(self.status("t2"), "done")
        self.p.step_ended(2, STEPS[2], False)           # done stays done
        self.assertEqual(self.status("t2"), "done")

    def test_a_last_step_reached_by_a_shortcut_is_skipped(self):
        self.p.step_ended(3, {"do": "goto", "task": "t3"}, True, shortcut=True)
        self.assertEqual(self.status("t3"), "skipped")
        self.p.step_ended(2, STEPS[2], True, shortcut=True)     # an until met only after a shortcut: skipped
        self.assertEqual(self.status("t2"), "skipped")

    def test_a_shortcut_in_an_earlier_step_of_the_task_skips_it(self):
        task = {"do": "goto", "task": "t2", "optional": True}
        self.p.step_started(1, task)
        self.p.step_ended(1, task, True, shortcut=True)
        self.p.step_started(2, STEPS[2])
        self.p.step_ended(2, STEPS[2], True)
        self.assertEqual(self.status("t2"), "skipped")
        self.p.step_ended(2, STEPS[2], True)            # a rerun on foot does not make it done
        self.assertEqual(self.status("t2"), "skipped")

    def test_a_background_done_during_a_step_with_a_shortcut_is_taken_back(self):
        self.p.step_started(2, STEPS[2])
        self.p.mark("t2", "done")                       # the done check held while the step ran (after a teleport)
        self.p.step_ended(2, STEPS[2], True, shortcut=True)
        self.assertEqual(self.status("t2"), "skipped")
        # and the background check does not give it back
        self.assertNotIn("t2", self.p.settle(lambda until: True, {294: {"num": 294, "spawnflags": 0}}))
        self.assertEqual(self.status("t2"), "skipped")

    def test_a_done_before_the_step_stays_done(self):
        self.p.mark("t2", "done")                       # done earlier, on foot
        self.p.step_started(2, STEPS[2])
        self.p.step_ended(2, STEPS[2], True, shortcut=True)
        self.assertEqual(self.status("t2"), "done")

    def test_a_done_taken_back_lowers_this_runs_best(self):
        with tempfile.TemporaryDirectory() as d:
            self.p.step_started(2, STEPS[2])
            self.p.mark("t2", "done")
            self.p.save(d)
            self.p.step_ended(2, STEPS[2], True, shortcut=True)
            doc = self.p.save(d)
            self.assertEqual({b["id"]: b["status"] for b in doc["best"]}["t2"], "skipped")

    def test_the_last_step_of_a_task_fails_it_even_when_optional(self):
        self.p.step_ended(3, STEPS[3], False)
        self.assertEqual(self.status("t3"), "failed")

    def test_finish_fails_what_was_left_doing(self):
        self.p.step_started(1, STEPS[1])
        self.p.finish()
        self.assertEqual(self.status("t2"), "failed")
        self.assertEqual(self.status("t1"), "todo")

    def test_steps_without_a_task_or_with_another_list(self):
        self.p.step_started(0, {"do": "goto"})
        self.p.step_ended(0, {"do": "goto", "task": "t99"}, True)
        self.assertTrue(all(i["status"] == "todo" for i in self.p.items.values()))


class Background(unittest.TestCase):
    def test_only_checks_that_say_something(self):
        p = tasklist.Progress(DOC, "run1")
        self.assertEqual([tid for tid, _ in p.pending()], ["t2", "t3"])     # not enemies_dead, not no check

    def test_settle_by_state_and_by_dump(self):
        p = tasklist.Progress(DOC, "run1")
        asked = []
        self.assertEqual(p.settle(lambda until: asked.append(until) or True, None), ["t3"])
        self.assertEqual(asked, [{"type": "objective", "id": 2, "status": 1}])   # ent checks never go to judge
        self.assertEqual(p.settle(lambda until: True, {294: {"spawnflags": 16}}), [])
        self.assertEqual(p.settle(lambda until: True, {294: {"spawnflags": 0}}), ["t2"])

    def test_ent_matches_like_the_supervisor(self):
        ents = {5: {"classname": "trigger_once", "contents": 0, "spawnflags": 0, "center": [0, 0, 0]}}
        self.assertTrue(tasklist.ent_matches({"num": 5, "contents": 0}, ents))
        self.assertFalse(tasklist.ent_matches({"num": 5, "contents": 0, "classname": "func_door"}, ents))
        self.assertTrue(tasklist.ent_matches({"num": 6, "gone": True}, ents))
        self.assertTrue(tasklist.ent_matches({"num": 5, "gone": True, "classname": "NPC"}, ents))
        self.assertTrue(tasklist.ent_matches({"num": 5, "from": [100, 0, 0], "by": 50}, ents))
        self.assertFalse(tasklist.ent_matches({"num": 5, "at": [100, 0, 0], "within": 50}, ents))

    def test_a_broken_crate_the_game_keeps_is_gone(self):
        # kejim_base run 20261209-004806-62751: crate 820 blew up, stayed in the dump with health 0, contents 0
        until = {"num": 820, "gone": True, "classname": "misc_exploding_crate"}
        blown = {820: {"classname": "misc_exploding_crate", "health": 0, "contents": 0}}
        whole = {820: {"classname": "misc_exploding_crate", "health": 40, "contents": 33121}}
        self.assertTrue(tasklist.ent_matches(until, blown))
        self.assertFalse(tasklist.ent_matches(until, whole))
        self.assertTrue(tasklist.ent_matches(until, {}))
        wall = {"num": 239, "gone": True, "classname": "func_breakable"}
        self.assertFalse(tasklist.ent_matches(wall, {239: {"classname": "func_breakable", "health": 1,
                                                           "contents": 32769}}))
        self.assertTrue(tasklist.ent_matches(wall, {239: {"classname": "func_breakable", "health": 0,
                                                          "contents": 0}}))
        # anything else stays until it is freed: a dead NPC, a door without contents
        self.assertFalse(tasklist.ent_matches({"num": 7, "gone": True}, {7: {"classname": "NPC", "health": 0,
                                                                             "contents": 0}}))
        self.assertFalse(tasklist.ent_matches({"num": 820, "gone": False}, blown))    # "still there" is false

    def test_read_dump_waits_for_the_waypoints(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "probe.jsonl")
            with open(path, "w") as f:
                f.write('{"num":3,"classname":"func_door","spawnflags":0}\n')
            self.assertIsNone(tasklist.read_dump(path))
            with open(path, "a") as f:
                f.write('{"node":0,"origin":[0,0,0],"edges":[]}\n')
            self.assertEqual(list(tasklist.read_dump(path)), [3])
            self.assertIsNone(tasklist.read_dump(os.path.join(d, "missing")))


class Files(unittest.TestCase):
    def test_live_block(self):
        p = tasklist.Progress(DOC, "run1")
        p.mark("t1", "done", "host")
        live = p.live()
        self.assertEqual(live["map"], "kejim_base")
        self.assertEqual([i["id"] for i in live["items"]], ["t1", "t2", "t3", "t4"])
        self.assertEqual({k: live["items"][0][k] for k in ("status", "by")}, {"status": "done", "by": "host"})
        self.assertIn("at", live["items"][0])

    def test_progress_keeps_the_last_run_and_the_best(self):
        with tempfile.TemporaryDirectory() as d:
            a = tasklist.Progress(DOC, "run1")
            a.mark("t1", "done")
            a.mark("t2", "failed")
            a.save(d)
            b = tasklist.Progress(DOC, "run2")
            b.mark("t2", "doing")
            doc = b.save(d)
            self.assertEqual(doc["last"]["run"], "run2")
            self.assertEqual([i["status"] for i in doc["last"]["items"]], ["todo", "doing", "todo", "todo"])
            best = {i["id"]: (i["status"], i["run"]) for i in doc["best"]}
            self.assertEqual(best["t1"], ("done", "run1"))
            self.assertEqual(best["t2"], ("doing", "run2"))
            self.assertEqual(doc["runs"], 2)
            with open(os.path.join(d, "tasks", "kejim_base.json")) as f:
                self.assertEqual(json.load(f)["last"]["run"], "run2")

    def test_load_list(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertIsNone(tasklist.load_list("kejim_base", d))
            with open(os.path.join(d, "kejim_base.json"), "w") as f:
                json.dump(DOC, f)
            self.assertEqual(tasklist.load_list("kejim_base", d)["map"], "kejim_base")
            with open(os.path.join(d, "bad.json"), "w") as f:
                f.write("{")
            self.assertIsNone(tasklist.load_list("bad", d))


class SupervisorHooks(unittest.TestCase):
    """The supervisor's hooks on a fake: they never raise, and they keep the status and the progress file."""

    def fake(self, state_dir):
        said, sent = [], []
        host = types.SimpleNamespace(name="host", send=sent.append, shortcuts=0, jumps=0,
                                     state={"objectives": [{"id": 2, "status": 1}], "map": "kejim_base"})
        sup = types.SimpleNamespace(map="kejim_base", run_id="run1", run_dir=state_dir, host=host, guest=host,
                                    route={"steps": STEPS}, tasks=None,
                                    event=lambda text, kind="info": said.append((kind, text)))
        for name in ("tasks_load", "tasks_end", "tasks_live", "task_step", "tasks_check", "condition", "ent_check"):
            setattr(sup, name, getattr(supervisor.Supervisor, name).__get__(sup))
        self.host = host
        return sup, said, sent

    def test_hooks(self):
        with tempfile.TemporaryDirectory() as d:
            old_dir, old_load = supervisor.STATE_DIR, tasklist.load_list
            supervisor.STATE_DIR = d
            tasklist.load_list = lambda m: DOC
            try:
                sup, said, sent = self.fake(d)
                host = self.host
                sup.tasks_load()
                self.assertEqual(len(sup.tasks.tasks), 4)
                sup.task_step(0, STEPS[0], None)
                self.assertEqual(sup.tasks_live()["items"][0]["status"], "doing")
                sup.task_step(0, STEPS[0], True)
                sup.task_step(3, STEPS[3], None)
                host.shortcuts = 1          # the walk needed a teleport
                sup.task_step(3, dict(STEPS[3], until=None), True)
                self.assertEqual(sup.tasks_live()["items"][2]["status"], "skipped")
                sup.tasks_check()       # the objective is done in the host's state; t2 asks for a dump
                items = {i["id"]: i["status"] for i in sup.tasks_live()["items"]}
                # t3's objective holds, but a teleport got the bots there: still skipped, not done
                self.assertEqual(items, {"t1": "done", "t2": "todo", "t3": "skipped", "t4": "todo"})
                self.assertEqual(sent, [f"bot_dump {d}/tasks-probe.jsonl"])
                sup.tasks_end(keep=True)
                with open(os.path.join(d, "tasks", "kejim_base.json")) as f:
                    self.assertEqual(json.load(f)["last"]["done"], 1)
                sup.tasks = types.SimpleNamespace()     # broken: the hooks warn, never raise
                sup.task_step(0, STEPS[0], True)
                self.assertIsNone(sup.tasks_live())
                self.assertTrue(any(kind == "warn" for kind, _ in said))
            finally:
                supervisor.STATE_DIR, tasklist.load_list = old_dir, old_load


if __name__ == "__main__":
    unittest.main()
