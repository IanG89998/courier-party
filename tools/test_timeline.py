import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import timeline  # noqa: E402

T0 = 1766380000000            # 2025-12-22 05:06:40 UTC
LOCAL = -6 * 3600 * 1000      # both PCs' local time is 6 hours behind UTC


def tod(t):
    return timeline.clock_text(t, LOCAL)


def line(t, level, text):
    return f"{tod(t)} {level} {text}\n"


def row(t, kind, **fields):
    return json.dumps({"t": t, "k": kind, **fields}) + "\n"


def npc(t, **changes):
    return row(t, "npc", **{"ref": "00104C80", "name": "Doc", "x": 100, "y": 0, "z": 50, "space": "0000003C",
                            "hp": 100, "max": 100, "dead": 0, "weapon": "00004322", "state": "own", **changes})


class Bundles(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        self.addCleanup(self.dir.cleanup)

    def bundle(self, pc, mark="a1b2c3d4", at=T0, log="", rows="", number=3, add=0, reason="mark", ended=""):
        folder = self.root / pc / "NVCoop-marks" / f"{at}-{reason}-{number:03}-{mark}"
        folder.mkdir(parents=True)
        (folder / "log.txt").write_text(log, encoding="utf-8")
        (folder / "rows.jsonl").write_text(rows, encoding="utf-8")
        (folder / "mark.json").write_text(json.dumps({
            "id": mark, "number": number, "reason": reason, "ended": ended, "by": "player 1", "pc": pc,
            "this_pc_only": False, "at_ms": at, "from_ms": at - 180000, "to_ms": at + 20000,
            "local_minus_utc_ms": LOCAL, "presses": [{"by": "player 1", "at_ms": at}],
            "clock": {"known": True, "add_for_host_ms": add, "trip_ms": 10}, "version": "", "protocol": 91}),
            encoding="utf-8")
        return folder

    def text(self, *args):
        out = self.root / "out.txt"
        with contextlib.redirect_stdout(io.StringIO()):
            timeline.main(["--host", str(self.root / "host"), "--friend", str(self.root / "friend"), "--out", str(out), *args])
        return out.read_text(encoding="utf-8")

    def test_both_pcs_on_one_clock_with_new_warnings_first(self):
        self.bundle("host", log=line(T0 - 5000, "INFO ", "the door opened") + line(T0 - 3000, "WARN ", "Old kind 12"))
        self.bundle("friend", at=T0 + 52800, add=-52800,
                    log=line(T0 + 52800 - 4000, "WARN ", "Doc (00104C80) is missing\nand more"))
        known = self.root / "known.json"
        known.write_text(json.dumps({"Old kind N": 4}), encoding="utf-8")
        text = self.text("--known", str(known), "--learn")
        self.assertLess(text.index("NEW WARNINGS: 1"), text.index("WARNINGS SEEN BEFORE: 1"))
        self.assertLess(text.index("WARNINGS SEEN BEFORE: 1"), text.index("TIMELINE"))
        body = text[text.index("TIMELINE"):]
        self.assertLess(body.index("the door opened"), body.index("is missing"))
        self.assertLess(body.index("is missing"), body.index("Old kind 12"))
        self.assertIn(tod(T0 - 4000) + " friend", body)
        self.assertEqual(body.count("PRESSED THE MARK KEY"), 1)
        self.assertIn("+52.8 s from the host's", text)
        self.assertIn("NAME (ID) is missing", json.loads(known.read_text(encoding="utf-8")))

    def test_shows_the_newest_shared_mark_or_the_one_asked_for(self):
        for pc in ("host", "friend"):
            self.bundle(pc, "00000001", number=1, log=line(T0, "INFO ", "first"))
            self.bundle(pc, "00000002", T0 + 600000, number=2, log=line(T0 + 600000, "INFO ", "second"))
        self.bundle("host", "00000003", T0 + 900000, number=3)
        self.assertIn("Mark 2", self.text())
        self.assertIn("first", self.text("--mark", "1"))
        self.assertIn("first", self.text("--mark", "00000001"))
        with self.assertRaises(SystemExit):
            self.text("--mark", "9")

    def test_a_crash_on_one_pc_is_matched_by_its_minutes(self):
        self.bundle("host", "0000000a", T0 + 3000, number=0, reason="sync", log=line(T0, "INFO ", "host side"))
        self.bundle("host", "0000000b", T0 - 900000, number=0, reason="sync")
        self.bundle("friend", "0000000c", T0 + 5000, number=0, reason="crash", ended="crash",
                    log=line(T0, "ERROR", "CRASH: code C0000005"))
        text = self.text()
        self.assertIn("matched by their times", text)
        self.assertIn("host side", text)
        self.assertIn("the game ended before the mark did (crash)", text)

    def test_one_pc_missing_is_said(self):
        self.bundle("host", log=line(T0, "INFO ", "x"))
        (self.root / "friend").mkdir()
        self.assertIn("friend: NOTHING FROM THIS PC", self.text())

    def test_differences_that_last(self):
        self.bundle("host", rows=npc(T0 - 60000) + npc(T0 - 20000, z=60) + row(T0 - 9000, "door", ref="0000D001", open=1, locked=0))
        self.bundle("friend", rows=npc(T0 - 60000, hp=98) + npc(T0 - 30000, dead=1, hp=0) + npc(T0 - 28500) +
                    npc(T0 - 15000, z=-900) + npc(T0 - 5000) +
                    row(T0 - 9000, "door", ref="0000D001", open=3, locked=0) + "junk\n")
        text = self.text()
        self.assertIn("DISAGREED FOR 3 S OR MORE: 2", text)   # dead for 1.5 s only: not listed
        self.assertIn("for 10 s: Doc (00104C80) at another height", text)
        self.assertIn("(0000D001) open in one game only", text)
        self.assertIn("1 rows can't be read", text)

    def test_missing_and_held_npcs(self):
        self.bundle("host", rows=npc(T0 - 60000) + npc(T0 - 1000))
        self.bundle("friend", rows=row(T0 - 60000, "missing", ref="00104C80", why="switched off here") +
                    npc(T0 - 20000, state="held"))
        text = self.text()
        self.assertIn("not shown in the friend's game: switched off here", text)
        self.assertIn("held in the friend's game", text)

    def test_too_far_away_is_no_difference(self):
        self.bundle("host", rows=npc(T0 - 60000) + npc(T0 - 1000))
        self.bundle("friend", rows=row(T0 - 60000, "missing", ref="00104C80", why="further away than NPCs are shown") +
                    row(T0 - 1000, "missing", ref="00104C80", why="further away than NPCs are shown"))
        self.assertNotIn("not shown in the friend's game", self.text())

    def test_video_pieces_are_on_the_hosts_clock(self):
        self.bundle("host")
        video = self.bundle("friend", add=-1000) / "video"
        video.mkdir()
        for name in (f"{T0 - 9000}-10000.mp4", f"{T0 - 19000}-9900.mp4", "junk.mp4"):
            (video / name).write_bytes(b"x")
        text = self.text()
        self.assertIn("- host: none", text)
        self.assertIn(f"- friend: 2 pieces, {tod(T0 - 20000)} to {tod(T0)}", text)
        self.assertRegex(text, rf"{tod(T0 - 10000)} friend +\| video {T0 - 9000}-10000\.mp4 begins")

    def test_a_lab_runs_folder(self):
        run = self.root / "run"
        for copy in ("a", "b"):
            (run / f"{copy}-NVCoop-recent").mkdir(parents=True)
            (run / f"{copy}-NVCoop-recent" / f"rows-{T0}.jsonl").write_text(
                npc(T0) + npc(T0 + 9000, dead=int(copy == "b")) + npc(T0 + 15000, hp=99), encoding="utf-8")
            (run / f"{copy}-NVCoop.log").write_text(
                line(T0, "INFO ", f"Clock: this log starts at {T0} ms UTC, local time is {LOCAL} ms ahead") +
                line(T0 + 5, "WARN ", f"from {copy}"), encoding="utf-8")
        text = self.text("--run", str(run))
        self.assertIn("host   | WARN  from a", text)
        self.assertIn("friend | WARN  from b", text)
        self.assertIn("for 6 s: Doc (00104C80) dead in the friend's game only", text)

    def test_whole_logs_over_midnight_with_the_clock_from_the_log(self):
        start = T0 - T0 % timeline.DAY - LOCAL + timeline.DAY - 60000   # a minute before local midnight
        for pc, shift in (("host", 0), ("friend", 52800)):
            folder = self.root / pc
            folder.mkdir()
            text = line(start + shift, "INFO ", f"Clock: this log starts at {start + shift} ms UTC, local time is {LOCAL} ms ahead")
            if shift:
                text += line(start + shift + 1000, "INFO ", "Clock: the host's is -52.800 s from ours (measured over a 9 ms round trip)")
            text += line(start + shift + 120000, "WARN ", f"after midnight, {pc}")
            (folder / "NVCoop.log").write_text(text, encoding="utf-8")
        text = self.text("--all")
        body = text[text.index("TIMELINE"):]
        self.assertIn("00:01:00.000 host   | WARN  after midnight, host", body)
        self.assertIn("00:01:00.000 friend | WARN  after midnight, friend", body)


if __name__ == "__main__":
    unittest.main()
