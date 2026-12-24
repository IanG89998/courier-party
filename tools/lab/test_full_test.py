"""python -m unittest test_full_test"""

import json
import unittest

import full_test as f
import runner


class Plan(unittest.TestCase):
    def test_every_scenario_is_in_it_or_left_out_with_a_reason(self):
        names = {r[0] for r in f.plan_rows()} | set(f.LEFT_OUT)
        self.assertEqual(names, set(runner.SCENARIOS))
        self.assertFalse({r[0] for r in f.plan_rows()} & set(f.LEFT_OUT))

    def test_the_other_parts_name_real_scenarios(self):
        for rows in (f.HEAP, f.SAVE):
            self.assertLessEqual({r.split(" ")[0] for r in rows.split(";")}, set(runner.SCENARIOS))

    def test_the_breaker_groups_are_real(self):
        for _, groups in f.BREAKER:
            runner.breaker_mix(groups or runner.BREAKER_MIX)

    def test_a_full_round_has_the_runs_and_the_hours(self):
        jobs = f.make_jobs("full", {})
        runs = lambda s: sum(j["runs"] for j in jobs if j["scenario"] == s and j["part"] == "scenarios")
        self.assertEqual((runs("items"), runs("far")), (3, 10))
        breaker = [j for j in jobs if j["part"] == "breaker"]
        self.assertGreaterEqual(len(breaker) * f.BREAKER_PLAY / 60, 16)
        self.assertEqual(len({j["options"].split()[1] for j in breaker}), len(breaker))   # no seed twice
        self.assertEqual(len({j["id"] for j in jobs}), len(jobs))

    def test_batches_stay_short_and_runs_go_on_counting(self):
        jobs = [j for j in f.make_jobs("full", {"far": 6.0}) if j["scenario"] == "far" and j["part"] == "scenarios"]
        self.assertEqual(sorted((j["first"], j["runs"]) for j in jobs), [(1, 3), (4, 3), (7, 3), (10, 1)])
        self.assertEqual(f.cut(3, 45), [1, 1, 1])

    def test_the_dry_round_plays_each_once_and_no_breaker(self):
        jobs = f.make_jobs("dry", {})
        self.assertTrue(all(j["runs"] == 1 for j in jobs))
        self.assertFalse([j for j in jobs if j["part"] == "breaker"])
        self.assertIn("--seconds 300", next(j["options"] for j in jobs if j["scenario"] == "secondlong"))


class Short(unittest.TestCase):
    def test_every_scenario_is_in_it_and_the_names_are_real(self):
        jobs = f.make_short({})
        self.assertLessEqual({r[0] for r in f.plan_rows()} | {"farlimit", "otherground", "breaker"}, {j["scenario"] for j in jobs})
        self.assertLessEqual(set(f.SHORT_EARLY) | set(f.SHORT_LATE), {r[0] for r in f.plan_rows()})
        self.assertEqual(len({j["id"] for j in jobs}), len(jobs))

    def test_the_most_important_first_and_only_what_is_over_in_time(self):
        jobs = f.make_short({"far": 4.0})
        first = f.next_job(jobs, True)
        self.assertIn((first["scenario"], first["options"]), f.SHORT_FIRST)
        self.assertEqual(f.next_job(jobs[len(f.SHORT_FIRST):], True)["tier"], 1)
        self.assertLessEqual(f.next_job(jobs, True, room=10)["minutes"], 9)
        self.assertIsNone(f.next_job(jobs, True, room=0.5))
        left = list(jobs)
        here, there = f.estimate(left, room=105)
        self.assertLessEqual(max(here + there), 107)
        self.assertFalse([j for j in left if j["tier"] <= 1])


class Order(unittest.TestCase):
    def test_the_other_pc_never_gets_what_only_this_one_can_play(self):
        jobs = f.make_jobs("full", {})
        while job := f.next_job(jobs, False):
            self.assertFalse(job["here"])
            jobs.remove(job)
        self.assertTrue(jobs and all(j["here"] for j in jobs))

    def test_all_pairs_end_together(self):
        here, there = f.estimate(f.make_jobs("full", {}))
        self.assertLess(max(here + there) - min(here + there), 30)


class Results(unittest.TestCase):
    def test_a_run_tried_again_counts_once_as_it_ended(self):
        text = "\n".join(json.dumps(r) for r in ({"run": 1, "passed": False, "startup_crash": True}, {"run": 1, "passed": True}))
        self.assertEqual([r["passed"] for r in f.results_in(text)], [True])

    def test_done_is_what_the_runner_says_last(self):
        self.assertTrue(f.is_done("x\n2 of 3 runs passed (0 startup crashes tried again)\n"))
        self.assertFalse(f.is_done('{"run": 1}\n'))

    def test_the_scenario_that_must_fail(self):
        self.assertTrue(f.ok({"scenario": "mismatch", "passed": False, "failure": "1 differences lasted over 3 s"}))
        self.assertFalse(f.ok({"scenario": "mismatch", "passed": True}))
        self.assertFalse(f.ok({"scenario": "mismatch", "passed": False, "failure": "copy a: timed out"}))

    def test_what_starts_the_hours_again(self):
        again = lambda at, times: f.verdict(at, times).startswith("STARTS")
        self.assertFalse(again("+8FE046", 2))
        self.assertTrue(again("+4C6862", 1))
        self.assertFalse(again("+123456", 1))
        self.assertTrue(again("+123456", 2))
        self.assertFalse(again("+992745", 1))
        self.assertIn("not proven", f.verdict("+992745", 1))   # what the table says of it

    def test_physics_contact_crashes_are_counted_together(self):
        runs = [{"seconds": 1800, "crashed": [{"at": "+992745", "who": "host"}]},
                {"seconds": 9999, "breaker": {"minutes": 90, "crashes": [
                    {"at": "+1", "who": "friend", "stack": ["FalloutNV.exe+5, FalloutNV.exe+8C1144"]},
                    {"at": "+4C6862", "who": "host", "stack": ["FalloutNV.exe+867110"]}]}}]
        self.assertEqual(f.contact_rates(runs), ["- all runs, 2.0 hours: host 1 (0.50 an hour), friend 1 (0.50 an hour)",
                                                 "- Breaker alone, 1.5 hours: host 0 (0.00 an hour), friend 1 (0.67 an hour)"])

    def test_crash_places_of_a_scenario_and_of_the_breaker(self):
        self.assertEqual(f.crash_places({"crashed": [{"at": "+1"}]}), ["+1"])
        self.assertEqual(f.crash_places({"breaker": {"crashes": [{"at": "+2"}]}}), ["+2"])
        self.assertEqual(f.crash_places({}), [])
        self.assertEqual(f.crashes_of({"failure": "copy b (friend) closed by itself", "breaker": {"crashes": []}}),
                         [{"at": "closed by itself", "who": "friend"}])


if __name__ == "__main__":
    unittest.main()
