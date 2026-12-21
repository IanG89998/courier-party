"""Unit tests for the lab runner's comparison. No game needed.

    python -I test_runner.py
"""

import sys
import unittest
from pathlib import Path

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


if __name__ == "__main__":
    unittest.main()
