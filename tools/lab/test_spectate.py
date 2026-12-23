"""Unit tests for the spectate window's lookups and layout. No game or window needed.

    python -I test_spectate.py
"""

import io
import json
import sys
import tempfile
import types
import unittest
from unittest import mock
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader
from pathlib import Path, PureWindowsPath

loader = SourceFileLoader("spectate", str(Path(__file__).resolve().with_name("spectate.pyw")))
spectate = module_from_spec(spec_from_loader("spectate", loader))
loader.exec_module(spectate)
sys.path.insert(0, str(Path(__file__).resolve().parent))
import spectate_remote  # noqa: E402

ROOT = PureWindowsPath("D:/nvcoop-test")


class Spectate(unittest.TestCase):
    def test_only_test_copies(self):
        self.assertEqual(spectate.copy_of(r"D:\nvcoop-test\game-a\FalloutNV.exe", ROOT), (1, "a"))
        self.assertEqual(spectate.copy_of(r"d:\NVCoop-test\pair4\game-b\falloutnv.exe", ROOT), (4, "b"))
        for other in (r"C:\Program Files (x86)\Steam\steamapps\common\Fallout New Vegas\FalloutNV.exe",
                      r"D:\nvcoop-test2\game-a\FalloutNV.exe", r"D:\nvcoop-test\pair2\game-a\other.exe", ""):
            self.assertIsNone(spectate.copy_of(other, ROOT))

    def test_name_is_the_newest_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.assertEqual(spectate.test_name(root, 2), "")
            for name in ("20260101-120000-idle-1", "20260102-090000-farahead-3", "notes"):
                (root / "pair2" / "runs" / name).mkdir(parents=True)
            self.assertEqual(spectate.test_name(root, 2), "farahead")
            (root / "pair2" / "runs" / "20260102-090000-farahead-3-again1").mkdir()
            self.assertEqual(spectate.test_name(root, 2), "farahead")

    def test_grid_fits_and_keeps_pairs_together(self):
        for pairs in ([1], [2, 4], [1, 2, 3], [1, 2, 3, 4]):
            for width, height in ((1600, 720), (700, 900), (480, 200)):
                tiles = spectate.grid(pairs, width, height)
                self.assertEqual(len(tiles), 2 * len(pairs))
                for (pair, copy), (x, y, w, h) in tiles.items():
                    self.assertTrue(x >= 0 and y >= spectate.LABEL and x + w <= width and y + h <= height)
                    if copy == "a":
                        self.assertEqual(tiles[pair, "b"], (x + w + spectate.GAP, y, w, h))

    def test_fit_keeps_the_shape(self):
        self.assertEqual(spectate.fit((10, 20, 400, 400), 640, 320), (10, 120, 400, 200))

    def test_viewer_reads_what_the_other_pc_sends(self):
        def state(games, note=""):
            return spectate_remote.message(b"J", json.dumps({"games": games, "note": note}).encode())

        def read(*messages):
            decoder = types.SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO())
            sender = types.SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO(b"".join(messages)), poll=lambda: 0)
            with mock.patch.object(spectate.threading, "Thread"):
                remote = spectate.Remote("Other", ["x"])
                with mock.patch.object(spectate.subprocess, "Popen", side_effect=[sender, decoder]):
                    remote.frame = b"old"
                    self.assertRaises(spectate.struct.error, remote.connect)   # how it notices the end
            return remote, decoder.stdin.getvalue()

        remote, video = read(state({"1a": "idle", "2b": "locks"}), spectate_remote.message(b"V", b"abc"),
                             spectate_remote.message(b"V", b"de"))
        self.assertEqual((remote.games, remote.note, video), ({(1, "a"): "idle", (2, "b"): "locks"}, "", b"abcde"))
        self.assertEqual(remote.frame, b"old")
        remote, _ = read(state({"1a": "idle"}, "locked"))
        self.assertEqual((remote.note, remote.frame), ("locked", None))   # no frozen picture under a note
        remote, _ = read(state({}))
        self.assertEqual((remote.note, remote.frame), ("no test games are running", None))

    def test_session_on_the_console(self):
        head = " SESSIONNAME   USERNAME   ID  STATE\n"
        for line, there in ((" console       me   2  Active", True), (">console       me   2  Active", True),
                            (">rdp-tcp#3     me   2  Active", False), ("               me   2  Disc", False)):
            with mock.patch.object(spectate_remote.subprocess, "run",
                                   return_value=types.SimpleNamespace(stdout=head + line + "\n")):
                self.assertEqual(spectate_remote.on_console(), there)


if __name__ == "__main__":
    unittest.main()
