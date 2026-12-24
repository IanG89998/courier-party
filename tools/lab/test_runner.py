"""Unit tests for the lab runner's comparison. No game needed.

    python -I test_runner.py
"""

import _winapi
import inspect
import itertools
import json
import os
import sys
import tempfile
import time
import types
import unittest
import unittest.mock
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import runner  # noqa: E402

SPACE = "000DA726"


def host_npc(pos, dead="0", health="180"):
    return {"local": "00168D6A", "name": "Feral Ghoul Reaver", "factions": "0001C6D3:0", "pos": pos,
            "space": SPACE, "health": health, "dead": dead, "anim": "0", "shown": "1"}


def friend_at(where, rows="", reach="8000"):
    """A friend's labstate npcs reply: its own row, then rows for NPCs."""
    return runner.parse_items(f"me 00000014 pos={where} space={SPACE} reach={reach}" + rows)


PARKED = " ; npc 00168D6A local=00168D6A there=0"
FAR_FRIEND = "96841,90832,4322"


class Floors(unittest.TestCase):
    def test_a_character_left_on_the_floor_below_is_timed(self):
        w = runner.FloorWatch()
        for t in range(6):
            w.add((0, 0, 6985), (0, 0, 7233), float(t))
        self.assertEqual((w.longest, w.worst), (5.0, -248))

    def test_behind_on_the_stairs_is_not_another_floor(self):
        w = runner.FloorWatch()
        for t in range(6):
            w.add((0, 0, 7065), (0, 100, 7146), float(t))
        self.assertEqual(w.longest, 0.0)

    def test_two_short_spells_do_not_add_up_to_one(self):
        w = runner.FloorWatch()
        for t, z in enumerate((6985, 6985, 7233, 6985, 6985)):
            w.add((0, 0, z), (0, 0, 7233), float(t))
        self.assertEqual(w.longest, 1.0)


class LabChannel(unittest.TestCase):
    def test_a_game_that_stands_still_as_a_whole_ends_the_wait(self):
        name = f"nvcoop-test-{os.getpid()}"
        pipe = _winapi.CreateNamedPipe("\\\\.\\pipe\\" + name, _winapi.PIPE_ACCESS_DUPLEX, _winapi.PIPE_WAIT, 1, 4096, 4096, 0, 0)
        lab = runner.Lab(name)
        try:
            lab.connect(5)
            with mock.patch.object(runner, "LAB_PATIENCE", 0.3):
                self.assertTrue(lab.ask("status").startswith("timeout:"))   # nobody reads the pipe
                begun = time.time()
                self.assertTrue(lab.ask("status").startswith("timeout:"))   # known by now: no second wait
                self.assertLess(time.time() - begun, 0.2)
        finally:
            lab.close()
            _winapi.CloseHandle(pipe)

    def test_an_answer_in_time_is_an_answer(self):
        name = f"nvcoop-test2-{os.getpid()}"
        pipe = _winapi.CreateNamedPipe("\\\\.\\pipe\\" + name, _winapi.PIPE_ACCESS_DUPLEX, _winapi.PIPE_WAIT, 1, 4096, 4096, 0, 0)
        lab = runner.Lab(name)
        try:
            lab.connect(5)
            _winapi.WriteFile(pipe, b"ok\r\n")
            self.assertEqual((lab.ask("status"), lab.silent), ("ok", False))
        finally:
            lab.close()
            _winapi.CloseHandle(pipe)


class StillRunning(unittest.TestCase):
    WORLD = "world loaded; co-op hosting (1 others); player at 0 0 0"
    LATE = "timeout: the game didn't take it (loading, or not running its frames?)"

    def copy(self, states, frames=lambda n: 60 * n, menu="0"):
        """A game that answers with these states in turn (the last one again and again)."""
        asked = {"status": 0, "framecost": 0}

        def ask(line):
            asked[line] = asked.get(line, 0) + 1
            if line == "status":
                return states[min(asked[line], len(states)) - 1]
            if line == "framecost":
                n = frames(asked[line])
                return n if isinstance(n, str) else f"frames={n} avg=1"
            return menu
        c = mock.Mock(role="host", gone=False, dead_stop="", count_cost=False, pid=1)
        c.name = "a"
        c.lab.ask.side_effect = ask
        return c

    def life(self, copy):
        clock = itertools.count()
        with mock.patch.object(runner.time, "time", lambda: float(next(clock))), \
                mock.patch.object(runner.time, "sleep"), mock.patch.object(runner, "hang_dump", lambda c: "dumped"):
            return runner.no_life(copy)

    def test_a_game_that_draws_frames_runs(self):
        self.assertEqual(self.life(self.copy([self.WORLD])), "")
        self.assertEqual(self.life(self.copy([self.LATE, self.WORLD])), "")   # a long loading screen just before
        self.assertEqual(self.life(self.copy([self.WORLD], lambda n: "unknown")), "")   # an older build

    def test_a_game_that_stopped_is_found_and_dumped(self):
        self.assertIn("no answer for 90 s; dumped", self.life(self.copy([self.LATE])))
        self.assertIn("then stopped; dumped", self.life(self.copy([self.WORLD, self.WORLD, self.LATE])))
        self.assertIn("then stopped; dumped", self.life(self.copy([self.WORLD], lambda n: self.LATE)))
        self.assertIn("drew 0 frames", self.life(self.copy([self.WORLD], lambda n: 5)))

    def test_an_open_menu_is_no_freeze_but_an_endless_loading_screen_is(self):
        menu = self.WORLD.replace("loaded;", "loaded (a menu is open);")
        self.assertEqual(self.life(self.copy([menu], lambda n: 5)), "")
        self.assertIn("drew 0 frames", self.life(self.copy([menu], lambda n: 5, menu="1.00")))
        self.assertEqual(self.life(self.copy(["world not loaded; co-op off"], lambda n: 0, menu="no world loaded")), "")

    def test_the_run_fails_for_a_frozen_game_also_when_the_scenario_closed_it(self):
        well, closed, dead = (self.copy([self.WORLD]) for _ in range(3))
        closed.gone = True
        dead.gone, dead.dead_stop, dead.role = True, "when the scenario closed it: no answer", "friend"
        with mock.patch.object(runner, "no_life", lambda c: "" if c is well else "asked though closed"):
            runner.check_still_running((well, closed))
            with self.assertRaisesRegex(runner.Failure, r"\(friend\) froze: when the scenario closed it"):
                runner.check_still_running((well, dead))

    def test_no_scenario_closes_a_game_without_looking_at_it(self):
        text = Path(runner.__file__).read_text(encoding="utf-8")
        self.assertNotRegex(text[:text.index("def one_run(")], r"(friend|host)\.stop\(\)")


class LeftBehind(unittest.TestCase):
    def rows(self, space, want):
        return runner.parse_items(f"standin 1 ref=FF0013AA pos=1,2,3 space={space} want=4,5,6 wantspace={want}")

    def test_a_character_whose_player_went_elsewhere_is_found(self):
        self.assertEqual(runner.left_behind(self.rows("000E5A8D", "000E5A88"), "000E5A8D"), ["standin 1"])

    def test_together_or_switched_off_or_run_elsewhere_is_fine(self):
        self.assertEqual(runner.left_behind(self.rows("000E5A8D", "000E5A8D"), "000E5A8D"), [])
        self.assertEqual(runner.left_behind(self.rows("000E5A88", "000E5A88"), "000E5A8D"), [])
        self.assertEqual(runner.left_behind(runner.parse_items("none"), "000E5A8D"), [])


class ParkedCopy(unittest.TestCase):
    def test_parse_reads_the_friends_row_and_the_not_there_row(self):
        f = friend_at(FAR_FRIEND, PARKED)
        self.assertEqual(f["me 00000014"]["reach"], "8000")
        self.assertEqual(f["npc 00168D6A"]["there"], "0")

    def test_host_npc_far_from_the_friend_is_no_difference(self):
        # 20261219-150251-far-11: the host's ghoul followed the host across the map; the friend parked its copy
        host = {"npc 00168D6A": host_npc("-75182,13564,10358")}
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND, PARKED)), {})

    def test_friends_own_npc_back_on_is_not_compared_when_the_host_has_it_far_away(self):
        # pair3 20261219-160049-far-9: the host stopped sharing it, so the friend switched its own (dead) roll back on
        own = " ; npc 00168D6A local=00168D6A name=\"\" factions=001616E7:0 pos=96842,90832,4322 "               f"space={SPACE} health=0 dead=1 anim=-1 shown=1"
        host = {"npc 00168D6A": host_npc("-72517,16134,10579")}
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND, own)), {})

    def test_host_npc_in_the_friends_view_but_not_there_is_a_difference(self):
        host = {"npc 00168D6A": host_npc("96000,90000,4322")}
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND, PARKED)),
                         {"npc 00168D6A there": ("1", "0")})

    def test_near_the_edge_of_the_view_is_no_difference(self):
        host = {"npc 00168D6A": host_npc("0,7900,0")}
        self.assertEqual(runner.differences(host, friend_at("0,0,0", PARKED)), {})

    def test_dead_host_npc_needs_no_copy(self):
        host = {"npc 00168D6A": host_npc("96000,90000,4322", dead="1", health="0")}
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND, PARKED)), {})

    def test_other_worldspace_is_no_difference(self):
        host = {"npc 00168D6A": dict(host_npc("96000,90000,4322"), space="0000003C")}
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND, PARKED)), {})

    def test_the_players_own_rows_are_not_compared(self):
        host = runner.parse_items(f"me 00000014 pos=0,0,0 space={SPACE} reach=8000")
        self.assertEqual(runner.differences(host, friend_at(FAR_FRIEND)), {})


class SharedNpc(unittest.TestCase):
    def test_a_copy_that_matches_is_no_difference(self):
        host = {"npc 00168D6A": host_npc("100,100,0")}
        friend = {"npc 00168D6A": dict(host_npc("150,100,0"), local="FF0013BB")}
        self.assertEqual(runner.differences(host, friend), {})

    def test_dead_versus_alive_in_the_friends_view_is_a_difference(self):
        host = {"npc 00168D6A": host_npc("100,100,0")}
        friend = dict(friend_at("0,0,0"), **{"npc 00168D6A": dict(host_npc("100,100,0"), dead="1", health="0")})
        self.assertEqual(runner.differences(host, friend)["npc 00168D6A dead"], ("0", "1"))

    def test_dead_versus_alive_is_a_difference(self):
        host = {"npc 00168D6A": host_npc("100,100,0")}
        friend = {"npc 00168D6A": dict(host_npc("100,100,0"), dead="1", health="0")}
        diffs = runner.differences(host, friend)
        self.assertEqual(diffs["npc 00168D6A dead"], ("0", "1"))
        self.assertIn("npc 00168D6A health", diffs)

    def test_bodies_resting_apart_are_no_difference_but_one_under_the_ground_is(self):
        body = dict(host_npc("100,100,0"), dead="1", health="0")
        host = {"npc 00168BC2": body}
        friend = {"npc 00168BC2": dict(body, pos="-300,500,20")}
        self.assertEqual(runner.differences(host, friend), {})
        friend = {"npc 00168BC2": dict(body, pos="100,100,-9000")}
        self.assertIn("npc 00168BC2 pos", runner.differences(host, friend))

    def test_not_shown_is_not_compared(self):
        host = {"npc 00168D6A": host_npc("100,100,0")}
        friend = {"npc 00168D6A": dict(host_npc("9999,100,0"), shown="0")}
        self.assertEqual(runner.differences(host, friend), {})


class Placeholder(unittest.TestCase):
    """Far-area falling body.md: 00157B25, the levelled list's 'nothing spawned' entry, kills and destroys itself on
    load; its invisible body lies on the ground in one game and far below it in the other."""

    def placeholder(self, pos):
        return dict(host_npc(pos, dead="1", health="0"), name="", destroyed="1")

    def test_dead_and_destroyed_in_both_is_no_difference(self):
        host = {"npc 00168D6A": self.placeholder("96841,90832,-54000")}
        friend = {"npc 00168D6A": dict(self.placeholder("96841,90832,4322"), local="FF0013C6")}
        self.assertEqual(runner.differences(host, friend), {})

    def test_destroyed_in_one_game_only_is_still_compared(self):
        host = {"npc 00168D6A": self.placeholder("96841,90832,-54000")}
        friend = {"npc 00168D6A": dict(self.placeholder("96841,90832,4322"), destroyed="0")}
        self.assertIn("npc 00168D6A pos", runner.differences(host, friend))

    def test_destroyed_but_alive_is_still_compared(self):
        host = {"npc 00168D6A": dict(host_npc("100,100,0"), destroyed="1")}
        friend = {"npc 00168D6A": dict(host_npc("100,100,0"), destroyed="1", dead="1", health="0")}
        self.assertEqual(runner.differences(host, friend)["npc 00168D6A dead"], ("0", "1"))


class CrashLog(unittest.TestCase):
    CRASH = ("1 ERROR CRASH: code C0000005 at 0092B276\n2 INFO  Error C0000005  in FalloutNV.exe+52B276 (thread 1)\n"
             "3 INFO  Error C0000005  in NVCoop.dll+3E9C5 (thread 1)\n4 ERROR Menus open: none\n"
             "5 ERROR Crash dump written: NVCoop-crash.dmp (send it with this log)\n")

    def test_counts_the_reporters_own_faults_after_the_crash(self):
        text = "0 INFO  Error C0000005  in NVCoop.dll+1234 (thread 2)\n" + self.CRASH
        self.assertEqual(runner.crash_log_faults(text), {"crash": True, "finished": True, "dump": True, "own_faults": 1})

    def test_an_unfinished_log(self):
        self.assertEqual(runner.crash_log_faults("1 ERROR CRASH: code C0000005\n"),
                         {"crash": True, "finished": False, "dump": False, "own_faults": 0})


class FellThrough(unittest.TestCase):
    def test_says_where_the_npc_was_lowest_and_where_the_host_was(self):
        watch = runner.Watch()
        me = {"me 00000014": {"pos": "3115,1328,8402", "space": SPACE}}
        runner.note_heights(watch, dict(me, **{"npc 00168D77": host_npc("86358,82644,5662")}), now=10)
        runner.note_heights(watch, dict(me, **{"npc 00168D77": host_npc("86358,82644,5000")}), now=11)
        runner.note_heights(watch, dict(me, **{"npc 00168D77": host_npc("86358,82644,-2494")}), now=12)
        runner.note_heights(watch, dict(me, **{"npc 00168D77": host_npc("86358,82644,-1000")}), now=13)
        self.assertEqual(runner.fell_through(watch), {"00168D77": [5662, -2494]})
        where = runner.fell_where(watch)["00168D77"]
        self.assertEqual(where["low"], {"t": 12, "pos": "86358,82644,-2494", "space": SPACE})
        self.assertEqual(where["before"]["pos"], "86358,82644,5000")
        self.assertEqual(where["host"], {"pos": "3115,1328,8402", "space": SPACE})

    def test_a_small_drop_is_not_a_fall(self):
        watch = runner.Watch()
        runner.note_heights(watch, {"npc 00168D77": host_npc("0,0,5000")}, now=1)
        runner.note_heights(watch, {"npc 00168D77": host_npc("0,0,0")}, now=2)
        self.assertEqual(runner.fell_where(watch), {})

    def test_a_fall_that_ends_just_under_the_land_counts(self):
        watch = runner.Watch()
        runner.note_heights(watch, {"npc 00168D77": host_npc("0,0,5000")}, now=1)
        runner.note_heights(watch, {"npc 00168D77": host_npc("0,0,-2304")}, now=2)
        self.assertEqual(runner.fell_through(watch), {"00168D77": [5000, -2304]})

    def test_the_games_nothing_spawns_here_creature_is_left_out(self):
        watch = runner.Watch()
        for t, z in enumerate((5000, -47000)):
            nothing = dict(host_npc(f"0,0,{z}", dead="1", health="0"), name="")
            runner.note_heights(watch, {"npc 00168D6A": nothing}, now=t)
        self.assertEqual(runner.fell_through(watch), {})

    def test_a_door_to_a_deeper_place_is_not_a_fall(self):
        watch = runner.Watch()
        runner.note_heights(watch, {"npc 00168D77": host_npc("0,0,5000")}, now=1)
        runner.note_heights(watch, {"npc 00168D77": dict(host_npc("0,0,-4000"), space="00012345")}, now=2)
        self.assertEqual(runner.fell_through(watch), {})


class Marks(unittest.TestCase):
    def bundle(self, root, mark="a1b2c3d4", log="21:03:55.120 INFO  a door opened\n", rows="{}\n" * 9, whole=True, **changes):
        folder = Path(root) / f"20261222-010203-mark-001-{mark}"
        folder.mkdir(parents=True)
        (folder / "log.txt").write_text(log, encoding="utf-8")
        (folder / "rows.jsonl").write_text(rows, encoding="utf-8")
        m = {"id": mark, "number": 1, "by": "player 1", "this_pc_only": False, "at_ms": 1000000,
             "clock": {"known": False, "add_for_host_ms": 0}}
        if whole:
            (folder / "mark.json").write_text(json.dumps({**m, **changes}), encoding="utf-8")

    def problems(self, host=None, friend=None):
        clock = {"known": True, "add_for_host_ms": -52800}
        with tempfile.TemporaryDirectory() as d:
            self.bundle(Path(d) / "h", **(host or {}))
            self.bundle(Path(d) / "f", **{"at_ms": 1052800, "clock": clock, **(friend or {})})
            h, f = runner.read_marks(Path(d) / "h"), runner.read_marks(Path(d) / "f")
            return runner.mark_problems(h["a1b2c3d4"], f["a1b2c3d4"])

    def test_the_same_mark_on_two_clocks_is_fine(self):
        self.assertEqual(self.problems(), [])

    def test_says_what_is_wrong(self):
        self.assertIn("52800 ms apart", self.problems(friend={"at_ms": 1105600})[0])
        self.assertIn("number", self.problems(friend={"number": 2})[0])
        self.assertIn("one PC only", self.problems(host={"this_pc_only": True})[0])
        self.assertIn("no log lines", self.problems(host={"log": ""})[0])
        self.assertIn("rows of detail", self.problems(friend={"rows": ""})[0])

    def test_private_text_is_found(self):
        for text in ("TesterA did it", r"C:\Users\someone\x", "from 192.168.1.20"):
            self.assertIn("private", self.problems(friend={"log": f"21:03:55.120 INFO  {text}\n"})[0], text)
        self.assertIn("private", self.problems(friend={"rows": "{}\n" * 9 + '{"text":"TesterB"}'})[0])
        self.assertEqual(self.problems(friend={"log": r"C:\Users\(user)\x, version 0.1.13" + "\n"}), [])

    def test_a_folder_without_mark_json_is_not_a_mark_yet(self):
        with tempfile.TemporaryDirectory() as d:
            self.bundle(d, whole=False)
            self.assertEqual(runner.read_marks(d), {})
            self.assertEqual(runner.read_marks(Path(d) / "none"), {})


class DesyncLines(unittest.TestCase):
    def test_only_reports_and_each_once(self):
        a = ("08:00:01.000 DEBUG Desync checks: 158 looks at NPCs, 0 disagreeing (the last 30 s)\n"
             "08:00:02.000 INFO  Desync: quest 00000001: 10 / 20 (60 s)\n")
        b = "08:00:09.000 WARN  Desync: weather 00000002: a / b (for 120 s now)\n08:00:10.000 INFO  Lab: Desync: x\n"
        self.assertEqual(runner.desync_lines([a, a, b]), [a.splitlines()[1], b.splitlines()[0]])
        self.assertEqual(runner.desync_lines(["nothing here\n"]), [])


class WithSettings(unittest.TestCase):
    def test_in_the_first_section_in_place_of_the_old(self):
        ini = b"[Coop]\r\nMode=host\r\ntestwindow = 1\r\nTestWindowPlace=left\r\n[Other]\r\nA=1"
        self.assertEqual(runner.with_settings(ini, ["TestWindow=0", "Borderless=0"]),
                         b"[Coop]\r\nTestWindow=0\r\nBorderless=0\r\nMode=host\r\nTestWindowPlace=left\r\n[Other]\r\nA=1")


class Lying(unittest.TestCase):
    def test_standing_down_and_left_in_the_pose(self):
        row = runner.parse_items('standin 0 ref=FF000801 downed=0 health=100 head=112 action=-1 out=1 '
                                 'playing="mtidle.kf:1"')["standin 0"]
        self.assertEqual(runner.lying(row), "")
        self.assertIn("counted as down", runner.lying(dict(row, downed="1")))
        self.assertIn("downed animation", runner.lying(dict(row, playing=runner.DOWNED_ANIM + ":1")))
        self.assertIn("head 22", runner.lying(dict(row, head="22")))
        self.assertEqual(runner.lying(None), "not there")


class Aggro(unittest.TestCase):
    def test_aggro_still_on(self):
        seen = [(0.5, "host"), (2.0, "player 1"), (6.0, "none")]
        self.assertEqual(runner.aggro_still_on(seen, "host", 4.0), "")
        self.assertIn("1 times", runner.aggro_still_on(seen + [(7.0, "host")], "host", 4.0))

    def test_turning_late_never_or_away_again(self):
        good = [(0, "player 1"), (2, "host"), (4, "host"), (6, "host"), (8, "host")]
        self.assertEqual(runner.aggro_verdict(good, "host"), "")
        self.assertIn("never", runner.aggro_verdict([(0, "player 1"), (9, "player 1")], "host"))
        self.assertIn("only after 9", runner.aggro_verdict([(0, "player 1"), (9, "host")], "host"))
        self.assertIn("kept to", runner.aggro_verdict([(0, "host"), (1, "player 1"), (2, "player 1")], "host"))
        self.assertEqual(runner.aggro_flips(good), 1)
        self.assertEqual(runner.aggro_flips([(0, "host"), (1, "none"), (2, "host")]), 0)


class ThePersonsScreen(unittest.TestCase):
    def copy_with(self, folder, test_window):
        plugins = Path(folder) / "game-a" / "Data" / "NVSE" / "Plugins"
        plugins.mkdir(parents=True)
        (plugins / "NVCoop.ini").write_text(f"[Coop]\nLabPipe=none\nTestWindow={test_window}\n", encoding="utf-8")
        (plugins / "NVCoop.dll").write_bytes(runner.EARLY_DOCUMENTS)
        return runner.Copy(Path(folder), "a", "host")

    def test_a_copy_that_would_take_the_screen_is_not_started(self):
        with tempfile.TemporaryDirectory() as d, mock.patch.object(runner.subprocess, "Popen") as started, \
                mock.patch.object(runner, "game_pids_in", return_value=[]):
            with self.assertRaises(SystemExit):
                self.copy_with(d, 0).start()
            started.assert_not_called()

    def test_no_window_comes_to_the_front_without_the_switch(self):
        with mock.patch.object(runner.ctypes, "windll") as windows:
            self.assertFalse(runner.bring_to_front(1))
            self.assertEqual(windows.mock_calls, [])


class Graphics(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.files = runner.prefs_files(self.root)
        self.before = b"[Display]\r\niScreenShotIndex=7\r\nuGridsToLoad=5\r\n" + b"".join(
            f"{k}=1024\r\n".encode() for k in runner.LOW_GRAPHICS)
        for f in self.files:
            f.parent.mkdir(parents=True)
            f.write_bytes(self.before)

    def test_low_and_back(self):
        runner.low_graphics(self.root)
        for f in self.files:
            self.assertIn(b"iSize W=640\r\n", f.read_bytes())
            self.assertIn(b"uGridsToLoad=5\r\n", f.read_bytes())
        runner.put_graphics_back(self.root)
        self.assertEqual([f.read_bytes() for f in self.files], [self.before] * 2)
        self.assertEqual([p.name for p in self.files[0].parent.iterdir()], ["FalloutPrefs.ini"])

    def test_a_killed_run_is_mended_and_the_games_own_count_stays(self):
        runner.low_graphics(self.root)
        self.files[0].write_bytes(self.files[0].read_bytes().replace(b"Index=7", b"Index=9"))
        self.files[1].write_bytes(b"")
        runner.low_graphics(self.root)   # the next runner
        runner.put_graphics_back(self.root)
        self.assertEqual(self.files[0].read_bytes(), self.before.replace(b"Index=7", b"Index=9"))
        self.assertEqual(self.files[1].read_bytes(), self.before)


class BreakerRuns(unittest.TestCase):
    ALL = ",".join(runner.BREAKER_GROUPS)

    def drawn(self, seed, groups, count):
        return list(itertools.islice(runner.breaker_plan(seed, groups), count))

    def test_a_seed_always_gives_the_same_steps(self):
        self.assertEqual(self.drawn(5, runner.BREAKER_MIX, 400), self.drawn(5, runner.BREAKER_MIX, 400))
        self.assertNotEqual(self.drawn(5, runner.BREAKER_MIX, 400), self.drawn(6, runner.BREAKER_MIX, 400))
        self.assertEqual(self.drawn(5, "fight=2,travel=1", 99), self.drawn(5, "travel=1,fight=2", 99))

    def test_every_step_can_be_carried_out(self):
        for group, step in self.drawn(1, self.ALL, 5000):
            name, *words = step.split()
            method = getattr(runner.Breaker, f"step_{name}")
            inspect.signature(method).bind(None, *words)

    def test_console_steps_only_when_asked_for(self):
        self.assertNotIn("console", {g for g, _ in self.drawn(2, runner.BREAKER_MIX, 5000)})
        self.assertNotIn("areas", {g for g, _ in self.drawn(2, runner.BREAKER_MIX, 5000)})
        only = {s.split()[0] for g, s in self.drawn(2, self.ALL, 9000) if g != "console"}
        self.assertFalse(only & {"raise", "churn", "fly"})

    def test_a_wrong_group_is_refused(self):
        with self.assertRaises(SystemExit):
            runner.breaker_mix("travel=1,figth=2")

    def test_a_part_starts_where_the_steps_before_left_the_players(self):
        whole = list(itertools.islice(runner.breaker_steps(9, runner.BREAKER_MIX, ""), 90))
        at = {}
        for _, _, step in whole[:59]:
            at.update(runner.breaker_moves(step))
        part = list(runner.breaker_steps(9, runner.BREAKER_MIX, "60-70"))
        self.assertEqual([s for s in part if s[0]], whole[59:70])
        for who, place in at.items():
            self.assertIn((0, "setup", f"go {who} {place}"), part)

    def test_steps_from_the_log(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / "steps.txt"
            f.write_text("  12 10:00:00   61.0 travel  | go host cell WastelandNV 0 0\n# a note\nwait 2\n", encoding="utf-8")
            self.assertEqual([s for _, _, s in runner.breaker_steps(1, "", str(f))], ["go host cell WastelandNV 0 0", "wait 2"])

    def test_where_a_step_puts_the_players(self):
        self.assertEqual(runner.breaker_moves("cross friend in TOPSCasino host cell WastelandNV 1 2 0.5"),
                         {"friend": "in TOPSCasino", "host": "cell WastelandNV 1 2"})
        self.assertEqual(runner.breaker_moves("wait 3"), {})

    def test_falls(self):
        f = runner.Falls()
        row = lambda pos, **more: {"npc 1": {"pos": pos, "space": "A", "dead": "0", **more}}
        self.assertEqual(f.add(row("0,0,5000"), 0, 1), [])
        self.assertEqual(f.add(row("9000,0,1000"), 1, 1), [])   # travelled
        self.assertEqual(f.add(row("9000,0,900"), 2, 1), [])
        self.assertEqual(len(f.add(row("9010,0,-900"), 3, 2)), 1)
        self.assertEqual(f.add(row("9010,0,-3000"), 4, 2), [])   # still the same fall
        self.assertEqual(f.add(row("9010,0,-9000"), 14, 2), [])   # too long between the looks
        self.assertEqual(f.add(row("9010,0,-19000", dead="1", destroyed="1"), 15, 2), [])

    def test_a_fall_between_looks_far_apart_is_counted_once(self):
        f = runner.Falls()
        row = lambda pos, space="A": {"npc 1": {"pos": pos, "space": space, "dead": "1", "name": "Radscorpion"}}
        self.assertEqual(f.add(row("0,0,4510"), 0, 1), [])
        self.assertEqual(f.add(row("40,0,-8136"), 60, 7), [])   # not after one look: see the next test
        self.assertEqual(f.add(row("40,0,-8136"), 61, 7), [])
        found = f.add(row("40,0,-8136"), 62, 7)
        self.assertEqual([(x["step"], x["from"], x["seen"]) for x in found], [(7, [0, 0, 4510], "later")])
        self.assertEqual(f.add(row("40,0,-12000"), 63, 8), [])
        self.assertEqual(f.add(row("40,0,-20000"), 90, 9), [])
        self.assertEqual(f.add(row("0,0,-20000", "B"), 91, 9), [])   # through a door

    def test_an_npc_far_below_for_a_moment_has_not_fallen(self):
        f = runner.Falls()
        row = lambda pos: {"npc 1": {"pos": pos, "space": "A", "dead": "0", "name": "Raven"}}
        for now, pos in ((0, "-61569,13156,10282"), (250, "1962,4388,1024"), (251, "2560,1760,8416"), (500, "2560,1760,8416"),
                         (600, "1962,4388,1024")):   # the second time counts anew
            self.assertEqual(f.add(row(pos), now, 1), [])

    def test_an_npc_moved_far_away_has_not_fallen(self):
        f = runner.Falls()
        row = lambda pos: {"npc 1": {"pos": pos, "space": "A", "dead": "0", "name": "Aurelius of Phoenix"}}
        self.assertEqual(f.add(row("33456,-46244,6617"), 0, 1), [])
        for now in (600, 601, 602, 603):   # at his post, which lies low
            self.assertEqual(f.add(row("63713,-89016,-1542"), now, 2), [])
        self.assertEqual(f.add(row("63713,-89016,-12000"), 700, 3), [])
        self.assertEqual(len(f.add(row("63713,-89016,-12000"), 703, 3)), 1)   # from there he can still fall

    def test_one_still_falling_after_the_first_look_counts_at_the_next(self):
        f = runner.Falls()
        row = lambda pos: {"npc 1": {"pos": pos, "space": "A", "dead": "0"}}
        f.add(row("0,0,4510"), 0, 1)
        self.assertEqual(f.add(row("40,0,-8136"), 60, 7), [])
        self.assertEqual(len(f.add(row("40,0,-12000"), 61, 7)), 1)
        self.assertEqual(f.add(row("40,0,-16000"), 62, 7), [])

    def test_a_freeze_is_read_from_the_log(self):
        copy = mock.Mock(role="host")
        copy.log_text.return_value = (
            "18:40:00.000 WARN  Freeze: the game has stopped for 8 s; it's at old\n18:40:00.000 WARN  Freeze stack: old\n"
            "18:49:13.551 WARN  Freeze: the game has stopped for 8 s; it's at ntdll.dll+7A29C\n"
            "18:49:13.551 WARN  Freeze stack: FalloutNV.exe+661D46\n")
        found = runner.freeze_of(copy)
        self.assertEqual((found["at"], found["time"], found["stack"]), ("froze", "18:49:13.551", ["FalloutNV.exe+661D46"]))
        copy.log_text.return_value = ""
        self.assertEqual(runner.freeze_of(copy)["stack"], [])

    def test_freed_far_cells_are_counted(self):
        line = "19:21:54.980 WARN  Far cells: cell -4, 20{} isn't attached any more (state {}); forgotten\n"
        text = line.format("", 121) + line.format("", 0) + line.format(" (kept while indoors)", 80) + line.format("", 5)
        self.assertEqual(runner.freed_cells(text), 2)

    def test_the_guards_counters_are_asked_of_a_game_that_still_answers(self):
        args = mock.Mock(out_dir=runner.Path("."))
        host, friend = mock.Mock(role="host"), mock.Mock(role="friend")
        host.log_text.return_value = friend.log_text.return_value = "all well"
        host.lab.ask.side_effect = lambda line: "regionguard=1 without=2" if line == "regionguard" else "unknown command"
        b = runner.Breaker(host, friend, args, None)
        self.assertEqual(b.guards(host), {"regionguard": "1 without=2"})
        friend.check_alive.side_effect = runner.Failure("gone")
        self.assertEqual(b.guards(friend), {})
        b.frozen = host
        self.assertEqual(b.guards(host), {})

    def test_the_crash_is_read_from_the_log(self):
        copy = mock.Mock(role="host")
        copy.log_text.return_value = (
            "16:06:20.100 ERROR CRASH: code C0000005 at 0102E389 (D:\\lab\\game-a\\FalloutNV.exe + C2E389)\n"
            "16:06:20.101 ERROR Stack: FalloutNV.exe+1\n16:06:20.102 ERROR Object near the crash: 00000014 (NPC)\n")
        crash = runner.crash_of(copy)
        self.assertEqual((crash["who"], crash["at"], crash["objects"]), ("host", "+C2E389", ["00000014 (NPC)"]))
        copy.log_text.return_value = "all well"
        self.assertIsNone(runner.crash_of(copy))

    def test_a_freed_far_cell_shows_by_its_state(self):
        log = ("WARN  Far cells: cell -6, 18 isn't attached any more (state 243); forgotten\n"
               "WARN  Far cells: cell 4, -2 isn't attached any more (state 3); forgotten\n"
               "WARN  Far cells: cell 1, 2 (kept while indoors) isn't attached any more (state 80)\n")
        self.assertEqual(runner.freed_cells_used(log), [(-6, 18, 243), (1, 2, 80)])

    def test_a_grid_cell_unloaded_is_found(self):
        log = "20:40:19.830 WARN  Far cells: cell 20, -4 is unloaded while in the player's grid (state 6)\n"
        self.assertEqual(runner.grid_cells_unloaded(log), [(20, -4, 6)])

    def test_the_report_counts_crashes_an_hour(self):
        row = {"build": "main 1", "groups_asked": "travel=1", "physics_check": {}, "seed": 1, "minutes": 15.0, "steps": 100,
               "falls": [], "physics_found": 0, "mismatches": [], "freed_cells": 3, "groups": {"travel": {"steps": 100, "seconds": 900.0}}}
        crash = {"who": "host", "at": "+C2E389", "group": "travel", "step": 100, "console": False, "last_steps": ["100 wait 1"]}
        said = runner.breaker_report([{**row, "crashes": [crash]}, {**row, "crashes": []}])
        self.assertIn("2 runs, 30 minutes, 200 steps, 0 not done, 1 crashes and freezes (2.0 an hour)", said)
        self.assertIn("2 runs that used freed cells", said)
        self.assertIn("host +C2E389 seed 1 step 100", said)

    def test_what_grew_puts_the_biggest_change_first(self):
        early = {"form3B": 1000, "form3A": 50000, "heapskb": 900, "same": 5}
        late = {"form3B": 1900, "form3A": 50200, "heapskb": 900, "same": 5, "new": 40}
        self.assertEqual(list(runner.what_grew(early, late)), ["form3B", "new", "form3A"])
        self.assertEqual(runner.what_grew(early, late)["new"], (0, 40))

    def test_a_tour_comes_to_the_same_places_again(self):
        steps = [s for g, s in self.drawn(3, "tour", 2600) if g == "tour"]
        ends = [n for n, s in enumerate(steps) if s in (f"memory 1 {runner.TOUR_STOPS}", f"memory 2 {runner.TOUR_STOPS}")]
        self.assertEqual(len(ends), 2)
        plain = lambda part: [s for s in part if not s.startswith("memory")]
        self.assertEqual(plain(steps[:ends[0]]), plain(steps[ends[0] + 1:ends[1]]))
        self.assertEqual(steps[ends[1] + 1], "purge models")
        self.assertEqual(len({runner.breaker_moves(s)["host"] for s in steps[:ends[0]] if s.startswith("cross")}), runner.TOUR_STOPS)
        self.assertNotIn("tour", {g for g, _ in self.drawn(4, runner.BREAKER_MIX, 3000)})

    def test_a_tours_growth_is_told_apart_by_turn(self):
        def book(turn, stop, t, free):
            game = {"memory": {"free": free}, "counts": {"form3B": 5000 - free}, "owners": {"heap": 9000 - free}}
            return {"turn": turn, "stop": stop, "t": t, "host": game, "friend": game}
        r = runner.tour_memory([book(1, "5", 0, 2000), book(1, "10", 60, 1900), book(1, "110", 660, 1500),
                                book(2, "110", 1260, 1490), book(2, "models", 1270, 1700)])
        self.assertEqual(r["grew_1"]["host"]["memory"], {"free": -400})
        self.assertEqual(r["grew_2"]["host"], {"minutes": 10.0, "memory": {"free": -10}, "counts": {"form3B": (3500, 3510)},
                                               "owners_kb": {"heap": 10}})
        self.assertEqual(r["free"][-1], [2, "models", 1700, 1700])
        self.assertEqual(runner.tour_memory([]), {"free": []})

    def test_a_lift_is_told_from_a_walk(self):
        before = {"A": (0, 0, 1000), "B": (0, 0, 1000), "C": (0, 0, 1000)}
        after = {"A": (3, 0, 7200), "B": (900, 0, 1350), "C": (5, 5, 1010), "D": (0, 0, 9000)}
        self.assertEqual(runner.height_jumps(before, after), {"A": [1000, 7200]})

    def test_the_heap_list_is_read_by_dll_and_place(self):
        text = ("heap lost=0 oldfreedkb=12 oldfreed=3 ; dll nvd3dum.dll kb=900 n=4 ; range d3d9.dll kb=64 n=1 ; "
                "site NVCoop.dll+1A<NVCoop.dll+2B kb=7 n=2")
        copy = types.SimpleNamespace(lab=types.SimpleNamespace(ask=lambda line: text))
        self.assertEqual(runner.heap_of(copy), {"lost": 0, "oldfreedkb": 12, "oldfreed": 3, "dll nvd3dum.dll": 900,
                                                "range d3d9.dll": 64, "site NVCoop.dll+1A<NVCoop.dll+2B": 7})
        self.assertEqual(runner.biggest_growth({"a": 5, "b": 9, "c": 1}, {"a": 6, "b": 2, "c": 1}), {"b": -7, "a": 1})

    def test_another_save_is_used_and_the_lab_saves_come_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, save = Path(tmp) / "pair", Path(tmp) / "Save 1.fos"
            save.write_text("real")
            save.with_suffix(".nvse").write_text("real nvse")
            for name in ("a", "b"):
                runner.saves_folder(root, name).mkdir(parents=True)
                (runner.saves_folder(root, name) / f"{runner.SAVE_NAME}.fos").write_text("lab")
            runner.use_save(root, save)
            for name in ("a", "b"):
                folder = runner.saves_folder(root, name)
                self.assertEqual((folder / f"{runner.SAVE_NAME}.fos").read_text(), "real")
                self.assertTrue((folder / f"{runner.SAVE_NAME}.nvse").is_file())
                (folder / "autosave.fos").write_text("made while playing")
            runner.put_saves_back(root)
            runner.put_saves_back(root)   # again does no harm
            for name in ("a", "b"):
                folder = runner.saves_folder(root, name)
                self.assertEqual([f.name for f in folder.iterdir()], [f"{runner.SAVE_NAME}.fos"])
                self.assertEqual((folder / f"{runner.SAVE_NAME}.fos").read_text(), "lab")
            self.assertEqual(save.read_text(), "real")

    def test_a_message_box_open_at_the_start_is_read_and_closed(self):
        boxes, asked = ["First", "Second"], []

        def ask(line):
            asked.append(line)
            if line == "gatemessage":
                return ("message " + (boxes[0] if boxes else "")).strip()
            boxes.pop(0)
            return "pressed"
        host = types.SimpleNamespace(name="a", lab=types.SimpleNamespace(ask=ask))
        with mock.patch.object(runner.time, "sleep"):
            self.assertEqual(runner.start_boxes([host]), {"a": ["First", "Second"]})
            self.assertEqual(runner.start_boxes([host]), {})
            boxes[:] = ["Stays"]
            asked.clear()
            self.assertEqual(runner.start_boxes([host], close=False), {"a": ["Stays"]})
            self.assertEqual(asked, ["gatemessage"])
            boxes[:] = ["Again"] * 9
            with self.assertRaises(runner.Failure):
                runner.start_boxes([host])

    def test_an_overlay_for_the_host_leaves_the_friend_alone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, mod = Path(tmp) / "pair", Path(tmp) / "mod"
            for folder in (root / "game-a", root / "game-b", mod / "Data"):
                folder.mkdir(parents=True)
            (mod / "Data" / "x.dll").write_text("mod")
            overlay = runner.Overlay(root, [mod], ("a",))
            self.assertTrue((root / "game-a" / "Data" / "x.dll").is_file())
            self.assertFalse((root / "game-b" / "Data").exists())
            overlay.remove()
            self.assertFalse((root / "game-a" / "Data" / "x.dll").exists())

    def travelling(self, *rows):
        """A Breaker whose games answer each question for the state with the next of these places: "<space> <x>,<y>"."""
        rows = list(rows)

        def ask(copy, line):
            if line != "labstate npcs":
                return ""
            space, pos = rows.pop(0).split()
            return f"me 00000014 pos={pos},0 space={space} reach=9000"
        copy = lambda role: types.SimpleNamespace(role=role, log_text=lambda: "", check_alive=lambda: None)
        args = types.SimpleNamespace(heap_guard="off", out_dir=Path("."), this_seed=1, groups="travel=1", build="main 1")
        b = runner.Breaker(copy("host"), copy("friend"), args, None)
        b.ask, b.guards = ask, lambda c: {}
        return b

    def test_every_place_can_be_recognised(self):
        for who, place in ((w, p) for _, step in self.drawn(3, self.ALL, 9000) for w, p in runner.breaker_moves(step).items()):
            self.assertIn(place.split()[1], runner.BREAKER_SPACES)

    def test_a_travel_that_went_nowhere_is_a_step_not_done(self):
        b = self.travelling("000DA726 -73000,13000", "000DA726 -73000,13000", "0010D2D4 10,20")
        for b.number, step in enumerate(("go host cell WastelandNV -18 3", "go host in TOPSCasino", "go host in TOPSCasino"), 1):
            b.done.append({"n": b.number, "group": "travel", "step": step, "t": 0})
            b.step_go(*step.split()[1:])
        b.settle("host")
        r = b.result(60)
        self.assertEqual((r["steps"], r["not_done"], r["groups"]["travel"]["steps"]), (2, [2], 2))
        self.assertEqual((r["travels"]["ordered"], r["travels"]["arrived"]), (3, 2))
        self.assertEqual([(m["who"], m["place"], m["at"]) for m in r["travels"]["missed"]],
                         [("host", "in TOPSCasino", "000DA726 -73000,13000,0")])
        self.assertIn("did not arrive: host in TOPSCasino 1 times", runner.breaker_report([r]))

    def test_a_player_seen_there_has_arrived_wherever_they_walk_after(self):
        b = self.travelling("000DA726 -73000,13000")
        b.step_go("friend", "cell", "WastelandNV", "-18", "3")
        b.state(b.friend)
        b.settle("friend")
        self.assertEqual((b.travels["arrived"], b.missed), (1, []))

    def test_a_place_it_does_not_know_is_not_checked(self):
        b = self.travelling()
        b.step_go("host", "in", "SomewhereElse")
        b.settle("host")
        self.assertEqual((b.travels, b.missed), ({"ordered": 1, "arrived": 0}, []))

    def test_beside_the_cell_counts_and_another_world_does_not(self):
        me = {"space": "000DA726", "pos": "-69000,13000,0"}
        self.assertTrue(runner.is_at(me, ("cell", "WastelandNV", "-18", "3")))
        self.assertFalse(runner.is_at(me, ("cell", "WastelandNV", "-15", "3")))
        self.assertFalse(runner.is_at(me, ("cell", "FreesideWorld", "-18", "3")))
        villa = {"space": "01000BAC", "pos": "-10000,9000,0"}   # a DLC's place in the load order goes first
        self.assertTrue(runner.is_at(villa, ("cell", "NVDLC01Villa", "-3", "2")))

    def test_kept_grid_cells_come_from_the_log(self):
        line = "INFO  Far cells: one of the player's grid cells was next to be pushed out of the cell buffer; an unused one goes instead ({} times)\n"
        self.assertEqual(runner.grid_cells_kept(line.format(1) + line.format(100)), 100)
        self.assertEqual(runner.grid_cells_kept("nothing"), 0)

    def test_the_areas_are_those_the_mod_runs(self):
        worlds = {s.split()[3] for g, s in self.drawn(4, "areas=1", 3000) if s.startswith("cross friend cell")}
        self.assertLessEqual({"FreesideWorld", "TheFortWorld", "NVDLC01Villa", "NVDLC02ZionCanyon", "NVDLC04DivideWorld"},
                             worlds)

    def test_zion_keeps_the_friend_there(self):
        steps = [s for _, s in self.drawn(4, "zion=1", 3000) if not s.startswith("compare")]
        self.assertIn("saveload", steps)
        friend = [m["friend"] for s in steps if "friend" in (m := runner.breaker_moves(s))]
        self.assertGreater(sum("ZionCanyon" in p for p in friend), len(friend) * 0.7)
        self.assertGreater(len({p for p in friend if "ZionCanyon" in p}), len(runner.BREAKER_ZION))
        self.assertNotIn("zion", {g for g, _ in self.drawn(4, runner.BREAKER_MIX, 3000)})

    def test_an_open_talk_is_closed_before_a_travel(self):
        said, answers = [], iter(("1", "0"))
        breaker = types.SimpleNamespace(ask=lambda copy, line: said.append(line) or (next(answers) if line.startswith("eval") else "closed"))
        runner.Breaker.end_talk(breaker, types.SimpleNamespace(role="host"))
        self.assertEqual(said, ["eval MenuMode 1009", "closemenu", "eval MenuMode 1009"])

    def test_an_open_box_is_closed_and_a_dead_player_waited_for_before_a_travel(self):
        said, boxes, dead = [], iter(("message You are now Vilified.", "message ")), iter(("1", "no world loaded", "0"))
        def ask(copy, line):
            said.append(line)
            return next(boxes) if line == "gatemessage" else next(dead) if line.startswith("eval") else "pressed"
        breaker = types.SimpleNamespace(ask=ask, alive=lambda: None)
        with unittest.mock.patch.object(runner.time, "sleep"):
            runner.Breaker.end_box(breaker, types.SimpleNamespace(role="host"))
        self.assertEqual(said, ["gatemessage", "messagepress 0", "gatemessage"] + ["eval player.GetDead"] * 3)

    def test_a_given_seed_is_played_in_every_run(self):
        seeds = lambda **given: [runner.seed_of(types.SimpleNamespace(**{"seed": None, "seed_step": None, "first_seed": 7, **given}), n)
                                 for n in (1, 2, 3)]
        self.assertEqual(seeds(seed=7), [7, 7, 7])
        self.assertEqual(seeds(seed=7, seed_step=1), [7, 8, 9])
        self.assertEqual(seeds(), [7, 8, 9])

    def test_apart_puts_them_a_few_cells_apart_then_one_goes_far(self):
        def gap(a, b):
            a, b = a.split(), b.split()
            return max(abs(int(a[2]) - int(b[2])), abs(int(a[3]) - int(b[3])))
        at, seen, known = {}, set(), False
        steps = [s for _, s in self.drawn(4, "apart=1", 3000) if s.startswith("go")]
        for before, step in zip(steps, steps[1:]):
            at.update(runner.breaker_moves(before))
            (who, place), = runner.breaker_moves(step).items()
            if len(at) == 2 and 2 <= gap(at["host"], at["friend"]) <= 4 and gap(at[who], place) >= 12:
                seen.add(who)
                known |= (at["friend"], at["host"], place) == runner.BREAKER_APART and who == "host"
        self.assertEqual(seen, {"host", "friend"})
        self.assertTrue(known)
        self.assertIn("apart", {g for g, _ in self.drawn(4, runner.BREAKER_MIX, 3000)})


if __name__ == "__main__":
    unittest.main()
