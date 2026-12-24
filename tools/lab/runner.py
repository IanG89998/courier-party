"""Co-op test runner: two test copies of the game on one PC, compared.

Starts copy A (host) and copy B (friend) made by setup_copies.py, waits until each has moved its saves to its own
test folder, loads the start save in both, waits until B has joined A, runs a scenario, reads the same state from
both games over their lab channels, compares it, and closes only the processes it started. A crash, a hang or a
failed join is a failure. After every run the real My Games\\FalloutNV and AppData\\Local\\FalloutNV are compared
with a backup; any change there is a failure too.

    python -I runner.py --root <test folder> --backup <backup folder> [--scenario idle] [--runs 5]

Exit code 0 when every run passed.
"""

import argparse
import atexit
import collections
import contextlib
import ctypes
import functools
import hashlib
import json
import math
import os
import random
import re
import shutil
import subprocess
import sys
import threading
import time
from ctypes import wintypes
from pathlib import Path

EARLY_DOCUMENTS = b"for the game from the start"   # in lab builds that use the test Documents from plugin load
SAVE_NAME = "nvtest-start"
LAG_SECONDS = 3.0   # a difference counts only if it lasts this long
POS_TOLERANCE = 200.0   # game units
BODY_HEIGHT_TOLERANCE = 1000.0   # game units: bodies dead in both games (differences())
HEALTH_TOLERANCE = 5.0
DUMP_WAIT = 60.0   # seconds a crashed copy gets to finish its crash dump before it is stopped
DUMP_DONE = r"Crash dump written|Couldn't (write|make) the crash dump"

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
PROCESS_TERMINATE = 0x0001
THREAD_TERMINATE = 0x0001   # what CancelSynchronousIo wants
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
SYNCHRONIZE = 0x00100000


class Failure(Exception):
    pass


# ---------------------------------------------------------------- processes


def process_image(pid):
    h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return None
    try:
        buf = ctypes.create_unicode_buffer(1024)
        size = wintypes.DWORD(len(buf))
        if kernel32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
            return buf.value
        return None
    finally:
        kernel32.CloseHandle(h)


def ini_value(path, key):
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith(key + "="):
            return line.split("=", 1)[1].strip()
    raise SystemExit(f"{key} missing from {path}")


def pair_root(root, pair):
    """Pair 1 is the root itself; pair N (make_pair.py) is root/pairN."""
    return root if pair == 1 else root / f"pair{pair}"


def lock_pair(root):
    """One runner per pair: a lock file holding the runner's process ID. A lock left by a runner that has exited
    is taken over."""
    lock = root / "pair.lock"
    while True:
        try:
            fd = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            try:
                owner = int(lock.read_text().strip() or 0)
            except (OSError, ValueError):
                owner = 0
            if owner and owner != os.getpid() and alive(owner):
                sys.exit(f"{root} is in use by runner process {owner} ({lock}); pick another --pair")
            lock.unlink(missing_ok=True)
            continue
        os.write(fd, str(os.getpid()).encode())
        os.close(fd)
        atexit.register(lambda: lock.unlink(missing_ok=True))
        return


NO_WINDOW = subprocess.CREATE_NO_WINDOW   # a console program started without it can open a window and take the focus
PHYSICS_GUARD = False   # --physics-guard: the host's game keeps back what Havok frees, to see who still writes to it
FREED_AGAIN = re.compile(r"Havok: (freed memory was written to|a block is freed twice|a block with a wrong size|a freed block isn't as just filled)|Sweep: (the lists of|\"remove|\"update)")
TAKE_SCREEN = False   # --take-the-screen: only when the person at the PC has said yes


def game_pids_in(folder):
    """FalloutNV.exe processes whose executable is inside this folder."""
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq FalloutNV.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, creationflags=NO_WINDOW).stdout
    pids = []
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[1].isdigit():
            image = process_image(int(parts[1]))
            if image and Path(image).resolve().parent == folder.resolve():
                pids.append(int(parts[1]))
    return pids


def alive(pid):
    h = kernel32.OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return False
    try:
        return kernel32.WaitForSingleObject(h, 0) == 0x102   # WAIT_TIMEOUT
    finally:
        kernel32.CloseHandle(h)


def terminate(pid):
    h = kernel32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if h:
        kernel32.TerminateProcess(h, 1)
        kernel32.CloseHandle(h)


# ---------------------------------------------------------------- graphics settings

# --graphics low: a small, plain picture, to save graphics memory (it saves no processor time). Only settings that change
# the picture: nothing here decides which land, objects or characters are loaded, shown or run. HDR stays on: without it
# the sky is black. The default leaves each copy's own settings alone.
LOW_GRAPHICS = {
    "iSize W": 640, "iSize H": 360, "iMultiSample": 0, "iWaterMultisamples": 0, "bTransparencyMultisampling": 0,
    "iMaxAnisotropy": 1, "iTexMipMapSkip": 1, "bDrawShadows": 0, "iShadowFilter": 0, "iShadowMapResolution": 256,
    "iActorShadowCountInt": 2, "iActorShadowCountExt": 2, "bUseWaterRefractions": 0, "bUseWaterReflections": 0,
    "bUseWaterReflectionBlur": 0, "bUseWaterDisplacements": 0, "iWaterReflectWidth": 256,
    "iWaterReflectHeight": 256, "iWaterBlurAmount": 0, "bForceHighDetailReflections": 0, "bDoDepthOfField": 0,
    "iRadialBlurLevel": 0}
KEPT = ".before-lab"   # the copy of a FalloutPrefs.ini that is there only while a run has changed it


def prefs_files(root):
    return [root / f"docs-{c}" / "My Games" / "FalloutNV" / "FalloutPrefs.ini" for c in "ab"]


def prefs_values(data, keys):
    found = {}
    for key in keys:
        m = re.findall(rb"(?m)^" + re.escape(key.encode()) + rb"=([^\r\n]*)", data)
        if len(m) != 1:
            raise SystemExit(f"FalloutPrefs.ini has {key} {len(m)} times, not once")
        found[key] = m[0]
    return found


def with_values(data, values):
    for key, value in values.items():
        value = value if isinstance(value, bytes) else str(value).encode()
        data = re.sub(rb"(?m)^" + re.escape(key.encode()) + rb"=[^\r\n]*", lambda m: key.encode() + b"=" + value, data)
    return data


def put_graphics_back(root):
    """The settings as they were before a run changed them. Only those keys: the game counts its screenshots in the
    same file. Also mends what a runner that was killed left behind."""
    for prefs in prefs_files(root):
        kept = prefs.with_name(prefs.name + KEPT)
        if not kept.exists():
            continue
        before = kept.read_bytes()
        old = prefs_values(before, LOW_GRAPHICS)
        try:
            data = with_values(prefs.read_bytes(), old)
            prefs_values(data, old)
        except (OSError, SystemExit):
            data = before   # the file itself was lost or cut short
        prefs.write_bytes(data)
        if prefs_values(prefs.read_bytes(), old) != old:
            raise SystemExit(f"{prefs} could not be put back; its copy is {kept}")
        kept.unlink()


def low_graphics(root):
    """Both copies draw with LOW_GRAPHICS until put_graphics_back. The pair must be locked and no game running from it."""
    put_graphics_back(root)
    atexit.register(put_graphics_back, root)
    for prefs in prefs_files(root):
        data = prefs.read_bytes()
        prefs_values(data, LOW_GRAPHICS)
        kept = prefs.with_name(prefs.name + KEPT)
        part = kept.with_name(kept.name + ".part")
        part.write_bytes(data)
        os.replace(part, kept)   # there whole or not at all
        prefs.write_bytes(with_values(data, LOW_GRAPHICS))


# ---------------------------------------------------------------- lab channel


LAB_PATIENCE = 90.0   # the mod itself answers "timeout" after 30 s, unless the whole game stands still


class Lab:
    def __init__(self, pipe):
        self.silent = False   # not even the mod's own thread answers: nothing more is asked
        self.path = r"\\.\pipe" + "\\" + pipe
        self.f = None
        self.lock = threading.RLock()   # the breaker moves the host while another thread waits for the friend

    def connect(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            try:
                self.f = open(self.path, "r+b", buffering=0)
                self.silent = False
                return
            except OSError:
                time.sleep(0.5)
        raise Failure(f"lab channel {self.path} never opened")

    def ask(self, line):
        if not self.f:
            raise Failure("lab channel not connected")
        with self.lock:
            return self.asked(line)

    def give_up(self, thread):
        """Ends the read or write that this thread is stuck in; without it the run would wait for ever."""
        self.silent = True
        h = kernel32.OpenThread(THREAD_TERMINATE, False, thread)
        if h:
            kernel32.CancelSynchronousIo(h)
            kernel32.CloseHandle(h)

    def asked(self, line):
        if self.silent:
            return "timeout: the whole game stands still"
        limit = threading.Timer(LAB_PATIENCE, self.give_up, (threading.get_ident(),))
        limit.daemon = True
        limit.start()
        try:
            self.f.write((line + "\n").encode("utf-8"))
            data = b""
            while not data.endswith(b"\n"):
                chunk = self.f.read(65536)
                if not chunk:
                    raise Failure(f"lab channel closed while asking {line!r}")
                data += chunk
        except OSError as e:
            if self.silent:
                return "timeout: the whole game stands still"
            raise Failure(f"lab channel error asking {line!r}: {e}")
        finally:
            limit.cancel()
        return data.decode("utf-8", "replace").strip()

    def close(self):
        if self.f:
            try:
                self.f.close()
            except OSError:
                pass
            self.f = None


# ---------------------------------------------------------------- one game copy


class Copy:
    def __init__(self, root, name, role):
        self.name = name
        self.role = role
        self.folder = root / f"game-{name}"
        self.log = self.folder / "NVCoop.log"
        self.marks = self.folder / "NVCoop-marks"
        self.recent = self.folder / "NVCoop-recent"
        self.lab = Lab(ini_value(self.folder / "Data" / "NVSE" / "Plugins" / "NVCoop.ini", "LabPipe"))
        self.pid = None
        self.saves = root / f"docs-{name}" / "My Games" / "FalloutNV"
        self.count_cost = False
        self.cost = None
        self.task_watch = False
        self.child_fix = "on"
        self.water_watch, self.water_lock = False, True
        self.tasks = []   # the task numbers of each game process that was stopped
        self.gone = False   # the scenario itself ended this game, or crashed it on purpose
        self.dead_stop = ""   # it had stopped answering when the scenario closed it
        self.dumps = None   # the run's folder, for a dump of a frozen game

    def start(self, keep_logs=False):
        self.gone = False
        for _ in range(120):   # the last run's game can take a while to exit; never stopped from here
            if not game_pids_in(self.folder):
                break
            time.sleep(0.5)
        if game_pids_in(self.folder):
            raise Failure(f"copy {self.name}: a game is already running from {self.folder}")
        dll = self.folder / "Data" / "NVSE" / "Plugins" / "NVCoop.dll"
        if EARLY_DOCUMENTS not in dll.read_bytes():
            # an older lab build uses the real Documents for its first seconds; never start one
            raise SystemExit(f"{dll} moves Documents only after start-up: rebuild it on the current main")
        if not TAKE_SCREEN and ini_value(dll.with_name("NVCoop.ini"), "TestWindow") != "1":
            raise SystemExit(f"copy {self.name} has no TestWindow=1: it would take the screen, the focus and the mouse. "
                             "Only with --take-the-screen, when the person at the PC has said yes")
        for stale in [] if keep_logs else self.folder.glob("NVCoop*.log"):
            stale.unlink()
        subprocess.Popen([str(self.folder / "nvse_loader.exe")], cwd=self.folder, creationflags=NO_WINDOW)
        end = time.time() + 90
        while time.time() < end and not self.pid:
            pids = game_pids_in(self.folder)
            if pids:
                self.pid = pids[0]
            else:
                time.sleep(0.5)
        if not self.pid:
            raise Failure(f"copy {self.name}: FalloutNV.exe never started")

    def log_text(self):
        try:
            return self.log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def check_alive(self):
        text = self.log_text()
        if "ERROR CRASH:" in text:
            m = re.search(r"ERROR CRASH: (.*)", text)
            raise Failure(f"copy {self.name} ({self.role}) crashed: {m.group(1) if m else ''}")
        if "the game's list DIFFERS from the script's" in text:   # the mod counts them in a loop of NVSE's
            raise Failure(f"copy {self.name} ({self.role}): a script's loop didn't find all plugins: a hook breaks NVSE's loops")
        if self.pid and not alive(self.pid):
            raise Failure(f"copy {self.name} ({self.role}) closed by itself")

    def wait_log(self, pattern, timeout, what):
        end = time.time() + timeout
        while time.time() < end:
            if re.search(pattern, self.log_text()):
                return
            self.check_alive()
            time.sleep(0.5)
        raise Failure(f"copy {self.name}: timed out waiting for {what}")

    def wait_status(self, pattern, timeout, what):
        end = time.time() + timeout
        last = ""
        while time.time() < end:
            self.check_alive()
            last = self.lab.ask("status")
            if re.search(pattern, last):
                return last
            time.sleep(1)
        raise Failure(f"copy {self.name}: timed out waiting for {what} (last status: {last}); {hang_dump(self)}")

    def safe_to_load(self):
        """Saves must go to the test folder before anything loads or saves."""
        self.wait_log(r"Test documents: saves now go to .*docs-" + self.name, 120, "the test save folder")
        m = re.search(r"Test documents: saves now go to (.*?) \(was", self.log_text())
        if not m or Path(m.group(1)).resolve() != self.saves.resolve():
            raise Failure(f"copy {self.name}: saves went to {m.group(1) if m else '?'}, not {self.saves}")
        if self.task_watch:   # after a rejoin too: it is a new game process
            print("task watch:", self.name, self.lab.ask("taskwatch on"), self.lab.ask(f"childfix {self.child_fix}"),
                  flush=True)
        if self.water_watch:
            print(self.name, self.lab.ask("waterwatch on"), flush=True)
        if not self.water_lock:
            print(self.name, self.lab.ask("waterlock off"), flush=True)

    def frame_cost(self):
        return {line: self.lab.ask(line) for line in ("framecost", "raywaits", "raylock")}

    def task_numbers(self):
        """The task watch's and the fix's numbers, of the game running now and of any stopped before it"""
        if self.lab.f:
            return self.tasks + [self.lab.ask("taskwatch") + " | " + self.lab.ask("childfix")]
        return list(self.tasks)

    def leave(self):
        """The scenario closes this game: first see whether it still ran, for a frozen one closes just as quietly."""
        if self.pid and self.lab.f and alive(self.pid) and "ERROR CRASH:" not in self.log_text():
            if problem := no_life(self, seconds=2):
                self.dead_stop = self.dead_stop or f"when the scenario closed it: {problem}"
        self.stop()
        self.gone = True

    def stop(self):
        if self.water_watch and self.lab.f:
            try:
                print("water:", self.name, self.lab.ask("water"), flush=True)
            except (Failure, OSError):
                pass   # its game is gone
        if self.task_watch and self.lab.f:   # a rejoin and the end of far close a game before the run ends
            try:
                self.tasks = self.task_numbers()
            except Failure:
                pass   # the game is gone; the run says so itself
        if self.count_cost and self.lab.f and not self.cost:   # far closes the friend's game before it ends
            try:
                self.cost = self.frame_cost()
            except Failure:
                pass   # the game is gone; the run says so itself
        self.lab.close()
        if self.pid and alive(self.pid) and "ERROR CRASH:" in self.log_text():
            # the mod writes its crash dump after logging the crash; stopping the game first leaves it empty
            end = time.time() + DUMP_WAIT
            while time.time() < end and alive(self.pid) and not re.search(DUMP_DONE, self.log_text()):
                time.sleep(0.5)
        if self.pid and alive(self.pid):
            terminate(self.pid)   # only the process this run started, by its ID
            for _ in range(120):
                if not alive(self.pid):
                    break
                time.sleep(0.25)


# ---------------------------------------------------------------- does a game still run?


ANSWER_TRIES = 3      # times 30 s without an answer from a game
WORLD_WAIT = 60.0     # a loading screen may take this long before the world is drawn again
NEW_FRAMES = 10       # frames of the world in the seconds looked at; the slowest runs draw several times as many


def frames_drawn(copy):
    """Frames of the world so far (menus and loading screens don't count); None if the build can't say, -1 without an
    answer."""
    said = copy.lab.ask("framecost")
    m = re.match(r"frames=(\d+)", said)
    return int(m[1]) if m else -1 if said.startswith("timeout:") else None


def no_life(copy, seconds=4.0, wait=WORLD_WAIT):
    """What is wrong with a game that should be running, or "". It must answer (the mod answers from the game's own
    frame loop, never while that stands still) and draw new frames of the world for some seconds. With a menu open or
    no world loaded nothing of the world is drawn: there the answers count."""
    for n in range(ANSWER_TRIES):
        copy.check_alive()
        if not copy.lab.ask("status").startswith("timeout:"):
            break
    else:
        return f"no answer for {ANSWER_TRIES * 30} s; {hang_dump(copy)}"
    if not copy.count_cost:   # --frame-cost is counting already
        copy.lab.ask("framecost reset")
    end = time.time() + wait
    while True:
        first, until = frames_drawn(copy), time.time() + seconds
        while time.time() < until:
            copy.check_alive()
            time.sleep(0.5)
            state = copy.lab.ask("status")
            if state.startswith("timeout:"):
                return f"it answered and then stopped; {hang_dump(copy)}"
        last = frames_drawn(copy)
        if -1 in (first, last):
            return f"it answered and then stopped; {hang_dump(copy)}"
        if first is None or last is None or last - first >= NEW_FRAMES:
            return ""
        idle = "world not loaded" in state or "(a menu is open)" in state
        if idle and not copy.lab.ask("eval MenuMode 1007").startswith("1"):   # 1007: the loading screen
            return ""
        if time.time() > end:
            return f"it answers but drew {last - first} frames of the world in {seconds:.0f} s ({state[:80]}); {hang_dump(copy)}"


def hang_dump(copy):
    """A full dump of a frozen game, by its process ID (hangdump.ps1), into the run's folder."""
    tool = Path(__file__).resolve().parent.parent / "hangdump.ps1"
    if not tool.exists():
        return "no dump: hangdump.ps1 isn't beside the runner's folder"
    try:
        got = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(tool), str(copy.dumps),
                              "-Id", str(copy.pid)], capture_output=True, text=True, timeout=120, creationflags=NO_WINDOW)
        return "dump " + (got.stdout.strip() or got.stderr.strip())[-120:]
    except (OSError, subprocess.TimeoutExpired) as e:
        return f"no dump: {e}"


def check_still_running(copies):
    """The end of every scenario. A game that has stopped for good looks like one with nothing to report: four runs of
    `far` passed with a frozen host (2026-12-22). Games the scenario ended itself were looked at as it closed them."""
    problems = []
    for c in copies:
        problem = c.dead_stop or ("" if c.gone or not c.pid else no_life(c))
        if problem:
            problems.append(f"copy {c.name} ({c.role}) froze: {problem}")
    if problems:
        raise Failure("; ".join(problems))


# ---------------------------------------------------------------- state and comparison


def parse_items(reply):
    items = {}
    if reply in ("none", "empty") or not reply:
        return items
    for part in reply.split(" ; "):
        words = part.split(" ", 2)
        if len(words) < 2:
            continue
        kind, key = words[0], words[1]
        fields = {}
        rest = words[2] if len(words) > 2 else ""
        for m in re.finditer(r'(\w+)=("([^"]*)"|\S*)', rest):
            fields[m.group(1)] = m.group(3) if m.group(3) is not None else m.group(2)
        items[f"{kind} {key}"] = fields
    return items


def read_state(copy, quests):
    state = {}
    state.update(parse_items(copy.lab.ask("labstate npcs")))
    rep = copy.lab.ask("labstate rep")
    m = re.match(r"karma (-?\d+)", rep)
    if m:
        state["karma"] = {"value": m.group(1)}
    state.update(parse_items(rep.split(" ; ", 1)[1] if " ; " in rep else ""))
    if quests:
        state.update(parse_items(copy.lab.ask("labstate quests " + " ".join(quests))))
    return state


def in_view(h, me):
    """Whether the host's NPC h is well inside the view of the friend whose own row is me."""
    if h.get("space") != me.get("space"):
        return False
    hp = [float(v) for v in h["pos"].split(",")]
    mp = [float(v) for v in me["pos"].split(",")]
    return math.hypot(hp[0] - mp[0], hp[1] - mp[1]) <= float(me["reach"]) - POS_TOLERANCE


def differences(host, friend):
    """What differs between the two games for things both can see."""
    out = {}
    me = next((v for k, v in friend.items() if k.startswith("me ")), None)
    for key, h in host.items():
        f = friend.get(key)
        if f is None or key.startswith("me "):
            continue   # not near the friend: nothing to compare
        if key.startswith("npc "):
            # an NPC the host runs out of the friend's view isn't in the friend's game, whatever the friend has under
            # its id (its own roll, switched off or back on, or a parked copy): nothing to compare
            if me and not in_view(h, me):
                continue
            if f.get("there") == "0":
                # the friend's copy of it is parked: wrong unless the host's NPC is dead (no copy is made of a dead
                # NPC, npcs.cpp)
                if h.get("dead") == "0":
                    out[f"{key} there"] = ("1", "0")
                continue
            # dead and marked destroyed in both games: a placeholder, such as a levelled list's "nothing spawned"
            # entry, or a body a script got rid of. Both games agree nothing is there; only where the invisible body
            # lies can differ. The game's flag, not form ids, so other mods' placeholders count too
            if all(x.get("dead") == "1" and x.get("destroyed") == "1" for x in (h, f)):
                continue
            # NPCs further from the friend than the mod copies them aren't kept in step (by design)
            if f.get("shown") == "0":
                continue
            # base ids aren't compared: a levelled NPC's base is a temporary form (FF...) made in each game
            for field in ("name", "factions", "dead"):
                if h.get(field) != f.get(field):
                    out[f"{key} {field}"] = (h.get(field), f.get(field))
            if h.get("space") == f.get("space"):
                hp = [float(v) for v in h["pos"].split(",")]
                fp = [float(v) for v in f["pos"].split(",")]
                # where a body comes to rest isn't kept in step yet (ragdolls: upstream PR #10, not taken), so a body
                # counts only when it lies far above or below the other game's: through the ground
                bodies = h.get("dead") == "1" and f.get("dead") == "1"
                apart = abs(hp[2] - fp[2]) > BODY_HEIGHT_TOLERANCE if bodies else \
                    max(abs(a - b) for a, b in zip(hp, fp)) > POS_TOLERANCE
                if apart:
                    out[f"{key} pos"] = (h["pos"], f["pos"])
            if h.get("dead") == "0" and abs(float(h["health"]) - float(f["health"])) > HEALTH_TOLERANCE:
                out[f"{key} health"] = (h["health"], f["health"])
        else:
            if h != f:
                out[key] = (h, f)
    return out


class Watch:
    """Differences that last longer than LAG_SECONDS."""

    def __init__(self, trace=None):
        self.trace = trace
        self.since = {}
        self.lasting = {}
        self.compared = set()
        self.heights = {}   # host's NPCs: [first z seen, lowest z seen]
        self.fall_deaths = {}   # host's NPCs whose health went far below zero: [name, health]
        self.lows = {}      # host's NPCs: the sample with the lowest z, the one before it and the host's own row
        self.last_seen = {}

    def add(self, diffs, keys, now):
        self.compared |= keys
        for k in list(self.since):
            if k not in diffs:
                del self.since[k]
        for k, v in diffs.items():
            self.since.setdefault(k, now)
            if now - self.since[k] >= LAG_SECONDS:
                self.lasting[k] = v


# ---------------------------------------------------------------- real folders


def tree_hashes(folder):
    out = {}
    for dirpath, _, files in os.walk(folder):
        for f in files:
            p = Path(dirpath) / f
            out[str(p.relative_to(folder))] = hashlib.sha256(p.read_bytes()).hexdigest()
    return out


def real_folders():
    docs = Path(os.path.expandvars(r"%USERPROFILE%"))
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                        r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as k:
        docs = Path(os.path.expandvars(winreg.QueryValueEx(k, "Personal")[0]))
    return {
        "MyGames-FalloutNV": docs / "My Games" / "FalloutNV",
        "LocalAppData-FalloutNV": Path(os.environ["LOCALAPPDATA"]) / "FalloutNV",
    }


def check_real_folders(backup):
    changed = []
    for name, real in real_folders().items():
        a, b = tree_hashes(real), tree_hashes(backup / name)
        for k in sorted(set(a) | set(b)):
            if a.get(k) != b.get(k):
                changed.append(f"{name}\\{k}")
    return changed


def real_snapshot():
    """Every file in the real folders with its time and size, so that a rewrite with the same content counts too."""
    out = {}
    for name, real in real_folders().items():
        for dirpath, _, files in os.walk(real):
            for f in files:
                st = (Path(dirpath) / f).stat()
                out[f"{name}\\{(Path(dirpath) / f).relative_to(real)}"] = (st.st_mtime_ns, st.st_size)
    return out


def real_changes(args):
    """Changed contents against the backup, plus any file written, added or removed since the runner started."""
    changed = check_real_folders(args.backup)
    now = real_snapshot()
    for k in sorted(set(now) | set(args.snapshot)):
        if now.get(k) != args.snapshot.get(k) and k not in changed:
            changed.append(k + " (written)" if k in now and k in args.snapshot else k)
    return changed


# ---------------------------------------------------------------- scenarios


def scenario_idle(host, friend, args, watch):
    """Both stand at the start save; compare for a while."""
    sample(host, friend, args, watch, args.seconds)


def scenario_mismatch(host, friend, args, watch):
    """A deliberate difference the runner must catch: the friend's copy of an NPC gets a faction the host's doesn't."""
    sample(host, friend, args, watch, 4)
    state, hosts = parse_items(friend.lab.ask("labstate npcs")), parse_items(host.lab.ask("labstate npcs"))
    me = next(v for k, v in state.items() if k.startswith("me "))
    # one that is compared: the nearest that is alive, shown and in the friend's view (compare() leaves the others out)
    near = [(math.dist(*([float(x) for x in w["pos"].split(",")] for w in (hosts[k], me))), v) for k, v in state.items()
            if k.startswith("npc ") and k in hosts and v.get("dead") == "0" and v.get("shown") != "0" and v.get("there") != "0"
            and in_view(hosts[k], me)]
    if not near:
        raise Failure("mismatch scenario: no shared NPC near the friend")
    npc = min(near, key=lambda n: n[0])[1]
    friend.lab.ask(f"on {npc['local']} addtofaction 0001B2A4 0")   # PlayerFaction: test copies only
    sample(host, friend, args, watch, args.seconds)


# outdoor spots in WastelandNV (cell x, y), far from each other, and interiors to step into and out of
FAR_SPOTS = [(-18, 3), (10, -10), (4, -26), (0, 0), (-6, -14)]
INTERIORS = ["GSDocMitchellHouse", "GSProspectorSaloonInterior", "qasmoke"]


def far_npcs_moving(host, friend, seconds=15):
    """Of the host's NPCs the friend can see while the host is far away, how many moved or changed animation
    in the host's game over a few seconds: the host runs them, so they should not stand frozen."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    refs = [k for k, v in f.items() if k.startswith("npc ") and not k.startswith("npc FF") and v.get("shown") == "1" and v.get("dead") == "0"]
    before = parse_items(host.lab.ask("labstate npcs"))
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    after = parse_items(host.lab.ask("labstate npcs"))
    seen = moved = 0
    for k in refs:
        if k not in before or k not in after:
            continue
        seen += 1
        p0 = [float(n) for n in before[k].get("pos", "0,0,0").split(",")]
        p1 = [float(n) for n in after[k].get("pos", "0,0,0").split(",")]
        if max(abs(a - b) for a, b in zip(p0, p1)) > 16 or before[k].get("anim") != after[k].get("anim"):
            moved += 1
    return f"{moved} of {seen}"


def check_put_backs(host, args):
    """Nobody is put back in the far area over and over: the game moved one to the host every frame (2026-12-22)."""
    times = collections.Counter(re.findall(r"\(([0-9A-F]{8})\) next to us when we arrived; put it back", host.log_text()))
    args.extra["put_back"] = dict(times.most_common(3))
    if times and max(times.values()) > 25:   # 5 in a row are allowed, after each of a few journeys
        raise Failure(f"put back in the far area again and again: {args.extra['put_back']}")


def scenario_far(host, friend, args, watch):
    """The friend stands far away outdoors with far areas on; the host goes in and out of buildings and fast
    travels, then the friend leaves while far cells are attached. Catches the far-area crashes."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")   # the spots have enemies: a death means a game over and a reload, a different test
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farland {args.far_land}"), flush=True)
    print("friend travels:", friend.lab.ask("cow WastelandNV 22 22"), flush=True)
    sample(host, friend, args, watch, 20)
    args.extra["far_npcs_moving"] = [far_npcs_moving(host, friend)]
    end = time.time() + args.seconds
    step = 0
    while time.time() < end:
        if step % 2 == 0:
            x, y = FAR_SPOTS[(step // 2) % len(FAR_SPOTS)]
            print(f"host to {x}, {y}:", host.lab.ask(f"cow WastelandNV {x} {y}"), flush=True)
        else:
            inside = INTERIORS[(step // 2) % len(INTERIORS)]
            print(f"host into {inside}:", host.lab.ask(f"coc {inside}"), flush=True)
        step += 1
        sample(host, friend, args, watch, 12)
    args.extra["far_npcs_moving"].append(far_npcs_moving(host, friend))
    # where the host is when the friend leaves, by run: far away outdoors, indoors, or right next to the friend
    # (the friend's far cells become the host's own grid cells)
    ending = ("outdoors far", "indoors", "next to the friend")[(args.run_number - 1) % 3]
    print("friend leaves with the host", ending, flush=True)
    host.lab.ask(f"cow WastelandNV {FAR_SPOTS[0][0]} {FAR_SPOTS[0][1]}")
    sample(host, friend, args, watch, 15)
    if ending == "indoors":
        host.lab.ask(f"coc {INTERIORS[0]}")
        sample(host, friend, args, watch, 10)
    elif ending == "next to the friend":
        host.lab.ask("cow WastelandNV 21 21")
        sample(host, friend, args, watch, 4)
    # the friend leaves while the host has far cells attached around them
    friend.leave()
    end = time.time() + 20
    while time.time() < end:
        host.check_alive()
        time.sleep(0.5)
    watch.compared.add("far")   # this scenario passes on no crash; the comparison above still counts
    check_put_backs(host, args)
    land = args.extra["far_land"] = far_land(host.log_text())
    fell = args.extra["fell_through"] = fell_through(watch)
    if fell:
        args.extra["fell_where"] = fell_where(watch)
    if fell:
        raise Failure(f"{len(fell)} NPCs fell through the ground in the host's game: {fell}")
    if args.far_land == "on" and land["not_ready_after_loading"]:
        raise Failure(f"far cells' land not ready after loading it: {land}")


def scenario_arrivebeside(host, friend, args, watch):
    """The host travels to a friend who has been far away for a while: the friend's far cells become the host's own.
    Three times; after each the host's game must still answer. A freeze prints who holds a cell (cell_lock.cpp)."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"celllock {args.cell_lock}"), flush=True)
    print("friend travels:", friend.lab.ask("cow WastelandNV 22 22"), flush=True)
    wait_quiet(host, friend, 15)
    arrivals = args.extra["arrivals"] = []
    watch.compared.add("arrivebeside")   # it passes on the host still answering
    for visit in range(3):
        for where, seconds in (("cow WastelandNV -18 3", 12), (f"coc {INTERIORS[0]}", 10),
                               ("cow WastelandNV -18 3", 12), ("cow WastelandNV 21 21", 12)):
            print(f"host: {where}:", host.lab.ask(where), flush=True)
            wait_quiet(host, friend, seconds)
        if "self 0" not in parse_items(host.lab.ask("labstate self")):
            time.sleep(20)   # its log and its marks say where it stands
            raise Failure(f"the host's game stands still beside the friend (arrival {visit + 1})")
        arrivals.append(host.lab.ask("celllock"))
        print(f"  arrival {visit + 1}: {arrivals[-1]}", flush=True)
        if " odd=0 " not in arrivals[-1]:
            raise Failure(f"cells left locked in the host's game (arrival {visit + 1}): {arrivals[-1]}")


TORN = 400   # game units between the highest and the lowest limb of one body
FELL_TO = -2000   # lower than any land near the friend


def scenario_farbody(host, friend, args, watch):
    """Do the dead and the living near a far friend stay on the ground? The host kills three NPCs near the friend, then
    travels, goes indoors and comes out, as in `arrivebeside`. Each second: how high each one is, and where its limbs are
    (lab line pairs). A body with limbs far apart was torn. Nobody may be put back either: nobody should have been moved."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"areawarp {args.area_warp}"), flush=True)
    host.lab.ask("cow WastelandNV -18 3")
    print("friend travels:", friend.lab.ask("cow WastelandNV 22 22"), flush=True)
    wait_quiet(host, friend, 15)
    me = next(v for k, v in parse_items(friend.lab.ask("labstate npcs")).items() if k.startswith("me "))
    fx, fy = [float(v) for v in me["pos"].split(",")][:2]
    near = []
    for key, v in parse_items(host.lab.ask("labstate npcs")).items():
        if key.startswith("npc ") and v.get("pos") and v.get("space") == me["space"] and not spawned_nothing(v):
            x, y = [float(p) for p in v["pos"].split(",")][:2]
            if math.hypot(x - fx, y - fy) < 14000:
                near.append((math.hypot(x - fx, y - fy), key[4:], v.get("dead") == "1"))
    near.sort()
    kill = [who for _, who, dead in near if not dead][:3]
    if not kill:
        raise Failure("no living NPC near the friend: nothing was tested")
    print("near the friend:", near, "killed:", {k: host.lab.ask(f"on {k} kill") for k in kill}, flush=True)
    rows, first, fallen = args.extra.setdefault("farbody", []), {}, {}
    watch.compared.add("farbody")

    def look(step, seconds):
        end = time.time() + seconds
        while time.time() < end:
            host.check_alive()
            friend.check_alive()
            state = parse_items(host.lab.ask("labstate npcs"))
            for _, who, _ in near:
                v = state.get(f"npc {who}")
                if not v or not v.get("pos") or v.get("space") != me["space"]:
                    continue
                z = float(v["pos"].split(",")[2])
                pairs = host.lab.ask(f"pairs {who}")
                rows.append([round(time.time(), 1), step, who, v.get("dead"), round(z), pairs])
                first.setdefault(who, z)
                limbs = [float(h) for h in re.findall(r"z=(-?\d+)", pairs)]
                apart = max(limbs) - min(limbs) if limbs else 0
                if who not in fallen and (apart > TORN or z < FELL_TO):
                    fallen[who] = [step, "dead " + str(v.get("dead")), round(first[who]), round(z), f"limbs {apart:.0f} apart"]
                    print(f"  {who} fell ({step}): {fallen[who]}, {pairs}", flush=True)
            time.sleep(0.7)

    look("start", 15)
    if args.body_jumps:
        who = [w for _, w, dead in near if not dead]
        for one in (who[0], who[-1]):
            print("  who moves", one, host.lab.ask(f"jumps {one}"), flush=True)
            for where in ("cow WastelandNV 4 -26", "cow WastelandNV -18 3"):
                host.lab.ask(where)
                wait_quiet(host, friend, 6)
            print("  seen:", host.lab.ask("jumps 0"), flush=True)
        return
    for n in range(args.body_rounds):
        for where in ("cow WastelandNV 4 -26", f"coc {INTERIORS[n % 2 * 2]}", "cow WastelandNV -18 3"):
            print(f"host: {where}:", host.lab.ask(where), flush=True)
            look(f"{n + 1} {where}", 14)
    back = args.extra["put_back"] = len(re.findall("next to us when we arrived", host.log_text()))
    print(f"put back or left beside the host: {back}; the last count of those left alone:",
          (re.findall(r"they stay \((.*) so far", host.log_text()) or ["none"])[-1], flush=True)
    if fallen:
        raise Failure(f"torn or fallen through the ground near the friend: {fallen}")
    if back:
        raise Failure(f"the game still moved {back} NPCs from the friend to the host")


DAM_ENGINEERS = ("0014695E", "00146964")   # work on the gun platform at Hoover Dam (cell 16, 5), 1700 over the land


def dam_people(host):
    """Where the two are in the host's game: {reference: (height, dead, what it said)}"""
    out = {}
    for who in DAM_ENGINEERS:
        said = host.lab.ask(f"holdup {who}")
        if m := re.search(r"at=[-\d.]+,[-\d.]+,([-\d.]+) dead=(\d)", said):
            out[who] = (float(m[1]), m[2] == "1", said)
    return out


def scenario_damfloor(host, friend, args, watch):
    """Do people keep the floor under them when a far cell is loaded again soon? The friend alone goes from cell 18, 7 at
    Hoover Dam to 20, 5 and back, so the engineers' cell is let go and attached again; what they stand on is in the next."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    host.lab.ask("farareas on")
    print("  " + host.lab.ask(f"holdup {args.hold_up}"), flush=True)
    friend.lab.ask("cow WastelandNV 17 6")
    wait_quiet(host, friend, 10)
    visits = args.extra["damfloor"] = []
    watch.compared.add("damfloor")
    for n in range(args.floor_visits):
        for place, seconds in (("cow WastelandNV 20 5", 10), ("player.moveto 0015CE02", 6)):
            friend.lab.ask(place)
            wait_quiet(host, friend, seconds)
        for who, (_, dead, _) in dam_people(host).items():
            if dead:
                print(f"  {who} was dead:", host.lab.ask(f"on {who} resurrect"), flush=True)
        friend.lab.ask("cow WastelandNV 18 7")
        looks, end = {e: [] for e in DAM_ENGINEERS}, time.time() + args.floor_seconds
        while time.time() < end:
            host.check_alive()
            friend.check_alive()
            for who, look in dam_people(host).items():
                looks[who].append((round(time.time() - end + args.floor_seconds, 1), *look))
            time.sleep(0.4)
        if not all(looks.values()):
            raise Failure("the engineers aren't in the host's game")
        fell = [who for who, seen in looks.items() if max(z for _, z, *_ in seen) - min(z for _, z, *_ in seen) > 400]
        visits.append({"fell": fell, "looks": looks})
        print(f"  visit {n + 1}: fell {fell or 'none'}; {host.lab.ask('holdup')}", flush=True)
    if any(v["fell"] for v in visits):
        raise Failure(f"people lost the floor under them in {sum(bool(v['fell']) for v in visits)} of {len(visits)} visits")


def scenario_damledge(host, friend, args, watch):
    """Who is held up without a navmesh, and who falls? The two engineers are put high in the air near the far friend. With
    the cells round them counted as missing they stay; one killed there and one knocked down there fall; with the cells
    loaded, one alive is let go again and falls."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    host.lab.ask("farareas on")
    host.lab.ask("holdup on")
    friend.lab.ask("cow WastelandNV 17 5")
    wait_quiet(host, friend, 20)
    watch.compared.add("damledge")
    said = args.extra["damledge"] = {}

    def lift():
        for who, (_, dead, _) in dam_people(host).items():
            if dead:
                host.lab.ask(f"on {who} resurrect")
                time.sleep(2)
            host.lab.ask(f"on {who} setpos z 5500")

    def drops(what, seconds):
        start, low, end = dam_people(host), {}, time.time() + seconds
        while time.time() < end:
            for who, (z, *_) in dam_people(host).items():
                low[who] = min(z, low.get(who, z))
            time.sleep(0.3)
        out = said[what] = {who: round(start[who][0] - low[who]) for who in start}
        print(f"  {what}: went down by {out}; {host.lab.ask('holdup')}; {[v[2] for v in dam_people(host).values()]}", flush=True)
        if len(out) < 2:
            raise Failure("the engineers aren't in the host's game")
        return out

    host.lab.ask("holdup edge")
    lift()
    if max(drops("alive, a cell next door missing", 5).values()) > 50:
        raise Failure("someone alive wasn't held up")
    a, b = DAM_ENGINEERS
    host.lab.ask(f"on {b} pushactoraway {a} 3")
    host.lab.ask(f"on {a} kill")
    fell = drops("knocked down and killed", 8)
    if fell[a] < 400:
        raise Failure("someone killed in the air didn't fall")
    lift()
    host.lab.ask(f"on {a} pushactoraway {b} 3")
    if drops("knocked down", 8)[b] < 400:
        raise Failure("someone knocked down in the air didn't fall")
    lift()
    host.lab.ask("holdup edge")
    time.sleep(3)
    host.lab.ask("holdup nomap")   # everything round them is loaded, as it is
    if min(drops("alive, everything round them loaded", 12).values()) < 400:
        raise Failure("someone wasn't let go though everything round them is loaded")


def scenario_farground(host, friend, args, watch):
    """Does the ground of the far cells hold? The friend stands far away outdoors, the host goes in and out as in
    `far`; after each step rays are cast down on the far land and under the NPCs there (lab line landprobe)."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farground {args.far_ground}"), host.lab.ask(f"fallheight {args.fall_height}"),
          flush=True)
    print("friend travels:", friend.lab.ask("cow WastelandNV 22 22"), flush=True)
    sample(host, friend, args, watch, 20)
    probes = args.extra["land_probes"] = [("friend there", host.lab.ask("landprobe"))]
    end = time.time() + args.seconds
    step = 0
    while time.time() < end:
        if step % 2 == 0:
            x, y = FAR_SPOTS[(step // 2) % len(FAR_SPOTS)]
            where = f"cow WastelandNV {x} {y}"
        else:
            where = f"coc {INTERIORS[(step // 2) % len(INTERIORS)]}"
        print(f"host: {where}:", host.lab.ask(where), flush=True)
        step += 1
        sample(host, friend, args, watch, 4)
        probes.append((where, host.lab.ask("landprobe")))
        sample(host, friend, args, watch, 8)
        probes.append((where, host.lab.ask("landprobe")))
        print(probes[-2:], flush=True)
    watch.compared.add("far")
    fell = args.extra["fell_through"] = fell_through(watch)
    if fell:
        args.extra["fell_where"] = fell_where(watch)
    killed = args.extra["killed_by_fall"] = dict(watch.fall_deaths)
    if killed:
        raise Failure(f"NPCs killed by a fall after the host travelled: {killed}; fell through: {fell}")
    bad = [p for p in probes if " 0 with holes; 0 NPCs below" not in p[1]]
    if fell or bad:
        raise Failure(f"the far ground didn't hold in {len(bad)} of {len(probes)} looks: {bad[:3]}; fell: {fell}")


VERONICA, ALEXANDER = "000E32A9", "000E686E"   # at the 188 trading post, cell 7, 7
PUT_BACK_DROPS = (3000,) * 6   # game units, until one hurts
# Further than this from the camera (squared) the game sets a walking NPC on the navmesh instead of moving it by the
# physics: it then sinks from a drop at 60 units a second, or lands without the game noticing (2026-12-23)
NAVMESH_FROM = "fCharControllerWarpDistSqr:HAVOK"
PUT_BACK_POST, PUT_BACK_NEAR, PUT_BACK_GONE = (28685, 30637), 6000, 20000   # the friend's spot; near it; too far to have walked
PUT_BACK_WATCH = 180   # seconds after the last travel
FALL_HURTS = 450.0   # game units; the game counts damage from there
PUT_BACK_TRIPS = ((1, 4), (0, 6))   # a hired companion or not, and how often the host travels


def host_npc_row(host, ref):
    return parse_items(host.lab.ask("labstate npcs")).get(f"npc {ref}")


def people_at_post(host, within):
    """The living NPCs the host's game has within so many units of the 188 trading post: {ref: name}."""
    found = {}
    for key, row in parse_items(host.lab.ask("labstate npcs")).items():
        if key.startswith("npc ") and row.get("dead") == "0" and row.get("pos") and row.get("space") == "000DA726":
            x, y, _ = (float(v) for v in row["pos"].split(","))
            if math.hypot(x - PUT_BACK_POST[0], y - PUT_BACK_POST[1]) <= within:
                found[key.split(" ", 1)[1]] = row.get("name")
    return found


def scenario_putback(host, friend, args, watch):
    """The host travels while the friend is with Veronica and others at the 188 trading post. With area_warp.cpp off, as
    here, the game sets the NPCs there down beside the host, or later where the host arrived before, and the mod
    puts them back. All of them must be there after each trip. Nobody may die of the fall that began beside the host; a
    fall of their own afterwards must still hurt."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farground {args.far_ground}"), host.lab.ask(f"fallheight {args.fall_height}"),
          flush=True)
    host.lab.ask("areawarp off")
    print("friend travels:", friend.lab.ask("cow WastelandNV 7 7"), flush=True)
    sample(host, friend, args, watch, 20)
    seen = args.extra["putback"] = {}
    step, lost, stood = 0, [], 0
    for hired, trips in PUT_BACK_TRIPS:
        host.lab.ask(f"on {VERONICA} setplayerteammate {hired}")
        for _ in range(trips):
            x, y = FAR_SPOTS[step % len(FAR_SPOTS)]
            where = f"coc {INTERIORS[step // 2 % len(INTERIORS)]}" if step % 2 else f"cow WastelandNV {x} {y}"
            step += 1
            before = people_at_post(host, PUT_BACK_NEAR)
            stood += len(before)
            host.lab.ask(where)
            sample(host, friend, args, watch, 8)
            there = people_at_post(host, PUT_BACK_GONE)
            lost += [f"{name} ({ref}), trip {step}: {where}" for ref, name in before.items()
                     if ref not in there and ref not in watch.fall_deaths]
            print(f"hired {hired}, host: {where}; Veronica: {host_npc_row(host, VERONICA)}", flush=True)
        seen[f"hired {hired}"] = {"killed": dict(watch.fall_deaths), "veronica": host_npc_row(host, VERONICA),
                                  "put back": len(re.findall(rf"put Veronica \({VERONICA}\) next to us.*put it back",
                                                             host.log_text()))}
    seen["fall heights not counted"] = len(re.findall("that height doesn't count", host.log_text()))
    # does a height from beside the host come back later? Every change of it is in the log
    mark = len(host.log_text())
    host.lab.ask(f"falltrace {ALEXANDER}")
    sample(host, friend, args, watch, PUT_BACK_WATCH)
    heights = [(float(z), float(began)) for z, began in re.findall(rf"Fall of {ALEXANDER}: .* z (-?\d+), began at (-?\d+)",
                                                                  host.log_text()[mark:])]
    seen["watched"] = {"seconds": PUT_BACK_WATCH, "changes": len(heights),
                       "highest": max((began - z for z, began in heights), default=0)}
    killed = args.extra["killed_by_fall"] = dict(watch.fall_deaths)
    seen["lost"], seen["looked for"] = lost, stood
    falls = seen["own falls"] = []
    # the host is in an interior here: navmesh_guard.cpp calls everyone outdoors far away then, whatever the setting
    print("host:", host.lab.ask("holdup place off"), flush=True)
    print("host:", host.lab.ask(f'SetNumericINISetting "{NAVMESH_FROM}" 1000000000000'), flush=True)
    for drop in PUT_BACK_DROPS:
        row = host_npc_row(host, ALEXANDER)
        if not row or row.get("dead") != "0":
            break
        host.lab.ask(f"on {ALEXANDER} moveto {ALEXANDER} 0 0 {drop}")
        sample(host, friend, args, watch, 10)
        after = host_npc_row(host, ALEXANDER) or {}
        falls.append([drop, row["health"], after.get("health")])
        if float(after.get("health") or 0) < float(row["health"]):
            break
    print(seen, flush=True)
    watch.compared.add("putback")
    if killed:
        raise Failure(f"NPCs killed by a fall after the host travelled: {killed}")
    if lost:
        raise Failure(f"not put back beside the friend after the host travelled, {len(lost)} of {stood}: {lost}")
    if not seen["hired 0"]["put back"]:
        raise Failure(f"Veronica was never put back, so nothing was tested: {seen}")
    if not heights or seen["watched"]["highest"] > FALL_HURTS:
        raise Failure(f"an old fall height came back, or none was seen: {seen}")
    if not any(float(after or 0) < float(before) for _, before, after in falls):
        raise Failure(f"no fall of its own hurt an NPC: {seen}")


COMPANY_NEAR = 3000   # game units: this close to the host counts as "with the host"
COMPANY_FRIEND = (7, 7)   # the friend stands with Veronica
COMPANY_TRIPS = ("cow WastelandNV 4 -26", "coc GSDocMitchellHouse", "door", "door", "cow WastelandNV -18 3",
                 "cow WastelandNV -17 3", "cow WastelandNV 12 7", "cow WastelandNV -18 3")   # 12, 7: beside the friend's area
CHASE_TRIPS = (("cow WastelandNV -18 3", "cow WastelandNV -17 3"), ("cow WastelandNV -18 3", "cow WastelandNV 4 -26"),
               ("cow WastelandNV 12 7", "cow WastelandNV -18 3"), ("coc GSDocMitchellHouse", "door"),
               ("door out of GSDocMitchellHouse", "door"))   # where the fight begins, and how the host leaves
CHASE_TRIES = 3   # at a door: whether an enemy gets through behind the host differs from time to time in the normal game too


def scenario_farcompany(host, friend, args, watch):
    """Who goes where when the host changes cell while a friend is far off: the host's companion comes along, somebody
    who fights the host does what they do in the normal game, and Veronica beside the friend stays there, hired or
    not. The same trips twice: with far areas off, which is the game's own way, and with them on (area_warp.cpp)."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    seen = args.extra["farcompany"] = {}
    watch.compared.add("farcompany")
    boone = BOONE[0]

    def place(who):
        """(is it with the host, how far, its space)"""
        rows = parse_items(host.lab.ask("labstate npcs"))
        me, v = next(v for k, v in rows.items() if k.startswith("me ")), rows.get(f"npc {who}")
        if not v or not v.get("pos"):
            return False, None, None
        a, b = ([float(n) for n in r["pos"].split(",")] for r in (me, v))
        far = round(math.dist(a, b)) if v.get("space") == me["space"] else None
        return far is not None and far < COMPANY_NEAR, far, v.get("space")

    def leave(how):
        if not how.startswith("door"):
            return host.lab.ask(how)
        if " of " in how:
            host.lab.ask("coc " + how.split(" of ")[1])
            wait_quiet(host, friend, 6)
        doors = [(float(m[2]), m[1]) for one in host.lab.ask("labstate locks").split(" ; ")
                 if (m := re.search(r"lock ([0-9A-F]{8}) kind=door locked=0 .*away=1.* dist=(\d+)", one))]
        if not doors:
            raise Failure("no door near the host to go through")
        before = space_of(host)
        said = host.lab.ask(f"activate {min(doors)[1]}")
        if not wait_until(lambda: space_of(host) != before, 30):
            raise Failure(f"the host did not get through the door {min(doors)[1]}: {said}")
        return f"{min(doors)[1]} {said}"

    for mode in ("normal", "fix"):
        host.lab.ask("farareas " + ("off" if mode == "normal" else "on"))
        host.lab.ask("areawarp " + args.area_warp)
        host.lab.ask("cow WastelandNV -18 3")
        friend.lab.ask("cow WastelandNV %d %d" % COMPANY_FRIEND)
        wait_quiet(host, friend, 12)
        out = seen[mode] = {"companion": [], "chaser": [], "beside the friend": []}
        for line in ("enable", "moveto player", "setplayerteammate 1"):
            host.lab.ask(f"on {boone} {line}")
        wait_quiet(host, friend, 5)
        for how in COMPANY_TRIPS:
            leave(how)
            came = wait_until(lambda: place(boone)[0], 15)
            wait_quiet(host, friend, 3)
            out["companion"].append([how, bool(came), place(boone)])
            print(f"  {mode}, companion, {how}: {out['companion'][-1][1:]}", flush=True)
        host.lab.ask(f"on {boone} setplayerteammate 0")
        host.lab.ask(f"on {boone} disable")
        for start, how in CHASE_TRIPS:
            followed, looks = False, []
            for _ in range(CHASE_TRIES if how == "door" else 1):
                leave(start)
                wait_quiet(host, friend, 6)
                before = set(parse_items(host.lab.ask("labstate npcs")))
                host.lab.ask(f"player.placeatme {AGGRO_BASE} 1")
                enemy = wait_until(lambda: next((k[4:] for k in parse_items(host.lab.ask("labstate npcs"))
                                                 if k.startswith("npc FF") and k not in before), None), 20)
                if not enemy:
                    raise Failure("the host's game spawned no enemy")
                for line in ("setav health 5000", "setav confidence 4", "setav aggression 2", "startcombat player"):
                    host.lab.ask(f"on {enemy} {line}")
                wait_quiet(host, friend, 4)
                leave(how)
                now = []
                for _ in range(3):
                    wait_quiet(host, friend, 4)
                    now.append(place(enemy))
                followed = followed or now[-1][0]
                looks.append(now)
                host.lab.ask(f"on {enemy} disable")
                if followed:
                    break
            out["chaser"].append([start, how, followed, looks])
            print(f"  {mode}, chaser, {start} then {how}: {followed} {looks}", flush=True)
        if mode == "normal":
            continue
        me = next(v for k, v in parse_items(friend.lab.ask("labstate npcs")).items() if k.startswith("me "))
        for hired in (0, 1):
            host.lab.ask(f"on {VERONICA} setplayerteammate {hired}")
            for how in ("cow WastelandNV 4 -26", "coc GSDocMitchellHouse", "door", "cow WastelandNV -18 3"):
                leave(how)
                for _ in range(8):
                    wait_quiet(host, friend, 1)
                    v = host_npc_row(host, VERONICA)
                    at = [float(n) for n in v["pos"].split(",")] if v and v.get("pos") else None
                    off = round(math.dist(at[:2], [float(n) for n in me["pos"].split(",")][:2])) if at else None
                    stays = bool(at) and v["space"] == me["space"] and off < 8192 and v.get("dead") == "0"
                    if not stays:
                        break
                out["beside the friend"].append([hired, how, stays, off])
                print(f"  {mode}, Veronica hired {hired}, {how}: stays {stays}, {off} from the friend", flush=True)
        host.lab.ask(f"on {VERONICA} setplayerteammate 0")
    wrong = [f"companion, {a[0]}: normal {a[1]}, fix {b[1]}"
             for a, b in zip(seen["normal"]["companion"], seen["fix"]["companion"]) if a[1] and not b[1]]
    wrong += [f"chaser, {a[0]} then {a[1]}: with the host in the normal game {a[2]}, here {b[2]}"
              for a, b in zip(seen["normal"]["chaser"], seen["fix"]["chaser"]) if a[2] != b[2]]
    wrong += [f"Veronica (hired {h}) left the friend, {how}" for h, how, stays, _ in seen["fix"]["beside the friend"] if not stays]
    if not any(a[1] for a in seen["normal"]["companion"]):
        wrong.append("the companion never came along in the normal game, so that was not tested")
    if wrong:
        raise Failure("; ".join(wrong))


PLANE_TRIPS = ("cow WastelandNV 10 7", "cow WastelandNV -18 3")   # beside the friend at COMPANY_FRIEND, and far away


def scenario_farplanes(host, friend, args, watch):
    """The host goes back and forth between a place where its grid takes in cells of the friend's area and one far away.
    The cells the grid took over were attached twice, so the game kept planes of unloaded cells and the host crashed
    (+833887 and others, 2026-12-23, built_cells.cpp). After each trip no plane may be listed twice or be freed.
    --built-cells off: as before the fix. --plane-areas off: no far areas, the game's own way."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"farareas {args.plane_areas}")
    host.lab.ask(f"builtcells {args.built_cells}")
    friend.lab.ask("cow WastelandNV %d %d" % COMPANY_FRIEND)
    seen = args.extra["farplanes"] = {"trips": 0, "looks": []}
    watch.compared.add("farplanes")
    bad = []
    for n in range(args.plane_trips):
        for how in PLANE_TRIPS:
            host.lab.ask(how)
            wait_quiet(host, friend, 7)
            said = host.lab.ask("planes")
            water = re.findall(r"water listed=[^;]*", host.lab.ask("labstate world2"))
            seen["looks"].append([how, said])
            print(f"  trip {n + 1}, {how}: {said} ; {water[-1] if water else 'water ?'}", flush=True)
            got = dict(re.findall(r"(\w+)=(-?\d+)", said))
            if got and (got["twice"] != "0" or got["freed"] != "0" or int(got["listed"]) < 0):
                bad.append(f"trip {n + 1}, {how}: {said}")
        seen["trips"] = n + 1
    if bad:
        raise Failure("planes listed twice or freed: " + "; ".join(bad[:4]))
    if not any(int(dict(re.findall(r"(\w+)=(-?\d+)", said)).get("listed", 0)) > 0 for _, said in seen["looks"]):
        raise Failure("the scene listed no plane at all, so nothing was tested")
    if args.plane_areas == args.built_cells == "on" and seen["looks"][-1][1].endswith("kept_built=0"):
        raise Failure("the grid took over none of our cells, so nothing was tested")


# farreload: who goes where, and how long after it (s). The friend's cells are thrown out of the host's cell buffer and
# loaded again before the game has deleted their old objects; then the host goes far away.
RELOAD_STEPS = (("host", "cow WastelandNV 10 7", 5), ("friend", "cow WastelandNV 7 7", 8), ("friend", "cow WastelandNV -18 3", 10),
                ("friend", "cow WastelandNV 7 7", 15), ("friend", "cow WastelandNV -18 3", 5), ("host", "cow WastelandNV 11 -13", 6))


def scenario_farreload(host, friend, args, watch):
    """A far cell is unloaded and loaded again at once. The late deletion of its old objects took the new ones off the
    game's form list, and at the next unloading their planes stayed listed in freed memory (the "apart" crashes of
    2026-12-23, form_ids.cpp). After each round no listed plane may be freed. --form-ids off: as before the fix."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    host.lab.ask(f"formids {args.form_ids}")
    kept = lambda: int(re.search(r"kept=(\d+)", host.lab.ask("formids"))[1])
    before = kept()   # loading a save has a few of its own
    seen = args.extra["farreload"] = {"rounds": 0, "looks": []}
    watch.compared.add("farreload")
    bad = []
    for n in range(args.reload_rounds):
        for who, how, wait in RELOAD_STEPS:
            (host if who == "host" else friend).lab.ask(how)
            wait_quiet(host, friend, wait)
            said = host.lab.ask("planes") + " ; " + host.lab.ask("formids")
            seen["looks"].append([who, how, said])
            print(f"  round {n + 1}, {who} {how}: {said}", flush=True)
            got = dict(re.findall(r"(\w+)=(-?\d+)", said))
            if int(got.get("freed", 0)) or int(got.get("listed", 0)) < 0:
                bad.append(f"round {n + 1}, {who} {how}: {said}")
        seen["rounds"] = n + 1
    if bad:
        raise Failure("freed planes are still listed: " + "; ".join(bad[:4]))
    seen["kept"] = kept() - before
    if args.form_ids == "on" and not seen["kept"]:
        raise Failure("no object was deleted after a newer one with its ID was loaded, so nothing was tested")


# where the host goes indoors in the fargrid scenario (cell x, y); the friend stands FARGRID_GAP cells east of it
FARGRID_SPOTS = [(-18, 3), (0, 0), (-6, -14), (10, -10)]
FARGRID_GAP = 2
FARGRID_ENDINGS = ("friend goes indoors", "host comes out", "friend quits")
# the host's interior, and where the friend goes in (the host's interior, as in one of the crashes seen in play, or another);
# the Prospector Saloon starts a conversation, and far cells wait while a menu is up
FARGRID_HOST_INSIDE = "GSDocMitchellHouse"
FARGRID_FRIEND_INSIDE = ["GSDocMitchellHouse", "qasmoke"]


def scenario_fargrid(host, friend, args, watch):
    """The far-area crash as the players' logs show it (+25893A, 2026-12-18): the friend stands just outside the host's
    grid; the host goes indoors, so the host's far cells around the friend take in cells of the host's own grid
    (the game keeps it while indoors). Then, by cycle: the friend goes indoors too (all far cells let go while the
    host is indoors), the host comes out next to the friend (the far cells become grid cells), or the friend quits
    (all let go at once). The host comes back out after each. Repeats until --seconds run out; the friend quits
    only in the last cycle."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"farland {args.far_land}"), flush=True)
    end = time.time() + args.seconds
    cycle = (args.run_number - 1) * 2   # each run starts at another spot and ending
    while True:
        hx, hy = FARGRID_SPOTS[cycle % len(FARGRID_SPOTS)]
        last = time.time() >= end
        ending = FARGRID_ENDINGS[2] if last else FARGRID_ENDINGS[cycle % 2]
        print(f"cycle {cycle}: host at {hx}, {hy}, friend at {hx + FARGRID_GAP}, {hy}; {ending}", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 12)
        host.lab.ask(f"coc {FARGRID_HOST_INSIDE}")
        sample(host, friend, args, watch, 16)   # 25 far cells, one every 0.5 s
        if ending == "friend goes indoors":
            friend.lab.ask(f"coc {FARGRID_FRIEND_INSIDE[(cycle // 2) % 2]}")
            sample(host, friend, args, watch, 15)
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            sample(host, friend, args, watch, 15)
        elif ending == "host comes out":
            # where it went in (the game re-attaches its grid as it left it) or a cell on (the grid is loaded again)
            host.lab.ask(f"cow WastelandNV {hx + (cycle // 2) % 2} {hy}")
            sample(host, friend, args, watch, 15)
        else:
            friend.leave()
            for _ in range(2):
                wait_host(host, 15)
                host.lab.ask(f"cow WastelandNV {hx} {hy}")
            wait_host(host, 10)
            break
        cycle += 1
    watch.compared.add("fargrid")


def scenario_gridpush(host, friend, args, watch):
    """The host's own grid cells pushed out of the game's cell buffer (+25893A, Breaker seed 2401 step 70): the friend
    stands diagonally next to the host's cell, so the ring of far cells round the friend lies along the host's grid. The
    host steps one cell over, short of moving its grid: the game queues the cells ahead, some of them far cells of the
    mod, and the grid's cells slide back in the buffer. Then the far cells are let go, by cycle: the friend travels
    away or goes indoors, the host loads a save (seed 1100 step 49; run 3 begins with it), or the friend quits (last
    cycle). --grid-guard off: as before the fix."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"cellbuffer {args.grid_guard}"), flush=True)
    end = time.time() + args.seconds
    cycle, looks = 0, args.extra.setdefault("cell_buffer", [])
    while True:
        last = time.time() >= end
        ending = "quits" if last else ("travels away", "goes indoors", "host loads")[(cycle + args.run_number - 1) % 3]
        host.lab.ask("cow WastelandNV 22 22")
        friend.lab.ask("cow WastelandNV 21 21")
        sample(host, friend, args, watch, 14)   # 9 far cells, one every 0.5 s
        before = host.lab.ask("cellbuffer")
        host.lab.ask("cow WastelandNV 21 23")
        sample(host, friend, args, watch, 5)
        looks.append([ending, before, host.lab.ask("cellbuffer")])
        print(f"cycle {cycle}, {ending}:", looks[-1][1:], flush=True)
        if last:
            friend.leave()
            wait_host(host, 12)
        elif ending == "host loads":
            soak_save_load(host, friend, args, watch, "nvtest-gridpush")
            for c in (host, friend):
                c.lab.ask("grouptravel off")
                c.lab.ask("tgm")
            sample(host, friend, args, watch, 8)
        else:
            friend.lab.ask("cow WastelandNV 0 0" if ending == "travels away" else f"coc {FARGRID_HOST_INSIDE}")
            sample(host, friend, args, watch, 8)
        print("  after:", host.lab.ask("cellbuffer"), flush=True)
        if last:
            break
        cycle += 1
    watch.compared.add("gridpush")


CELLCLASH_FRIEND = [(-10, -7), (2, 14), (-18, 16), (14, 4)]   # areas far from FAR_SPOTS and from each other


def scenario_cellclash(host, friend, args, watch):
    """A far cell attached while the game's loading thread builds a cell ahead of the host (+44931A, Breaker seed 1100
    step 49): the friend travels to an area of its own, and while its far cells are attached one by one the host steps
    over a cell border and back, short of moving its grid, so the game reads five cells ahead each time. A load waits
    for a far cell to begin, which makes the rare overlap common. Every third cycle the host loads a save there.
    --load-guard off: as before the fix. --load-guard stall: a far cell being built waits for the loading thread, which
    waits for it; that must end by itself after 3 s, without a freeze."""
    def ready():
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        host.lab.ask("tcl")
        print("host:", host.lab.ask("cellloads " + {"on": "on meet", "off": "off meet", "stall": "on meet stall"}[args.load_guard]), flush=True)

    ready()
    host.lab.ask("farareas on")
    end = time.time() + args.seconds
    cycle, counts = args.run_number - 1, ""
    try:
        while time.time() < end:
            hx, hy = FAR_SPOTS[cycle % len(FAR_SPOTS)]
            fx, fy = CELLCLASH_FRIEND[cycle % len(CELLCLASH_FRIEND)]
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            sample(host, friend, args, watch, 2)
            friend.lab.ask(f"cow WastelandNV {fx} {fy}")
            for step in range(4):
                sample(host, friend, args, watch, 1)
                x, y = [(hx + 1.2, hy + .5), (hx + .5, hy + 1.2), (hx - .2, hy + .5), (hx + .5, hy - .2)][step]
                for axis, value in (("x", x * CELL), ("y", y * CELL), ("z", SCRIPT_HEIGHT)):
                    host.lab.ask(f"player.setpos {axis} {value:.0f}")
            if (cycle - args.run_number) % 3 == 1:
                soak_save_load(host, friend, args, watch, "nvtest-cellclash")
                ready()
            sample(host, friend, args, watch, 3)
            counts = host.lab.ask("cellloads")
            print(f"cycle {cycle}:", counts, flush=True)
            cycle += 1
    finally:
        args.extra["cell_loads"] = counts
    met = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", counts)}
    if not met.get("both") and not met.get("held") and not met.get("putoff"):
        raise Failure("no far cell and cell read ahead came together: nothing was tested")
    if args.load_guard == "on" and (met["both"] or met["gaveup"]):
        raise Failure(f"a far cell was built while the loading thread built one: {counts}")
    if args.load_guard == "stall" and not met["gaveup"]:
        raise Failure(f"no far cell waited for the loading thread: nothing was tested ({counts})")
    watch.compared.add("cellclash")


def scenario_batchquery(host, friend, args, watch):
    """Many bodies join the physics at once, as cells load, while another thread asks its list who is in a box (likely
    +8FE046, +8FE112, +992745): the list is made longer before the new entries are filled in, so the search takes leftover
    memory for body numbers and writes past its table. A thread of the lab reads the outdoor list as such a search does,
    writes nothing, and counts how often the count changed meanwhile (count_moved) and a number didn't fit the table
    (too_small). Both travel far apart and let go of all cells, which moves the most bodies. The lock gives up after
    100 ms, which can happen on a PC that is full; only that many looks may be disturbed. --search-lock off: as before
    the fix."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask(f"searchlock {args.search_lock}")
        print(f"{c.role}:", c.lab.ask("listreader on"), flush=True)
    host.lab.ask("farareas on")
    end, cycle, counts = time.time() + args.seconds, args.run_number - 1, {}
    try:
        while time.time() < end:
            for c, (x, y) in ((host, FAR_SPOTS[cycle % len(FAR_SPOTS)]), (friend, CELLCLASH_FRIEND[cycle % len(CELLCLASH_FRIEND)])):
                c.lab.ask(f"cow WastelandNV {x} {y}")
                c.lab.ask("pcb")
            sample(host, friend, args, watch, 8)
            for c in (host, friend):
                counts[c.role] = c.lab.ask("raylock")
                print(f"cycle {cycle} {c.role}:", counts[c.role], flush=True)
            cycle += 1
    finally:
        args.extra["batch_query"] = counts
        for c in (host, friend):
            c.lab.ask("listreader off")
    seen = {role: {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)} for role, text in counts.items()}
    if any(v["too_small"] + v["count_moved"] > v["gaveup"] for v in seen.values()):
        raise Failure(f"the physics list changed under a search ({counts})")
    if not all(v["reads"] and v["changes"] for v in seen.values()) or not any(v["waited"] for v in seen.values()):
        raise Failure(f"no search and change had to wait for each other: nothing was tested ({counts})")
    watch.compared.add("batchquery")


# the farinterior scenario's interiors: the host's, then the friend's, swapped every other cycle
# (qasmoke doesn't load by coc in the lab: the game stays where it was)
FARINTERIOR_PAIRS = [("GSDocMitchellHouse", "NovacMotelLobby"), ("NovacGiftShop", "GSDocMitchellHouse")]
# REPCONN HQ's three floors, where the players saw it live (2026-12-21): linked rooms on overlapping coordinates.
# Each step: (host's room, friend's room), the host moving after the friend; a room the friend left stays attached
# for 10 s, so two far rooms are attached at once
FARINTERIOR_ROOMS = ["RepconHQ01", "RepconHQ02", "RepconHQ03"]
FARINTERIOR_ROOM_STEPS = [(0, 0), (0, 1), (0, 2), (2, 2), (2, 0), (1, 1), (1, 0), (1, 2), (0, 2)]


def with_settings(ini, lines):
    """An NVCoop.ini's bytes with these Key=value lines in its first section, in place of the ones it had."""
    keys = "|".join(re.escape(v.split("=")[0]) for v in lines).encode()
    rest = re.sub(rb"(?mi)^(?:" + keys + rb")[ \t]*=.*(?:\n|$)", b"", ini)
    new = "".join(v + "\r\n" for v in lines).encode()
    return re.sub(rb"(?m)^\[[^\]\r\n]+\]\r?\n", lambda m: m[0] + new, rest, count=1)


def in_front():
    """The window in front: its process and title."""
    user32 = ctypes.windll.user32
    hwnd, pid, title = user32.GetForegroundWindow(), wintypes.DWORD(), ctypes.create_unicode_buffer(80)
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    user32.GetWindowTextW(hwnd, title, 80)
    return f"{pid.value} '{title.value}'"


def bring_to_front(pid):
    """Restores and raises the game window of process pid (a full-screen copy draws only while in front). It takes the
    focus and types an Alt, so it does nothing without --take-the-screen; a test window draws in the background."""
    if not TAKE_SCREEN:
        return False
    user32 = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(each, 0)
    for hwnd in found:
        user32.ShowWindow(hwnd, 9)   # SW_RESTORE
        front = user32.GetWindowThreadProcessId(user32.GetForegroundWindow(), None)
        mine = ctypes.windll.kernel32.GetCurrentThreadId()
        if front and front != mine:   # sharing the front window's input state lets us change which one is in front
            user32.AttachThreadInput(mine, front, True)
            user32.BringWindowToTop(hwnd)
            user32.SetForegroundWindow(hwnd)
            user32.AttachThreadInput(mine, front, False)
        user32.keybd_event(0x12, 0, 0, 0)   # an Alt tap lets a background process take the foreground
        user32.keybd_event(0x12, 0, 2, 0)
        user32.SetForegroundWindow(hwnd)
    return bool(found)


def take_shot(c, args, label):
    """The game's own screenshot (the Print Screen key through NVSE's TapKey; needs bAllowScreenShot=1 and no
    multisampling), moved into the run folder as <label>.bmp. Returns the file name or None."""
    if not getattr(args, "shots", False):
        return None
    bring_to_front(c.pid)
    time.sleep(4)
    c.lab.ask("CloseAllMenus")   # JIP LN: the pause menu came up over the REPCONN HQ shots
    time.sleep(1)
    before = set(c.folder.glob("ScreenShot*.bmp"))
    c.lab.ask("TapKey 183")
    end = time.time() + 15
    while time.time() < end:
        new = sorted(set(c.folder.glob("ScreenShot*.bmp")) - before)
        if new:
            time.sleep(2)   # the game writes it in one go; give it time to close the file
            name = re.sub(r"[^A-Za-z0-9_.-]+", "_", label)[:80] + ".bmp"
            shutil.move(str(new[-1]), str(args.out_dir / name))
            print(f"screenshot: {name}", flush=True)
            return name
        time.sleep(0.5)
    print(f"screenshot: none for {label}", flush=True)
    return None


def scene_state(c):
    """The game's scene against our player's cell (labstate scene): its portal graph and its light count."""
    reply = c.lab.ask("labstate scene")
    return dict(kv.split("=", 1) for kv in reply.split() if "=" in kv) | {"reply": reply}


HALF_LOADED_ID = "0010D2D4"   # TOPSCasino
HALF_LOADED_VISITS = ["GSDocMitchellHouse", "GSProspectorSaloonInterior", "NovacGiftShop", "NovacMotelLobby"]


def scenario_halfloaded(host, friend, args, watch):
    """+422B4C, 2026-12-23: the game unloads an interior the host runs for a friend, for it is in the buffer of the last 3
    interiors: when memory is short, or as the host goes through 3 others (--int-buffer off: the host crashed, 1 of 1). The friend in it must go on being run there, and
    when the host goes in later its NPCs must have had both steps of their loading (dev/half_loaded.h), and so after a save
    and a load there."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"intbuffer {args.int_buffer}"), flush=True)
    bad, seen = [], args.extra.setdefault("halfloaded", [])

    def count(what):
        return len(re.findall(rf"Far interior {HALF_LOADED_ID}: {what}", host.log_text()))

    def until(what, more_than, seconds=40):
        end = time.time() + seconds
        while time.time() < end and count(what) <= more_than:
            sample(host, friend, args, watch, 1)
        return count(what) > more_than

    def friend_in():
        n = count("attached")
        friend.lab.ask("coc TOPSCasino")
        if not until("attached", n):
            raise Failure("the host's game didn't attach the friend's interior: nothing was tested")

    def friend_out():
        n = count("detached") + count("not attached any more") + count("the game")
        friend.lab.ask("cow WastelandNV 10 -10")
        until("(?:detached|not attached any more|the game)", n, 25)

    for way in ("memory", "visits") if args.half_way == "both" else (args.half_way,):
        friend.lab.ask("cow WastelandNV 10 -10")   # after a load they are in the interior with the host
        host.lab.ask("cow WastelandNV -18 3")
        sample(host, friend, args, watch, 15)
        friend_in()
        friend_out()   # from here on the game has it in its buffer
        friend_in()
        gone = count("the game")
        if way == "memory":
            for _ in range(6):
                print("host:", host.lab.ask("labfreecell"), flush=True)
        else:
            for name in HALF_LOADED_VISITS:
                host.lab.ask(f"coc {name}")
                sample(host, friend, args, watch, 6)
        host.lab.ask("cow WastelandNV -18 3")
        sample(host, friend, args, watch, 5)
        unloaded = count("the game") - gone
        friend_out()
        sample(host, friend, args, watch, 3)
        host.lab.ask("coc TOPSCasino")
        sample(host, friend, args, watch, 10)
        soak_save_load(host, friend, args, watch, f"nvtest-half-{way}")
        sample(host, friend, args, watch, 10)
        half = host.lab.ask("halfloaded") + "; " + host.lab.ask("loadlevel")
        seen.append({way: {"unloaded with the friend in it": unloaded, "half": half}})
        print(f"{way}: unloaded with the friend in it {unloaded} times; {half}", flush=True)
        if unloaded:
            bad.append(f"{way}: the friend's interior was unloaded with the friend in it")
        if re.search(r"(used|noinit|effects|targets)=[1-9]", half):
            bad.append(f"{way}: NPCs were used half loaded ({half})")
    watch.compared.add("halfloaded")
    if bad:
        raise Failure(f"halfloaded scenario, {len(bad)} faults: " + " | ".join(bad))


TOPS_ROUNDS = 10


# what the host's game lets go of before each round, so that it reads the casino from disk again
TOPS_COLD = [("cells", "models"), ("models",), ("cells", "models", "textures")]


def scenario_topsfloor(host, friend, args, watch, cold=False, late=False):
    """2026-12-23, Breaker seed 410400: a living dealer sank through the floor of the Tops in the host's game, seconds after
    that game attached the casino for the friend. The same again, 10 times in one game: the host goes into Novac's gift
    shop while the friend goes into the Tops, every other time from Lonesome Road as then. dev/floor_watch.cpp notes
    frame by frame whether each person there has a body and a floor under them. From the second round on the casino is
    still in the host's memory and is there at once; `cold` (topsfloorcold) has the host's game forget it each time.
    `late` (topsfloorlate): the floor and all else that stands still comes --floor-late ms after the attach, 4 rounds;
    nobody may sink meanwhile, and somebody has to have been held up."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask("floors on"), host.lab.ask(f"holdup inside {args.hold_inside}"),
          host.lab.ask(f"holdup place {args.hold_inside}"), flush=True)
    rounds = 4 if late else TOPS_ROUNDS
    if late:
        host.lab.ask(f"floorhold {args.floor_late}")
    seen, tell = args.extra.setdefault("topsfloor", []), re.compile(rf"Floors {HALF_LOADED_ID}: (.*)")

    def count(what):
        return len(re.findall(rf"Far interior {HALF_LOADED_ID}: {what}", host.log_text()))

    def until(what, more_than, seconds):
        end = time.time() + seconds
        while time.time() < end and count(what) <= more_than:
            sample(host, friend, args, watch, 0.5)
        return count(what) > more_than

    for n in range(rounds):
        start = "cow NVDLC04Road01World 1 1" if n % 2 else "cow WastelandNV -18 3"
        host.lab.ask("cow WastelandNV 4 -26")
        friend.lab.ask(start)
        sample(host, friend, args, watch, 14)   # the casino is let go of 10 s after the friend left it
        if cold:
            for what in TOPS_COLD[n % len(TOPS_COLD)]:
                host.lab.ask(f"labpurge {what}")
        was, told = count("attached"), len(tell.findall(host.log_text()))
        go = threading.Thread(target=lambda: host.lab.ask("coc NovacGiftShop"))
        go.start()
        friend.lab.ask("coc TOPSCasino")
        go.join()
        if not until("attached", was, 40):
            raise Failure(f"round {n + 1}: the host's game didn't attach the casino: nothing was tested")
        sample(host, friend, args, watch, 10)
        lines = tell.findall(host.log_text())[told:]
        seen.append({"from": start, "found": lines})
        print(f"round {n + 1}, the friend from {start[4:]}:", *lines, sep="\n    ", flush=True)
    total, held = host.lab.ask("floors"), host.lab.ask("holdup")
    print("host:", total, held, flush=True)
    watch.compared.add("floors")
    if f"attaches={rounds} " not in total or "people=0" in total:
        raise Failure(f"not every round was watched: {total}")
    if not total.endswith("sunk=0"):
        raise Failure(f"people sank through the floor: {total}")
    if late and (" heldbodies=0 " in total or " bare=0 " in total):
        raise Failure(f"nobody was without a floor: nothing was tested ({total})")


def scenario_nearbynumbers(host, friend, args, watch):
    """2026-12-24: a living Powder Ganger outdoors near the friend fell through the ground while the host stood in the Tops,
    2449 units from him by the coordinates alone: nearer than that the game moves people by the physics, further away
    by the navmesh. Here the lab makes everybody who isn't where the host is count as near, on and off every 3 s."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"holdup place {args.far_by_place}"), flush=True)
    host.lab.ask("coc TOPSCasino")
    falls, seen = Falls(), args.extra.setdefault("nearbynumbers", {})
    for n, place in enumerate(("WastelandNV 0 1", "WastelandNV -18 3", "WastelandNV 0 1")):
        friend.lab.ask(f"cow {place}")
        sample(host, friend, args, watch, 10)
        end, people = time.time() + 30, set()
        while time.time() < end:
            host.check_alive()
            friend.check_alive()
            host.lab.ask(f"holdup near {'on' if int(end - time.time()) // 3 % 2 else 'off'}")
            state = {k: v for k, v in parse_items(host.lab.ask("labstate npcs")).items() if k.startswith("npc ")}
            people |= {k for k, v in state.items() if v.get("space") == "000DA726" and v.get("dead") == "0"}
            for f in falls.add(state, time.time(), n):
                print("  FELL:", f, flush=True)
            time.sleep(0.4)
        host.lab.ask("holdup near off")
        seen[f"{n + 1} {place}"] = len(people)
        print(f"  {place}: {len(people)} living people outdoors seen", flush=True)
        if len(people) < 2:
            raise Failure(f"nobody outdoors at {place}: nothing was tested")
    watch.compared.add("nearbynumbers")
    living = [f for f in falls.falls if f["dead"] == "0"]
    seen["fell"] = falls.falls
    if living:
        raise Failure(f"{len(living)} living people fell through the ground: {[(f['who'], f['name'], f['step']) for f in living]}")


def scenario_farinterior(host, friend, args, watch):
    """Issue 4 of the 2026-12-21 session: the host in one interior, the friend in another, far areas on. The host's
    game attaches the friend's interior hidden (far_interior.cpp); that used to make its portal graph the scene's and
    drop every light of the host's interior: no lighting, rooms missing. Checks, each step, that the scene renders
    through the host's own cell's graph and kept its lights: with the friend in another interior, after the host
    goes into the friend's, with the host outdoors and the friend in, and with the host indoors and the friend far
    away outdoors (far cells attached around the friend while the host is indoors)."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"scenekeep {args.scene_keep}"), flush=True)
    bad, seen = [], args.extra.setdefault("scene", [])

    def check(label, base=None):
        take_shot(host, args, f"{len(seen):02d} {label}")
        st = scene_state(host)
        seen.append({label: st["reply"]})
        print(f"host {label}: {st['reply']}", flush=True)
        if st.get("graph_is_cells") != "1":
            bad.append(f"{label}: the scene's portal graph isn't the host's cell's ({st['reply']})")
        lights = int(st.get("lights", "0"))
        if base is not None and base >= 2 and lights < base // 2:
            bad.append(f"{label}: the host's lights dropped from {base} to {lights}")
        if base is not None and lights > base * 3 // 2 + 4:
            bad.append(f"{label}: the host's lights went from {base} to {lights} (another room's in his scene)")
        return lights

    end = time.time() + args.seconds
    cycle = args.run_number - 1
    while True:
        mine, theirs = FARINTERIOR_PAIRS[cycle % len(FARINTERIOR_PAIRS)]
        x, y = FAR_SPOTS[cycle % len(FAR_SPOTS)]
        print(f"cycle {cycle}: host in {mine}, friend in {theirs}", flush=True)
        # the baseline with the friend in the same room: nothing far attached
        friend.lab.ask(f"coc {mine}")
        host.lab.ask(f"coc {mine}")
        sample(host, friend, args, watch, 12)
        base = check(f"in {mine} with the friend")
        friend.lab.ask(f"coc {theirs}")
        sample(host, friend, args, watch, 4)
        check(f"in {mine}, the friend just gone into {theirs}", base)
        sample(host, friend, args, watch, 8)   # the friend's interior is attached within 0.5 s of the plan
        check(f"in {mine}, the friend in {theirs}", base)
        host.lab.ask(f"coc {theirs}")
        sample(host, friend, args, watch, 8)
        check(f"gone into the friend's {theirs}")
        host.lab.ask(f"coc {mine}")
        sample(host, friend, args, watch, 10)
        check(f"back in {mine}, the friend in {theirs}", base)
        host.lab.ask(f"cow WastelandNV {x} {y}")
        sample(host, friend, args, watch, 10)
        check(f"outdoors at {x}, {y}, the friend in {theirs}")
        sx, sy = FAR_SPOTS[(cycle + 2) % len(FAR_SPOTS)]
        friend.lab.ask(f"cow WastelandNV {sx} {sy}")
        host.lab.ask(f"coc {mine}")
        sample(host, friend, args, watch, 4)
        base = check(f"in {mine}, the friend outdoors at {sx}, {sy}")
        sample(host, friend, args, watch, 14)   # far cells around the friend, one every 0.5 s
        check(f"in {mine}, far cells around the friend at {sx}, {sy}", base)
        # both going in and out of linked rooms; the friend moves first, then the host, a few seconds apart
        room_base = {}   # each room's lights with the friend in it too: nothing far attached
        for h, f in FARINTERIOR_ROOM_STEPS:
            friend.lab.ask(f"coc {FARINTERIOR_ROOMS[f]}")
            sample(host, friend, args, watch, 3)
            host.lab.ask(f"coc {FARINTERIOR_ROOMS[h]}")
            sample(host, friend, args, watch, 1)
            # 2026-12-21: the host "clipped through the floor" after a door. Where he stands just after
            # arriving and 5 s later: a fall through the room's floor shows as a drop
            z0 = float(scene_state(host).get("pos", "0,0,0").split(",")[2])
            sample(host, friend, args, watch, 5)
            z1 = float(scene_state(host).get("pos", "0,0,0").split(",")[2])
            heights = args.extra.setdefault("room_heights", [])
            heights.append([FARINTERIOR_ROOMS[h], FARINTERIOR_ROOMS[f], round(z0), round(z1)])
            if z0 - z1 > 150:
                bad.append(f"in {FARINTERIOR_ROOMS[h]}, the friend in {FARINTERIOR_ROOMS[f]}: the host fell from "
                           f"{z0:.0f} to {z1:.0f}")
            lights = check(f"in {FARINTERIOR_ROOMS[h]}, the friend in {FARINTERIOR_ROOMS[f]}",
                           None if h == f else room_base.get(h))
            if h == f:
                room_base[h] = lights
        cycle += 1
        if time.time() >= end:
            break
    log = host.log_text()
    interiors = len(re.findall(r"Far interior [0-9A-F]{8}: attached", log))
    cells = len(re.findall(r"Far cells: cell -?\d+, -?\d+ attached", log))
    most = max([int(n) for n in re.findall(r"Far interiors: [0-9A-F]{8} attached for a friend in it \((\d+) now\)", log)]
               or [0])
    args.extra["far_attached"] = {"interiors": interiors, "cells": cells, "most_interiors_at_once": most}
    watch.compared.add("farinterior")
    if not interiors:
        raise Failure("the host's game attached no far interior: nothing was tested")
    if bad:
        raise Failure(f"{len(bad)} scene checks failed: " + " | ".join(bad[:6]))


# friendstays: where the host and the friend start, then who goes where; the friend's character in the host's game
# must be with the friend and stay there. The friend's first place is far from the host, so the host's game runs it
FRIENDSTAYS_STEPS = [
    ("friend comes in by a door", "coc GSDocMitchellHouse", "coc NovacMotelLobby", None, "coc GSDocMitchellHouse"),
    ("friend comes out to the host", "cow WastelandNV 0 0", "coc NovacMotelLobby", None, "cow WastelandNV 0 0"),
    ("both leave for one place", "coc GSDocMitchellHouse", "coc NovacMotelLobby", "cow WastelandNV 4 -26",
     "cow WastelandNV 4 -26"),
    ("friend fast travels to the host", "cow WastelandNV 0 0", "cow WastelandNV 22 22", None, "cow WastelandNV 0 0"),
    ("host fast travels, friend stays far outdoors", "cow WastelandNV 0 0", "cow WastelandNV 22 22",
     "cow WastelandNV -18 3", None),
    ("host travels, friend stays in a far interior", "cow WastelandNV 0 0", "coc NovacMotelLobby",
     "cow WastelandNV -18 3", None),
]
FRIENDSTAYS_NEAR = 600      # units from where the friend is
FRIENDSTAYS_ARRIVE = 8      # seconds for the travel and the first time beside the friend
FRIENDSTAYS_WATCH = 6       # seconds after that in which the character may not leave (it was sent back every second)


def standin_with_friend(host):
    """Whether the friend's character in the host's game is where the friend is, and the row it was read from."""
    row = next(iter(parse_items(host.lab.ask("labstate standins")).values()), None)
    if not row:
        return False, "no character"
    at, want = ([float(v) for v in row[k].split(",")] for k in ("pos", "want"))
    near = row["space"] == row["wantspace"] and math.hypot(at[0] - want[0], at[1] - want[1]) <= FRIENDSTAYS_NEAR
    return near, " ".join(f"{k}={row[k]}" for k in ("pos", "space", "want", "wantspace"))


def friendstays_shots(host, friend, args, what):
    """--shots, for people to look at: each player as the other one's game shows them, the host a few steps away on
    each of four sides, since walls and rubble hide some of them."""
    at = [float(v) for v in next(iter(parse_items(host.lab.ask("labstate standins")).values()))["pos"].split(",")]
    for side, dx, dy in (("south", 0, -170), ("east", 170, 0), ("north", 0, 170), ("west", -170, 0)):
        for axis, v in zip("xyz", (at[0] + dx, at[1] + dy, at[2] + 40)):
            host.lab.ask(f"player.setpos {axis} {v:.0f}")
        wait_quiet(host, friend, 2)
        for c in (host, friend):
            other = next(iter(parse_items(c.lab.ask("labstate standins")).values()), None)
            if not other:
                print(f"   LOOK {what}: no other player in the {c.role}'s game", flush=True)
                continue
            x, y, z = (float(v) for v in other["pos"].split(","))
            aim_at(c, (x, y, z + 60))
            print(f"   LOOK {what}: {c.role}'s game has the other at {other['pos']}: "
                  f"{take_shot(c, args, f'{what}-{side}-seen-by-{c.role}')}", flush=True)


def scenario_friendstays(host, friend, args, watch):
    """The friend vanishing from the host's screen (2026-12-21, finding 3): the friend was in a far interior the
    host's game runs and then came to the host; the far-area put-back sent their character back there each second
    until the interior was let go, 10 s later."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    ref = next(iter(parse_items(host.lab.ask("labstate standins")).values()), {}).get("ref", "?")
    bad, steps = [], args.extra.setdefault("friendstays", [])
    for what, host_from, friend_from, host_to, friend_to in FRIENDSTAYS_STEPS:
        friend.lab.ask(friend_from)
        host.lab.ask(host_from)
        wait_quiet(host, friend, 7)   # the friend's place is attached within 0.5 s of them being there
        before = len(host.log_text())
        if friend_to:
            friend.lab.ask(friend_to)
        if host_to:
            host.lab.ask(host_to)
        time.sleep(1)
        end = time.time() + FRIENDSTAYS_ARRIVE
        near, row = standin_with_friend(host)
        while not near and time.time() < end:
            wait_quiet(host, friend, 0.2)
            near, row = standin_with_friend(host)
        away, looks, worst = 0, 0, ""
        end = time.time() + FRIENDSTAYS_WATCH
        while near and time.time() < end:
            wait_quiet(host, friend, 0.1)
            looks += 1
            here, row = standin_with_friend(host)
            if not here:
                away += 1
                worst = worst or row
        ref = next(iter(parse_items(host.lab.ask("labstate standins")).values()), {}).get("ref", ref)
        sent = len(re.findall(rf"the game put .*\({ref}\) next to us when we arrived; put it back",
                              host.log_text()[before:]))
        steps.append({"step": what, "arrived": near, "looks": looks, "away": away, "sent_back": sent})
        print(f"{what}: {steps[-1]} {worst}", flush=True)
        if not near:
            bad.append(f"{what}: never beside the friend ({row})")
        elif away or sent:
            bad.append(f"{what}: away in {away} of {looks} looks, sent back {sent} times ({worst})")
        if near and friend_to and args.shots:
            friendstays_shots(host, friend, args, what)
    log = host.log_text()
    args.extra["far_attached"] = {"interiors": len(re.findall(r"Far interiors: [0-9A-F]{8} attached for", log)),
        "cells": len(re.findall(r"Far cells: cell -?\d+, -?\d+ attached around", log))}
    watch.compared.add("friendstays")
    if not all(args.extra["far_attached"].values()):
        raise Failure(f"the host's game ran no far place: nothing was tested ({args.extra['far_attached']})")
    if bad:
        raise Failure(f"{len(bad)} of {len(steps)} steps failed: " + " | ".join(bad))


FOLLOW_START = "cow WastelandNV 7 7"
FOLLOW_TRIPS = ("cow WastelandNV -18 3", "coc GSDocMitchellHouse", "cow WastelandNV 10 -7")   # one after the other
FOLLOW_LEFT = 8     # seconds the friend stays behind
FOLLOW_ARRIVE = 15  # seconds after the friend followed in which the companions must be there


def scenario_companionsfollow(host, friend, args, watch):
    """The companions only the host saw (session of 2026-12-23, mark 1): the host travels and its companions come along,
    so the friend's game switches its own off where they stood; the friend follows. They must then be beside both players
    in the friend's game too. --leave-hidden on: as it was, they stay off until the friend is back at the old place."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    print("friend:", friend.lab.ask(f"leavehidden {args.leave_hidden}"), flush=True)
    host.lab.ask("farareas on")
    host.lab.ask("tcai")
    keys, trips, bad = (VERONICA, COMPANION), args.extra.setdefault("companionsfollow", []), []

    def there(copy, ref):
        rows = parse_items(copy.lab.ask("labstate npcs"))
        me, v = next((r for k, r in rows.items() if k.startswith("me ")), None), rows.get(f"npc {ref}")
        if not me or not v or not v.get("pos") or v.get("on") == "0" or v.get("space") != me["space"]:
            return False
        a, b = ([float(n) for n in r["pos"].split(",")][:2] for r in (me, v))
        return math.dist(a, b) < 3000

    def with_host():
        for c in (host, friend):   # a companion that arrives greets its player, and the open screen stops everything
            c.lab.ask("closemenu")
        return all(there(host, r) for r in keys)

    def go(copy, to):
        """Sent there and arrived: until then everyone still stands together at the old place."""
        start = len(copy.log_text())
        copy.lab.ask(to)
        if not wait_until(lambda: re.search(r"We went (to|through a door to) place", copy.log_text()[start:]), 30):
            raise Failure(f"test setup: {to}: a player never arrived")

    for c in (host, friend):
        c.lab.ask(FOLLOW_START)
    wait_quiet(host, friend, 8)
    # not beside the host: a companion greets the nearest player, and stays with a friend it talked to
    me = next(r for k, r in parse_items(friend.lab.ask("labstate npcs")).items() if k.startswith("me "))
    friend.lab.ask(f"player.setpos x {float(me['pos'].split(',')[0]) + 1500:.0f}")
    wait_quiet(host, friend, 2)
    for ref in keys:
        for line in ("enable", "moveto player", "setplayerteammate 1"):
            host.lab.ask(f"on {ref} {line}")
    if not wait_until(lambda: all(there(c, r) for c in (host, friend) for r in keys), 20):
        raise Failure("test setup: the companions never stood beside both players")
    for _ in range(6):   # their greetings done
        with_host()
        wait_quiet(host, friend, 1)
    for to in FOLLOW_TRIPS:
        with_host()
        mark = len(friend.log_text())
        go(host, to)
        came = bool(wait_until(with_host, 10))
        wait_quiet(host, friend, FOLLOW_LEFT)
        if not with_host():   # they may walk out again, or follow the friend they talked to: fetched, they stand there too
            for r in keys:
                host.lab.ask(f"on {r} moveto player")
            wait_until(with_host, 10)
        hidden = sum(f"({r}) is out of our view in the host's game" in friend.log_text()[mark:] for r in keys)
        go(friend, to)
        _, took = wait_for(host, friend, FOLLOW_ARRIVE, lambda: all(there(friend, r) or not there(host, r) for r in keys))
        with_host()
        wait_quiet(host, friend, 5)   # and they stay
        seen = {r: (there(host, r), there(friend, r)) for r in keys}   # in the host's game, in the friend's
        trips.append({"trip": to, "came_along": came, "hidden": hidden, "seconds": took, "host, friend": seen})
        print(f"trip: {trips[-1]}", flush=True)
        if any(h and not f for h, f in seen.values()):
            bad.append(f"{to}: with the host, not in the friend's game: {[r for r, (h, f) in seen.items() if h and not f]}")
    watch.compared.add("companionsfollow")
    if sum(bool(t["hidden"]) and any(h for h, _ in t["host, friend"].values()) for t in trips) < 1:
        raise Failure("no companion switched off as the host left was with the host again: nothing was tested")
    if bad:
        raise Failure(" | ".join(bad))


# npcgap: the host's cell, then the friend's, three cells apart: just past the host's own grid (5 by 5). The first is
# the Boomer gate of 2026-12-21, the guard's home cell being 8, 31
NPCGAP_SPOTS = [((7, 34), (8, 31)), ((19, 22), (22, 22)), ((10, -7), (10, -10))]
NPCGAP_NEAR = 4096      # units: held NPCs this close count as next to the friend
NPCGAP_SETTLE = 12      # seconds after both arrived; the cells around a friend come one each half second


def held_near(friend, reach=NPCGAP_NEAR):
    """The friend's NPCs held still, not switched off, within reach: {ref: (name, distance, the host's answer)}."""
    rows = parse_items(friend.lab.ask("labstate held"))
    return {k.split(" ")[1]: (v.get("name"), v.get("dist"), v.get("answer")) for k, v in rows.items()
            if v.get("hidden") == "0" and 0 <= float(v.get("dist", "-1")) <= reach}


def two_players(host, friend, args):
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        print(f"{c.role}:", c.lab.ask(f"oldnpcs {args.old_npcs}"), flush=True)
    host.lab.ask("farareas on")


def scenario_npcgap(host, friend, args, watch):
    """Frozen NPCs next to the friend (2026-12-21, finding 4): the friend stands three cells from the host, where
    neither the host's own grid nor the far cells reached. Also with the host going ahead through the friend's cell
    and the friend following later, as at the Boomer gate."""
    two_players(host, friend, args)
    bad, steps = [], args.extra.setdefault("npcgap", [])
    cases = [(h, f, False) for h, f in NPCGAP_SPOTS] + [(*NPCGAP_SPOTS[0], True)]
    for (hx, hy), (fx, fy), ahead in cases:
        what = f"host at {hx}, {hy}, friend at {fx}, {fy}" + (", the host gone ahead" if ahead else "")
        if ahead:
            friend.lab.ask("coc GSDocMitchellHouse")
            host.lab.ask(f"cow WastelandNV {fx} {fy}")
            wait_quiet(host, friend, 6)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        if ahead:
            wait_quiet(host, friend, 5)
        friend.lab.ask(f"cow WastelandNV {fx} {fy}")
        wait_quiet(host, friend, NPCGAP_SETTLE)
        always, end = None, time.time() + 5
        while time.time() < end:
            wait_quiet(host, friend, 0.5)
            now = held_near(friend)
            always = now if always is None else {k: now[k] for k in always if k in now}
        shown = sum(1 for k, v in parse_items(friend.lab.ask("labstate npcs")).items()
                    if k.startswith("npc ") and v.get("shown") == "1" and v.get("dead") == "0")
        steps.append({"where": what, "held": always, "npcs_near": shown})
        print(f"{what}: {len(always)} held still near the friend of {shown}: {always}", flush=True)
        if always:
            bad.append(f"{what}: {len(always)} held {always}")
    watch.compared.add("npcgap")
    if not any(s["npcs_near"] for s in steps):
        raise Failure("no living NPC near the friend anywhere: nothing was tested")
    if bad:
        raise Failure(f"{len(bad)} of {len(steps)} places with frozen NPCs: " + " | ".join(bad))


# npccopy: an NPC that exists only while its own cell is loaded (0015E94D, a centaur of cell -2, 0; one of the six
# missing on 2026-12-21), the host beside it and the friend where that cell isn't loaded
NPCCOPY_REF = "0015E94D"
NPCCOPY_HOME = (-2, 0)
NPCCOPY_FRIEND = (4, 0)


def wait_for(host, friend, seconds, look):
    """look() until it gives something true: (that, seconds taken), or (None, seconds)."""
    start = time.time()
    while time.time() - start < seconds:
        got = look()
        if got:
            return got, round(time.time() - start, 1)
        wait_quiet(host, friend, 0.2)
    return None, seconds


def scenario_npccopy(host, friend, args, watch):
    """NPCs one player has and the other doesn't (2026-12-21, finding 4). An NPC walks up to the friend whose own cell
    the friend's game hasn't loaded: a copy must stand in for it, and go once the friend's own is loaded. Then the
    host's game switches off an NPC near the friend: the friend's must go too, and come back with the host's."""
    two_players(host, friend, args)
    seen = args.extra.setdefault("npccopy", {})
    key = f"npc {NPCCOPY_REF}"

    def ours(copy=None):
        """The friend's row of it while it stands where the host's does; with copy, only a copy or only its own."""
        f = parse_items(friend.lab.ask("labstate npcs")).get(key)
        h = parse_items(host.lab.ask("labstate npcs")).get(key)
        if not f or not h or f.get("there") == "0" or f.get("on") == "0" or f.get("space") != h.get("space"):
            return None
        a, b = ([float(v) for v in r["pos"].split(",")] for r in (f, h))
        if math.hypot(a[0] - b[0], a[1] - b[1]) > POS_TOLERANCE:
            return None
        return f if copy is None or f["local"].startswith("FF") == copy else None

    def gone():
        """Nothing of it stands in the friend's game, neither its own nor a copy, whichever part of the mod did it."""
        f = parse_items(friend.lab.ask("labstate npcs")).get(key)
        return "gone" if not f or f.get("there") == "0" or f.get("on") == "0" else None

    def bring():
        """The host's game moves it to the friend's character, where it stays: the test is about it being there."""
        who = next(iter(parse_items(host.lab.ask("labstate standins")).values()), {})
        if not who.get("ref"):
            raise Failure("test setup: the host's game has no character for the friend")
        said = [host.lab.ask(f"on {NPCCOPY_REF} {line}") for line in ("setrestrained 1", f"moveto {who['ref']}")]
        wait_quiet(host, friend, 1)
        row = parse_items(host.lab.ask("labstate npcs")).get(key)
        print("host brings it to the friend:", said, row, "friend's character at", who.get("pos"), flush=True)
        if not row or math.dist([float(v) for v in row["pos"].split(",")][:2],
                                [float(v) for v in who["pos"].split(",")][:2]) > 600:
            raise Failure(f"test setup: the host's {NPCCOPY_REF} isn't beside the friend's character ({said}, {row})")

    friend.lab.ask("cow WastelandNV {} {}".format(*NPCCOPY_FRIEND))
    host.lab.ask("cow WastelandNV {} {}".format(*NPCCOPY_HOME))
    wait_quiet(host, friend, 10)
    bring()
    row, took = wait_for(host, friend, 12, lambda: ours(copy=True))
    seen["copy"] = {"seconds": took, "row": row}
    print("the friend's copy:", seen["copy"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} is next to the friend in the host's game and not in the friend's after {took} s")
    # its own cell loads for the friend: their own takes over. The host's goes home first: left in the friend's far area,
    # it is unloaded with it when the friend leaves. 1800 units from the host: nearer, the mod takes it for the game's own
    # mistake (kOntoPlayer) and puts it back
    print("host's goes home:", host.lab.ask(f"on {NPCCOPY_REF} moveto player 1800"), flush=True)
    friend.lab.ask("cow WastelandNV {} {}".format(*NPCCOPY_HOME))
    wait_quiet(host, friend, 8)
    bring()
    row, took = wait_for(host, friend, 12, lambda: ours(copy=False))
    seen["own"] = {"seconds": took, "row": row}
    print("the friend's own:", seen["own"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} was not taken over by the friend's own within {took} s")
    # switched off in the host's game
    host.lab.ask(f"on {NPCCOPY_REF} disable")
    row, took = wait_for(host, friend, 15, gone)
    seen["off"] = {"seconds": took, "gone": bool(row)}
    print("switched off:", seen["off"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} is switched off in the host's game and still stands in the friend's after {took} s")
    host.lab.ask(f"on {NPCCOPY_REF} enable")
    row, took = wait_for(host, friend, 15, ours)
    seen["on"] = {"seconds": took, "row": row}
    print("switched on again:", seen["on"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} is back in the host's game and not in the friend's after {took} s")
    # the same while the friend is away: they come back to a place whose NPC the host has switched off meanwhile
    friend.lab.ask("cow WastelandNV {} {}".format(*NPCCOPY_FRIEND))
    wait_quiet(host, friend, 6)
    host.lab.ask(f"on {NPCCOPY_REF} disable")
    wait_quiet(host, friend, 3)
    friend.lab.ask("cow WastelandNV {} {}".format(*NPCCOPY_HOME))
    wait_quiet(host, friend, 6)
    row, took = wait_for(host, friend, 15, gone)
    seen["off_while_away"] = {"seconds": took, "gone": bool(row)}
    print("switched off while the friend was away:", seen["off_while_away"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} was switched off while the friend was away and still stands there after {took} s")
    host.lab.ask(f"on {NPCCOPY_REF} enable")
    row, took = wait_for(host, friend, 15, ours)
    seen["on_after_away"] = {"seconds": took, "row": row}
    print("and on again:", seen["on_after_away"], flush=True)
    if not row:
        raise Failure(f"{NPCCOPY_REF} is back in the host's game and not in the friend's after {took} s (away)")
    check_put_backs(host, args)
    watch.compared.add("npccopy")


ONLYHERE_SECONDS = 25   # the friend asks every 10 s about the ones it holds
ONLYHERE_FAR = (7, 7)


def scenario_onlyhere(host, friend, args, watch):
    """An enemy only the friend sees (session of 2026-12-23, marks 4 and 6): the host's game doesn't have an NPC at all
    though its cell is loaded, as when its levelled list gave nothing there. Here the host's game acts as if it had none (the
    lab's "nothere": not shared, and not there when asked). The friend's own must go. --keep-only-here on: as it was, it stays, and then the check for
    differences must say so."""
    two_players(host, friend, args)
    print("friend:", friend.lab.ask(f"keeponlyhere {args.keep_only_here}"), flush=True)
    key, seen = f"npc {NPCCOPY_REF}", args.extra.setdefault("onlyhere", {})
    home, far = ("cow WastelandNV %d %d" % c for c in (NPCCOPY_HOME, ONLYHERE_FAR))
    friend.lab.ask(far)
    host.lab.ask(home)
    wait_quiet(host, friend, 8)
    if key not in parse_items(host.lab.ask("labstate npcs")):
        raise Failure(f"test setup: the host's game has no {NPCCOPY_REF}")
    print("the host's goes:", host.lab.ask(f"nothere {NPCCOPY_REF}"), flush=True)
    wait_quiet(host, friend, 2)
    host.lab.ask(far)
    wait_quiet(host, friend, 6)
    marks = {c: len(c.log_text()) for c in (host, friend)}
    host.lab.ask(home)
    wait_quiet(host, friend, 6)
    friend.lab.ask(home)

    def alive_here():
        """The friend's own stands there, held still and not switched off."""
        f = parse_items(friend.lab.ask("labstate held")).get(f"held {NPCCOPY_REF}")
        return bool(f and f.get("hidden") == "0")

    end, stood = time.time() + ONLYHERE_SECONDS, 0
    while time.time() < end:
        wait_quiet(host, friend, 1)
        stood += alive_here()
    held = f"({NPCCOPY_REF}) is near us but the host's game doesn't share it" in friend.log_text()[marks[friend]:]
    said = re.findall(rf"a friend holds {NPCCOPY_REF} still: here it is ([^;]*);", host.log_text()[marks[host]:])
    told = re.findall(rf"Desync: NPC {NPCCOPY_REF} .*", friend.log_text()[marks[friend]:])
    seen.update({"held": held, "host_said": said, "seconds_it_stood": stood, "still_there": alive_here(), "check_said": told[:2]})
    print("onlyhere:", seen, flush=True)
    watch.compared.add("onlyhere")
    if not held or not any("though its cell is loaded" in s for s in said):
        raise Failure(f"the friend never held one the host's game doesn't have: nothing was tested ({seen})")
    if seen["still_there"]:
        raise Failure(f"{NPCCOPY_REF} isn't in the host's game and still stands in the friend's; the check said {told[:1]}")


# The session's own scorpion, at home in cell -5, 0, which the start save doesn't load. The loaded cells follow a walking
# player only some 2000 units past a cell's border (a jump moves them at once): the friend walks west from cell -2, 0 to
# 1100 units inside the next, and what its game has loaded still ends at x -16384
EDGE_REF = "000F0A7E"
EDGE_HOME, EDGE_FRIEND = (-5, 0), (-2, 0)
EDGE_FRIEND_X, EDGE_STEP = -9300, 300
EDGE_NPC_AT = (-16800, 2000)      # its own cell, 7500 units from the friend: near enough to be shown, not loaded
EDGE_GRID = "centre=-2,0 half=2 cell=-3,0"
EDGE_SECONDS = 15


def scenario_edgecopies(host, friend, args, watch):
    """An enemy just outside the friend's loaded cells (session of 2026-12-23, scorpions): no copy may be made there, as
    the game unloads it at once and each comes back once the friend walks up. --lose-copies on: as it was."""
    two_players(host, friend, args)
    seen = args.extra.setdefault("edgecopies", {})
    lost = stand_at_edge(host, friend, seen, args.lose_copies)
    extra = walk_up(host, friend)
    seen["extra"] = len(extra)
    print("after the friend walked up:", len(extra), "extra held:", extra[:5], flush=True)
    watch.compared.add("edgecopies")
    if lost > 1 or extra:
        raise Failure(f"{lost} copies lost at the edge and {len(extra)} extra NPCs stand in the friend's game")


def walk_up(host, friend):
    """The friend goes to where the enemy walks: the NPCs made while playing that its game then holds still there."""
    friend.lab.ask("cow WastelandNV %d %d" % EDGE_HOME)
    wait_quiet(host, friend, 12)
    return [k for k in parse_items(friend.lab.ask("labstate held")) if "FF" in k]


def stand_at_edge(host, friend, seen, lose):
    """The host's enemy stands just outside what the friend's game has loaded; how many copies of it were lost there."""
    print("friend:", friend.lab.ask(f"losecopies {lose}"), flush=True)
    key = f"npc {EDGE_REF}"

    def me():
        rows = parse_items(friend.lab.ask("labstate npcs"))
        return [float(v) for v in next(v for k, v in rows.items() if k.startswith("me "))["pos"].split(",")]

    def own():
        return "no such" not in friend.lab.ask(f"on {EDGE_REF} getrestrained")

    friend.lab.ask("cow WastelandNV %d %d" % EDGE_FRIEND)
    host.lab.ask("cow WastelandNV %d %d" % EDGE_HOME)
    wait_quiet(host, friend, 10)

    def put():
        return [host.lab.ask(f"on {EDGE_REF} {w}") for w in ("setrestrained 1", *(f"setpos {a} {v}" for a, v in
                                                                                  zip("xy", EDGE_NPC_AT)))]

    print("the host's stands at the edge:", put(), flush=True)
    has = {"before the walk": own()}
    x = me()[0]
    while x > EDGE_FRIEND_X:
        x = max(x - EDGE_STEP, EDGE_FRIEND_X)
        friend.lab.ask(f"player.setpos x {x:.0f}")
        wait_quiet(host, friend, 0.6)
    # the game loads the next cells ahead of a walking player, without attaching them: let go of again, or the enemy's
    # own is there and no copy is called for
    has["after it"] = own()
    start = len(friend.log_text())
    friend.lab.ask("pcb")
    has["purged"] = own()
    grid = friend.lab.ask("labstate grid")
    for _ in range(EDGE_SECONDS // 3):   # it walks off at times, restrained or not
        put()
        wait_quiet(host, friend, 3)
    row = parse_items(host.lab.ask("labstate npcs")).get(key)
    at = [float(v) for v in (row or {"pos": "0,0,0"})["pos"].split(",")]
    said = friend.log_text()[start:]
    lost = said.count(f"our copy of {EDGE_REF} is gone; making another")
    seen.update({"host": row, "friend_at": me(), "lost": lost, "own": has, "grid": (grid, friend.lab.ask("labstate grid"))})
    seen["apart"] = round(math.dist(at[:2], seen["friend_at"][:2]))
    print("edgecopies:", seen, flush=True)
    if not row or not 7000 < seen["apart"] < 7900 or not all(EDGE_GRID in g for g in seen["grid"]):
        raise Failure(f"test setup: the host's isn't at the edge of what the friend's game has loaded ({seen})")
    if not re.search(rf"the host's {EDGE_REF} .*isn't in our game", said):
        raise Failure(f"test setup: the friend's game has its own {EDGE_REF}, so no copy is called for")
    return lost


LEFTCOPIES_SAVE = "nvtest-leftcopies"
LEFTCOPIES_FORGOTTEN = r"NPCs: switched off (\d+) copies of the host's NPCs an earlier version left"
LEFTCOPIES_NOTED = r"a copy of ours the game had unloaded, is back: switched off"
LEFTCOPIES_OTHER = "001689C1"     # another kind, that only the friend has there: it must stay


def scenario_leftcopies(host, friend, args, watch):
    """Lost copies in a friend's save (session of 2026-12-23: 300 scorpions). First as an older version left them, with
    nothing in the save to say so, then noted in the save. After a load they must go once the friend is near them; the
    save made then has none switched on, and another NPC the friend alone has stays. --lose-copies on: they stay."""
    two_players(host, friend, args)
    seen = args.extra.setdefault("leftcopies", {})

    def save_and_rejoin(name):
        print("host saves:", host.lab.ask(f'save "{name}"'), flush=True)
        friend.wait_log(rf'ours is saved \(".*{name}"\)', 90, "the friend's save that goes with the host's")
        save = next(f for f in friend.saves.rglob("Co-op - *.fos") if f.stem.endswith(name))
        rejoin(host, friend, args, save=save.stem, first=f"losecopies {args.lose_copies}")
        two_players(host, friend, args)
        host.lab.ask("tgm")     # it still had it on

    def switched_off(case):
        said = LEFTCOPIES_FORGOTTEN if case == "forgotten" else LEFTCOPIES_NOTED
        return sum(int(n) if n.isdigit() else 1 for n in re.findall(said, friend.log_text()))

    def look(case, at, step):
        """Where the copies stand, after a load there: how many still do, and how many were switched off."""
        held = walk_up(host, friend)
        at[step] = {"held": held, "switched_off": switched_off(case)}
        print(f"leftcopies, {case}, {step}:", len(held), "held,", at[step]["switched_off"], "switched off", flush=True)
        return at[step]

    for case in ("forgotten", "noted"):
        at = seen.setdefault(case, {})
        if case == "noted":     # from the start again: by now the friend's game has its own there
            host.lab.ask("coc GSDocMitchellHouse")
            rejoin(host, friend, args)
            two_players(host, friend, args)
            host.lab.ask("tgm")     # it still had it on
            wait_quiet(host, friend, 12)    # gone from there too soon after the load, it fell through the land
        lost = stand_at_edge(host, friend, at, "on")
        if lost < 10:
            raise Failure(f"test setup: only {lost} copies were lost ({at})")
        if case == "forgotten":     # they stand there, as in the session, and that is saved
            extra = len(walk_up(host, friend))
            if extra < 10:
                raise Failure(f"test setup: only {extra} of the {lost} lost copies came back")
        else:                       # saved while they are unloaded, and carried on in the next save
            friend.lab.ask("losecopies off")
            wait_quiet(host, friend, 3)
            save_and_rejoin(f"{LEFTCOPIES_SAVE}-{case}-away")
            walk_up(host, friend)
        save_and_rejoin(f"{LEFTCOPIES_SAVE}-{case}")
        friend.lab.ask(f"losecopies {args.lose_copies}")
        first = look(case, at, "first load")
        if first["held"] or first["switched_off"] < 10:
            raise Failure(f"{case}: {len(first['held'])} of the {lost} lost copies stand there after the load, "
                          f"{first['switched_off']} switched off")
        print("the friend's own:", friend.lab.ask(f"player.placeatme {LEFTCOPIES_OTHER} 1"), flush=True)
        wait_quiet(host, friend, 3)
        save_and_rejoin(f"{LEFTCOPIES_SAVE}-{case}-after")
        friend.lab.ask(f"losecopies {args.lose_copies}")
        second = look(case, at, "second load")
        if len(second["held"]) != 1 or second["switched_off"]:
            raise Failure(f"{case}: after the second load {len(second['held'])} are held, not the friend's own one, or "
                          f"more were switched off ({second})")
        print("away with it:", friend.lab.ask(f"on {second['held'][0].split()[-1]} disable"), flush=True)
    watch.compared.add("leftcopies")


COPYDOOR_S = 15
COPYDOOR_FROM, COPYDOOR = "HiddenValley01", "000D77D4"     # the bunker's first level, and the door to its second


def scenario_copydoor(host, friend, args, watch):
    """A copy of the host's NPC beside a door that leads away (session of 2026-12-23: ten copies of one scribe in two
    seconds); between two interiors, as outdoors the game keeps it. The copy's own AI goes to use the door while the
    host's NPC stays: it must stay too. --copy-doors on: as it was. The players themselves still leave through it."""
    two_players(host, friend, args)
    print("friend:", friend.lab.ask(f"copydoors {args.copy_doors}"), flush=True)
    seen = args.extra.setdefault("copydoor", {})
    for c in (host, friend):
        c.lab.ask(f"coc {COPYDOOR_FROM}")
    wait_quiet(host, friend, 8)

    def copy():
        rows = parse_items(friend.lab.ask("labstate npcs"))
        return next(((k.split()[1], r["local"]) for k, r in rows.items() if k.startswith("npc FF") and r.get("there") != "0"
                     and r.get("on") != "0" and r.get("dead") == "0" and r.get("local", "").startswith("FF")), None)

    print("friend:", friend.lab.ask(f"copydoors use {COPYDOOR}"), flush=True)
    start = len(friend.log_text())
    print("host spawns:", host.lab.ask(f"player.placeatme {LEVELLED_BASES[0]} 1"), flush=True)
    until = time.time() + COPYDOOR_S
    while time.time() < until:   # rooms nobody is in are unloaded, as in a long session
        friend.lab.ask("pcb")
        wait_quiet(host, friend, 0.3)
    friend.lab.ask("copydoors use 0")
    log = friend.log_text()[start:]
    lost = len(re.findall(r"our copy of [0-9A-F]{8} is gone; making another", log))
    left = sum(a != b for a, b in re.findall(rf"used the door {COPYDOOR}: .*cell ([0-9A-F]+) > ([0-9A-F]+)", log))
    seen.update({"door": COPYDOOR, "left": left, "lost": lost, "said": friend.lab.ask(f"copydoors {args.copy_doors}"), "at_the_end": copy()})
    print("copydoor:", seen, flush=True)
    watch.compared.add("copydoor")
    if left or lost or not seen["at_the_end"]:
        raise Failure(f"a copy left through the door {left} times and was made anew {lost} times: {seen}")
    if "(0 stopped)" in seen["said"]:
        raise Failure(f"test setup: no copy went to use the door ({seen})")
    before = space_of(friend)
    friend.lab.ask(f"activate {COPYDOOR}")
    wait_quiet(host, friend, 8)
    after = space_of(friend)
    print("the friend itself:", before, "->", after, flush=True)
    if before == after:
        raise Failure("the friend can't leave through the door")


AWAY_SPOTS = [("TheStripWorldNew", 0, 0), ("FreesideWorld", 0, 0)]
AWAY_TOLD = "told our player: Co-op: the host's game isn't running this area"
AWAY_OVER = "told our player: Co-op: the host's game is running this area now"


def scenario_awaymessage(host, friend, args, watch):
    """The friend alone in another outdoor area: told once that the host's game doesn't run it, and again when the host
    has come. Nothing is said where the host's game does run the friend's place."""
    two_players(host, friend, args)
    seen = args.extra.setdefault("awaymessage", [])
    host.lab.ask("secondworld off")   # or the host's game runs these places, and there is nothing to say
    mark = len(friend.log_text())
    host.lab.ask("cow WastelandNV 10 -7")
    friend.lab.ask("cow WastelandNV 19 22")
    wait_quiet(host, friend, 25)
    if AWAY_TOLD in friend.log_text()[mark:]:
        raise Failure("said in a far area the host's game does run")
    for world, x, y in AWAY_SPOTS:
        mark = len(friend.log_text())
        friend.lab.ask(f"cow {world} {x} {y}")
        _, took = wait_for(host, friend, 45, lambda: AWAY_TOLD in friend.log_text()[mark:])
        step = {"where": f"{world} {x}, {y}", "held": len(held_near(friend, 20000)), "told_after": took,
                "told": friend.log_text()[mark:].count(AWAY_TOLD)}
        seen.append(step)
        host.lab.ask(f"cow {world} {x} {y}")
        over, step["over_after"] = wait_for(host, friend, 45, lambda: AWAY_OVER in friend.log_text()[mark:] or
                                            not held_near(friend, 20000))
        print("awaymessage:", step, flush=True)
        if step["told"] != 1 or not over:
            raise Failure(f"told {step['told']} times, over: {bool(over)}: {step}")
        host.lab.ask("cow WastelandNV 10 -7")
        wait_quiet(host, friend, 3)
    watch.compared.add("awaymessage")
STRIP, FREESIDE = "13B308", "10BEEA"


class SecondWorldLook:
    """The outdoor world the host's game runs for a friend: who is in it, who fell, and what the friend still holds."""

    def __init__(self, host, friend, rows):
        self.host, self.friend, self.rows, self.bad, self.first = host, friend, rows, [], {}

    def __call__(self, label, world=None):
        """world: the one that should run now, "" for none; the friend should hold nobody near them while one runs."""
        reply = self.host.lab.ask("labstate world2")
        head, _, _ = reply.partition(" ; ")
        got = dict(re.findall(r"(\w+)=(\S+)", head))
        if "space" not in got:
            raise Failure(f"no second outdoor world in this build: {reply[:200]}")
        actors = {k.split(" ")[1]: v for k, v in parse_items(reply).items() if k.startswith("actor ")}
        spot = {r: tuple(float(n) for n in v["pos"].split(",")) for r, v in actors.items() if v["ours"] == "1"}
        for row in parse_items(self.host.lab.ask("labstate standins")).values():
            spot.pop(row.get("ref"), None)   # the friend's own character: it comes down with them
        for r, at in spot.items():
            self.first.setdefault(r, at)
        # straight down: someone who walks down a hill gets further along than down
        fell = [r for r, at in spot.items() if self.first[r][2] - at[2] > max(400,
                math.hypot(at[0] - self.first[r][0], at[1] - self.first[r][1]))]
        moved = [r for r, at in spot.items() if abs(at[0] - self.first[r][0]) + abs(at[1] - self.first[r][1]) > 64]
        near = held_near(self.friend, 4096)
        step = {"at": label, "space": got["space"], "cells": int(got["cells"]), "free_mb": int(got["free"]),
                "step_ms": got["step_ms"], "most_ms": got["most_ms"], "actors": len(spot),
                "loaded": sum(v["loaded"] == "1" for v in actors.values()), "moved": len(moved), "fell": fell,
                "combat": [r for r, v in actors.items() if v["combat"] == "1"], "held_near": len(near),
                "held": len(held_near(self.friend, 20000)),
                "water": " ".join(f"{k}={got.get(k)}" for k in ("listed", "no3d", "twice", "taken_out")),
                "physics": " ".join(f"{k}={got.get(k)}" for k in ("heap", "heap_blocks", "heap_ms", "heap_most_ms", "bodies",
                                                                  "bodies_none", "bodies_wrong", "bodies_odd", "chars",
                                                                  "chars_none", "chars_wrong", "guard", "freed", "held_kb", "stale", "skeletons",
                                                                  "twice", "sizes", "misfilled", "sweep", "sweep_broken",
                                                                  "sweep_strangers", "sweep_met", "other_world",
                                                                  "outdated"))}
        self.rows.append(step)
        if got.get("no3d", "0") != "0" or got.get("twice", "0") != "0":   # the crash at +477A3A
            self.bad.append(f"{label}: water listed twice or with no 3D: {step['water']}")
        if any(got.get(k, "0") != "0" for k in ("stale", "twice", "sizes", "misfilled")):
            self.bad.append(f"{label}: freed physics memory used again: {step['physics']}")
        if got.get("heap") == "damaged" or got.get("bodies_wrong", "0") != "0" or got.get("chars_wrong", "0") != "0":
            self.bad.append(f"{label}: Havok's memory, or something in the wrong physics world: {step['physics']}")
        print("second area:", step, flush=True)
        if fell:
            self.bad.append(f"{label}: fell {fell}")
        if strays := [k.split(" ")[1] for k in parse_items(reply) if k.startswith("stray ")]:
            self.bad.append(f"{label}: beside the host instead of in the second world: {strays}")
        if world is not None and int(got["space"], 16) != int(world or "0", 16):
            self.bad.append(f"{label}: runs {got['space']}, not {world or 'none'}")
        if world and near:
            self.bad.append(f"{label}: the friend still holds {near} beside them")
        return step


GATE_PHASES = ("idle", "waiting", "asking", "bringing", "started", "stopped")
GATE_WHY = ("", "said no", "no answer", "fighting", "down", "loading", "no place", "waited too long", "called off",
            "left", "not there")


def gate(copy, number=0):
    """What a game knows of the scenes that take everyone, and of one of them ("gate")."""
    for _ in range(20):   # no whole answer while its game stands in a loading screen
        head, *rows = copy.lab.ask("gate").split(" | ")
        if len(rows) > number:
            break
        time.sleep(1)
    else:
        raise Failure(f"{copy.role}: no whole answer about gate {number}: {head!r}")
    out = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", head)}
    out |= {k: v if k == "ref" else int(v) for k, v in re.findall(r"(\w+)=(\w+)", rows[number])}
    out["phase"], out["why"] = GATE_PHASES[out["phase"]], GATE_WHY[out["why"]]
    return out


def no_level_ups(*copies):
    """A quest's XP would bring up the level-up screen. No one is there to click it, and the scene waits behind it."""
    for c in copies:
        for setting in ("iXPBase", "iXPBumpBase"):
            c.lab.ask(f"setgs {setting} 100000")


def scenario_gatedeadmoney(host, friend, args, watch):
    """Dead Money's start takes both. The friend steps into the bunker's gas with the host in the Mojave: the host says
    no, then the friend calls it off, and nothing happens to either. Then the host says yes: both end up in the villa,
    both have their items in the locker."""
    two_players(host, friend, args)
    steps, bad = args.extra.setdefault("gatedeadmoney", []), []

    def note(what, ok, **seen):
        steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"gatedeadmoney: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            bad.append(f"{what}: {seen}")

    def me(copy):
        return next(v for k, v in parse_items(copy.lab.ask("labstate npcs")).items() if k.startswith("me "))

    def phase(copy, *names, seconds=20):
        got, _ = wait_for(host, friend, seconds, lambda: gate(copy)["phase"] in names)
        return bool(got)

    trigger = gate(host)["ref"]
    if trigger == "00000000":
        raise Failure("Dead Money isn't in this test copy: nothing was tested")
    quest = trigger[:2] + "005229"
    no_level_ups(host, friend)
    host.lab.ask("secondworld on")
    host.lab.ask(SECOND_HOST)
    friend.lab.ask("coc SLBoSBunkerINT")
    host.lab.ask(f"setstage {quest} 10")
    wait_quiet(host, friend, 10)
    note("the script waits in both games", all(gate(c)["on"] and gate(c)["held"] for c in (host, friend)),
         host=gate(host), friend=gate(friend))
    items = {c.role: player_items(c) for c in (host, friend)}
    spots = {c.role: me(c)["space"] for c in (host, friend)}

    def untouched(what):
        now = {c.role: me(c)["space"] for c in (host, friend)}
        note(what, now == spots and quest_stage(host, quest) == 10 and
             all(player_items(c) == items[c.role] for c in (host, friend)), places=now, stage=quest_stage(host, quest))

    def step_in():
        friend.lab.ask("coc SLBoSBunkerINT")
        wait_quiet(host, friend, 4)
        friend.lab.ask(f"player.moveto {trigger}")

    step_in()
    note("the host is asked", phase(host, "asking") and wait_for(host, friend, 5, lambda: gate(host)["box"])[0],
         host=gate(host), friend=gate(friend))
    untouched("nothing happens while it asks")
    host.lab.ask("gatebutton 1")
    note("the host says no", phase(friend, "stopped") and gate(friend)["why"] == "said no", friend=gate(friend))
    wait_quiet(host, friend, 4)
    note("it doesn't ask again by itself", gate(friend)["phase"] == "stopped", friend=gate(friend))
    untouched("nothing happened after the no")

    step_in()
    note("asked again after stepping in again", phase(host, "asking") and
         wait_for(host, friend, 5, lambda: gate(friend)["box"])[0], friend=gate(friend))
    friend.lab.ask("gatebutton 0")
    note("the friend calls it off", phase(host, "stopped") and gate(host)["why"] == "called off", host=gate(host))
    untouched("nothing happened after calling it off")

    step_in()
    note("asked a third time", phase(host, "asking") and wait_for(host, friend, 5, lambda: gate(host)["box"])[0],
         host=gate(host))
    for c in (host, friend):   # the host's intro moves the host; the friend comes by the group's own way
        c.lab.ask("grouptravel on")
    host.lab.ask("gatebutton 0")
    note("it starts with both there", phase(host, "started", seconds=100), host=gate(host), friend=gate(friend))
    # stage 100 also stops the quest, which then reads -1
    note("the quest goes on", wait_for(host, friend, 20, lambda: quest_stage(host, quest) in (100, -1) and
         quest_stage(friend, quest) in (100, -1))[0], host=quest_stage(host, quest), friend=quest_stage(friend, quest))

    def there():
        a, b = me(host)["space"], me(friend)["space"]
        return a == b == trigger[:2] + "000BAC"
    # the slides take 105 s
    note("both are in the villa", wait_for(host, friend, 200, there)[0], host=me(host)["space"],
         friend=me(friend)["space"])
    wait_quiet(host, friend, 15)
    def free(copy):
        return "locked=0" in copy.lab.ask("labstate self")
    note("both can move again", wait_for(host, friend, 90, lambda: free(host) and free(friend))[0],
         host=free(host), friend=free(friend))
    left = {c.role: player_items(c) for c in (host, friend)}
    # what the game doesn't take: the Pip-Boy and its glove, star bottle caps, and the mod's own teleporter (made here);
    # and the drained cells, which the scene gives afterwards
    stays = {"00015038", "00025B83", "00103B1C", "0015C629"}
    kept = {r: sorted(i for i in set(items[r]) & set(left[r]) - stays if not i.startswith("FF")) for r in items}
    note("the items of both are in the locker", not any(kept.values()), still=kept)
    watch.compared.add("gatedeadmoney")
    if bad:
        raise Failure(" | ".join(bad))


# --battle: who, their last line (its end script takes the controls and sets the save and warning going), the gate's place
# in kGates
BATTLES = {"moore": ("001206FE", "00136DD8", 5), "caesar": ("00121FF0", "00163C01", 1),
           "lucius": ("0011FC9E", "0017398A", 2), "house": ("001264C5", "0015EB69", 3),
           "yesman": ("0016A21E", "00160735", 4)}


def scenario_gatebattle(host, friend, args, watch):
    """The final battle takes both, from indoors and from other worlds. The friend says the last line of --battle with
    the host in the Mojave. The host says no: neither is moved, saves or gets the warning, both can move and it can be
    asked again. Then the host says yes: the host is brought there, and only the host gets the game's own warning."""
    who, line, number = BATTLES[args.battle]
    two_players(host, friend, args)
    no_level_ups(host, friend)   # nobody clicks that menu away here, and the friend only follows once it's gone
    steps, bad = args.extra.setdefault("gatebattle", []), []

    def note(what, ok, **seen):
        steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"gatebattle: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            bad.append(f"{what}: {seen}")

    def phase(copy, *names, seconds=20):
        return wait_for(host, friend, seconds, lambda: gate(copy, number)["phase"] in names)[0]

    def space(copy):
        return next(v for k, v in parse_items(copy.lab.ask("labstate npcs")).items() if k.startswith("me "))["space"]

    def saving(copy):
        m = re.search(r"bSaveGame=([-\d.]+)", copy.lab.ask(f"labrefvars {who}"))
        return float(m.group(1)) if m else None

    def free(copy):
        return "locked=0" in copy.lab.ask("labstate self")

    def warned(copy):
        return "Hoover Dam" in copy.lab.ask("gatemessage") or saving(copy) == 2

    host.lab.ask("secondworld on")
    host.lab.ask(SECOND_HOST)
    for c in (host, friend):
        if args.battle == "yesman":   # he takes Mr. House's place in the story, on the same spot
            c.lab.ask(f"on {BATTLES['house'][0]} disable")
        c.lab.ask(f"on {who} enable")   # "prid" isn't kept for the next line
    friend.lab.ask(f"player.moveto {who} 0 -120 20")
    wait_quiet(host, friend, 10)
    friend.lab.ask(f"player.moveto {who} 0 -120 20")
    wait_quiet(host, friend, 6)
    note("they are there for the friend", any(who in k and v.get("dead") == "0" for k, v in
         parse_items(friend.lab.ask("labstate npcs")).items()))
    place = space(host)

    def say():
        print("friend:", friend.lab.ask(f"labline {who} {line} 1"), flush=True)
        note("the host is asked", phase(host, "asking") and wait_for(host, friend, 5,
             lambda: gate(host, number)["box"])[0], host=gate(host, number), friend=gate(friend, number))
        note("the script waits in the host's game", gate(host, number)["held"] and saving(host) == 1,
             host=saving(host), friend=saving(friend))

    say()
    host.lab.ask("gatebutton 1")
    note("the host says no", phase(friend, "stopped") and gate(friend, number)["why"] == "said no",
         friend=gate(friend, number))
    wait_quiet(host, friend, 5)
    note("the host stays where they were", space(host) == place, now=space(host), was=place)
    note("no save or warning in either game", all(not saving(c) for c in (host, friend)),
         host=saving(host), friend=saving(friend))
    note("both can move", free(host) and free(friend), host=free(host), friend=free(friend))

    say()
    for c in (host, friend):   # as in the game: the friend goes where the host goes
        c.lab.ask("grouptravel on")
    host.lab.ask("gatebutton 0")
    note("it starts with both there", phase(host, "started", seconds=100), host=gate(host, number),
         friend=gate(friend, number))
    note("the host is there too", space(host) == space(friend) != place, host=space(host), friend=space(friend))
    note("the host gets the game's warning", wait_for(host, friend, 20, lambda: warned(host))[0],
         message=host.lab.ask("gatemessage"), save=saving(host))
    note("the friend doesn't, and can move", not warned(friend) and wait_for(host, friend, 5, lambda: free(friend))[0],
         message=friend.lab.ask("gatemessage"), save=saving(friend))
    if args.through:
        there = space(host)
        wait_for(host, friend, 20, lambda: "Hoover Dam" in host.lab.ask("gatemessage"))
        both_through(host, friend, note, lambda: (space(host), space(friend)), there)
    watch.compared.add("gatebattle")
    if bad:
        raise Failure(" | ".join(bad))


# The gates someone uses: its place in kGates, the friend's way there, the end of its reference, what the host does
# first, and what shows that the host's game did it: words of the game's own message, "moved", "talk", or a variable of
# another reference
GATE_USES = {
    "satellite": (7, "cow WastelandNV -9 -27", "011D91", ("set gamehour to 0",), "crashed satellite"),
    "villa": (8, "cow NVDLC01Villa -3 2", "00D5AD", ("on {ref} unlock",
              "setstage {file}000FC1 100"), "Sierra Madre"),   # the story over: else the slides are the start's
    "zion": (9, "cow NVDLC02ZionCanyon -4 -11", "00A66E", (), "Without a map"),
    "zionmap": (9, "cow NVDLC02ZionCanyon -4 -11", "00A66E", ("player.additem {file}00AE9F 1",), "moved"),   # out of it
    "divide": (10, "cow NVDLC04DivideVistaWorld 23 -6", "003300", (), "moved"),
    "fountain": (11, "cow NVDLC01Villa -3 2", "013C86", (), "talk"),
    "casino": (12, "cow NVDLC01Villa -3 3", "001314", ("on {ref} unlock",), "Sierra Madre Casino"),
    "launch": (13, "cow NVDLC04Road02World 6 1", "00DEB3", ("set NVDLC04EDETerminalLeverLaunch01REF.nState to 2",
               "set NVDLC04MissileLaunchTerminalREF.bAccess to 1"), ("007CF0", "bLaunched=1")),
    "end": (14, "coc NVDLC04DivideUlyssesTemple", "003D1B", ("setstage {file}003615 20",), "moved"),
}


class GatePlay:
    """The host in Goodsprings, the friend at a gate."""

    def __init__(self, host, friend, args, name, number):
        self.host, self.friend, self.name, self.number = host, friend, name, number
        self.steps, self.bad = args.extra.setdefault(name, []), []
        self.what = ""
        host.lab.ask(f"on {SECOND_COYOTE} disable")

    def note(self, what, ok, **seen):
        what = f"{self.what}: {what}" if self.what else what
        self.steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"{self.name}: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            self.bad.append(f"{what}: {seen}")
        return ok

    def gate(self, copy):
        return gate(copy, self.number)

    def phase(self, copy, *names, seconds=20):
        return bool(wait_for(self.host, self.friend, seconds, lambda: self.gate(copy)["phase"] in names)[0])

    def space(self, copy):
        return next(v for k, v in parse_items(copy.lab.ask("labstate npcs")).items() if k.startswith("me "))["space"]

    def asked(self):
        """The host's box is up."""
        ok = self.phase(self.host, "asking") and wait_for(self.host, self.friend, 5,
                                                          lambda: self.gate(self.host)["box"])[0]
        return self.note("the host is asked", ok, host=self.gate(self.host), friend=self.gate(self.friend))

    def refuse(self):
        self.host.lab.ask("gatebutton 1")
        self.note("the host says no", self.phase(self.friend, "stopped") and
                  self.gate(self.friend)["why"] == "said no", friend=self.gate(self.friend))
        wait_quiet(self.host, self.friend, 3)

    def agree(self):
        for c in (self.host, self.friend):   # they come and go the group's own way
            c.lab.ask("grouptravel on")
        self.host.lab.ask("gatebutton 0")
        return self.note("it starts with both there", self.phase(self.host, "started", seconds=100),
                         host=self.gate(self.host), friend=self.gate(self.friend))

    def through(self, there):
        """The host says yes in the game's own box: both leave <there> for the same place."""
        both_through(self.host, self.friend, self.note, lambda: (self.space(self.host), self.space(self.friend)), there)


def both_through(host, friend, note, spaces, there):
    answer = host.lab.ask("messagepress 1")   # 1 is yes in all of these
    wait_for(host, friend, 180, lambda: spaces()[0] != there and spaces()[0] == spaces()[1])
    at = spaces()
    note("both come out at the same place", at[0] != there and at[0] == at[1], answer=answer, host=at[0], friend=at[1])
    wait_quiet(host, friend, 15)
    host.check_alive()
    friend.check_alive()
    at = spaces()
    note("and are still together", at[0] != there and at[0] == at[1], host=at[0], friend=at[1])


def scenario_gateuse(host, friend, args, watch):
    """What someone uses and takes both: Old World Blues' satellite, the ways out of three DLCs, Dead Money's fountain and
    casino, Lonesome Road's launch and end (--gates picks, four or so a run). The friend uses it with the host in the Mojave: the host says no and nothing happens, then yes, and
    the host is brought there and the host's game does it."""
    two_players(host, friend, args)
    no_level_ups(host, friend)
    host.lab.ask("secondworld on")
    bad = []
    for name in args.gates.split(","):
        number, way, low, first, sign = GATE_USES[name]
        play = GatePlay(host, friend, args, "gateuse", number)
        play.what = name
        ref = gate(host, number)["ref"]
        if ref[2:] != low:
            raise Failure(f"{name}: its DLC isn't in this test copy ({ref}): nothing was tested")
        for c in (host, friend):
            c.lab.ask("closemenu")
            c.lab.ask("grouptravel off")
        host.lab.ask(SECOND_HOST)
        friend.lab.ask(way)
        wait_quiet(host, friend, 12)
        for line in first:
            for c in (host, friend):
                c.lab.ask(line.format(ref=ref, file=ref[:2]))
        friend.lab.ask(f"player.moveto {ref} 0 -100 20")
        wait_quiet(host, friend, 5)
        home, there = play.space(host), play.space(friend)

        def seen(copy):
            """What this gate does has begun in that game."""
            if sign == "moved":
                return gate(copy, number)["phase"] == "started" and play.space(copy) != there
            if sign == "talk":
                return copy.lab.ask("labtalk") != "closed"
            if isinstance(sign, tuple):
                return re.search(re.escape(sign[1]) + r"(?![\d.]*[1-9])", copy.lab.ask(f"labrefvars {ref[:2]}{sign[0]}"))
            return sign in copy.lab.ask("gatemessage")

        def use():
            # a gate doesn't ask while its player has a menu open, and no one here clicks a box away
            print("friend's open box:", friend.lab.ask("gatemessage"), "|", friend.lab.ask("closemenu"), flush=True)
            wait_quiet(host, friend, 1)
            print("friend:", friend.lab.ask(f"activate {ref}"), flush=True)
            play.asked()
            play.note("nothing happens while it asks", not seen(friend) and play.space(friend) == there and
                      play.space(host) == home, friend=play.space(friend), host=play.space(host))
        play.note("it waits for both", gate(friend, number)["held"], friend=gate(friend, number))
        use()
        play.refuse()
        play.note("nothing happened after the no", not seen(friend) and play.space(friend) == there and
                  play.space(host) == home, friend=play.space(friend), host=play.space(host))
        use()
        if play.agree():
            play.note("the host's game does it", wait_for(host, friend, 30, lambda: seen(host))[0],
                      message=host.lab.ask("gatemessage"), talk=host.lab.ask("labtalk")[:80], host=play.space(host))
            if sign == "moved":
                play.note("the friend comes along", wait_for(host, friend, 60, lambda: play.space(friend) ==
                          play.space(host) != there)[0], host=play.space(host), friend=play.space(friend))
            elif isinstance(sign, str):
                play.note("not in the friend's too", not seen(friend), message=friend.lab.ask("gatemessage"))
                if args.through:
                    play.through(there)
        bad += play.bad
        wait_quiet(host, friend, 5)
        if sign == "talk" and not args.leave:
            # leaving in the same moment as a talk is cut off brings out a crash main has too (00A61A74): --leave cut does it
            host.lab.ask("closemenu")
            wait_quiet(host, friend, 10)
    if args.leave:
        # the host crashed (00A61A74) leaving the villa right after Elijah's talk was cut off, the friend staying
        if args.leave == "off":
            host.lab.ask("secondworld off")
            wait_quiet(host, friend, 3)
        for c in (host, friend):
            c.lab.ask("closemenu")
            c.lab.ask("grouptravel off")
        if args.leave == "wait":
            wait_quiet(host, friend, 10)
        host.lab.ask(SECOND_HOST)
        wait_quiet(host, friend, 60)   # one crash came later, on another thread
        host.check_alive()
        print(f"gateuse: the host left ({args.leave}): ok", flush=True)
    watch.compared.add("gateuse")
    if bad:
        raise Failure(" | ".join(bad))


JED_GATE, JED_LINE, JED_CAPS = 6, "009EB8", 175   # its end script starts the slides and the journey


def scenario_gatejed(host, friend, args, watch):
    """Honest Hearts' start takes both. The friend says Jed's last line with the host in the Mojave. The host says no:
    no slides, nobody moved, the friend's caps as before. Then yes: both go to the slides and on to Zion."""
    two_players(host, friend, args)
    no_level_ups(host, friend)
    play = GatePlay(host, friend, args, "gatejed", JED_GATE)
    jed = play.gate(host)["ref"]
    if jed == "00000000":
        raise Failure("Honest Hearts isn't in this test copy: nothing was tested")
    host.lab.ask("secondworld on")
    host.lab.ask(SECOND_HOST)
    friend.lab.ask("coc NorthernPassageINT")
    wait_quiet(host, friend, 10)
    friend.lab.ask(f"player.moveto {jed} 0 150 20")
    wait_quiet(host, friend, 6)
    home, there = play.space(host), play.space(friend)
    caps = lambda: player_items(friend).get("0000000F", 0)
    had = caps()

    def say():
        print("friend:", friend.lab.ask(f"labline {jed} {jed[:2]}{JED_LINE} 1"), flush=True)
        play.asked()
        play.note("the slides wait", play.space(host) == home and play.space(friend) == there and
                  play.gate(host)["held"], host=play.gate(host), places=(play.space(host), play.space(friend)))

    say()
    play.refuse()
    play.note("nobody moved", play.space(host) == home and play.space(friend) == there,
              places=(play.space(host), play.space(friend)))
    play.note("the friend's caps are as before", caps() == had, was=had, now=caps())
    play.note("both can move", all("locked=0" in c.lab.ask("labstate self") for c in (host, friend)))
    play.note("he can be asked again", not play.gate(host)["applies"], host=play.gate(host))

    say()
    if play.agree():
        play.note("the slides start for the host", wait_for(host, friend, 30, lambda: play.space(host) not in
                  (home, there))[0], host=play.space(host))
        zion = jed[:2] + "00683B"
        play.note("both arrive in Zion", wait_for(host, friend, 240, lambda: play.space(host) == zion and
                  play.space(friend) == zion)[0], host=play.space(host), friend=play.space(friend))
    watch.compared.add("gatejed")
    if play.bad:
        raise Failure(" | ".join(play.bad))


ZION, DANIEL, JOSHUA = "00683B", "0093C2", "0093BE"
ZION_GATES = {"fight": 15, "escape": 16, "marys": 17, "meeting": 19, "tunnel": 20, "story": 21}   # places in kGates


def scenario_gatezion(host, friend, args, watch):
    """Zion's two endings (--ending) take both. The host stands in the Mojave before each step and is asked; the friend
    sets it going: Daniel's last line, the area on the way, then what ends the story: Joshua's line at Three Marys, the
    detonator's stage at Pine Creek. A no leaves the script waiting, and talking to Daniel again asks again. Then both
    are moved each time, see the slides and come out in Zion together, able to move."""
    two_players(host, friend, args)
    no_level_ups(host, friend)
    file = gate(host, ZION_GATES["fight"])["ref"][:2]
    if gate(host, ZION_GATES["fight"])["ref"] == "00000000":
        raise Failure("Honest Hearts isn't in this test copy: nothing was tested")
    host.lab.ask("secondworld on")
    bad, fight = [], args.ending == "marys"
    zion, daniel, joshua = file + ZION, file + DANIEL, file + JOSHUA

    def step(name):
        play = GatePlay(host, friend, args, "gatezion", ZION_GATES[name])
        play.what = name
        return play

    def apart(where=None):
        """The host in the Mojave, the friend at someone in Zion, or at its way out."""
        for c in (host, friend):
            c.lab.ask("closemenu")
            c.lab.ask("grouptravel off")
        host.lab.ask(SECOND_HOST)
        friend.lab.ask(f"player.moveto {where} 0 -120 20" if where else "cow NVDLC02ZionCanyon -4 -11")
        wait_quiet(host, friend, 14)

    def free(copy):
        return "locked=0" in copy.lab.ask("labstate self")

    def both_free(play, seconds=20):
        play.note("both can move", wait_for(host, friend, seconds, lambda: free(host) and free(friend))[0],
                  host=free(host), friend=free(friend))

    def spot(copy):
        me = next(v for k, v in parse_items(copy.lab.ask("labstate npcs")).items() if k.startswith("me "))
        return [float(v) for v in me["pos"].split(",")]

    def together(play, was, seconds=60):
        """The host's game moved its player on in Zion, and the friend is there too."""
        def there():
            a, b = spot(host), spot(friend)
            return play.space(host) == play.space(friend) == zion and math.dist(a[:2], b[:2]) < 1500 and \
                math.dist(a[:2], was[:2]) > 1500
        play.note("both are moved on together", wait_for(host, friend, seconds, there)[0], host=spot(host),
                  friend=spot(friend), was=was)

    def say(play, who, line):
        print("friend:", friend.lab.ask(f"labline {who} {file}{line} 0"), friend.lab.ask(f"labline {who} {file}{line} 1"),
              flush=True)
        play.asked()

    friend.lab.ask("cow NVDLC02ZionCanyon 3 8")
    wait_quiet(host, friend, 10)
    apart(daniel)
    play, line = step("fight" if fight else "escape"), "010718" if fight else "0093AA"
    home, was = play.space(host), spot(friend)
    say(play, daniel, line)
    play.note("nobody is moved while it asks", play.space(host) == home and math.dist(spot(friend)[:2], was[:2]) < 300,
              host=play.space(host), friend=spot(friend))
    play.refuse()
    both_free(play)
    play.note("it still waits", play.gate(host)["held"] and play.space(host) == home, host=play.gate(host))
    say(play, daniel, line)
    if play.agree():
        together(play, was)
    bad += play.bad

    play = step("marys" if fight else "meeting")
    if fight:
        host.lab.ask("set NVDLC02MQ04.iJoshuaSequence to 2")   # he waits at the end of the canyon
    apart()
    # first its cell: the area can't be found by its number while that isn't loaded
    friend.lab.ask("cow NVDLC02ZionCanyon -7 -9" if fight else "cow NVDLC02ZionCanyon 1 7")
    wait_quiet(host, friend, 8)
    print("friend:", friend.lab.ask(f"player.moveto {play.gate(host)['ref']} 0 0 20"), spot(friend), flush=True)
    play.asked()
    was = spot(friend)
    play.note("the friend can move meanwhile", free(friend), friend=free(friend))
    if play.agree():
        if fight:
            together(play, was)
        else:
            both_free(play, 40)
        play.note("it is over in both games", wait_for(host, friend, 60, lambda: not play.gate(host)["applies"])[0],
                  host=play.gate(host), friend=play.gate(friend))
    bad += play.bad

    if fight:
        apart(joshua)
    else:
        play = step("tunnel")
        apart(daniel)
        was = spot(friend)
        say(play, daniel, "0096D0")
        if play.agree():
            together(play, was)
            play.note("the friend has the detonator", wait_for(host, friend, 20, lambda: player_items(friend).get(
                file + "01031A", 0))[0], friend=player_items(friend).get(file + "01031A", 0))
            # the game's own script says three things here, one after the other: Joshua left, his perk, the detonator
            texts = []
            while len(texts) < 6 and wait_for(host, friend, 4, lambda: box_text(host))[0]:
                texts.append(box_text(host))
                host.lab.ask("messagepress 0")
                time.sleep(1)
            play.note("the game's own three messages", len(texts) == 3 and "detonator" in " ".join(texts), boxes=texts)
        bad += play.bad
        for c in (host, friend):
            c.lab.ask("grouptravel off")
        host.lab.ask(SECOND_HOST)
        wait_quiet(host, friend, 14)
    play = step("story")
    if fight:
        say(play, joshua, "0109C3")
    else:   # what the detonator's script tells the host's game from the friend's: the quest itself it can't start
        host.lab.ask(f"setstage {file}008A37 100")
        play.note("the host's game starts it", wait_for(host, friend, 25, lambda: play.gate(host)["applies"])[0],
                  host=play.gate(host))
        # nobody talked: the host's game asks, and the friend is who it asks for
        play.note("the friend is asked", play.phase(friend, "asking") and wait_for(host, friend, 5,
                  lambda: play.gate(friend)["box"])[0], host=play.gate(host), friend=play.gate(friend))
    if fight:
        play.agree()
    else:
        for c in (host, friend):
            c.lab.ask("grouptravel on")
        friend.lab.ask("gatebutton 0")
        play.note("it starts with both there", play.phase(host, "started", seconds=100), host=play.gate(host),
                  friend=play.gate(friend))
    play.note("both see the slides", wait_for(host, friend, 60, lambda: play.space(host) == play.space(friend) != zion and
              play.space(host) != home)[0], host=play.space(host), friend=play.space(friend))
    boxes = []

    def out():
        """An open box holds the narrator up. It is written down and counts as wrong; the click only shows the rest."""
        for c, who in ((host, "host"), (friend, "friend")):
            if text := box_text(c):
                boxes.append(f"{who}: {text}")
                print("open box:", boxes[-1], c.lab.ask("messagepress 0"), flush=True)
        return play.space(host) == play.space(friend) == zion
    play.note("both come out in Zion", wait_for(host, friend, 540, out)[0], host=play.space(host),
              friend=play.space(friend))
    play.note("no box was open over the slides", not boxes, boxes=boxes)
    both_free(play, 40)
    bad += play.bad
    watch.compared.add("gatezion")
    if bad:
        raise Failure(" | ".join(bad))


AUTODOC, SURGICAL_TOOLS, FORT_FREEFORM = "00162C04", "00157249", "0011F9CF"   # Caesar's tent; VFreeformTheFort
CAESAR = "00121FF0"


def scenario_surgery(host, friend, args, watch):
    """The surgery machine in Caesar's tent takes the controls and gives them back when it is over: the friend alone in
    the tent, then both there and either one using it; then the friend alone by hand, and killing him with the machine.
    Both must be able to move once it is over, not only when the mod's own limit of 60 seconds gives the controls back,
    and Caesar must be awake, or dead, in both games."""
    two_players(host, friend, args)
    no_level_ups(host, friend)
    steps, bad = args.extra.setdefault("surgery", []), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask("player.setav medicine 100")

    def note(what, ok, **seen):
        steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"surgery: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            bad.append(f"{what}: {seen}")

    def locked(copy):
        return "locked=0" not in copy.lab.ask("labstate self")

    cases = (
            ("the friend alone", friend, SECOND_HOST, AUTODOC, 1),
            ("both there, the friend uses it", friend, None, AUTODOC, 1),
            ("both there, the host uses it", host, None, AUTODOC, 1),
            ("the friend alone, by hand", friend, SECOND_HOST, CAESAR, 1),
            ("the friend alone, killing him", friend, SECOND_HOST, AUTODOC, 2))
    for what, user, host_at, ref, button in [cases[int(n) - 1] for n in args.cases.split(",")]:
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
            c.lab.ask(host_at if c is host and host_at else "cow TheFortWorld 0 0")
        wait_quiet(host, friend, 15)
        for line in ("resetquest VMS35", "startquest VMS35", "set VStoryEventCaesarCured to 0"):
            host.lab.ask(line)
        wait_quiet(host, friend, 3)
        for c in (host, friend):
            for line in ("set VMS35.bAutoDocRepaired to 1", "set VMS35.nSurgeryStatus to 0",
                         "set VFreeformTheFort.bCaesarInComa to 1", f"on {AUTODOC} setdestroyed 0",
                         f"player.additem {SURGICAL_TOOLS} 1", "player.additem 000CB05C 1"):
                c.lab.ask(line)
        # someone in a coma lies still; the case before may have cured him, and then he walks out of the tent
        host.lab.ask(f"on {CAESAR} moveto {AUTODOC} 0 150 0")
        host.lab.ask(f"on {CAESAR} setrestrained 1")
        wait_quiet(host, friend, 6)
        for c in (host, friend):
            if not (c is host and host_at):
                c.lab.ask(f"player.moveto {ref} 0 90 0")
        wait_quiet(host, friend, 8)
        there = [f"npc {CAESAR}" in parse_items(c.lab.ask("labstate npcs")) for c in (host, friend)]
        note(f"{what}: before, Caesar is there", all(there), there=there)
        # Cured in the case before, he may still want to talk; in the coma again, his script answers that with its own
        # box. Closed without an answer it isn't gone, and the next box comes one late: so each is answered.
        early = []
        for c in (host, friend):
            for _ in range(6):
                if "message" not in menus_of(c).lower():
                    break
                early.append((c.role, c.lab.ask("gatemessage")[len("message "):].strip()[:60], c.lab.ask("messagepress 0")))
                wait_quiet(host, friend, 1)
            c.lab.ask("CloseAllMenus")
        if early:
            print(f"surgery: {what}: boxes open before it: {early}", flush=True)
        wait_quiet(host, friend, 1)
        note(f"{what}: before, both can move", not locked(host) and not locked(friend))
        logs = {c.role: len(c.log_text()) for c in (host, friend)}
        used = user.lab.ask(f"activate {ref}")
        # at first the game still has the text of the last box; a button pressed then is lost
        read = []   # every text it had, for when the right one never comes
        def question():
            text = user.lab.ask("gatemessage")[len("message "):].strip()
            if read[-1:] != [text]:
                read.append(text)
            return text if ("Auto-Doc" if ref == AUTODOC else "in a coma") in text else ""
        text, _ = wait_for(host, friend, 8, question)
        wait_quiet(host, friend, 1)
        pressed = user.lab.ask(f"messagepress {button}") if text else "no box"
        note(f"{what}: it asks and is told so", pressed == "pressed", used=used, text=text, pressed=pressed,
             **({} if text else {"read": read, "menus": menus_of(user), "again": user.lab.ask("gatemessage")}))
        start, spans, talk = time.time(), {"host": [], "friend": []}, {}
        while time.time() - start < 80:
            for c in (host, friend):
                c.check_alive()
                at = round(time.time() - start, 1)
                if locked(c):
                    spans[c.role].append(at)
                if "dialog" in menus_of(c).lower():   # Caesar speaks once it is over; closed after 3 s
                    if at - talk.setdefault(c.role, at) > 3:
                        c.lab.ask("CloseAllMenus")
            wait_quiet(host, friend, 0.5)
        lock = {role: (seen[0], seen[-1]) if seen else None for role, seen in spans.items()}
        if user is host:   # a friend isn't held for it
            note(f"{what}: the one who used it was held", lock[user.role] is not None, held=lock)
        limit = {c.role: "nothing gave them back for 60 s" in c.log_text()[logs[c.role]:] for c in (host, friend)}
        note(f"{what}: both can move when it is over", all(not v or v[1] < 30 for v in lock.values()) and
             not any(limit.values()), held=lock, talked=talk, by_the_limit=limit)
        coma = [quest_value(c, FORT_FREEFORM, "bCaesarInComa") for c in (host, friend)]
        dead = [dead_in(c, CAESAR) for c in (host, friend)]
        status = quest_value(host, "001252D6", "nSurgeryStatus")
        note(f"{what}: Caesar is {'awake' if button == 1 else 'dead'} in both games",
             coma == [0, 0] and dead == [button == 2] * 2 and status == (6 if button == 2 else status or 1),
             coma=coma, dead=dead, status=status)
        for c in (host, friend):   # the next one starts free, whatever happened here
            c.lab.ask("CloseAllMenus")
            c.lab.ask("enableplayercontrols")
    watch.compared.add("surgery")
    if bad:
        raise Failure(" | ".join(bad))


BOAT, BOAT_GATE, LUCULLUS = "00130B9B", "00136FB5", "0012FCB4"   # at Cottonwood Cove; the Fort's gate; the ferryman
BOAT_THERE, BOAT_BACK = (95607, 38331), (67946, -91758)   # where the boat puts whoever took it
# (what is done, by saying a line to Lucullus or by using something; whether it goes to the Fort)
BOAT_TRIPS = {"talk there": ("00133030", True), "talk back": ("0013A675", False),
              "together there": ("00133030", True), "use there": (BOAT, True), "use back": (BOAT_GATE, False)}


def scenario_boat(host, friend, args, watch):
    """The boat to the Fort at Cottonwood Cove and back, taken by one player with the other in Goodsprings, group travel
    on as in a real game: whoever took it is moved, the other stays, and both can move. --boat picks who takes it.
    "together" is with Areas Around Far Friends off, where the group always travels together: nobody may hang then."""
    two_players(host, friend, args)
    no_level_ups(host, friend)
    steps, bad = args.extra.setdefault("boat", []), []

    def note(what, ok, **seen):
        steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"boat: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            bad.append(f"{what}: {seen}")

    def spot(copy):
        me, _ = wait_for(host, friend, 60, lambda: next((v for k, v in parse_items(copy.lab.ask("labstate npcs")).items()
                                                        if k.startswith("me ")), None))
        if not me:
            raise Failure(f"the {copy.role}'s game says nothing of where its player is for 60 s; {bad}")
        return me["space"], [round(float(v)) for v in me["pos"].split(",")]

    def near(copy, at, reach):
        space, pos = spot(copy)
        return space == "000DA726" and math.dist(pos[:2], at) < reach

    def free(copy):
        return "locked=0" in copy.lab.ask("labstate self")

    who = args.boat
    taker, other = (friend, host) if who == "friend" else (host, friend)
    for name, (what, there) in BOAT_TRIPS.items():
        for c in (host, friend):
            c.lab.ask("closemenu")
            c.lab.ask("grouptravel off")
        other.lab.ask(SECOND_HOST)
        taker.lab.ask("cow WastelandNV 16 -23" if there else "cow WastelandNV 23 9")
        wait_quiet(host, friend, 10)
        if name == "use back":   # the gate only opens by itself once Lucullus is dead; the last of the four
            host.lab.ask("setessential 0012B515 0")
            host.lab.ask(f"on {LUCULLUS} kill")
        taker.lab.ask(f"player.moveto {BOAT if there else '00129539'} 0 0 40")
        wait_quiet(host, friend, 6)
        together = name.startswith("together")
        for c in (host, friend):
            c.lab.ask("farareas off" if together else "farareas on")
            c.lab.ask("grouptravel on")
        wait_quiet(host, friend, 1)
        home, trips = spot(other), host.lab.ask(f"labrefvars {LUCULLUS}")
        if name.startswith("use"):
            said = taker.lab.ask(f"activate {what}")
        else:
            said = [taker.lab.ask(f"labline {LUCULLUS} {what} {end}") for end in (0, 1)]
        print(f"boat: {who}, {name}: {said}, from {spot(taker)}, other at {home}", flush=True)
        target = BOAT_THERE if there else BOAT_BACK
        moved, took = wait_for(host, friend, 30, lambda: near(taker, target, 700))
        note(f"{who}, {name}: whoever took it is there", moved, at=spot(taker), seconds=took)
        wait_quiet(host, friend, 15)   # the group would follow after 4 s
        space, pos = spot(other)
        if together:
            note(f"{who}, {name}: the other came along", near(other, target, 1500), at=(space, pos))
        else:
            note(f"{who}, {name}: the other stayed", space == home[0] and math.dist(pos[:2], home[1][:2]) < 400,
                 at=(space, pos), was=home)
        note(f"{who}, {name}: and whoever took it too", near(taker, target, 1500), at=spot(taker))
        note(f"{who}, {name}: both can move", free(host) and free(friend), host=free(host), friend=free(friend))
        print("boat: the ferryman's variables:", trips, "->", host.lab.ask(f"labrefvars {LUCULLUS}"), flush=True)
        for c in (host, friend):
            c.check_alive()
    watch.compared.add("boat")
    if bad:
        raise Failure(" | ".join(bad))


def scenario_secondarea(host, friend, args, watch):
    """The friend alone in Freeside, then on the Strip, the host in the Mojave: the host's game runs the place by itself,
    follows the friend, lets go when they leave, and hands over when the host walks in while it runs."""
    two_players(host, friend, args)
    look = SecondWorldLook(host, friend, args.extra.setdefault("secondarea", []))
    host.lab.ask("cow WastelandNV 10 -7")
    friend.lab.ask("cow FreesideWorld 0 0")
    wait_quiet(host, friend, 15)
    if look("by default", FREESIDE)["loaded"] == 0:
        look.bad.append("the host's game doesn't run Freeside by default")
    host.lab.ask("secondworld off")
    wait_quiet(host, friend, 12)
    before = look("off", "")
    if not before["held"]:
        raise Failure("the friend holds nobody in Freeside with it off, so nothing would be tested")
    host.lab.ask("secondworld on")
    wait_quiet(host, friend, 12)
    if look("Freeside", FREESIDE)["loaded"] == 0:
        look.bad.append("no NPC of Freeside loaded in the host's game")
    for x, y in ((2, 3), (-4, -3), (0, 0)):   # as someone walking through it, away from where its physics was centred
        friend.lab.ask(f"cow FreesideWorld {x} {y}")
        wait_quiet(host, friend, 12)
        look(f"Freeside {x}, {y}", FREESIDE)
    host.lab.ask("cow WastelandNV 0 0")   # the same coordinates, another world
    wait_quiet(host, friend, 12)
    look("the host at 0, 0 in the Mojave", FREESIDE)
    host.lab.ask("coc GSDocMitchellHouse")
    wait_quiet(host, friend, 10)
    look("the host indoors", FREESIDE)
    friend.lab.ask("cow TheStripWorldNew 0 0")
    wait_quiet(host, friend, 15)
    look("the friend on the Strip", STRIP)
    host.lab.ask("cow TheStripWorldNew 0 0")   # the host walks in while it runs
    wait_quiet(host, friend, 15)
    look("the host there too", "")
    if held := held_near(friend, 4096):
        look.bad.append(f"the host on the Strip, and the friend holds {held}")
    host.lab.ask("cow WastelandNV 10 -7")
    wait_quiet(host, friend, 15)
    look("the host gone again", STRIP)
    friend.lab.ask("cow WastelandNV 10 -7")
    wait_quiet(host, friend, 15)
    look("the friend with the host", "")
    watch.compared.add("secondarea")
    if look.bad:
        raise Failure(" | ".join(look.bad))


# The friend alone in Freeside with something to do there, the host in the Mojave. Everything stands in cell 0, -1.
SECOND_HOST = "cow WastelandNV -18 3"   # Goodsprings: people about, and nothing that attacks and pushes the host but this:
SECOND_COYOTE = "00154139"   # sometimes it walks up to the host, and no scene starts while someone fights
SECOND_CELL = "cow FreesideWorld 0 -1"
SECOND_BOX = "0011A364"      # a mail dropbox by the street
SECOND_NPC = "0016B754"      # one of the Kings, leaning at a corner 1200 units from it
SECOND_SAME = "0013EF04"    # the Silver Rush crier, the same person in every game
SECOND_OTHER = "0016A238"    # another, for the line that starts a fight
SECOND_TALKER = "0015968B"   # Old Ben in cell -2, -2, who has a conversation and comes to "the player" by himself


class SecondWorldPlay:
    """Puts the two where they belong, checks the frozen state with the second world off, then the host's own area."""

    def __init__(self, host, friend, args, watch, name, way=SECOND_CELL, world=FREESIDE):
        two_players(host, friend, args)
        self.host, self.friend, self.watch, self.name = host, friend, watch, name
        self.steps, self.bad = args.extra.setdefault(name, []), []
        self.look = SecondWorldLook(host, friend, self.steps)
        self.player = f"player {friend_player_id(friend)}"
        self.go(way, world)

    def go(self, way, world, what=""):
        """The friend goes to <world>, the host waits in the Mojave, and the second world is off."""
        self.world, self.what = world, what
        self.look.first.clear()   # the friend's character comes along to the next place, at another height
        self.host.lab.ask("secondworld off")
        self.host.lab.ask(SECOND_HOST)
        self.friend.lab.ask(way)
        wait_quiet(self.host, self.friend, 15)
        self.look(f"{what} off".strip(), "")

    def note(self, what, ok, **seen):
        what = f"{self.what}: {what}" if self.what else what
        self.steps.append({"step": what, "ok": bool(ok), **seen})
        print(f"{self.name}: {what}: {'ok' if ok else 'WRONG'} {seen}", flush=True)
        if not ok:
            self.bad.append(f"{what}: {seen}")
        return ok

    def must_be_frozen(self, *refs):
        """With it off nothing would be tested unless these stand frozen for the friend."""
        held = held_near(self.friend, 20000)
        if missing := [r for r in refs if r not in held]:
            raise Failure(f"off: {missing} not held still for the friend, so nothing would be tested (held: {held})")
        self.steps.append({"step": "off: frozen", "held": {r: held[r] for r in refs}})

    def turn_on(self):
        self.host.lab.ask("secondworld on")
        got, took = wait_for(self.host, self.friend, 30, lambda: self.look("coming on")["loaded"] and
                             not held_near(self.friend))
        if not got:
            raise Failure(f"{self.what or 'Freeside'} doesn't run in the host's game after {took} s: {self.steps[-1]}")
        self.look("on", self.world)
        # a coyote that lives there goes for the host by itself, which isn't the second world's doing
        for k, v in parse_items(self.host.lab.ask("labstate npcs")).items():
            if k.startswith("npc ") and "oyote" in v.get("name", ""):
                self.host.lab.ask(f"on {k.split()[1]} disable")
        wait_quiet(self.host, self.friend, 2)
        self.area = self.host_area()

    def row(self, copy, ref):
        return parse_items(copy.lab.ask("labstate npcs")).get(f"npc {ref}")

    def host_area(self):
        """The host's own surroundings: where they stand, what they carry, and the NPCs of their world."""
        rows = parse_items(self.host.lab.ask("labstate npcs"))
        me = next(v for k, v in rows.items() if k.startswith("me "))
        near = {k: v for k, v in rows.items() if k.startswith("npc ") and v.get("space") == me["space"]}
        return {"me": me, "items": player_items(self.host), "npcs": near,
                "fights": {k for k in near if self.host.lab.ask(f"labtarget {k.split(' ')[1]}") in ("host", self.player)}}

    def area_unchanged(self, moved=False):
        """moved: the host's game has loaded a save since, so its NPCs may stand elsewhere, have rolled again or met the host."""
        was, now = self.area, self.host_area()
        at, to = ([float(v) for v in a["me"]["pos"].split(",")] for a in (was, now))
        self.note("the host still stands where they stood", was["me"]["space"] == now["me"]["space"] and
                  math.dist(at, to) < 128, was=was["me"]["pos"], now=now["me"]["pos"], space=now["me"]["space"])
        self.note("the host's items are the same", was["items"] == now["items"],
                  change=item_change(was["items"], now["items"]))
        if not moved:
            self.note("nobody new fights a player beside the host", not now["fights"] - was["fights"],
                      who=sorted(now["fights"] - was["fights"]))
            died = [k for k, v in now["npcs"].items() if v.get("dead") == "1" and
                    was["npcs"].get(k, {}).get("dead") == "0"]
            off = [k for k, v in now["npcs"].items() if v.get("on") == "0" and was["npcs"].get(k, {}).get("on") == "1"]
            self.note("nobody beside the host died or was switched off", not died and not off, died=died, off=off)

    def fight(self, near, game_shots=False):
        """An enemy placed beside <near> goes for the friend and hurts them, the friend kills it, it is dead in both
        games, and the friend takes from it. <game_shots>: first with the game's own shots, which all miss."""
        host, friend = self.host, self.friend
        before = set(parse_items(host.lab.ask("labstate npcs")))
        print("the host's game places an enemy:", host.lab.ask(f"on {near} placeatme {AGGRO_BASE} 1"), flush=True)

        def arrived():
            for k, v in parse_items(friend.lab.ask("labstate npcs")).items():
                if k.startswith("npc FF") and k not in before and v.get("shown") == "1" and v.get("local"):
                    return k.split(" ", 1)[1], v
            return None
        got, took = wait_for(host, friend, 20, arrived)
        if not got:
            raise Failure("the friend never saw the enemy placed in the host's second world")
        enemy, row = got
        self.note("the friend sees the enemy", True, enemy=enemy, after=took)
        for line in ("setav health 500", "setav confidence 4", "setav aggression 1", "removeallitems",
                     f"additem {GUN} 1", f"additem {GUN_AMMO} 200", f"equipitem {GUN}"):
            host.lab.ask(f"on {enemy} {line}")   # a gun: a bullet is a ray through a physics world, a tire iron isn't
        friend.lab.ask("player.setav health 5000")
        friend.lab.ask("tgm")   # off: it must be able to hurt the friend
        self_health = lambda: float(parse_items(friend.lab.ask("labstate self"))["self 0"]["health"])
        start = self_health()
        friend.lab.ask(f"player.moveto {row['local']} 0 200 40")
        hit = friend.lab.ask(f"friendhit 20 {row['name']}")
        self.note("the friend's hit goes to it", hit == f"hit the host's {enemy}", answer=hit)
        _, took = wait_for(host, friend, 15, lambda: host.lab.ask(f"labtarget {enemy}") == self.player)
        aimed, target = took < 15, host.lab.ask(f"labtarget {enemy}")   # may shoot a neighbour first: noted below
        if game_shots:
            fired = lambda: int(re.search(r"elsewhere=(\d+)", host.lab.ask("ownshots"))[1])
            first = fired()
            host.lab.ask("ownshots off")
            wait_quiet(host, friend, 1)   # one may be on its way
            was = self_health()
            wait_for(host, friend, 25, lambda: fired() >= first + 10)
            self.note("the game's own shots don't hurt the friend", fired() >= first + 10 and self_health() >= was,
                      shots=fired() - first, health=(was, self_health()))
            host.lab.ask("ownshots on")
            start = self_health()
        spots = []   # where both stood when it kept missing: something may be in the way there
        for side in (200, -200, 60):
            hurt, took = wait_for(host, friend, 15, lambda: self_health() < start - 1)
            if hurt:
                break
            rows = parse_items(friend.lab.ask("labstate npcs"))
            spots.append({k.split()[0]: v.get("pos") for k, v in rows.items() if k.startswith("me ") or enemy in k})
            now = rows.get(f"npc {enemy}", row)
            friend.lab.ask(f"player.moveto {now.get('local', row['local'])} 0 {-side} 40")
        self.note("it goes for the friend", aimed or hurt, target=target)
        self.note("it hurts the friend", hurt, health=(start, self_health()), after=took, missed_at=spots)
        friend.lab.ask("tgm")
        host.lab.ask(f"on {enemy} additem {ITEM} 2")   # not sooner: hurt, they'd use one

        for _ in range(5):   # the nearest of that name: only this one
            friend.lab.ask(f"player.moveto {row['local']} 0 120 40")
            friend.lab.ask(f"friendhit 900 {row['name']}")   # one blow: hurt, it would use a stimpak
            wait_quiet(host, friend, 1)
            if dead_in(host, enemy):
                break
        self.note("dead in the host's game", dead_in(host, enemy))
        dead, took = wait_for(host, friend, 15, lambda: dead_in(friend, enemy))
        if self.note("dead in the friend's game", dead, after=took):
            body = self.row(friend, enemy)["local"]
            had = player_items(friend).get(ITEM, 0)
            friend.lab.ask(f"activate {body}")
            wait_quiet(host, friend, 2)
            answer = friend.lab.ask(f"boxmove {body} {ITEM} -2")
            wait_quiet(host, friend, 4)
            friend.lab.ask("closemenu")
            self.note("the friend takes 2 from the body", player_items(friend).get(ITEM, 0) == had + 2 and
                      item_count_in(host, enemy) == item_count_in(friend, body) == 0, answer=answer,
                      friend=player_items(friend).get(ITEM, 0) - had, body=(item_count_in(host, enemy),
                                                                          item_count_in(friend, body)))

    def done(self):
        self.look("at the end", self.world)
        self.area_unchanged(moved=self.name == "secondsave")
        self.watch.compared.add(self.name)
        if self.bad or self.look.bad:
            raise Failure(" | ".join(self.look.bad + self.bad))


def scenario_secondfight(host, friend, args, watch):
    """A fight in Freeside with the host in the Mojave. Off: the friend hits someone and nobody answers. On: an enemy
    goes for the friend and hurts them, the friend kills it, it is dead in both games, and the friend takes from it."""
    play = SecondWorldPlay(host, friend, args, watch, "secondfight")
    play.must_be_frozen(SECOND_NPC)
    friend.lab.ask(f"player.moveto {SECOND_NPC} 0 150 20")
    for _ in range(3):
        friend.lab.ask("friendhit 1 Kings")
        wait_quiet(host, friend, 1)
    target = host.lab.ask(f"labtarget {SECOND_NPC}")
    if target == play.player:
        raise Failure("off: the one the friend hit fights back, so nothing would be tested")
    play.note("off: the one hit doesn't fight back", True, target=target)
    friend.lab.ask(f"player.moveto {SECOND_BOX} 0 200 40")

    play.turn_on()
    play.fight(SECOND_BOX, game_shots=True)
    play.done()


def scenario_secondtalk(host, friend, args, watch):
    """Dialogue in Freeside with the host in the Mojave. Off: a line that starts a fight starts none. On: a line's item
    reaches the friend once and not the host, that same line makes its NPC go for the friend, and Old Ben can be talked
    to and doesn't walk off to the host."""
    play = SecondWorldPlay(host, friend, args, watch, "secondtalk")
    item_line, item_end, _ = find_line(host, "item")
    fight_line, fight_end, _ = find_line(host, "combat")

    def fight(ref, seconds):
        friend.lab.ask(f"player.moveto {ref} 0 150 20")
        wait_quiet(host, friend, 2)
        friend.lab.ask(f"labline {ref} {fight_line} {fight_end}")
        got, took = wait_for(host, friend, seconds, lambda: host.lab.ask(f"labtarget {ref}") == play.player)
        return bool(got), took

    play.must_be_frozen(SECOND_NPC, SECOND_OTHER)
    began, took = fight(SECOND_NPC, 8)
    if began:
        raise Failure("off: the line starts its fight, so nothing would be tested")
    play.note("off: the line starts no fight", True, waited=took)

    play.turn_on()
    friend.lab.ask(f"player.moveto {SECOND_OTHER} 0 150 20")
    wait_quiet(host, friend, 2)
    before = player_items(friend), player_items(host)
    friend.lab.ask(f"labline {SECOND_OTHER} {item_line} {item_end}")
    wait_quiet(host, friend, 6)
    got = item_change(before[0], player_items(friend)), item_change(before[1], player_items(host))
    play.note("the line's item reaches the friend alone", got[0] and not got[1], friend=got[0], host=got[1])
    began, took = fight(SECOND_OTHER, 10)
    play.note("the line's NPC goes for the friend", began, target=host.lab.ask(f"labtarget {SECOND_OTHER}"), after=took)
    host.lab.ask(f"on {SECOND_OTHER} stopcombat")

    friend.lab.ask(f"player.moveto {SECOND_TALKER} 0 120 20")
    wait_quiet(host, friend, 12)
    play.look("with Old Ben", FREESIDE)
    try:
        talk = converse(friend, host, friend, SECOND_TALKER, [])
        heard, options = talk.lines, talk.offered[-1] if talk.offered else {}
        if ask := [o for o, text in options.items() if text != "Goodbye."]:
            # He may have come up and said his greeting before the first look, so an answer counts, not the greeting
            heard = heard + converse(friend, host, friend, SECOND_TALKER, ask[:1]).lines
        play.note("Old Ben talks and answers", options and heard, lines=heard, offered=options)
    except Failure as e:
        host.check_alive()
        friend.check_alive()
        play.note("Old Ben talks and answers", False, why=str(e))
    end_talk(friend, host, friend)
    play.done()


def scenario_secondbox(host, friend, args, watch):
    """A container in Freeside with the host in the Mojave. Off: the host's game doesn't have it. On: the friend takes
    from it and puts back, both games agree each time, and nothing reaches the host."""
    play = SecondWorldPlay(host, friend, args, watch, "secondbox")
    play.must_be_frozen(SECOND_NPC)
    answer = host.lab.ask(f"labstate box {SECOND_BOX}")
    if answer != "no such container here":
        raise Failure(f"off: the host's game has the container ({answer}), so nothing would be tested")
    play.note("off: the host's game doesn't have the container", True)

    play.turn_on()
    host.lab.ask(f"on {SECOND_BOX} additem {ITEM} 3")
    friend.lab.ask(f"player.moveto {SECOND_BOX} 0 90 20")
    wait_quiet(host, friend, 3)
    had = player_items(friend).get(ITEM, 0)
    for what, n, inside in (("takes 1", -1, 2), ("takes 2", -2, 0), ("puts 1 back", 1, 1)):
        friend.lab.ask(f"activate {SECOND_BOX}")
        wait_quiet(host, friend, 2)
        answer = friend.lab.ask(f"boxmove {SECOND_BOX} {ITEM} {n}")
        counts = lambda: (item_count_in(host, SECOND_BOX), item_count_in(friend, SECOND_BOX),
                          player_items(friend).get(ITEM, 0) - had)
        want = (inside, inside, 3 - inside)
        wait_for(host, friend, 10, lambda: counts() == want)
        wait_quiet(host, friend, 3)   # and it must stay so
        friend.lab.ask("closemenu")
        play.note(f"the friend {what}", counts() == want, answer=answer, host_box=counts()[0], friend_box=counts()[1],
                  friend_has=counts()[2])
        wait_quiet(host, friend, 1)
    play.done()


def scenario_secondsave(host, friend, args, watch):
    """The host saves and loads in the Mojave with the friend in Freeside, who comes to the host with the load and goes
    back. Off: people are frozen again. On: Freeside runs again, what was put in a container is still there,
    and turning it off lets go."""
    play = SecondWorldPlay(host, friend, args, watch, "secondsave")

    def save_and_load(name):
        """A load brings everyone to the host, by design, so the friend goes back to Freeside after it."""
        soak_save_load(host, friend, args, watch, name)
        two_players(host, friend, args)
        wait_quiet(host, friend, 10)   # the trip to the host is over
        friend.lab.ask(SECOND_CELL)
        wait_quiet(host, friend, 15)

    play.must_be_frozen(SECOND_NPC)
    save_and_load("nvtest-second-off")
    play.must_be_frozen(SECOND_NPC)

    def boxes(when):
        now = {c.role: c.lab.ask(f"labstate box {SECOND_BOX}") for c in (host, friend)}
        play.steps.append({"at": when, "box": now})
        print(f"secondsave: {when}: {now}", flush=True)

    play.turn_on()
    boxes("before anything is put in")
    host.lab.ask(f"on {SECOND_BOX} additem {ITEM} 3")
    wait_quiet(host, friend, 2)
    boxes("put in")
    save_and_load("nvtest-second-on")
    boxes("after the load")
    runs, took = wait_for(host, friend, 30, lambda: play.look("after the load")["loaded"] and not held_near(friend))
    play.note("Freeside runs again after the load", runs, after=took)
    friend.lab.ask(f"activate {SECOND_BOX}")
    wait_quiet(host, friend, 3)
    boxes("the friend has opened it")
    counts = item_count_in(host, SECOND_BOX), item_count_in(friend, SECOND_BOX)
    friend.lab.ask("closemenu")
    play.note("the container still has its 3", counts == (3, 3), host=counts[0], friend=counts[1])
    play.done()
    host.lab.ask("secondworld off")
    wait_quiet(host, friend, 12)
    play.look("off again", "")
    # not SECOND_NPC: a load can roll another person in each game, and the friend's copy of the host's is then put away
    play.must_be_frozen(SECOND_SAME)
    if play.look.bad:
        raise Failure(" | ".join(play.look.bad))


def scenario_secondmemory(host, friend, args, watch):
    """Where the memory goes that the host doesn't get back after running Freeside: its address space by kind before,
    during and after, then after the game's own ways to free what nothing uses."""
    two_players(host, friend, args)
    rows = args.extra.setdefault("secondmemory", [])

    def note(label):
        rows.append({"at": label, "memory": host.lab.ask("labmem")[:900]})
        print("secondmemory:", rows[-1], flush=True)

    host.lab.ask("secondworld off")
    host.lab.ask("cow WastelandNV 10 -7")
    friend.lab.ask("cow FreesideWorld 0 0")
    wait_quiet(host, friend, 20)
    note("before")
    for n in (1, 2):
        host.lab.ask("secondworld on")
        wait_quiet(host, friend, 15)
        SecondWorldLook(host, friend, [])(f"running {n}", FREESIDE)
        note(f"running {n}")
        host.lab.ask("secondworld off")
        wait_quiet(host, friend, 8)
        note(f"let go {n}")
    for what in ("models", "textures", "cells"):
        host.lab.ask(f"labpurge {what}")
        wait_quiet(host, friend, 4)
        note(f"after freeing {what}")
    watch.compared.add("secondmemory")


def memory_of(copy):
    """The game's address space, textures and kept cells ("labmem", mem_map.cpp), in MB."""
    text = copy.lab.ask("labmem")
    if not text.startswith("mem "):
        raise Failure(f"copy {copy.name}: no memory figures ({text[:80]})")
    return {k: float(v) if "." in v else int(v) for k, v in (p.split("=") for p in text.split()[1:])}


def counts_of(copy):
    """What the memory in use is made of ("labcounts", mem_map.cpp): name to number."""
    text = copy.lab.ask("labcounts")
    if not text.startswith("counts"):
        return {}   # an older build
    return {k: int(v) for k, v in (p.split("=") for p in text.split()[1:])}


def owners_of(copy):
    """Who holds the address space ("labowners", heap_watch.cpp): holder to KB."""
    text = copy.lab.ask("labowners")
    return {k: int(v) for k, v in (p.split("=") for p in text.split()[1:])} if text.startswith("owners") else {}


def heap_of(copy):
    """What was made since "labheap on" and is still held: {"dll nvd3dum.dll": KB, "range ...": KB, "site a+1<b+2": KB}."""
    text = copy.lab.ask("labheap")
    if not text.startswith("heap lost="):
        return {}
    head, *rows = text.split(" ; ")
    out = {k: int(v) for k, v in (p.split("=") for p in head.split()[1:])}
    for row in rows:
        what, kb, _ = row.rsplit(" ", 2)
        out[what] = out.get(what, 0) + int(kb[3:])
    return out


def biggest_growth(early, late, most=20):
    """The numbers that grew or shrank most, in their own unit: {name: late - early}."""
    change = {k: late.get(k, 0) - early.get(k, 0) for k in {*early, *late}}
    return {k: v for k, v in sorted(change.items(), key=lambda c: (-abs(c[1]), c[0]))[:most] if v}


def what_grew(early, late, most=25):
    """The counts that changed most between two moments, biggest change for its size first."""
    change = {k: (early.get(k, 0), late.get(k, 0)) for k in {*early, *late} if early.get(k, 0) != late.get(k, 0)}
    return dict(sorted(change.items(), key=lambda c: -abs(c[1][1] - c[1][0]) / (c[1][0] + 100))[:most])


# the other outdoor worlds of step 2: where the friend stands (wiki, Survey of the other outdoor worlds); IDs without
# the plugin's place in the load order
SECOND_PLACES = {
    "north": ("FreesideNorthWorld", "12D94D", (1, 1)), "mormon": ("FreesideFortWorld", "12D94E", (1, 0)),
    "tent": ("TheFortWorld", "13C0B6", (0, 0)), "gomorrah": ("GamorrahWorld", "110628", (0, 0)),
    "boulder": ("BoulderCityWorld", "14C723", (0, 0)),
    "mccarran": ("WastelandNVmini", "148C05", (0, -5)), "northvegas": ("WastelandNVmini", "148C05", (0, 5)),
    "villa": ("NVDLC01Villa", "000BAC", (-3, 2)), "westtown": ("NVDLC01WestTownN", "001315", (0, 1)),
    "zion": ("NVDLC02ZionCanyon", "00683B", (-5, -7)), "bigmt": ("NVDLC03BigMT", "000E81", (-3, -5)),
    "hopeville": ("NVDLC04Road01World", "002866", (1, 1)), "divide": ("NVDLC04DivideWorld", "002C7E", (4, 0)),
}


def scenario_secondplaces(host, friend, args, watch):
    """The friend alone in each of --places while the host is in the Mojave: who is frozen with the second world off,
    nobody with it on; then the host walks in while it runs, and leaves again."""
    two_players(host, friend, args)
    look = SecondWorldLook(host, friend, args.extra.setdefault("secondplaces", []))
    host.lab.ask(SECOND_HOST)
    for place in args.places.split(","):
        name, low, (x, y) = SECOND_PLACES[place]
        host.lab.ask("secondworld off")
        friend.lab.ask(f"cow {name} {x} {y}")
        wait_quiet(host, friend, 15)
        look(f"{place}, off", "")
        host.lab.ask("secondworld on")
        wait_quiet(host, friend, 15)
        ran = dict(re.findall(r"(\w+)=(\S+)", host.lab.ask("labstate world2").partition(" ; ")[0])).get("space", "0")
        if int(ran, 16) & 0xFFFFFF != int(low, 16):
            look.bad.append(f"{place}: the host runs {ran}, not {low}")
            continue
        if look(f"{place}, on", ran)["loaded"] == 0:
            look.bad.append(f"{place}: nobody loaded in the host's game")
        host.lab.ask(f"cow {name} {x} {y}")
        wait_quiet(host, friend, 15)
        look(f"{place}, the host there too", "")
        if held := held_near(friend, 4096):
            look.bad.append(f"{place}: the host there, and the friend holds {held}")
        host.lab.ask(SECOND_HOST)
        wait_quiet(host, friend, 15)
        look(f"{place}, the host gone again", ran)
    watch.compared.add("secondplaces")
    if look.bad:
        raise Failure(" | ".join(look.bad))


SECOND_BOUND = {"0010FA82", "0010EB29"}   # the hostages in Boulder City; they and holograms can't fight


def scenario_secondspots(host, friend, args, watch):
    """In each of --places, with the host in the Mojave: people stand frozen with the second world off. With it on, a
    fight (both ways, kill and loot), a line whose item reaches the friend alone, a line that starts a fight, and
    nothing changes beside the host."""
    play = None
    item_line, item_end, _ = find_line(host, "item")
    fight_line, fight_end, _ = find_line(host, "combat")
    for place in args.places.split(","):
        name, low, (x, y) = SECOND_PLACES[place]
        way = f"cow {name} {x} {y}"
        if play is None:
            play = SecondWorldPlay(host, friend, args, watch, "secondspots", way, "")
            play.what = place
        else:
            friend.lab.ask("closemenu")
            play.go(way, "", place)
        if not (held := held_near(friend, 20000)):
            play.note("somebody stands frozen with it off", False)
            continue
        play.steps.append({"step": f"{place}, off: frozen", "held": held})
        host.lab.ask("secondworld on")
        wait_for(host, friend, 20, lambda: low in host.lab.ask("labstate world2"))
        play.world = dict(re.findall(r"(\w+)=(\S+)", host.lab.ask("labstate world2").partition(" ; ")[0])).get("space", "")
        if not play.note("the host's game runs it", play.world[2:] == low, space=play.world):
            continue
        play.turn_on()
        npc = next((r for r in sorted(held, key=lambda r: float(held[r][1]))
                    if r not in SECOND_BOUND and "Hologram" not in str(held[r][0]) and not dead_in(host, r)), None)
        if npc is None:
            play.note("somebody there is alive", False, held=held)
            continue
        friend.lab.ask(f"player.moveto {npc} 0 150 20")
        wait_quiet(host, friend, 3)
        before = player_items(friend), player_items(host)
        said = friend.lab.ask(f"labline {npc} {item_line} {item_end}")
        wait_quiet(host, friend, 6)
        got = item_change(before[0], player_items(friend)), item_change(before[1], player_items(host))
        play.note("a line's item reaches the friend alone", got[0] and not got[1], said=said, friend=got[0], host=got[1])
        try:
            play.fight(npc)
        except Failure as e:
            host.check_alive()
            friend.check_alive()
            play.note("the fight", False, why=str(e))
        # one with a fight of their own goes on with it (the Divide's mole rats and Marked Men)
        npc = next((r for r in [npc, *held] if r not in SECOND_BOUND and "Hologram" not in str(held[r][0]) and
                    not dead_in(host, r) and host.lab.ask(f"labtarget {r}") == "none"), npc)
        friend.lab.ask(f"player.moveto {npc} 0 150 20")
        wait_quiet(host, friend, 2)
        host.lab.ask(f"on {npc} setav confidence 4")   # a coward (a gambler on the Strip) runs instead
        friend.lab.ask(f"labline {npc} {fight_line} {fight_end}")
        began, took = wait_for(host, friend, 10, lambda: host.lab.ask(f"labtarget {npc}") == play.player)
        play.note("a line's NPC goes for the friend", began, npc=npc, name=held[npc][0],
                  target=host.lab.ask(f"labtarget {npc}"), after=took)
        host.lab.ask(f"on {npc} stopcombat")
        play.look(f"{place} at the end", play.world)
        play.area_unchanged()
    watch.compared.add("secondspots")
    if play.bad or play.look.bad:
        raise Failure(" | ".join(play.look.bad + play.bad))


def scenario_secondlong(host, friend, args, watch):
    """The second outdoor world for a whole session (--seconds 3600): round after round the friend walks Freeside and
    the Strip while the host travels, goes indoors, walks in on them and leaves again. Every step is checked as in
    secondarea; the host's memory at the same step of each round shows whether anything climbs. --second-off: the same
    rounds without the second world, to compare."""
    two_players(host, friend, args)
    look = SecondWorldLook(host, friend, args.extra.setdefault("secondlong", []))
    rounds, counts, owners, heaps = args.extra.setdefault("rounds", []), [], args.extra.setdefault("owners", []), []
    host.lab.ask(SECOND_HOST)
    host.lab.ask("secondworld " + ("off" if args.second_off else "on"))
    if args.heap_watch:
        print("host:", host.lab.ask("labheap on"), flush=True)
    end = time.time() + max(args.seconds, 60)
    spots = {FREESIDE: ("FreesideWorld", [(0, 0), (2, 3), (-4, -3), (0, -1)]), STRIP: ("TheStripWorldNew", [(0, 0), (0, 2), (-1, 0)])}
    hosts = ["cow WastelandNV 0 0", "coc GSDocMitchellHouse", SECOND_HOST]
    n = 0
    runs = lambda world: "" if args.second_off else world
    while time.time() < end:
        n += 1
        for world, (name, cells) in spots.items():
            for i, (x, y) in enumerate(cells):
                friend.lab.ask(f"cow {name} {x} {y}")
                host.lab.ask(hosts[(n + i) % len(hosts)])
                wait_quiet(host, friend, 20)
                row = look(f"round {n}, {name} {x}, {y}", runs(world))
                if not args.second_off and row["loaded"] == 0 and (x, y) == (0, 0):
                    look.bad.append(f"round {n}: nobody loaded in {name}")
            host.lab.ask(f"cow {name} 0 0")   # the host walks in, then leaves again
            wait_quiet(host, friend, 20)
            look(f"round {n}, the host in {name} too", "")
            if held := held_near(friend, 4096):
                look.bad.append(f"round {n}: the host in {name}, and the friend holds {held}")
            host.lab.ask(SECOND_HOST)
            wait_quiet(host, friend, 20)
            look(f"round {n}, the host gone from {name}", runs(world))
        friend.lab.ask(SECOND_HOST)
        wait_quiet(host, friend, 20)
        look(f"round {n}, together", "")
        rounds.append({"round": n, "minutes": round((args.seconds - (end - time.time())) / 60, 1),
                       "host": memory_of(host), "friend": memory_of(friend)})
        print("second long:", rounds[-1], flush=True)
        counts.append({"host": counts_of(host), "friend": counts_of(friend)})
        print("second long counts:", counts[-1], flush=True)
        owners.append({"host": owners_of(host), "friend": owners_of(friend)})
        print("second long owners:", owners[-1], flush=True)
        if args.heap_watch:
            heaps.append(heap_of(host))
            print("second long heap:", heaps[-1], flush=True)
        if len(look.bad) > 20:
            break
    if len(counts) > 3:   # the first rounds fill the game's caches
        args.extra["grew"] = {w: what_grew(counts[2][w], counts[-1][w]) for w in ("host", "friend")}
        print("  grew since round 3:", args.extra["grew"], flush=True)
        args.extra["owners_grew_kb"] = {w: biggest_growth(owners[2][w], owners[-1][w]) for w in ("host", "friend")}
        print("  by holder since round 3, KB:", args.extra["owners_grew_kb"], flush=True)
        if heaps:
            args.extra["heap_grew_kb"] = biggest_growth(heaps[2], heaps[-1], 40)
            print("  Windows heaps since round 3, KB:", args.extra["heap_grew_kb"], flush=True)
    args.extra["frames"] = {w: frame_times(c) for w, c in (("host", host), ("friend", friend))}
    args.extra["stops"] = {w: [f"{t} {ms} ms" for t, ms in re.findall(r"(?m)^(\S+) .*Hitch: a frame took (\d+) ms",
                                                                      c.log_text())
                               if int(ms) > 2000] for w, c in (("host", host), ("friend", friend))}
    print("  frame times:", args.extra["frames"], "stops over 2 s:", args.extra["stops"], flush=True)
    watch.compared.add("secondlong")
    if look.bad:
        raise Failure(" | ".join(look.bad[:20]))


OTHER_GROUND = ["cow TheStripWorldNew 0 0", "cow FreesideWorld 0 0", "coc GSProspectorSaloonInterior"]


def height_jumps(before, after):
    """NPCs whose height changed by over 300 while they hardly went anywhere: lifted or fallen, not walked."""
    return {r: [round(before[r][2]), round(at[2])] for r, at in after.items() if r in before and abs(at[2] - before[r][2]) > 300 and
            math.hypot(at[0] - before[r][0], at[1] - before[r][1]) < abs(at[2] - before[r][2])}


def scenario_otherground(host, friend, args, watch):
    """The host outdoors in the Mojave, the friend in another world or an interior whose coordinates the Mojave has too.
    The game measured the people there against the Mojave's ground and lifted those below it (Mister Holdout on the
    Strip, 6200 units, with a copy of a real save; two in the Goodsprings saloon). Each place with the guard on, then all
    of them with it off, in that order: who is lifted once is no longer where they belong. Both players arrive at the
    same moment, as when Mister Holdout was lifted; then the host goes indoors, when those lifted fall. Fails when
    anyone's height jumps with the guard on, or when it had nothing to do."""
    two_players(host, friend, args)
    host.lab.ask("secondworld on")
    host.lab.ask("farareas on")
    rows, bad = args.extra.setdefault("other_ground", []), []
    space = None

    def people(dead="0"):
        return {k.split(" ")[1]: tuple(float(n) for n in v["pos"].split(",")) for k, v in
                parse_items(host.lab.ask("labstate npcs")).items()
                if k.startswith("npc ") and v.get("dead") == dead and v.get("space") == space}

    for guard in ("on", "off"):
        for place in OTHER_GROUND:
            host.lab.ask("coc GSDocMitchellHouse")   # nobody is lifted while the host is indoors: where they belong
            friend.lab.ask(place)
            wait_quiet(host, friend, 12)
            space = re.search(r"^me .*space=(\w+)", friend.lab.ask("labstate npcs"))[1]
            first = people()
            friend.lab.ask(SECOND_HOST)
            wait_quiet(host, friend, 6)
            said = len(friend.log_text())
            host.lab.ask(f"ownground {guard}")
            friend.lab.ask(place)
            host.lab.ask("cow WastelandNV 0 0")
            jumps, seen = {}, 0
            for _ in range(5):
                wait_quiet(host, friend, 5)
                now = people()
                seen = max(seen, len(now))
                for r, at in now.items():
                    first.setdefault(r, at)
                jumps |= height_jumps(first, now)
            lifts = {k.split(" ")[1]: f"{v['times']} times, {v['most']}" for k, v in
                     parse_items(host.lab.ask("ownground")).items() if k.startswith("lift ")}
            host.lab.ask("coc GSDocMitchellHouse")
            wait_quiet(host, friend, 10)
            fell, died = height_jumps(first, people()), sorted(set(first) & set(people("1")))
            row = {"guard": guard, "place": place, "people": len(first), "seen": seen, "lifts": lifts, "jumps": jumps,
                   "after_indoors": fell, "died": died,
                   "desyncs": re.findall(r"WARN +(Desync: NPC .*)", friend.log_text()[said:])}
            rows.append(row)
            print("other ground:", row, flush=True)
            if guard == "on" and (jumps or fell or died):
                bad.append(f"{place}: with the guard on, heights jumped {jumps or fell}, died {died}")
    watch.compared.add("otherground")
    if bad:
        raise Failure(" | ".join(bad))
    if not any(r["lifts"] for r in rows if r["guard"] == "on"):
        raise Failure("the game would have lifted nobody, so the guard wasn't tested")


def scenario_secondvisit(host, friend, args, watch):
    """Only the step both long runs crashed after: the friend stays in Freeside, the host walks in and leaves again, and
    the second world starts there once more. Over and over for --seconds; --second-off: the same without it."""
    two_players(host, friend, args)
    look = SecondWorldLook(host, friend, args.extra.setdefault("secondvisit", []))
    host.lab.ask(SECOND_HOST)
    host.lab.ask("secondworld " + ("off" if args.second_off else "on"))
    friend.lab.ask("cow FreesideWorld 0 0")
    wait_quiet(host, friend, 15)
    look("before the first visit", "" if args.second_off else FREESIDE)
    end, n = time.time() + max(args.seconds, 60), 0
    while time.time() < end and not look.bad:
        n += 1
        args.extra["visits"] = n
        host.lab.ask("cow FreesideWorld 0 0")
        wait_quiet(host, friend, 8)
        look(f"visit {n}, the host in Freeside", "")
        host.lab.ask(SECOND_HOST)
        until = time.time() + 40   # all 25 cells, or as long as they take, then some time to run
        while not args.second_off and time.time() < until:
            if int((re.search(r"cells=(\d+)", host.lab.ask("labstate world2")) or [0, 0])[1]) >= 25:
                break
            wait_quiet(host, friend, 1)
        wait_quiet(host, friend, 20 if args.second_off else 12)
        look(f"visit {n}, the host gone", "" if args.second_off else FREESIDE)
    watch.compared.add("secondvisit")
    if look.bad:
        raise Failure(" | ".join(look.bad[:20]))


class MemoryBook:
    """Both games' memory over a run: a trace every 2 s (memory.jsonl), and the median of a few looks at each step."""
    def __init__(self, host, friend, args):
        self.host, self.friend, self.args = host, friend, args
        self.trace = args.out_dir / "memory.jsonl"
        self.steps = args.extra.setdefault("memory", [])

    def look(self, label):
        row = {"t": round(time.time(), 1), "label": label, "host": memory_of(self.host)}
        if self.friend.pid and alive(self.friend.pid):
            row["friend"] = memory_of(self.friend)
        with open(self.trace, "a", encoding="utf-8") as t:
            t.write(json.dumps(row) + "\n")
        return row

    def wait(self, seconds, label=""):
        end = time.time() + seconds
        while time.time() < end:
            self.host.check_alive()
            self.friend.check_alive()
            self.look(label)
            time.sleep(min(2, max(0, end - time.time())))

    def step(self, label):
        """What the game holds once settled: the median of 5 looks over 4 s."""
        rows = []
        for _ in range(5):
            self.host.check_alive()
            self.friend.check_alive()
            rows.append(self.look(label))
            time.sleep(0.8)
        out = {"label": label}
        for who in ("host", "friend"):
            seen = [r[who] for r in rows if who in r]
            if seen:
                out[who] = {k: sorted(r[k] for r in seen)[len(seen) // 2] for k in seen[0]}
        self.steps.append(out)
        h = out["host"]
        print(f"  {label}: free {h['free']}, largest {h['largest']}, commit {h['commit']}, textures {h['texmb']}, "
              f"cells {h['ext']}+{h['int']}", flush=True)
        return out


# far areas for the memory scenarios: cells with little and much in them, far from FARMEM_HOST; interiors small to large
FARMEM_HOST = (-18, 3)
FARMEM_OUT = {"desert": (22, 22), "camp": (10, -10), "town": (4, -26)}
FARMEM_IN = ["NovacGiftShop", "GSDocMitchellHouse", "Gomorrah00", "TOPSCasino", "Gomorrah01"]


def far_places(host):
    """How many far cells and interiors the host has attached now, by its own log."""
    text = host.log_text()
    cells = len(re.findall(r"Far cells: cell -?\d+, -?\d+ attached \(state", text)) - \
        len(re.findall(r"Far cells: cell -?\d+, -?\d+ (?:let go \(state|is one of the player's grid cells)", text))
    inside = len(re.findall(r"Far interior \w+: attached", text)) - len(re.findall(r"Far interior \w+: detached", text))
    return cells, inside


def frame_times(copy):
    """Frame times from the game's own log, which counts them every 30 s: the median and slowest half minute's average
    in ms, and how many frames took over 50 ms."""
    text = copy.log_text()
    rows = re.findall(r"(\d\d):(\d\d):([\d.]+) INFO +Frame cost: .* over (\d+) frames; (\d+) frames over 50 ms", text)
    spans, last = [], None
    for h, m, s, frames, _ in rows:
        t = int(h) * 3600 + int(m) * 60 + float(s)
        if last is not None and 0 < t - last < 60:
            spans.append((t - last) * 1000 / int(frames))
        last = t
    spans.sort()
    return {"median_ms": round(spans[len(spans) // 2], 2), "slowest_ms": round(spans[-1], 2),
            "over_50ms": int(rows[-1][4])} if spans else {}


def device_loss(host, book, args):
    """The host's graphics device is lost and wants a reset, as after an alt-tab out of full screen, three times."""
    seen = [host.lab.ask("labdevice")]
    for _ in range(3):
        host.lab.ask("labdevice lose")
        time.sleep(6)
        host.check_alive()
        seen.append(host.lab.ask("labdevice"))
    args.extra["device"] = seen
    for line in seen:
        print("  ", line, flush=True)
    book.step("after 3 lost devices")
    if "waiting=1" in seen[-1] or not re.search(r"resets=[1-9]", seen[-1]):
        raise Failure(f"the graphics device did not come back: {seen[-1]}")


def scenario_bufferfail(host, friend, args, watch):
    """The crash at +A76871 (2026-12-22, a far area's land drawn for the first time): DirectX refuses the game a vertex
    buffer and the game uses what it got anyway (vertex_buffers.cpp). The friend travels far away and the host moves
    between places while DirectX refuses every new one. Then it works again and both games must have come through. --buffer-fix off leaves the game's code as it was. Fails on a
    crash, or if nothing was refused. Pictures: while it refuses and after."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    print("host:", host.lab.ask(f"bufferfix {args.buffer_fix}"), flush=True)
    friend.lab.ask("cow WastelandNV 0 0")
    host.lab.ask("cow WastelandNV -18 3")
    sample(host, friend, args, watch, 12)
    print("host:", host.lab.ask("labbufferfail on"), flush=True)
    friend.lab.ask("cow WastelandNV 22 22")   # the host loads the land around them
    sample(host, friend, args, watch, 15)
    host.check_alive()
    for x, y in FAR_SPOTS[1:3]:
        host.lab.ask(f"cow WastelandNV {x} {y}")
        sample(host, friend, args, watch, 10)
        host.check_alive()
    picture(host, args, "while-refused")
    seen = args.extra["buffers"] = [host.lab.ask("labbuffers")]
    seen.append(host.lab.ask("labbufferfail off"))
    sample(host, friend, args, watch, 10)
    picture(host, args, "after")
    seen.append(host.lab.ask("labbuffers"))
    host.check_alive()
    print("host:", *seen, sep="\n   ", flush=True)
    if not re.search(r"refused=[1-9]", seen[-1]):
        raise Failure(f"no vertex buffer was refused, so nothing was tested: {seen[-1]}")
    watch.compared.add("bufferfail")


TABLE_SPOTS = ((0, 0), (-18, 3), (22, 22), (13, 18), (-9, -14), (18, -9))


def scenario_texturetable(host, friend, args, watch):
    """The crashes at +661A74 and +65C571 (2026-12-22), both when the host leaves Dead Money's fountain in the middle of
    the talk there: the game's table of textures keeps an entry that has been freed (texture_table.cpp), and a talking
    hologram's model is gone when its line ends (talk_end.cpp). Both players go to the villa, the host uses the fountain
    and leaves; then both move about. Each time both tables are counted. --table-fix off and --talk-fix off leave the
    game's code as it was; with the table's off it is only reported. Fails on a crash, on a file listed twice, on an
    entry left behind, or if the talk or the second listing did not come."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        print(c.lab.ask(f"texturetable {args.table_fix}"), c.lab.ask(f"talkend {args.talk_fix}"), flush=True)
    host.lab.ask("farareas on")
    rows = []

    def count(what):
        row = {who: c.lab.ask("texturetable") for who, c in (("host", host), ("friend", friend))}
        rows.append({"at": what, **row})
        print(f"  {what}:", row, host.lab.ask("talkend"), flush=True)
    count("start")
    for c in (host, friend):
        c.lab.ask("cow NVDLC01Villa -3 2")
    sample(host, friend, args, watch, 14)
    count("villa")
    print("host:", host.lab.ask("player.moveto 01013C86 0 -100 20"), host.lab.ask("activate 01013C86"), flush=True)
    talk = False
    for _ in range(20):
        sample(host, friend, args, watch, 1)
        talk = talk or host.lab.ask("labtalk") != "closed"
        if talk:
            break
    sample(host, friend, args, watch, 3)
    count("fountain")
    host.lab.ask("closemenu")
    host.lab.ask("cow WastelandNV -18 3")
    sample(host, friend, args, watch, 25)
    count("host left")
    for n, (x, y) in enumerate(TABLE_SPOTS[:args.trips or 3]):
        host.lab.ask(f"cow WastelandNV {x} {y}")
        friend.lab.ask(f"cow WastelandNV {y} {x}")
        sample(host, friend, args, watch, 10)
        for c in (host, friend):
            c.check_alive()
            c.lab.ask("labpurge textures")
        count(f"trip {n + 1}")
    args.extra["texturetable"] = rows
    args.extra["talkend"] = host.lab.ask("talkend")
    if not talk:
        raise Failure("no one talked at the fountain, so nothing was tested")
    if args.table_fix == "on":
        bad = [(row["at"], who, row[who]) for row in rows for who in ("host", "friend")
               if not re.search(r"texturetable=1 .* twice=0 left=0 ", row[who])]
        if bad:
            raise Failure(f"the table of textures isn't clean: {bad[:3]}")
        again = [int(re.search(r"again=(\d+)", row["host"]).group(1)) for row in rows]
        if again[-1] == again[0]:
            raise Failure(f"no file was listed a second time, so nothing was tested: {rows[-1]}")
    watch.compared.add("texturetable")


def scenario_purgeclash(host, friend, args, watch):
    """The freeze the breaker found (2026-12-22): the main thread lets go of unused textures while a loading screen is drawn,
    and the two wait for each other (purge_guard.cpp). After a move, with textures left over, the host plays that moment
    five times; then both games play on and textures are let go as usual. --purge-guard off leaves the game's code as it
    was: the host freezes. Fails on a freeze or a crash, if the guard was not needed, or if nothing is let go afterwards."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    print("host:", host.lab.ask(f"purgeguard {args.purge_guard}"), flush=True)
    seen = args.extra["purges"] = []
    for x, y in ((0, 0), (22, 22), (-18, 3), (13, 18), (-9, -14)):
        host.lab.ask(f"cow WastelandNV {x} {y}")
        sample(host, friend, args, watch, 8)
        before = host.lab.ask("labmem")
        seen.append(host.lab.ask("labpurgeclash"))
        host.lab.ask("labpurge textures")
        sample(host, friend, args, watch, 1)
        after = host.lab.ask("labmem")
        found = [re.search(r"texunused=(\d+)", text or "") for text in (before, after)]
        if not all(found):
            raise Failure(f"the host stopped answering at clash {len(seen) // 2 + 1}: the freeze (last answer: {after!r})")
        unused = [int(m.group(1)) for m in found]
        seen.append(unused)
        print("  host:", *seen[-2:], flush=True)
        host.check_alive()
    left = int(re.search(r"left=(\d+)", seen[-2]).group(1))
    if left < 5:
        raise Failure(f"the other thread was in the way only {left} times of 5, so nothing was tested")
    if not any(b < a for a, b in seen[1::2]):
        raise Failure(f"no unused texture was let go afterwards: {seen}")
    watch.compared.add("purgeclash")


def scenario_farmem(host, friend, args, watch):
    """Where the host's memory goes: before a far area, with it, after it is let go, and after each of the game's own
    ways to free what it keeps. --mem-part picks outdoors (odd runs first a desert, even ones first a town) or
    interiors, so that the two can run side by side on two pairs."""
    book = MemoryBook(host, friend, args)
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas off")
    hx, hy = FARMEM_HOST
    host.lab.ask(f"cow WastelandNV {hx} {hy}")
    out = args.mem_part == "outdoors"
    places = list(FARMEM_OUT) if out else list(FARMEM_IN)
    if args.run_number % 2 == 0:
        places.reverse()
    for place in places:
        friend.lab.ask(("cow WastelandNV %d %d" % FARMEM_OUT[place]) if out else f"coc {place}")
        book.wait(10, "settle")
        book.step(f"{place}: before")
        host.lab.ask("farareas on")
        book.wait(12 if out else 8, f"{place}: loading")
        row = book.step(f"{place}: attached")
        row["cells"], row["interiors"] = far_places(host)
        if out:   # with the host indoors the block is 5x5
            host.lab.ask("coc GSDocMitchellHouse")
            book.wait(18, f"{place}: 5x5 loading")
            row = book.step(f"{place}: 5x5, host indoors")
            row["cells"], row["interiors"] = far_places(host)
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            book.wait(8, "settle")
        host.lab.ask("farareas off")
        book.wait(4, f"{place}: let go")
        book.step(f"{place}: let go")
    for what in ("textures", "models", "cells", "textures"):
        print("  host:", host.lab.ask(f"labpurge {what}"), flush=True)
        book.wait(3, f"purge {what}")
        book.step(f"purged {what}")
    args.extra["frames"] = {w: frame_times(c) for w, c in (("host", host), ("friend", friend))}
    print("  frame times:", args.extra["frames"], flush=True)
    device_loss(host, book, args)
    watch.compared.add("farmem")


def scenario_alttab(host, friend, args, watch):
    """The friend's game on the whole screen (--friend-screen window: the mod's borderless window; full: real full
    screen. The friend's: it starts second, and no game starts while another is full screen), switched away from to the
    desktop and back five times: whether the game came to the front each time, whether its graphics device was lost, and
    whether it came back (screenshots with --shots)."""
    user32 = ctypes.windll.user32
    seen = args.extra.setdefault("device", [friend.lab.ask("labdevice")])

    def look(label, front):
        friend.check_alive()
        reply = friend.lab.ask("labdevice")
        seen.append(f"{label}: {reply} in front: {in_front()}")
        print("  " + seen[-1], flush=True)
        if f"front={front}" not in reply:
            raise Failure(f"{label}: the game was {'not ' if front else 'still '}in front, so nothing was tested: "
                          f"{seen[-1]} (the game: {friend.pid})")
        return reply

    bring_to_front(friend.pid)
    time.sleep(8)
    first = look("start", 1)
    if f"windowed={0 if args.friend_screen == 'full' else 1}" not in first:
        raise Failure(f"not the screen mode asked for ({args.friend_screen}): {first}")
    take_shot(friend, args, "before alt-tab")
    for n in range(5):
        user32.keybd_event(0x12, 0, 0, 0)
        user32.keybd_event(0x12, 0, 2, 0)
        user32.SetForegroundWindow(user32.FindWindowW("Progman", None))
        time.sleep(4)
        look(f"{n} away", 0)
        bring_to_front(friend.pid)
        time.sleep(6)
        last = look(f"{n} back", 1)
    take_shot(friend, args, "after alt-tab")
    watch.compared.add("alttab")
    if "texmem=0" in last or re.search(r"last=8|waiting=1", last):
        raise Failure(f"the graphics device did not come back: {last}")
    if args.friend_screen == "full" and not re.search(r"resets=[1-9]", last):
        raise Failure(f"full screen, but the device was never lost: {last}")


FARTIGHT_TOUR = [("cow", 4, -26), ("coc", "Gomorrah00"), ("cow", 22, 22), ("coc", "TOPSCasino"), ("cow", 10, -10),
                 ("coc", "GSDocMitchellHouse"), ("coc", "Gomorrah01"), ("cow", -4, 20)]


FARTIGHT_HOST = [(-18, 3), (-16, 1), "GSProspectorSaloonInterior", (-18, 3), (-20, 5)]


def scenario_fartight(host, friend, args, watch):
    """The host's game near its memory limit (--tight-mb of address space left free, held by the lab), the friend going
    from one far place to the next for --seconds. How long each place stays without anything run for the friend, what
    was unloaded to make room and how long that took, and the least that was left. Fails on a crash or if a place gets
    nothing for 20 s. --far-room old: the limit as before 2026-12-22."""
    book = MemoryBook(host, friend, args)
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"cow WastelandNV {FARMEM_HOST[0]} {FARMEM_HOST[1]}")
    host.lab.ask(f"farroom {args.far_room}")
    host.lab.ask("farareas on")
    book.wait(10, "settle")
    held = 0
    waits, least, stop = [], {}, time.time() + args.seconds
    queue, queue_most = {}, {}   # bytes each game had waiting to be sent
    n = 0
    while time.time() < stop or n < len(FARTIGHT_TOUR):
        place = FARTIGHT_TOUR[n % len(FARTIGHT_TOUR)]
        # only takes more, never gives back: what the mod frees must do the rest
        want = int(memory_of(host)["free"] - args.tight_mb)
        if want >= 8:
            held += want
            host.lab.ask(f"labfill {held}")
        if args.host_moves and n:   # the host on the move too, always far from the friend's next place
            spot = FARTIGHT_HOST[n % len(FARTIGHT_HOST)]
            host.lab.ask(f"coc {spot}" if isinstance(spot, str) else f"cow WastelandNV {spot[0]} {spot[1]}")
            time.sleep(6)
        at = len(host.log_text())
        friend.lab.ask(f"cow WastelandNV {place[1]} {place[2]}" if place[0] == "cow" else f"coc {place[1]}")
        t0, first = time.time(), None
        while time.time() < t0 + 20:
            for c in (host, friend):
                c.check_alive()
            m = book.look(f"{n} {place[1:]}")["host"]
            for k in ("free", "largest"):
                least[k] = min(least.get(k, 9999), m[k])
            new = host.log_text()[at:]
            if first is None and re.search(r"Far cells: cell .* attached around a friend|Far interiors: \w+ attached for", new):
                first = round(time.time() - t0, 1)
            time.sleep(1)
        waits.append({"place": " ".join(map(str, place)), "first_s": first, "free": m["free"]})
        for c in (host, friend):
            now, most = map(int, re.findall(r"=(\d+)", c.lab.ask("labqueue")))
            queue.setdefault(c.role, []).append(now)
            queue_most[c.role] = most
        print(f"  {n} {place}: first area after {first} s; free {m['free']}, largest {m['largest']}, holding {held}", flush=True)
        n += 1
    text = host.log_text()
    freed = [int(v) for v in re.findall(r"unloaded \d+ cells our game kept in (\d+) ms", text)]
    args.extra["tight"] = {"room": args.far_room, "waits": waits, "least": least, "held": held,
                           "refused": len(re.findall(r"nothing more is run for friends until", text)),
                           "unloaded": sum(int(v) for v in re.findall(r"unloaded (\d+) cells our game kept", text)), "unload_ms": freed,
                           "unused_ms": re.findall(r"the (models|textures) nothing uses in (\d+) ms", text), "frames": frame_times(host),
                           # parts, the longest in ms, what it was, getting ready and tidying up in ms at most
                           "model_parts": re.findall(r"(\d+) parts, the longest ([\d.]+) ms \((\w+); getting ready and tidying up ([\d.]+)", text),
                           "textures": host.lab.ask("labtextures"),
                           "queue": queue, "queue_most": queue_most}
    print("  ", json.dumps(args.extra["tight"]), flush=True)
    watch.compared.add("fartight")
    missed = [w["place"] for w in waits if w["first_s"] is None]
    if missed:
        raise Failure(f"nothing run for the friend within 20 s at {len(missed)} of {len(waits)} places: {missed[:8]}")


def scenario_farlimit(host, friend, args, watch):
    """The host's game at our two memory limits (far_area.h: under 650 MB free it tidies, under 350 it runs nothing more
    for friends). The lab fills it to 750, 600 and 320 MB free; at each the friend goes to Freeside (the second outdoor
    world) and to two far places of the wasteland, and the host saves. Then the filler goes, and the friend should get
    their area back; then the save made at 320 is loaded, once with room and once with 320 MB free again. Fails on a crash, a save that isn't written, or when nothing
    comes back; what happens under the limit itself is written down, not judged."""
    two_players(host, friend, args)
    host.lab.ask(SECOND_HOST)
    host.lab.ask("secondworld on")
    host.lab.ask("farareas on")
    time.sleep(10)
    out = args.extra.setdefault("limit", [])
    held = 0
    saves = saves_folder(args.root, host.name)

    def fill(target):
        nonlocal held
        for _ in range(8):   # the mod gives some back in between
            want = int(memory_of(host)["free"] - target)
            if want < 8:
                return
            held += want
            host.lab.ask(f"labfill {held}")
            time.sleep(1.5)

    def go(label, order, target=None):
        if target:
            fill(target)
        at, asked = len(host.log_text()), memory_of(host)["free"]
        friend.lab.ask(order)
        t0, first, least = time.time(), None, 9999
        while time.time() < t0 + 25:
            for c in (host, friend):
                c.check_alive()
            least = min(least, memory_of(host)["free"])
            if first is None and re.search(r"Far cells: cell .* attached around a friend|Second world: .* (?:runs|attached|started)",
                                           host.log_text()[at:]):
                first = round(time.time() - t0, 1)
            time.sleep(1)
        world = dict(re.findall(r"(\w+)=(\S+)", host.lab.ask("labstate world2").partition(" ; ")[0]))
        row = {"at": label, "friend": order, "free_before": asked, "least": least, "free": memory_of(host)["free"],
               "first_s": first, "second_world": world.get("space"), "second_cells": world.get("cells"),
               "held_near": len(held_near(friend, 4096)), "owners": owners_of(host),
               "said": [l[13:260] for l in host.log_text()[at:].splitlines()
                        if "Far areas:" in l or "WARN  Second world:" in l or "Second world: run again" in l][:12]}
        out.append(row)
        print("limit:", row, flush=True)
        if row["held_near"] and "Freeside" in order and "too short of memory to run it" not in host.log_text():
            raise Failure(f"{label}: the friend holds NPCs in Freeside and the host's log doesn't say why")
        return row

    def save(name):
        host.lab.ask(f'save "{name}"')
        end = time.time() + 20
        size = 0
        while time.time() < end:
            host.check_alive()
            now = (saves / f"{name}.fos").stat().st_size if (saves / f"{name}.fos").is_file() else 0
            if now and now == size:
                break
            size = now
            time.sleep(1)
        out.append({"save": name, "bytes": size, "nvse": (saves / f"{name}.nvse").is_file(), "free": memory_of(host)["free"]})
        print("limit:", out[-1], flush=True)
        if not size:
            raise Failure(f"no save written with {out[-1]['free']} MB free")

    freeside, places = "cow FreesideWorld 0 0", ["cow WastelandNV 22 22", "cow WastelandNV 4 -26"]
    go("before", freeside)
    for target in (750, 600, 320):
        for n, order in enumerate([places[0], freeside, places[1]]):
            go(f"{target} MB", order, target)
        save(f"NVCoopLimit{target}")
    host.lab.ask("labfill 0")
    held = 0
    t0 = time.time()
    back = None
    while time.time() < t0 + 60 and back is None:   # the friend stays where nothing ran
        if not held_near(friend, 4096):
            back = round(time.time() - t0, 1)
        time.sleep(1)
    args.extra["back_after_s"] = back
    print("limit: room again, the friend holds nobody near after", back, "s", flush=True)
    after = go("room again", freeside)
    soak_save_load(host, friend, args, watch, "NVCoopLimit320", save=False)
    time.sleep(20)   # the friend is brought to the host some seconds after a load; sent off before that, they come back
    loaded = go("after loading the save made at 320", freeside)
    fill(320)
    soak_save_load(host, friend, args, watch, "NVCoopLimit320", save=False)
    time.sleep(20)   # the friend is brought to the host some seconds after a load; sent off before that, they come back
    tight = go("the same with 320 MB free again", freeside)
    host.lab.ask("labfill 0")
    time.sleep(15)
    out.append({"at": "room after that load", "held_near": len(held_near(friend, 4096)), "free": memory_of(host)["free"],
                "second_world": dict(re.findall(r"(\w+)=(\S+)", host.lab.ask("labstate world2").partition(" ; ")[0])).get("space")})
    print("limit:", out[-1], flush=True)
    watch.compared.add("farlimit")
    if back is None or after["first_s"] is None and after["second_world"] in (None, "00000000"):
        raise Failure(f"with room again the friend got nothing back (held near until {back}; {after})")
    if loaded["second_world"] in (None, "00000000"):
        raise Failure(f"after the load nothing runs for the friend: {loaded}")
    if out[-1]["second_world"] in (None, "00000000") or out[-1]["held_near"]:
        raise Failure(f"with room again after the load near the limit, nothing runs for the friend: {out[-1]}, before it {tight}")


def soak_save_load(host, friend, args, watch, name, save=True):
    if save:
        print("host saves:", host.lab.ask(f'save "{name}"'), flush=True)
        time.sleep(5)
    print("host loads:", host.lab.ask(f'load "{name}"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")


def scenario_followload(host, friend, args, watch):
    """The soak's friend crash at +159456 (2026-12-20): the friend stands two cells from the host, which saves and
    loads; the friend loads its linked save and then follows the host. Repeats until --seconds run out."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    end = time.time() + args.seconds
    cycle = args.run_number - 1
    loads = 0
    while time.time() < end:
        hx, hy = FAR_SPOTS[cycle % len(FAR_SPOTS)]
        print(f"cycle {cycle}: host at {hx}, {hy}, friend two cells off; the host saves and loads", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 10)
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 8)
        soak_save_load(host, friend, args, watch, "nvtest-follow")
        loads += 1
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        sample(host, friend, args, watch, 15)
        cycle += 1
    args.extra["loads"] = loads
    watch.compared.add("followload")


ITEMLOAD_DROPS = 24
ITEMLOAD_KEPT = 3   # each player drops as many before the save: those must be there once in both games after each load


def scenario_itemload(host, friend, args, watch, ids="new"):
    """The friend's crashes in Johnny Guitar after a save load (+30D0D and +21896, 2026-12-23): the friend's game deleted
    its copies of the host's items by the IDs they had before the load. The host saves, drops items, waits until the
    friend has copies, and loads. After the load the friend may ask to delete nothing by an ID from before it, and nothing that isn't an item. What both dropped before
    the save lies there once in both games after each load: neither doubled nor gone. "itemloadold" plays it as before the fix, and is meant to fail."""
    for c in (host, friend):
        print(f"{c.role}:", c.lab.ask(f"itemids {ids}"), flush=True)
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 5)
    rounds = args.extra["itemload"] = []
    for c in (host, friend):
        c.lab.ask(f"player.additem {ITEM} {ITEMLOAD_KEPT}")
        time.sleep(2)   # got and dropped within one look, our player never had them
        for _ in range(ITEMLOAD_KEPT):
            c.lab.ask(f"player.drop {ITEM} 1")
    sample(host, friend, args, watch, 8)
    start = [item_counts(c)["world"] for c in (host, friend)]
    print(f"itemload: {start} of the item lie there before the save (host, friend)", flush=True)
    if start[0] != start[1] or start[0] < 2 * ITEMLOAD_KEPT:
        raise Failure(f"the two games don't agree on the items before the save: {start}")
    for n in range(3):
        print("host saves:", host.lab.ask('save "nvtest-itemload"'), flush=True)
        time.sleep(4)
        host.lab.ask(f"player.additem {ITEM} {ITEMLOAD_DROPS}")
        for _ in range(ITEMLOAD_DROPS):
            host.lab.ask(f"player.drop {ITEM} 1")
        end = time.time() + 20
        while time.time() < end and len(item_counts(friend)["refs"]) < ITEMLOAD_DROPS:
            sample(host, friend, args, watch, 1)
        old = {r for r in item_counts(friend)["refs"] if r.startswith("FF")}
        mark = len(friend.log_text())
        overlay = [friend.lab.ask("overlayrefs")]
        soak_save_load(host, friend, args, watch, "nvtest-itemload", save=False)
        overlay.append(friend.lab.ask("overlayrefs"))
        sample(host, friend, args, watch, 15)
        end = time.time() + 20   # items settle and are seen again within some seconds
        while (lie := [item_counts(c)["world"] for c in (host, friend)]) != start and time.time() < end:
            sample(host, friend, args, watch, 2)
        after = friend.log_text()[mark:].partition("Save loaded")[2]
        asked = " ".join(re.findall(r"Lab: to delete by ID:(.*)", after))
        theirs = set(re.findall(r"FF\w{6}", overlay[1]))
        print(f"  copies before the load: {' '.join(sorted(old))}\n  Johnny Guitar's before and after: {overlay}\n"
              f"  asked to delete after it: {asked}", flush=True)
        gone = re.findall(r"Lab: deleting (\w{8}) \((.*?)\)(: NOT AN ITEM)?", after)
        rounds.append({"copies": len(old), "deleted": len(gone), "by_old_id": sorted({i for i, _, _ in gone} & old),
                       "asked": len(asked.split()) // 2,
                       "asked_for_nothing": re.findall(r"(FF\w{6}) \(none\)", asked), "plugin_had": sorted(theirs & old),
                       "lie_there": lie, "left_alone": after.count("isn't the item we knew by that ID"),
                       "not_items": [f"{i} ({what})" for i, what, bad in gone if bad]})
        print(f"itemload {n + 1}: {rounds[-1]}", flush=True)
        if not old:
            raise Failure("the friend made no copies of what the host dropped")
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
    # "by_old_id" alone is no fault: the friend's save holds copies too, and those are taken away and made anew
    # the game may give such an ID to anything again: what the friend asks to delete has to be there
    if any(r["asked_for_nothing"] for r in rounds):
        raise Failure("after a load the friend asked to delete by IDs from before it: "
                      f"{[len(r['asked_for_nothing']) for r in rounds]} a load, {rounds}")
    if any(r["deleted"] for r in rounds):   # deleting saved objects just after a load has crashed the game before
        raise Failure(f"after a load the friend deleted copies that are in its save, to make them again: {rounds}")
    if any(r["not_items"] for r in rounds):
        raise Failure(f"after a load the friend deleted something that isn't an item: {rounds}")
    if any(r["lie_there"] != start for r in rounds):
        raise Failure(f"items doubled or went after a load, {start} lay there before (host, friend): {rounds}")
    watch.compared.add("itemload")


LEAVE_HOST = (-2, 0)      # the friend is out of these NPCs' reach here
LEAVE_FRIEND = (4, 0)     # NCR troopers whose rolls differ
LEAVE_FAR = (10, -10)     # where the host goes first, and the friend follows
LEAVE_ON = "is switched on again: no copy stands for it any more"


def scenario_leavecopies(host, friend, args, watch):
    """The friend's crash of 2026-12-22 (+F154A and +4AD3B7, beside NCR Trooper 000E35D2): the friend is with NPCs that
    rolled differently in the two games, so its own are switched off for copies, and travels away: first while the
    host stays elsewhere, then 4 s after the host, whose leaving takes the copies away. Before that the host's game
    stands still for 15 s, as on a long loading screen, and shares nothing. None of the friend's own may be switched on
    in any of these. Each game start rolls once, so many short runs say more than many trips."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask("farareas on")
    trips, bad = args.extra.setdefault("leavecopies", []), []
    host.lab.ask("cow WastelandNV {} {}".format(*LEAVE_HOST))

    def leave(what, before):
        rows = parse_items(friend.lab.ask("labstate npcs"))
        trips.append(sum(1 for r in rows.values() if str(r.get("local", "")).startswith("FF")))
        mark = len(friend.log_text())
        to = before()
        friend.lab.ask("cow WastelandNV {} {}".format(*to))
        wait_quiet(host, friend, 7)
        on = friend.log_text()[mark:].count(LEAVE_ON)
        print(f"{what}: {trips[-1]} copies beside the friend, {on} of its own switched on as it left", flush=True)
        if on:
            bad.append(f"{what}: {on} of the friend's own switched on as it left")

    def host_first():
        host.lab.ask("cow WastelandNV {} {}".format(*LEAVE_FAR))
        wait_quiet(host, friend, 4)
        return LEAVE_FAR

    friend.lab.ask("cow WastelandNV {} {}".format(*LEAVE_FRIEND))
    wait_quiet(host, friend, 7)
    leave("the friend leaves alone", lambda: LEAVE_HOST)
    for c in (host, friend):
        c.lab.ask("cow WastelandNV {} {}".format(*LEAVE_FRIEND))
    wait_quiet(host, friend, 7)
    mark = len(friend.log_text())
    print("the host's game stands still:", host.lab.ask("freezetest 15"), flush=True)
    wait_quiet(host, friend, 4)
    on = friend.log_text()[mark:].count(LEAVE_ON)
    print(f"the host's game stood still: {on} of the friend's own switched on", flush=True)
    if on:
        bad.append(f"the host's game stood still: {on} of the friend's own switched on")
    leave("the host leaves first", host_first)
    watch.compared.add("leavecopies")
    if not all(trips):
        raise Failure(f"no NPC rolled differently: nothing was tested ({trips})")
    if bad:
        raise Failure(" | ".join(bad))


def scenario_soak(host, friend, args, watch):
    """A long session with far areas on, chaining what a real one does until --seconds run out: both travel to a
    spot together; the friend moves two cells off and the host goes in and out of a building; then, by cycle, the
    host saves and loads (the friend follows), the friend quits and joins again (and travels back to the host), or
    the host travels far away and back. Passes on no crash and no NPC through the ground; differences are kept."""
    def setup():
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        host.lab.ask("farareas on")
        host.lab.ask(f"farland {args.far_land}")

    setup()
    end = time.time() + args.seconds
    cycle = args.run_number - 1   # each run starts at another spot and step
    done = {"save_load": 0, "rejoin": 0, "far_travel": 0, "cycles": 0}
    while time.time() < end:
        hx, hy = FAR_SPOTS[cycle % len(FAR_SPOTS)]
        print(f"cycle {cycle}: both to {hx}, {hy}", flush=True)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        friend.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 12)
        friend.lab.ask(f"cow WastelandNV {hx + FARGRID_GAP} {hy}")
        sample(host, friend, args, watch, 8)
        inside = INTERIORS[cycle % len(INTERIORS)]
        print(f"  host into {inside} with the friend two cells off", flush=True)
        host.lab.ask(f"coc {inside}")
        sample(host, friend, args, watch, 16)
        host.lab.ask(f"cow WastelandNV {hx} {hy}")
        sample(host, friend, args, watch, 12)
        step = cycle % 3
        if step == 0:
            soak_save_load(host, friend, args, watch, "nvtest-soak")
            setup()
            done["save_load"] += 1
        elif step == 1:
            print("  friend quits and joins again", flush=True)
            rejoin(host, friend, args)
            setup()
            friend.lab.ask(f"cow WastelandNV {hx} {hy}")
            done["rejoin"] += 1
        else:
            fx, fy = FAR_SPOTS[(cycle + 2) % len(FAR_SPOTS)]
            print(f"  host travels far away to {fx}, {fy} and back", flush=True)
            host.lab.ask(f"cow WastelandNV {fx} {fy}")
            sample(host, friend, args, watch, 15)
            host.lab.ask(f"cow WastelandNV {hx} {hy}")
            done["far_travel"] += 1
        sample(host, friend, args, watch, 12)
        cycle += 1
        done["cycles"] += 1
    args.extra["soak"] = done
    watch.compared.add("soak")
    fell = args.extra["fell_through"] = fell_through(watch)
    if fell:
        args.extra["fell_where"] = fell_where(watch)
        raise Failure(f"{len(fell)} NPCs fell through the ground in the host's game: {fell}")


def wait_host(host, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        time.sleep(0.5)


# levelled NPCs the friend must copy (Primm's bandit bases, brief part 4), and where to spawn them
LEVELLED_BASES = ["001689C1", "001689C2"]
LEVELLED_PLACES = [None, (-18, 3), (10, -10)]   # None: where the save starts (Primm)


def scenario_levelled(host, friend, args, watch):
    """The host spawns levelled NPCs next to both players, so the friend has to make copies; name, factions and
    death must match. Then the friend kills one and reputation must change the same in both games."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for place in LEVELLED_PLACES:
        if place:
            for c in (host, friend):
                c.lab.ask(f"cow WastelandNV {place[0]} {place[1]}")
            sample(host, friend, args, watch, 15)
        for base in LEVELLED_BASES:
            print(f"host spawns {base} at {place or 'start'}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
        sample(host, friend, args, watch, args.seconds / len(LEVELLED_PLACES))
        f = parse_items(friend.lab.ask("labstate npcs"))
        made = [v for k, v in f.items() if k.startswith("npc FF") and v.get("dead") == "0" and v.get("shown") == "1"]
        print(f"friend sees {len(made)} spawned NPCs:", "; ".join(
            f'{v.get("name")} base={v.get("base")} factions={v.get("factions")}' for v in made), flush=True)
        if made and args.kill_by == "friend":
            print("friend kills one:", friend.lab.ask(f"killhere {made[0]['local']}"), flush=True)
            sample(host, friend, args, watch, 10)
        elif made:
            key = next(k for k, v in f.items() if v is made[0]).split(" ", 1)[1]
            print("host kills one:", host.lab.ask(f"on {key} kill player"), flush=True)
            sample(host, friend, args, watch, 10)
    # the same after the host saves and loads (the friend follows), and after the friend leaves and joins again
    print("host saves:", host.lab.ask('save "nvtest-levelled"'), flush=True)
    time.sleep(5)
    print("host loads:", host.lab.ask('load "nvtest-levelled"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 20)
    friend.leave()
    friend.pid = None
    shutil.copy2(friend.log, args.out_dir / "b-NVCoop-before-rejoin.log")
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)
    sample(host, friend, args, watch, 20)
    watch.compared.add("levelled")


CHURN_AT_ONCE = 8   # NPCs the host makes at a time
CHURN_BATCHES = 3   # batches alive at once


def scenario_copychurn(host, friend, args, watch):
    """The host makes and deletes NPCs without pause, so the friend makes and removes copies of them: hundreds a
    minute. A game crashed on a copy just made, or taken back into use, twice in about 2400 (FalloutNV.exe+4DD9D).
    With --task-watch on, a load task let go of once too often is logged even when the game doesn't crash."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for c in (host, friend):   # not earlier: it would make the loading screens minutes long
        print("a file under a load task is late by", c.lab.ask(f"childslow {args.child_slow}"), flush=True)
    batches, made, cycle, end = [], 0, 0, time.time() + args.seconds
    while time.time() < end:
        before = {k for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc FF")}
        host.lab.ask(f"player.placeatme {LEVELLED_BASES[cycle % 2]} {CHURN_AT_ONCE}")
        time.sleep(1.5)
        new = [k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))
               if k.startswith("npc FF") and k not in before]
        made += len(new)
        batches.append(new)
        if len(batches) > CHURN_BATCHES:
            for ref in batches.pop(0):
                host.lab.ask(f"on {ref} disable")
                host.lab.ask(f"on {ref} markfordelete")
        host.check_alive()
        friend.check_alive()
        cycle += 1
        if cycle % 20 == 0:
            print(f"{made} made by the host;",
                  *(c.lab.ask(q) for c in (host, friend) for q in ("taskwatch", "childfix")), sep=" | ", flush=True)
    args.extra["churn"] = {"made": made, "copies": friend.log_text().count("our copy of the host's")}
    if made < args.seconds / 2:   # about 55 a minute on a slow PC with --child-slow 5
        raise Failure(f"copy churn: only {made} NPCs made, so this tests little")
    watch.compared.add("copychurn")


SITTING_INSIDE = ("CampForlornHope02", "GSProspectorSaloonInterior")
RESURRECT_INSIDE = "CampForlornHope02"   # NCR soldiers, where the crash came
RESURRECT_AWAY = "Lucky38SuiteFloor22"
RESURRECT_ROUNDS = 4
SIT_SECONDS = 8
SIT_VISITS = 8


def sits(c, ref):
    m = re.search(r"-?\d+(\.\d+)?", c.lab.ask(f"evalon {ref} GetSitting"))
    return m[0] if m and float(m[0]) != 0 else ""


def living_npcs(c):
    return [k.split(" ", 1)[1] for k, v in parse_items(c.lab.ask("labstate npcs")).items()
            if k.startswith("npc ") and not k.startswith("npc FF") and v.get("dead") == "0"]


WEAPON_PLACES = ("CampForlornHope02", "GSProspectorSaloonInterior")


def scenario_weaponclash(host, friend, args, watch):
    """The friend's crash of 2026-12-23 (FalloutNV.exe+83D6CF): two threads change one NPC's weapon at the same moment,
    and one frees the list of files the other fills. NPCs load again and again; while another thread arms one, slowly,
    the main thread gives it the same weapon. --weapon-guard off: as the game does, so it should crash."""
    said = args.extra["weaponclash"] = {}
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        print(c.role, c.lab.ask(f"weaponguard {args.weapon_guard}"), flush=True)
    for trip in range(args.weapon_trips):
        for place in WEAPON_PLACES:
            for where in (place, RESURRECT_AWAY, place):   # the first visit is to know who is there
                for c in (host, friend):
                    c.lab.ask("pcb")
                    c.lab.ask(f"coc {where}")
                sample(host, friend, args, watch, 4)
                for c in (host, friend):
                    c.check_alive()
                    if where == place:
                        c.lab.ask(f"weaponguard slow {args.weapon_slow} {','.join(living_npcs(c))}")
        for c in (host, friend):
            said[c.role] = c.lab.ask("weaponguard")
        print(trip + 1, said, flush=True)
    counts = [dict(p.split("=") for p in s.split()) for s in said.values()]
    if any(int(c["gaveup"]) for c in counts):
        raise Failure(f"a wait ran out: {said}")
    if not any(int(c["together"]) for c in counts):
        raise Failure(f"no two threads changed one NPC's weapon together, so nothing was tested: {said}")
    watch.compared.add("weaponclash")
IDLE_PLACES = ("coc CampForlornHope02", "player.moveto 0011365E",   # that one lies on a floor bed: the crash's NPC
               "coc GSProspectorSaloonInterior", "player.moveto 0011365E")
IDLE_PAIR = ("0004BA13", "00003B06")   # FloorBedDynamicIdle, then FloorBedRightEntry: what the NPC had been given
FURNITURE_IDLES = {"floorbeddynamicidle.kf": "0004BA13", "floorsleepdynamicidle.kf": "000ACDB8",
                   "dynamicidle_chairfemalesit.kf": "0009B5D6", "dynamicidle_chairskirtsit.kf": "0009B5C2"}


def shares_idle(slots):
    """whether an NPC's special idle plays in an ordinary slot, not only in slot 7, its own (the lab's idleslots line)"""
    idle = slots.split("idle=", 1)[-1].split(" ")[0]
    return any(part.endswith("@" + idle) and not part.startswith("7:") for part in slots.split(" file=")[0].split())


def scenario_idlepair(host, friend, args, watch):
    """The friend's crash of 2026-12-23 (FalloutNV.exe+108D9D): an NPC on furniture is given the furniture's own idle,
    which plays in the ordinary slot already, and soon after another. The game frees the first and that slot plays on. An
    NPC on such furniture gets that one; for the others the lab puts their special idle in the ordinary slot, as the
    crash dump shows it. --idle-guard off: as the game does, so it should crash."""
    said = args.extra["idlepair"] = []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        print(c.role, c.lab.ask(f"idleguard {args.idle_guard}"), flush=True)
    for trip in range(args.idle_trips):
        for where in (f"coc {RESURRECT_AWAY}", "pcb", IDLE_PLACES[trip % len(IDLE_PLACES)]):
            for c in (host, friend):
                c.lab.ask(where)
            sample(host, friend, args, watch, 3)
        for ref in living_npcs(host):
            before = host.lab.ask(f"idleslots {ref}")
            own = FURNITURE_IDLES.get(before.lower().replace("\\", "/").rsplit("/", 1)[-1])
            first = host.lab.ask(f"idleplay {ref} {own or IDLE_PAIR[0]}")
            if before == "none" or first == "not played":
                continue
            start, until = time.time(), time.time() + 3   # its file is loaded first
            while not shares_idle(first) and time.time() < until:
                time.sleep(0.05)
                first = host.lab.ask(f"idleslots {ref}" if own and time.time() < start + 1.5 else f"idleshare {ref}")
            time.sleep(0.085)
            then = host.lab.ask(f"idleslots {ref}")
            after = host.lab.ask(f"idleplay {ref} {IDLE_PAIR[1]}")
            said.append((ref, bool(own), shares_idle(then), before, first, then, after))
            print(*said[-1], sep=" | ", flush=True)
            time.sleep(0.3)
            host.check_alive()
        sample(host, friend, args, watch, 3)
        for c in (host, friend):
            c.check_alive()
        print(trip + 1, host.lab.ask("idleguard"), "friend:", friend.lab.ask("idleguard"), flush=True)
    end = args.extra["idlepair_end"] = host.lab.ask("idleguard")
    if not int(end.rsplit("shared=", 1)[1]):
        raise Failure(f"no freed idle was still playing, so nothing was tested: {end}")
    watch.compared.add("idlepair")


LEFT_PLACES = ("coc CampForlornHope02", "player.moveto 0011365E", "coc GSProspectorSaloonInterior")


def left_bodies(c, *what):
    """bodyguard's answer as numbers."""
    return {k: int(v) for k, v in (part.split("=") for part in c.lab.ask(" ".join(("bodyguard",) + what)).split())}


def scenario_leftbodies(host, friend, args, watch):
    """The host's crash of 2026-12-23 (FalloutNV.exe+B6CF9): a jump leaves NPCs behind while another thread uses the model
    loader. The game then keeps their bodies for later but frees the models those point at. Both games jump away from
    NPCs again and again, and the lab makes the loader busy at that moment. --body-guard off: as the game does, so it
    should crash, and fails without a crash too."""
    said = args.extra["leftbodies"] = []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        print(c.role, left_bodies(c, args.body_guard), flush=True)
    for trip in range(args.body_trips):
        for c in (host, friend):
            c.lab.ask(LEFT_PLACES[trip % len(LEFT_PLACES)])
        sample(host, friend, args, watch, 8)
        for c in (host, friend):
            before = left_bodies(c, "busy")
            c.lab.ask(f"player.moveto {AWAY}")
            until, emptied = time.time() + 25, False
            now = before
            while time.time() < until and not emptied:
                time.sleep(0.2)
                c.check_alive()
                now = left_bodies(c)
                emptied = now["busy"] > before["busy"] and not now["bodies"] and not now["models"]
            said.append((trip + 1, c.role, emptied, now))
            print(*said[-1], sep=" | ", flush=True)
            if now["early"]:
                raise Failure(f"{c.role}: models of NPCs left behind were freed before the bodies that use them: {now}")
            if now["busy"] > before["busy"] and not emptied:
                raise Failure(f"{c.role}: bodies or models of NPCs left behind were not deleted in 25 s: {now}")
        sample(host, friend, args, watch, 3)
    for c in (host, friend):
        now = left_bodies(c)
        if not now["busy"] or now["kept"] < now["busy"]:
            raise Failure(f"{c.role}: no jump left bodies behind with the loader busy, so nothing was tested: {now}")
    watch.compared.add("leftbodies")


def scenario_nocell(host, friend, args, watch):
    """The host's crash of 2026-12-22 (FalloutNV.exe+25FDA): an object loads while the player has no cell. On purpose:
    the game's question is asked as if there were none, indoors and outdoors. --region-guard off: as the game does."""
    print("host:", host.lab.ask(f"regionguard {args.region_guard}"), flush=True)
    said = args.extra["nocell"] = []
    for where in ("coc GSDocMitchellHouse", "cow WastelandNV -18 3", "cow WastelandNV 10 -10"):
        host.lab.ask(where)
        sample(host, friend, args, watch, 8)
        said.append((where, host.lab.ask("regionnocell")))
        print(said[-1], flush=True)
        sample(host, friend, args, watch, 2)
        host.check_alive()
    args.extra["nocell_end"] = host.lab.ask("regionguard")
    print(args.extra["nocell_end"], flush=True)
    if not any(s.startswith("asked without a cell") for _, s in said):
        raise Failure(f"the game never got to the cell, so nothing was tested: {said}")
    watch.compared.add("nocell")


def scenario_freeditem(host, friend, args, watch):
    """The friend's crash at FalloutNV.exe+1E1CCE: a cell still lists an item the game has freed, and our look at the
    items runs a script on it. On purpose: a freed weapon is listed for one look. --list-guard off: it is used."""
    said = args.extra["freeditem"] = []
    for c in (host, friend):
        c.lab.ask(f"player.additem {GUN} 1")
    sample(host, friend, args, watch, 3)
    host.lab.ask(f"player.drop {GUN} 1")
    sample(host, friend, args, watch, 5)
    # with the guard on, what the games' own cells hold is counted too: an object left out by mistake would show here
    before = [c.lab.ask("listguard") for c in (host, friend)]
    print("before:", before, flush=True)
    for c in (friend, host):
        c.lab.ask(f"listguard {args.list_guard}")
        for _ in range(3):
            said.append((c.role, c.lab.ask("freeditem")))
            print(said[-1], flush=True)
            sample(host, friend, args, watch, 2)
            c.check_alive()
    end = args.extra["freeditem_end"] = {"before": before, "after": [c.lab.ask("listguard") for c in (host, friend)]}
    print(end, flush=True)
    if any(not s.startswith("the look left it out, 1 left alone") for _, s in said):
        raise Failure(f"a freed item was used, or none was listed: {said}")
    if any(not s.endswith(": 0") for s in before):
        raise Failure(f"objects were left out before any was freed on purpose: {before}")
    watch.compared.add("freeditem")


def scenario_stripgates(host, friend, args, watch):
    """The gates between the parts of the Strip stay where they are when used (mark 9 of 2026-12-23), and those that went
    before the fix come back. The robots their script moves are not set in either lab game, as in the friend's then.
    --empty-move off: as the game does it."""
    two_players(host, friend, args)
    said, bad = args.extra.setdefault("stripgates", []), []

    def look(when, wrong):
        for c in (host, friend):
            for door, y, face in (("0016A14D", 5345, 180), ("0016A14E", 4595, 0)):
                for axis, v in (("x", -151), ("y", y), ("z", 1030)):
                    c.lab.ask(f"player.setpos {axis} {v}")
                c.lab.ask(f"player.setangle z {face}")
                c.lab.ask("player.setangle x 0")
                for _ in range(4):   # somebody may walk by
                    wait_quiet(host, friend, 1.5)
                    aim = c.lab.ask("labaim").strip()
                    if f"aimed={door}" in aim:
                        break
                said.append([when, c.role, door, aim])
                print(f"  {when}, {c.role} at {door}: {aim}", flush=True)
                if f"aimed={door}" not in aim:
                    wrong.append(f"{when}: {c.role} doesn't aim at {door}")

    def use_both():
        for door in ("0016A14D", "0016A14E"):
            print(f"  host uses {door}:", host.lab.ask(f"activate {door}"), flush=True)
            wait_quiet(host, friend, 3)

    for c in (host, friend):
        c.lab.ask(f"emptymove {args.empty_move}")
        c.lab.ask("set VStreetFluffNPC.NPCNormal to 1")   # its street people are about: the gates move them
        c.lab.ask(f"player.moveto 0016A14D -114 {60 if c is host else 400} 20")   # not in the host's way
    wait_quiet(host, friend, 12)
    look("at the start", bad)
    use_both()
    look("after the host's use", bad)
    if args.empty_move == "on":
        for c in (host, friend):
            c.lab.ask("emptymove off")
        use_both()
        gone = []
        look("moved on purpose", gone)
        if len(gone) != 4:
            bad.append(f"only {len(gone)} of 4 gates went with the guard off: the test shows nothing")
        for c in (host, friend):
            c.lab.ask("emptymove on")
        wait_quiet(host, friend, 4)
        look("put back", bad)
    watch.compared.add("stripgates")
    if bad:
        raise Failure("stripgates scenario: " + " | ".join(bad))


def scenario_freeduser(host, friend, args, watch):
    """The host's crash at FalloutNV.exe+44E3AA: a script asks an object who used it last, and the game has freed them.
    On purpose, for a dropped weapon. --user-guard off: as the game does it."""
    said = args.extra["freeduser"] = []
    for c in (host, friend):
        c.lab.ask(f"player.additem {GUN} 1")
    sample(host, friend, args, watch, 3)
    host.lab.ask(f"player.drop {GUN} 1")
    sample(host, friend, args, watch, 5)
    before = [c.lab.ask("freeduser") for c in (host, friend)]
    print("before:", before, flush=True)
    for c in (friend, host):
        c.lab.ask(f"freeduser {args.user_guard}")
        for n in range(1, 4):
            said.append((c.role, c.lab.ask("freeduser ask"), n))
            print(said[-1], flush=True)
            sample(host, friend, args, watch, 2)
            c.check_alive()
    if any(s != f"users: 00000000 00000014 00000000 forgotten {2 * n}" for _, s, n in said):
        raise Failure(f"a freed user was named, or a living one was not: {said}")
    if any(s != "forgotten 0" for s in before):
        raise Failure(f"users were forgotten before any was freed on purpose: {before}")
    watch.compared.add("freeduser")


def scenario_lostgroup(host, friend, args, watch):
    """The host's crash at FalloutNV.exe+7A126: an NPC's fight points at a combat group the game deleted. On purpose: NPCs
    near the host fight each other, and all members are taken out of one's group. --group-guard off: as the game."""
    emptied = 0
    for place in (None, "cow WastelandNV -18 3", "cow WastelandNV 0 0"):
        if place:
            for c in (host, friend):
                c.lab.ask(place)
            sample(host, friend, args, watch, 10)
        for _ in range(3):
            near = living_npcs(host)[:6]
            for a, b in zip(near[::2], near[1::2]):
                host.lab.ask(f"on {a} startcombat {b}")
            sample(host, friend, args, watch, 3)
            said = host.lab.ask("groupguard empty")
            print(f"{place or 'start'}: {said}", flush=True)
            emptied += "now empty" in said
            sample(host, friend, args, watch, 6)
            host.check_alive()
            friend.check_alive()
    end = args.extra["lostgroup"] = {"emptied": emptied, "host": host.lab.ask("groupguard")}
    print(end, flush=True)
    if not emptied:
        raise Failure("no group was emptied, so nothing was tested")
    if args.group_guard == "on" and "kept=0" in end["host"]:
        raise Failure(f"no emptied group was still pointed at, so nothing was tested: {end}")
    watch.compared.add("lostgroup")


def scenario_gonegroup(host, friend, args, watch):
    """The host's crash at FalloutNV.exe+568646: an NPC is loaded with a fight whose combat group the game has deleted.
    On purpose: NPCs near the host fight, the host saves and loads, and the first fight that is loaded finds its group
    gone. --group-guard off: as the game does it."""
    for place in ("cow WastelandNV -18 3",) * 2:   # nobody was loaded fighting at 0 0
        for c in (host, friend):
            c.lab.ask(place)
        sample(host, friend, args, watch, 10)
        near = living_npcs(host)[:6]
        for a, b in zip(near[::2], near[1::2]):
            host.lab.ask(f"on {a} startcombat {b}")
        sample(host, friend, args, watch, 3)
        print(f"{place}: host saves:", host.lab.ask('save "nvtest-fight"'), flush=True)
        sample(host, friend, args, watch, 2)
        host.lab.ask("groupguard gone")
        print("  host loads:", host.lab.ask('load "nvtest-fight"'), flush=True)
        sample(host, friend, args, watch, 20)
        host.check_alive()
        friend.check_alive()
        end = args.extra["gonegroup"] = host.lab.ask("groupguard")
        print(" ", end, flush=True)
    if args.group_guard == "on" and "gone=0" in end:
        raise Failure(f"no fight was loaded without its group, so nothing was tested: {end}")
    watch.compared.add("gonegroup")


def scenario_deadgroup(host, friend, args, watch):
    """The host's crashes at FalloutNV.exe+5869E4 and +586540: creatures are unloaded while a fight points at a combat group
    the game has deleted. On purpose: NPCs near the host fight; one fight's group goes, then it is to lose a target
    (--group-case target), or it ends (end). --group-guard off: as the game does it."""
    done = dict.fromkeys(args.group_case.split(","), 0)
    for place in ("cow WastelandNV -18 3", "cow WastelandNV 0 0", "cow WastelandNV -18 3"):
        for c in (host, friend):
            c.lab.ask(place)
        sample(host, friend, args, watch, 10)
        for case in done:
            near = living_npcs(host)[:6]
            for a, b in zip(near[::2], near[1::2]):
                host.lab.ask(f"on {a} startcombat {b}")
            sample(host, friend, args, watch, 3)
            said = host.lab.ask(f"groupguard {case}")
            if case == "end":
                for a in near:
                    host.lab.ask(f"on {a} stopcombat")
            sample(host, friend, args, watch, 5)
            host.check_alive()
            friend.check_alive()
            end = host.lab.ask("groupguard")
            print(f"{place}, {case}: {said}; {end}", flush=True)
            done[case] = int(re.search(r"ended=(\d+)" if case == "end" else r"renewed=(\d+)", end)[1])
    args.extra["deadgroup"] = {**done, "host": end}
    if args.group_guard == "on" and not all(done.values()):
        raise Failure(f"not every case came up, so not everything was tested: {args.extra['deadgroup']}")
    watch.compared.add("deadgroup")
def scenario_lostfollower(host, friend, args, watch):
    """The friend's crash at FalloutNV.exe+57009C: the mod switched an NPC off that led others, both players left, and the
    others were unloaded. Back there, the game had the leader in its lists again, though still off, and read its followers
    as the next NPC was switched off. On purpose, all in one step: a leader whose follower is gone is switched off, and the
    next NPC too, while the game still has the leader in its lists. Also with a leader the mod leaves on, as one that came
    from a save (2026-12-22), and with one the game's AI comes upon (+481535). --follower-guard off: the list stays."""
    done = dict.fromkeys(args.follower_case.split(","), 0)
    for home in ("cow WastelandNV -18 3", "cow WastelandNV 0 0"):
        for c in (host, friend):
            c.lab.ask(home)
        sample(host, friend, args, watch, 12)
        for c in (host, friend):
            near = living_npcs(c)[:6]
            for leader, following, how in zip(near[::2], near[1::2], list(done) * 3):
                said = c.lab.ask(f"lostfollower {leader} {following} {how}")
                print(f"{home}, {c.role}, {leader} then {following}, {how}: {said}", flush=True)
                done[how] += said.startswith(("the next one is off", "left to"))
                sample(host, friend, args, watch, 1)
                c.check_alive()
    end = {c.role: c.lab.ask("followerguard") for c in (host, friend)}
    args.extra["lostfollower"] = {**done, **end}
    print(args.extra["lostfollower"], flush=True)
    if not all(done.values()) or args.follower_guard == "on" and all("out=0" in s for s in end.values()):
        raise Failure(f"too few NPCs were near, so not every case was tested: {args.extra['lostfollower']}")
    watch.compared.add("lostfollower")


def scenario_lightqueue(host, friend, args, watch):
    """The friend's freeze at Hoover Dam (2026-12-22): the game deletes objects while it holds the lock of the list they
    wait in for new light, and the physics step takes the two locks the other way round. On purpose: a lab thread takes
    them in the physics step's order all the time while both travel. --light-queue off: as the game does it."""
    for c in (host, friend):
        c.lab.ask(f"lightqueue {args.light_queue}")
        c.lab.ask("lightqueue clash")
    for place in ("cow WastelandNV 18 7", "cow WastelandNV 0 0", "cow WastelandNV -18 3") * 2:
        for c in (host, friend):
            c.lab.ask(place)
        sample(host, friend, args, watch, 12)
        for c in (host, friend):
            c.check_alive()
            print(f"{place}, {c.role}:", c.lab.ask("lightqueue"), flush=True)
    end = args.extra["lightqueue"] = {c.role: c.lab.ask("lightqueue calm") for c in (host, friend)}
    if args.light_queue == "on" and any(" last=0 " in s for s in end.values()):
        raise Failure(f"no object was deleted from the list, so nothing was tested: {end}")
    watch.compared.add("lightqueue")


HELMET_PLACES = ("cow WastelandNV 4 -26", "coc CampForlornHope02", "cow WastelandNV 0 0", "cow WastelandNV -18 3")


def scenario_latehelmet(host, friend, args, watch):
    """The friend's crash at FalloutNV.exe+44E3AA: a helmet finishes loading after its NPC's body was emptied. On purpose:
    both travel, and in each place the next helmet to be put on finds its slot empty, its load cancelled with the body
    freed, or the body freed alone (--helmet-case, all: in turn). --helmet-guard off: as the game."""
    cases = ("empty", "cancelled", "gone") if args.helmet_case == "all" else (args.helmet_case,)
    for c in (host, friend):
        print(f"{c.role}:", c.lab.ask(f"helmetguard {args.helmet_guard}"), flush=True)
    for n, place in enumerate(HELMET_PLACES * 2):
        for c in (host, friend):
            c.lab.ask(f"helmetguard {cases[n % len(cases)]}")
            c.lab.ask(place)
        sample(host, friend, args, watch, 10)
        for c in (host, friend):
            c.check_alive()
            print(f"{place}, {c.role}:", c.lab.ask("helmetguard"), flush=True)
    end = args.extra["latehelmet"] = {c.role: c.lab.ask("helmetguard") for c in (host, friend)}
    for case in cases if args.helmet_guard == "on" else ():
        if all(f" {'late' if case == 'empty' else case}=0" in s for s in end.values()):
            raise Failure(f"no helmet came late ({case}), so that wasn't tested: {end}")
    watch.compared.add("latehelmet")


def scenario_copyrace(host, friend, args, watch):
    """The host's freeze of 2026-12-22: the thread that copies models reads a physics body while the main thread changes
    how it moves, and stops at "pure virtual function call"; the next loading screen never ends. On purpose: two threads
    do just that to one body for some seconds. --copy-guard off: as the game does. Then the host travels, so real
    models are copied too."""
    print("host:", host.lab.ask(f"copyguard {args.copy_guard}"), flush=True)
    said = args.extra["copyrace"] = []
    for where in ("cow WastelandNV -18 3", "coc GSDocMitchellHouse", "cow WastelandNV 10 -10"):
        host.lab.ask(where)
        sample(host, friend, args, watch, 8)
        said.append((where, host.lab.ask("copyrace 3")))
        print(said[-1], flush=True)
        if "hangs" in said[-1][1]:
            raise Failure(f"the copying thread hangs in the game's error box: {said[-1][1]}")
        host.check_alive()
    args.extra["copyrace_end"] = host.lab.ask("copyguard")
    print(args.extra["copyrace_end"], flush=True)
    if not any(s.startswith("both threads") for _, s in said):
        raise Failure(f"no body was found, so nothing was tested: {said}")
    watch.compared.add("copyrace")


SWAP_TRIPS = (("cow WastelandNV 22 22", "cow WastelandNV 0 0"), ("coc GSDocMitchellHouse", "cow WastelandNV 1 -1"))


def scenario_bodyswap(host, friend, args, watch):
    """The friend's crash of 2026-12-22 and -23 (FalloutNV.exe+88F2F9): the thread that copies models reads a physics
    body while the main thread puts the model's first user in the world and takes the body apart. Both go far away, the
    game lets go of its models, and both come back to the boulders where it was. The first copy of a model whose body
    can be swapped is made slow, so the two do meet. --swap-guard off: as the game does, so it should crash."""
    said = args.extra["bodyswap"] = {}
    for c in (host, friend):
        c.lab.ask(f"swapguard {args.swap_guard}")
        print(c.role, c.lab.ask(f"swapguard slow {args.swap_slow}"), flush=True)
    for cycle in range(args.swap_rounds):
        for away, back in SWAP_TRIPS:
            for where, seconds in ((away, 3), ("pcb", 1), (back, 5)):
                for c in (host, friend):
                    c.lab.ask(f"swapguard slow {args.swap_slow}")   # each model is new again
                    c.lab.ask(where)
                sample(host, friend, args, watch, seconds)
                for c in (host, friend):
                    c.check_alive()
        for c in (host, friend):
            said[c.role] = c.lab.ask("swapguard")
        print(cycle + 1, said, flush=True)
    counts = [dict(p.split("=") for p in s.split()) for s in said.values()]
    if any(int(c["empty"]) or int(c["gaveup"]) for c in counts):
        raise Failure(f"a body was copied with nothing in it, or a wait ran out: {said}")
    if args.swap_guard == "on" and args.swap_slow and not any(int(c["met"]) for c in counts):
        raise Failure(f"the two never met, so nothing was tested: {said}")
    watch.compared.add("bodyswap")


DRESS_PLACE, DRESS_BODIES = "cow WastelandNV 4 0", ("000E35D5", "000E35D2")   # the crash's own: NCR troopers


def scenario_bodydress(host, friend, args, watch):
    """The friend's crash of 2026-12-24 (FalloutNV.exe+44E3AA, seed 523700 step 170): the game is putting a body's weapon on,
    on a thread of its own, while our mod gives the body what the host's holds and so takes the weapon away. The friend's
    game makes the body's model again, the lab makes that thread wait at the weapon, and meanwhile the host's body loses
    the weapon. With --gear-wait on the friend's keeps it until the model is there, and then loses it too. off: as before;
    the friend's game crashes."""
    said = args.extra["bodydress"] = []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask(DRESS_PLACE)
    print("friend:", friend.lab.ask(f"gearwait {args.gear_wait}"), flush=True)
    wait_quiet(host, friend, 12)

    def gear():
        return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", friend.lab.ask("gearwait"))}

    def friends(body):   # the friend's game may show a copy with an ID of its own
        m = re.search(rf"npc {body} local=(\w+)", friend.lab.ask("labstate npcs"))
        if not m:
            raise Failure(f"bodydress: the friend's game doesn't have {body}, so nothing was tested: {said}")
        return m.group(1)

    def has(c, body):
        return GUN.lstrip("0") in c.lab.ask(f"labstate box {body}")

    def until(what, seconds, ask):
        end = time.time() + seconds
        while time.time() < end:
            for c in (host, friend):
                c.check_alive()
            if ask():
                return
            time.sleep(0.2)
        raise Failure(f"bodydress: {what} didn't happen within {seconds} s, so nothing was tested: {said}")

    for body in DRESS_BODIES:
        host.lab.ask(f"on {body} kill")
    sample(host, friend, args, watch, 6)
    for turn in range(args.dress_turns):
        body = DRESS_BODIES[turn % len(DRESS_BODIES)]
        ours = friends(body)
        host.lab.ask(f"on {body} additem {GUN} 1")
        host.lab.ask(f"on {body} equipitem {GUN}")
        until("the friend's body getting the weapon", 20, lambda: has(friend, ours))
        sample(host, friend, args, watch, 6)   # it is put on there too
        before = gear()
        friend.lab.ask("gearwait slow 6000")
        friend.lab.ask(f"on {ours} disable")
        time.sleep(0.5)
        friend.lab.ask(f"on {ours} enable")
        until("the weapon being put on", 10, lambda: gear()["slowed"] > before["slowed"])
        host.lab.ask(f"on {body} removeitem {GUN} 1")
        held = []
        end = time.time() + 5
        while time.time() < end:
            held.append(has(friend, ours))
            time.sleep(0.3)
        friend.lab.ask("gearwait slow 0")
        until("the friend's body losing the weapon too", 20, lambda: not has(friend, ours))
        until("the game's thread going on", 10, lambda: time.time() > end + 3)   # it finds the slot empty, or crashes
        now = gear()
        said.append({"body": body, "ours": ours, "kept": sum(held), "looks": len(held), **now})
        print(turn + 1, said[-1], flush=True)
        if now["emptied"] > before["emptied"]:
            raise Failure(f"bodydress: the weapon was taken away while the game was putting it on: {said}")
        if now["waits"] == before["waits"]:
            raise Failure(f"bodydress: nothing had to wait, so nothing was tested: {said}")
        sample(host, friend, args, watch, 2)
    watch.compared.add("bodydress")


GUARD_CELL, GUARDED_DOOR, DOOR_GUARD = "Gomorrah00", "0011D21E", "0011D21D"   # the crash's own: an Omerta Thug's


def scenario_guarddoor(host, friend, args, watch):
    """The friend's crash of 2026-12-24 (FalloutNV.exe+504010, seed 530600 step 213): one player uses a door that somebody
    guards, and the other's game sets it too, by nobody. The host and the friend use it in turn, guarded in both games
    each time. The guard must be told in the game of whoever used it, and not in the other. --door-guards off: as the
    game does it; the other's game crashes."""
    said = args.extra["guarddoor"] = []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask("tcai")   # no fight over the door
        c.lab.ask(f"coc {GUARD_CELL}")
        print(c.role, c.lab.ask(f"doorguards {args.door_guards}"), flush=True)
    wait_quiet(host, friend, 12)
    for c, offset in ((host, "120 120 0"), (friend, "-120 120 0")):   # out of the doorway
        go_to(c, GUARDED_DOOR, host, friend, offset)
    for c in (host, friend):
        print(c.role, locks_of(c).get(GUARDED_DOOR), flush=True)
    host.lab.ask(f"on {GUARDED_DOOR} unlock")
    wait_quiet(host, friend, 3)
    for c in (host, friend):
        print(c.role, locks_of(c).get(GUARDED_DOOR), flush=True)

    def told(copy):
        return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", copy.lab.ask("doorguards"))}

    def is_open(copy):
        return locks_of(copy).get(GUARDED_DOOR, {}).get("open")

    pair = (host, friend) if args.door_first == "host" else (friend, host)
    for turn in range(args.door_turns):
        user, other = pair if turn % 2 == 0 else pair[::-1]
        if is_open(host) is None or is_open(host) != is_open(friend):
            raise Failure(f"guarddoor: the door isn't the same in both games at the start of turn {turn + 1}: {said}")
        for c in (host, friend):
            answer = c.lab.ask(f"guarddoor {GUARDED_DOOR} {DOOR_GUARD}")
            if answer != "guarded":
                raise Failure(f"guarddoor: {c.role}: {answer}, so nothing was tested: {said}")
        start, first = {c.role: told(c) for c in (host, friend)}, is_open(user)
        user.lab.ask(f"on {GUARDED_DOOR} activate player")
        end = time.time() + 12
        while time.time() < end and not is_open(user) == is_open(other) != first:
            for c in (host, friend):
                c.check_alive()
            time.sleep(0.3)
        wait_quiet(host, friend, 2)
        for c in (host, friend):
            c.check_alive()
        now = {c.role: {k: v - start[c.role][k] for k, v in told(c).items()} for c in (host, friend)}
        said.append({"user": user.role, "open": [first, is_open(user), is_open(other)], "told": now})
        print(turn + 1, said[-1], flush=True)
        if not is_open(user) == is_open(other) != first:
            raise Failure(f"guarddoor: the door didn't change in both games: {said}")
        if now[user.role]["told"] != 1:
            raise Failure(f"guarddoor: the guard wasn't told in the game of whoever used the door: {said}")
        if now[other.role]["told"]:
            raise Failure(f"guarddoor: the guard was told of somebody in the other game: {said}")
        if not now[other.role]["nobody"]:
            raise Failure(f"guarddoor: the other game didn't set a guarded door, so nothing was tested: {said}")
    watch.compared.add("guarddoor")


def scenario_listshrink(host, friend, args, watch):
    """The host's crashes of 2026-12-23 and 24 in the lights and elsewhere (seed 522300, steps 175-207): the game gives a
    list of more than 1,024 entries a smaller buffer and writes past its end. The lab has the game's own code take
    entries out of lists made for this, with room behind them, so nothing breaks. --shrink-guard off: as the game does,
    and the test fails."""
    said = {}
    for c in (host, friend):
        print(c.role, c.lab.ask(f"shrinkguard {args.shrink_guard}"), flush=True)
        said[c.role] = c.lab.ask("listcheck")
        print(c.role, said[c.role], flush=True)
    args.extra["listshrink"] = said
    sample(host, friend, args, watch, 3)
    for c in (host, friend):
        c.check_alive()
        seen = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", said[c.role])}
        if seen.get("past") or seen.get("wrong"):
            raise Failure(f"{c.role}: the game wrote past a list's end or mixed up its entries: {said[c.role]}")
        if not seen.get("lists") or not seen.get("shrunk"):
            raise Failure(f"{c.role}: no list got a smaller buffer, so nothing was tested: {said[c.role]}")
    watch.compared.add("listshrink")


ADDLOOP_TURRETS = (("5 -1", "000E07DD"), ("6 -25", "0013E780"))   # ARCHIMEDES' own (the crash's), Camp Searchlight's


def scenario_addloop(host, friend, args, watch):
    """The friend's crash of 2026-12-23 (a full stack, bhkRigidBody::Add over and over): a sentry turret's body is put in
    a physics world that is locked just then, so its action finds it in no world and adds it again. Both go to a turret
    again and again, and the lab puts its linked bodies back while the world is locked. --add-guard off: as the game
    does; the lab stops the loop after 200 rounds and the test fails, unless the game crashes first."""
    said = args.extra["addloop"] = {"host": [], "friend": []}
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        print(c.role, c.lab.ask(f"addguard {args.add_guard}"), flush=True)
    for trip in range(args.add_trips):
        place, turret = ADDLOOP_TURRETS[trip % len(ADDLOOP_TURRETS)]
        for where in (f"coc {RESURRECT_AWAY}", f"cow WastelandNV {place}"):
            for c in (host, friend):
                c.lab.ask(where)
            sample(host, friend, args, watch, 4)
        for c in (host, friend):
            text, until = "busy", time.time() + 5
            while text == "busy" and time.time() < until:
                text = c.lab.ask(f"addlocked {turret}")
            said[c.role].append(text)
            print(trip + 1, c.role, text, flush=True)
        sample(host, friend, args, watch, 3)
        for c in (host, friend):
            c.check_alive()
    for role, texts in said.items():
        seen = [{k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)} for text in texts]
        if any(s.get("loops") for s in seen):
            raise Failure(f"{role}: a body was added over and over: {texts}")
        if any(s.get("back", 0) != s.get("tried", 0) for s in seen):
            raise Failure(f"{role}: a body didn't come back into its physics world: {texts}")
        if not any(s.get("tried") for s in seen) or not seen[-1].get("again"):
            raise Failure(f"{role}: no linked body was put in a locked world, so nothing was tested: {texts}")
    watch.compared.add("addloop")


def scenario_queueloop(host, friend, args, watch):
    """The host's crash of 2026-12-23 (a full stack, hkpWorldOperationQueue::executeAllPending over and over): the
    physics works off the changes that waited for its world, while another thread has that world locked again. That
    thread waits for the lock for reference counts, which working off the list holds, so it never ends. Both go into the
    saloon again and again, and the lab takes loose things there out of the world and puts them back through that list,
    with a thread of its own that has the world locked. --queue-guard off: as the game does; the lab stops the loop
    after 200 rounds and the test fails."""
    said = args.extra["queueloop"] = {"host": [], "friend": []}
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        print(c.role, c.lab.ask(f"queueguard {args.queue_guard}"), flush=True)
    for trip in range(args.queue_trips):
        for where in (f"coc {RESURRECT_AWAY}", "coc GSProspectorSaloonInterior"):
            for c in (host, friend):
                c.lab.ask(where)
            sample(host, friend, args, watch, 4)
        for c in (host, friend):
            text, until = "busy", time.time() + 5
            while text == "busy" and time.time() < until:
                text = c.lab.ask("queuelocked")
            sample(host, friend, args, watch, 1)
            after = c.lab.ask("queuecheck")   # the game itself has to have done the rest by now
            said[c.role].append((text, after))
            print(trip + 1, c.role, text, "| after:", after, flush=True)
        sample(host, friend, args, watch, 2)
        for c in (host, friend):
            c.check_alive()
    for role, texts in said.items():
        seen = [[{k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)", t)} for t in pair] for pair in texts]
        if any(before.get("loops") for before, _ in seen):
            raise Failure(f"{role}: waiting changes were tried again and again: {texts}")
        if any(before.get("tried") and (after["back"] != after["bodies"] or after["waiting"] or after["waitingmerges"])
               for before, after in seen):
            raise Failure(f"{role}: a change that had to wait was never carried out: {texts}")
        if not any(before.get("tried") and before.get("waiting") for before, _ in seen):
            raise Failure(f"{role}: no change met a locked world, so nothing was tested: {texts}")
        if not any(before.get("tried") and before.get("waitingmerges") for before, _ in seen):
            raise Failure(f"{role}: no merge met a locked world, so that part wasn't tested: {texts}")
    watch.compared.add("queueloop")


def scenario_nobody(host, friend, args, watch):
    """The host's crash of 2026-12-22 (FalloutNV.exe+8A9600): an NPC that sits or lies is moved while it has no body in
    the physics. First as it came: both leave some soldiers, who are then resurrected one after another. Then on
    purpose: NPCs are sent to a chair and the bodies of those that sit are taken away. --move-guard off: as the game
    does it, so it should crash."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        print(c.name, c.lab.ask(f"moveguard {args.move_guard}"), flush=True)
    for n in range(RESURRECT_ROUNDS):
        for c in (host, friend):
            c.lab.ask(f"coc {RESURRECT_INSIDE}")
        sample(host, friend, args, watch, 6)
        soldiers = living_npcs(host)
        for c in (friend, host):
            c.lab.ask(f"coc {RESURRECT_AWAY}")
        time.sleep(1)
        for ref in soldiers:
            host.lab.ask(f"on {ref} stopcombat")
            host.lab.ask(f"on {ref} resurrect")
            time.sleep(0.1)
            host.check_alive()
        print(f"round {n + 1}: {len(soldiers)} resurrected;", host.lab.ask("moveguard"), flush=True)
    natural = host.lab.ask("moveguard")
    sat = 0
    for visit in range(SIT_VISITS):   # whether anybody sits is settled as the place loads, so go in again
        for inside in (RESURRECT_AWAY, SITTING_INSIDE[visit % len(SITTING_INSIDE)]):
            for c in (host, friend):
                c.lab.ask(f"coc {inside}")
            sample(host, friend, args, watch, 3)
        for ref in living_npcs(host):
            if not sits(host, ref):
                host.lab.ask(f"sit {ref}")
        sample(host, friend, args, watch, SIT_SECONDS)
        for ref in living_npcs(host):
            how = sits(host, ref)
            if how:
                sat += 1
                print(f"visit {visit + 1}: {ref} sits ({how}); its body in the physics:",
                      host.lab.ask(f"takecontroller {ref}"), flush=True)
                time.sleep(1)
                host.check_alive()
        if sat:
            sample(host, friend, args, watch, 5)
            host.check_alive()
            break
    args.extra["nobody"] = {"resurrected": natural, "sat": sat, "end": host.lab.ask("moveguard")}
    print(args.extra["nobody"], flush=True)
    if not sat:
        raise Failure("no body scenario: nobody sat, so this tests little")
    if args.move_guard == "on" and args.extra["nobody"]["end"].endswith("without=0"):
        raise Failure("no body scenario: no NPC was moved without a body, so this doesn't test the guard")
    watch.compared.add("nobody")


# how long a copy killed in the friend's game alone may stay dead: the first try waits 2 s, then 3 tries 3 s apart,
# then it is switched off and a copy of the host's is made (npcs.cpp, copy_revive.h)
DEAD_HERE_SECONDS = 30
DEAD_HERE_MADE = 3   # made copies killed per run
REVIVE_LINES = re.compile(r"NPCs: .*(bringing it back|making a new copy|stays dead here).*")


def kill_here_and_wait(host, friend, key, local, kind):
    """Kills the friend's copy of the host's NPC `key` in the friend's game alone; it must be alive again there
    within DEAD_HERE_SECONDS while the host's stays alive, and neither game may crash."""
    # the player as killer, as in the levelled runs that crashed (kNVSE reacts to the kill); the host isn't told.
    # killhere: the friend's own scripts no longer kill an NPC the host runs (scenario_scriptkill)
    print(f"friend kills its {kind} copy {local} of {key} here alone:", friend.lab.ask(f"killhere {local}"),
          flush=True)
    end = time.time() + DEAD_HERE_SECONDS
    while True:
        host.check_alive()
        friend.check_alive()
        h = parse_items(host.lab.ask("labstate npcs")).get(f"npc {key}")
        f = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}")
        if h and h.get("dead") != "0":
            raise Failure(f"dead here scenario: the host's {key} died too; the kill wasn't the friend's alone")
        if f and f.get("dead") == "0":
            print(f"friend's copy of {key} is alive again (now {f.get('local')})", flush=True)
            return
        if time.time() > end:
            raise Failure(f"dead here scenario: the friend's {kind} copy of {key} still dead after "
                          f"{DEAD_HERE_SECONDS} s" + ("" if f else " (or gone)"))
        time.sleep(0.5)


def scenario_deadhere(host, friend, args, watch):
    """A copy dies in the friend's game alone (the friend's revive crash): one of an NPC both games have, which is
    brought back, then DEAD_HERE_MADE the friend made of levelled NPCs the host spawned, which are made again. The friend must
    not crash and both must match afterwards."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)

    def living(kind):
        f = parse_items(friend.lab.ask("labstate npcs"))
        for k, v in f.items():
            key = k.split(" ", 1)[1]
            own = v.get("local") == key
            if k.startswith("npc ") and v.get("dead") == "0" and v.get("shown") == "1" and own == (kind == "own"):
                return key, v["local"]
        return None

    own = living("own")
    if not own:
        raise Failure("dead here scenario: no living copy of an NPC both games have near the friend")
    kill_here_and_wait(host, friend, *own, "own")
    sample(host, friend, args, watch, 10)

    # reviving a made copy crashed the friend in about half the levelled runs: several per run
    for i in range(DEAD_HERE_MADE):
        base = LEVELLED_BASES[i % len(LEVELLED_BASES)]
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
        sample(host, friend, args, watch, 15)
        made = living("made")
        if not made:
            raise Failure("dead here scenario: the friend made no copy of the spawned NPC")
        kill_here_and_wait(host, friend, *made, "made")
        sample(host, friend, args, watch, 10)
    sample(host, friend, args, watch, args.seconds)
    for line in REVIVE_LINES.finditer(friend.log_text()):
        print("friend:", line.group(0), flush=True)
    watch.compared.add("deadhere")


WALKS_EMPTIED = 6
WALK_LINE = re.compile(r"path=1 handler=1 handlerpath=1 behind=(\d+) ahead=([1-9]\d*) ")


def scenario_lostwalk(host, friend, args, watch):
    """The friend's crash of 2026-12-22 (FalloutNV.exe+4DDCA): an NPC's mover has a path and the part that walks it has
    none, so its next step reads a path that isn't there. How that came about after a save load isn't known, so it is made
    here: WALKS_EMPTIED living NPCs in the friend's game lose that part's path on their way. --walk-guard off: as the game
    does it."""
    for c in (host, friend):
        c.lab.ask("tgm")
    print("friend:", friend.lab.ask(f"walkguard {args.walk_guard}"), flush=True)
    done = args.extra["lostwalk"] = []
    used = set()
    for where in ("cow WastelandNV -18 3", "cow WastelandNV 5 -3", "cow WastelandNV -4 20", "cow WastelandNV 22 22"):
        for c in (host, friend):
            c.lab.ask(where)
        sample(host, friend, args, watch, 12)
        end = time.time() + 40
        while time.time() < end and len(done) < WALKS_EMPTIED:
            for c in (host, friend):
                c.check_alive()
            for k, v in parse_items(friend.lab.ask("labstate npcs")).items():
                key = k.split(" ", 1)[1]
                if not k.startswith("npc ") or v.get("dead") != "0" or v.get("local") != key or key in used:
                    continue
                line = friend.lab.ask(f"walk {key}")
                if not WALK_LINE.search(line) or friend.lab.ask(f"emptywalk {key}") != "emptied":
                    continue
                used.add(key)
                print(f"{key} walks here: {line}; emptied", flush=True)
                time.sleep(3)
                friend.check_alive()
                done.append({"npc": key, "before": line, "after": friend.lab.ask(f"walk {key}"),
                             "guard": friend.lab.ask("walkguard")})
                print("  3 s later:", done[-1]["after"], done[-1]["guard"], flush=True)
                break
            else:
                time.sleep(0.5)
    ended = int(re.search(r"ended=(\d+)", friend.lab.ask("walkguard")).group(1))
    args.extra["lostwalk_ended"] = ended
    if not done or (args.walk_guard == "on" and not ended):
        raise Failure(f"no NPC took a step without its walk, so nothing was tested: {done}")
    watch.compared.add("lostwalk")


FIGHT_REVIVES = 3   # NPCs both games have, killed in the friend's game alone during a fight


def scenario_fightrevive(host, friend, args, watch):
    """The revive crash in combat (kNVSE.dll+9BDF1): convicts the host spawns at Primm fight the NCR troopers; the
    friend kills, in its game alone, NPCs both games have, one at a time. Each is brought back and must survive the
    fight going on: its next blends (getting up, drawing its weapon) broke kNVSE after ResurrectActor 1."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 20)
    killed = set()
    for _ in range(FIGHT_REVIVES):
        f = parse_items(friend.lab.ask("labstate npcs"))
        own = [(k.split(" ", 1)[1], v) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
               and v.get("shown") == "1" and v.get("local") == k.split(" ", 1)[1]]
        own = [(key, v) for key, v in own if key not in killed and not key.startswith("FF")]
        if not own:
            break
        # the NCR troopers first: they are the ones the crashed runs brought back
        own.sort(key=lambda kv: "NCR" not in kv[1].get("name", ""))
        key, v = own[0]
        killed.add(key)
        print(f"reviving {v.get('name')}:", flush=True)
        kill_here_and_wait(host, friend, key, v["local"], "own")
        sample(host, friend, args, watch, 20)
    if not killed:
        raise Failure("fight revive scenario: no living NPC both games have near the friend")
    for line in REVIVE_LINES.finditer(friend.log_text()):
        print("friend:", line.group(0), flush=True)
    watch.compared.add("fightrevive")


def party(copy):
    """XP, karma and kill counts as the game shows them (labstate rep)."""
    state = read_state(copy, [])
    me = state.get("progress me", {})
    return {"xp": int(me.get("xp", -1)), "karma": int(state.get("karma", {}).get("value", 0)),
            "people": int(me.get("people", -1)), "creatures": int(me.get("creatures", -1))}


def reputations(copy):
    return {k: v for k, v in read_state(copy, []).items() if k.startswith("rep ")}


def living_shared(friend):
    """NPCs both games have, alive and shown near the friend: (the host's ref, the friend's copy)."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    return [(k.split(" ", 1)[1], v) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
            and v.get("shown") == "1" and v.get("there") != "0"]


def scenario_progress(host, friend, args, watch):
    """The host's game decides XP, karma, kill counts and reputation, and the friend's shows them. The friend kills
    an NPC both games have (the host's game must pay it), then kills its copy of one in its game alone (nobody is
    paid), the host kills one, both games change a reputation by console, and the friend leaves and joins again
    from its own older save. XP, karma, kill counts and reputations must match throughout."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 15)
    start = party(host)
    print("party at the start:", start, "friend:", party(friend), flush=True)
    if start["xp"] < 0 or start["people"] < 0:
        raise Failure("progress scenario: the game can't tell XP or kill counts (labstate rep)")

    shared = living_shared(friend)
    if len(shared) < 2:
        raise Failure("progress scenario: fewer than two living NPCs both games have near the friend")
    key, v = shared[0]
    print(f"friend kills {v.get('name')} {key} with a shot the host hears of:", friend.lab.ask(f"labkill {key}"),
          flush=True)
    sample(host, friend, args, watch, 10)
    after_shared = party(host)
    print("party after the friend's kill:", after_shared, flush=True)
    h = parse_items(host.lab.ask("labstate npcs")).get(f"npc {key}", {})
    if h.get("dead") != "1":
        raise Failure(f"progress scenario: the friend's kill of {key} didn't kill the host's NPC")
    if after_shared["xp"] <= start["xp"] or after_shared["people"] + after_shared["creatures"] <= \
            start["people"] + start["creatures"]:
        raise Failure(f"progress scenario: the host's game didn't pay the friend's kill ({start} -> {after_shared})")
    args.extra["paid_for_the_friends_kill"] = {k: after_shared[k] - start[k] for k in start}

    touched = {key}
    key, v = next((kv for kv in living_shared(friend) if kv[0] not in touched), (None, None))
    if not key:
        raise Failure("progress scenario: no second living NPC both games have near the friend")
    print(f"friend kills its copy {v['local']} of {key} in its game alone:",
          friend.lab.ask(f"killhere {v['local']}"), flush=True)
    touched.add(key)
    sample(host, friend, args, watch, 10)
    after_alone = party(host)
    print("party after the friend's kill in its game alone:", after_alone, flush=True)
    if after_alone != after_shared:
        raise Failure(f"progress scenario: a kill in the friend's game alone changed the host's ({after_shared} -> "
                      f"{after_alone})")

    h = parse_items(host.lab.ask("labstate npcs"))
    mine = [k.split(" ", 1)[1] for k, x in h.items() if k.startswith("npc ") and x.get("dead") == "0"
            and k.split(" ", 1)[1] in {s[0] for s in living_shared(friend)} - touched]
    if mine:
        print(f"host kills {mine[0]}:", host.lab.ask(f"on {mine[0]} kill player"), flush=True)
        sample(host, friend, args, watch, 10)
        print("party after the host's kill:", party(host), flush=True)

    reps = sorted(reputations(host))
    if reps:
        form = reps[0].split(" ", 1)[1]
        before = reputations(host)
        print(f"friend changes reputation {form} by console:", friend.lab.ask(f"addreputation {form} 1 5"), flush=True)
        sample(host, friend, args, watch, 8)
        if reputations(host) != before:
            raise Failure(f"progress scenario: the friend's own reputation change reached the host's game")
        print(f"host changes reputation {form} by console:", host.lab.ask(f"addreputation {form} 0 5"), flush=True)
        sample(host, friend, args, watch, 8)
        print("reputation now:", reputations(host).get(f"rep {form}"), reputations(friend).get(f"rep {form}"),
              flush=True)

    # the friend leaves and joins again from the start save, which has its own older XP, karma and kills
    friend.leave()
    friend.pid = None
    shutil.copy2(friend.log, args.out_dir / "b-NVCoop-before-rejoin.log")
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)
    sample(host, friend, args, watch, 20)
    print("party at the end:", party(host), "friend:", party(friend), flush=True)
    watch.compared.add("progress")

GAME_OVER = re.compile(r"Game over: .*|.* Game over!.*")


def no_game_over(host, friend, what):
    for c in (host, friend):
        m = GAME_OVER.search(c.log_text())
        if m:
            raise Failure(f"script kill scenario: {what} ended the session ({c.role}: {m.group(0)})")


def shared_living(friend, skip=()):
    """The friend's view of NPCs both games have, alive and shown: [(host id, friend's id)]."""
    f = parse_items(friend.lab.ask("labstate npcs"))
    return [(k.split(" ", 1)[1], v["local"]) for k, v in f.items() if k.startswith("npc ") and v.get("dead") == "0"
            and v.get("shown") == "1" and v.get("there") != "0" and k.split(" ", 1)[1] not in skip
            and not k.split(" ", 1)[1].startswith("FF")]


def dead_in(copy, key):
    v = parse_items(copy.lab.ask("labstate npcs")).get(f"npc {key}")
    return v is not None and v.get("dead") != "0"


def scenario_scriptkill(host, friend, args, watch):
    """Scripts (console lines, which the game runs as scripts) kill NPCs and players in each game. The host's game
    decides and the friend's shows it: a script kill of an NPC in the host's game shows in the friend's; one in the
    friend's game is not done there (the host's game runs the same object scripts); a script kill of either player
    ends the session for both (the friend's in odd runs, the host's in even ones)."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)

    # 1. a script in the host's game kills an NPC both games have: dead in both, the session goes on
    living = shared_living(friend)
    if len(living) < 2:
        raise Failure("script kill scenario: fewer than two living NPCs both games have near the friend")
    key, _ = living[0]
    print(f"host's script kills {key}:", host.lab.ask(f"on {key} kill"), flush=True)
    end = time.time() + 10
    while not dead_in(friend, key):
        if time.time() > end:
            raise Failure(f"script kill scenario: {key}, killed by the host's script, still alive in the friend's game")
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    print(f"{key} dead in the friend's game too", flush=True)
    sample(host, friend, args, watch, 10)
    no_game_over(host, friend, "the host's script killing an NPC")

    # 2. a script in the friend's game kills an NPC both games have: the host's game decides, so it lives in both
    key, local = shared_living(friend, skip={key})[0]
    print(f"friend's script kills its copy {local} of {key}:", friend.lab.ask(f"on {local} kill"), flush=True)
    end = time.time() + 10
    while time.time() < end:
        if dead_in(friend, key):
            raise Failure(f"script kill scenario: the friend's script killed {key} in the friend's game alone")
        if dead_in(host, key):
            raise Failure(f"script kill scenario: the friend's script killed the host's {key}")
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)
    sample(host, friend, args, watch, 5)
    no_game_over(host, friend, "the friend's script killing an NPC")

    # 3. a scripted death ends the game for both, whichever player it is (decided 2026-12-20): the friend's in odd runs,
    # the host's in even ones; the host's game sends the game over and the friend's shows it
    for c in (host, friend):
        c.lab.ask("tgm")   # off again: god mode would keep the player alive
    dying = friend if args.run_number % 2 else host
    print(f"{dying.role}'s script kills the {dying.role}'s player:", dying.lab.ask("player.kill"), flush=True)
    host.wait_log(r"Game over: .* was killed", 15, f"the host's game over for the {dying.role}'s death")
    friend.wait_log(r"was killed\. Game over!", 15, "the friend showing the game over")
    print(f"the {dying.role}'s scripted death ended the session for both", flush=True)
    for c in (host, friend):
        c.check_alive()
    watch.compared.add("scriptkill")


COMPANION, COMPANION_QUEST = "001732D1", "001572E8"   # ED-E; its OnDeath fails "ED-E My Love" (stage 100)
COMPANION_TRIES = 4   # whether OnDeath runs before the friend's copy is alive again is a matter of timing
DEATH_STAGE_NPC, DEATH_STAGE_QUEST, DEATH_STAGE = "001370C9", "001349B5", 66   # Sergeant Kilborn's OnDeath
FRIEND_ONLY_BLAST = "00014C06"   # the Fat Man's explosion: 600 damage to everything near
COMPANION_VARS = ["bEDEHired", "bEDEDead", "bCritterInParty", "nCurrentFollowers", "bPlayerHasFollower"]


def ask_number(copy, expression):
    text = copy.lab.ask(f"eval {expression}")
    try:
        return float(text)
    except ValueError:
        raise Failure(f"host deaths scenario: {copy.role}'s {expression} answered {text!r}")


def companion_state(copy):
    # a joined game holds the host's quests without their scripts, so their variables only read in the host's
    out = {v: ask_number(copy, f"VNPCFollowers.{v}") for v in COMPANION_VARS} if copy.role == "host" else {}
    out["perk"] = ask_number(copy, "player.HasPerk EnhancedSensors")
    out["quest completed or failed"] = ask_number(copy, "GetQuestCompleted vDialogueEDE")
    return out


def watch_deaths(host, friend, ref, seconds):
    """Whether ref was ever dead in the friend's game over the next seconds; it must stay alive in the host's."""
    died, end = False, time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        if dead_in(host, ref):
            raise Failure(f"host deaths scenario: {ref} died in the host's game; the damage wasn't the friend's alone")
        died = died or dead_in(friend, ref)
        time.sleep(0.2)
    return died


def scenario_hostdeaths(host, friend, args, watch):
    """The host's game decides who dies. A companion (ED-E) hurt to death in the friend's game alone, by a script and
    by an explosion, doesn't die there, and its OnDeath changes nothing in either game. An NPC whose OnDeath sets a
    quest stage, killed there alone by the friend's player, comes back and the stage isn't set. Killed in the host's
    game, the stage is set once, by the host's own script, and reaches the friend."""
    wrong = []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask(f"on {COMPANION} enable")   # switched off in the start save
        for line in ("set VNPCFollowers.bEDEDead to 0", "set VNPCFollowers.bEDEHired to 1",
                     "set VNPCFollowers.bCritterInParty to 1", "set VNPCFollowers.nCurrentFollowers to 1",
                     "set VNPCFollowers.bPlayerHasFollower to 1", "player.addperk EnhancedSensors"):
            c.lab.ask(line)
    host.lab.ask(f"on {COMPANION} setplayerteammate 1")
    for ref in (COMPANION, DEATH_STAGE_NPC):
        print(f"host brings {ref}:", host.lab.ask(f"on {ref} moveto player 150"), flush=True)
    end = time.time() + 40
    while not all(ref in [k for k, _ in shared_living(friend)] for ref in (COMPANION, DEATH_STAGE_NPC)):
        if time.time() > end:
            raise Failure("host deaths scenario: the companion or the test NPC never showed in the friend's game")
        time.sleep(0.5)
    sample(host, friend, args, watch, 10)
    before = {c.role: companion_state(c) for c in (host, friend)}
    stage_before = quest_stage(host, DEATH_STAGE_QUEST)
    print("companion state before:", before, "stage", stage_before, flush=True)

    # 1. a companion, by a script's damage and by an explosion in the friend's game alone
    for what, line in (("a script's damage", f"on {COMPANION} damageactorvalue health 9999"),
                       ("an explosion", f"on {COMPANION} placeatme {FRIEND_ONLY_BLAST} 1")) * COMPANION_TRIES:
        print(f"friend alone, {what} on the companion:", friend.lab.ask(line), flush=True)
        if watch_deaths(host, friend, COMPANION, 8):
            wrong.append(f"{what} in the friend's game alone killed the companion there")
        for c in (host, friend):
            now = companion_state(c)
            if now != before[c.role]:
                wrong.append(f"{what} in the friend's game alone changed the {c.role}'s "
                             f"{ {k: [before[c.role][k], v] for k, v in now.items() if v != before[c.role][k]} }")
                before[c.role] = now

    # 2. an NPC with a quest stage in OnDeath, killed by the friend's player in the friend's game alone
    print(f"friend's player kills {DEATH_STAGE_NPC} there alone:", friend.lab.ask(f"killhere {DEATH_STAGE_NPC}"),
          flush=True)
    died = watch_deaths(host, friend, DEATH_STAGE_NPC, 12)
    print("  it was dead in the friend's game for a while:", died, flush=True)
    if not died:
        wrong.append("the friend's own player's kill didn't show in the friend's game")
    if dead_in(friend, DEATH_STAGE_NPC):
        wrong.append("the NPC the friend's player killed there alone never came back")
    for c in (host, friend):
        if quest_stage(c, DEATH_STAGE_QUEST) != stage_before:
            wrong.append(f"a death in the friend's game alone set stage {quest_stage(c, DEATH_STAGE_QUEST)} of "
                         f"{DEATH_STAGE_QUEST} in the {c.role}'s")

    # 3. the same NPC really dies, in the host's game
    since = len(host.log_text())
    print(f"host kills {DEATH_STAGE_NPC}:", host.lab.ask(f"on {DEATH_STAGE_NPC} kill"), flush=True)
    end = time.time() + 15
    while time.time() < end and not (dead_in(friend, DEATH_STAGE_NPC) and all(
            quest_stage(c, DEATH_STAGE_QUEST) == DEATH_STAGE for c in (host, friend))):
        time.sleep(0.5)
    sample(host, friend, args, watch, 5)
    stages = [quest_stage(c, DEATH_STAGE_QUEST) for c in (host, friend)]
    if not dead_in(friend, DEATH_STAGE_NPC) or stages != [DEATH_STAGE] * 2:
        wrong.append(f"the host's real death: dead in the friend's game {dead_in(friend, DEATH_STAGE_NPC)}, stage in "
                     f"the host's and the friend's {stages}, wanted {DEATH_STAGE}")
    again = re.findall(rf"Quests: .*did SetStage {DEATH_STAGE_QUEST} {DEATH_STAGE} .*", host.log_text()[since:])
    if again:
        wrong.append(f"the friend's copy of the script asked for the stage too: {again}")
    args.extra["host_deaths"] = wrong
    for line in wrong:
        print("  WRONG:", line, flush=True)
    if wrong:
        raise Failure(f"host deaths scenario: {len(wrong)} wrong: " + "; ".join(wrong))
    watch.compared.add("hostdeaths")


def crash_log_faults(text):
    """What a crash log says about the crash reporter itself (crash.cpp): whether it got to the end, and the faults
    of its own the lab's error tracing caught after the crash (second_copy.cpp traces the first 30 of a game's)."""
    after = text.split("ERROR CRASH:", 1)[1] if "ERROR CRASH:" in text else ""
    return {"crash": bool(after), "finished": bool(re.search(r"ERROR Menus open:", after)),
            "dump": bool(re.search(DUMP_DONE, after)),
            "own_faults": len(re.findall(r"Error C0000005 +in NVCoop\.dll", after))}


def scenario_crashlog(host, friend, args, watch):
    """The friend's game crashes on purpose once the games have met (lab line crashtest, on the game's thread). The
    crash log must reach its end and the crash reporter must fault nowhere itself."""
    sample(host, friend, args, watch, 10)
    try:
        friend.lab.ask("crashtest")
    except Failure:
        pass   # the game died while answering
    end = time.time() + DUMP_WAIT
    while time.time() < end and not re.search(DUMP_DONE, friend.log_text()):
        time.sleep(0.5)
    texts = [p.read_text(encoding="utf-8", errors="replace") for p in friend.folder.glob("NVCoop-crash-*.log")]
    found = crash_log_faults(texts[-1] if texts else friend.log_text())
    args.extra["crash_log"] = found
    if not found["crash"] or not found["finished"] or not found["dump"]:
        raise Failure(f"the friend's crash log is incomplete: {found}")
    if found["own_faults"]:
        raise Failure(f"the crash reporter faulted {found['own_faults']} times while writing the log")
    host.check_alive()
    friend.gone = True   # crashed on purpose


def scenario_overlaycrash(host, friend, args, watch, how="overlay"):
    """Johnny Guitar crashes in the friend's game as it did on 2026-12-23 (+21896), on a reference of its own that is gone,
    or with the table of them unreadable. The crash log must name all 8 and the crash reporter must fault nowhere itself."""
    sample(host, friend, args, watch, 10)
    try:
        print("friend:", friend.lab.ask(f"crashtest {how}"), flush=True)
    except Failure:
        pass   # the game died while answering
    end = time.time() + DUMP_WAIT
    while time.time() < end and not re.search(DUMP_DONE, friend.log_text()):
        time.sleep(0.5)
    text = friend.log_text().partition("ERROR CRASH:")[2]
    found = {**crash_log_faults(friend.log_text()), "in_plugin": "johnnyguitar.dll" in text.split("\n", 1)[0],
             "overlay": re.findall(r"ERROR (Overlay.*)", text)}
    args.extra["crash_log"] = found
    print("  crash:", text.split("\n", 1)[0], *found["overlay"], sep="\n    ", flush=True)
    wrong = [k for k in ("crash", "in_plugin", "finished", "dump") if not found[k]]
    rows = [r for r in found["overlay"] if re.match(r"Overlay \d:", r)]
    whole = sum(" is a reference " in r for r in rows)
    if wrong or found["own_faults"] or len(rows) != 8:
        raise Failure(f"the crash report isn't right: missing {wrong}, own faults {found['own_faults']}, rows {len(rows)}")
    if how == "overlay" and (whole != 7 or "can't be read (given back" not in rows[4]):
        raise Failure(f"the report doesn't tell the broken reference from the 7 good ones: {rows}")
    if how == "overlaytable" and sum("the table can't be read" in r for r in rows) != 8:
        raise Failure(f"the report doesn't say that the table can't be read: {rows}")
    host.check_alive()
    friend.gone = True   # crashed on purpose


LOAD_STALL = 40   # seconds; the threads are logged at 12 s, the dump is written at 30 s


def scenario_loadreport(host, friend, args, watch):
    """The host's game hung in the first load on 2026-12-23 and left nothing. A load of the host's stands still here for a
    while, with another crash reporter put in front of ours (lab line loadstall): the log must name every thread's place,
    a dump must be there, ours must be back in front before the load ends, and the load must then finish."""
    sample(host, friend, args, watch, 10)
    friend.leave()   # so long a stop would lose the friend anyway
    print("host saves:", host.lab.ask('save "nvtest-loadreport"'), flush=True)
    time.sleep(5)
    print(host.lab.ask(f"loadstall {LOAD_STALL}"), flush=True)
    start = len(host.log_text())
    print("host loads:", host.lab.ask('load "nvtest-loadreport"'), flush=True)
    end = time.time() + LOAD_STALL + 60
    while time.time() < end and "Save loaded" not in host.log_text()[start:]:
        host.check_alive()
        time.sleep(1)
    during, loaded, _ = host.log_text()[start:].partition("Save loaded")
    args.extra["load_report"] = found = {
        "stood": "Lab: this load stands still" in during, "loaded": bool(loaded),
        "said": "Load: this save has been loading for" in during,
        "threads": len(re.findall(r"Load: thread \d+", during)),
        "main": bool(re.search(r"Load: thread \d+ \(the game's main one\) at \S+ \| \S+", during)),
        "dump": "Crash dump written: NVCoop-crash-hang-" in during,
        "in_front": "Something replaced our crash reporter" in during}
    print(found, flush=True)
    if not all(found.values()) or found["threads"] < 5:
        raise Failure(f"the report of a load that stands still isn't as it should be: {found}")
    host.wait_status(r"world loaded", 60, "the world after the load")


def scenario_errorbox(host, friend, args, watch):
    """The friend's game puts up its C runtime's error box ("pure virtual function call") on a thread other than the main
    one (lab line crashtest box). Nobody sees such a box in the lab: its text, stack and dump must be in the log, and the
    game must end."""
    sample(host, friend, args, watch, 10)
    print(friend.lab.ask("crashtest box"), flush=True)
    end = time.time() + DUMP_WAIT
    while time.time() < end and alive(friend.pid):
        time.sleep(0.5)
    text = friend.log_text()
    m = re.search(r"ERROR CRASH: (the message box .*)", text)
    args.extra["error_box"] = found = {"line": m.group(1) if m else "", "ended": not alive(friend.pid),
                                       "dump": bool(re.search(DUMP_DONE, text))}
    print(found, flush=True)
    if "R6025" not in found["line"] or not found["ended"] or not found["dump"]:
        raise Failure(f"the error box is not in the friend's log as it should be: {found}")
    host.check_alive()
    friend.gone = True   # ended on purpose


def rejoin(host, friend, args, save=None, first=None):
    """The friend leaves and joins again from the start save, or from <save>; first: a lab line before it loads."""
    friend.leave()
    friend.pid = None
    with open(args.out_dir / "b-NVCoop-before-rejoin.log", "a", encoding="utf-8") as kept:   # one after the other
        kept.write(friend.log_text())
    friend.start()
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    if first:
        friend.lab.ask(first)
    friend.lab.ask(f'load "{save or SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    host.wait_status(r"\(1 others\)", 60, "the host seeing the friend again")
    print("friend joined again", flush=True)


COPY_HEALTH_TOP = 80   # the most health the host gives its spawned NPCs (a new convict starts with 10)
COPY_HEALTH_LEFT = 0.8   # share of it the host leaves them, above what a new copy starts with


def scenario_copyhealth(host, friend, args, watch):
    """A copy's health after a rejoin: the host spawns convicts, gives them more health than a new copy starts with
    and hurts them, without killing, so that their health then stays put; the friend leaves and joins again and
    makes new copies of them. Each copy's health must match the host's within the lag allowed (in two runs of
    2026-12-20 one stayed off for 7 and 42 s)."""
    for c in (host, friend):
        c.lab.ask("tgm")
    for base in LEVELLED_BASES:
        print(f"host spawns {base}:", host.lab.ask(f"player.placeatme {base} 2"), flush=True)
    sample(host, friend, args, watch, 15)
    hurt = 0
    hurt_keys = []
    h = parse_items(host.lab.ask("labstate npcs"))
    for key, _ in living_shared(friend):
        v = h.get(f"npc {key}", {})
        if not key.startswith("FF") or v.get("dead") != "0":
            continue
        health = float(v.get("health", "0"))
        if health >= 4:
            # as in the lag seen: the host's NPC has more health than a new copy starts with (a levelled roll that
            # went up with the host's level), and less than its most
            top = COPY_HEALTH_TOP + 4 * hurt
            left = round(top * COPY_HEALTH_LEFT) - hurt
            print(f"host gives {v.get('name')} {key} {top} health and hurts it to {left}:",
                  host.lab.ask(f"on {key} setav health {top}"),
                  host.lab.ask(f"on {key} damageav health {top - left}"), flush=True)
            hurt += 1
            hurt_keys.append(key)
    if not hurt:
        print("host's NPCs:", {k: (v.get("name"), v.get("health"), v.get("dead")) for k, v in h.items()}, flush=True)
        print("friend's living shared:", [k for k, _ in living_shared(friend)], flush=True)
        raise Failure("copy health scenario: no living NPC the host spawned to hurt")
    sample(host, friend, args, watch, 10)
    rejoin(host, friend, args)
    sample(host, friend, args, watch, 30)
    # the comparisons allow HEALTH_TOLERANCE, which hides a copy left a few points off for good: here, with the
    # NPCs' health long settled, each copy must show the host's exactly
    h, f = parse_items(host.lab.ask("labstate npcs")), parse_items(friend.lab.ask("labstate npcs"))
    off = {key: (h.get(f"npc {key}", {}).get("health"), f.get(f"npc {key}", {}).get("health")) for key in hurt_keys
           if f.get(f"npc {key}", {}).get("dead") == "0" and h.get(f"npc {key}", {}).get("dead") == "0"}
    off = {key: v for key, v in off.items() if v[0] != v[1]}
    args.extra["health_off_at_end"] = off
    drifts = re.findall(r"NPCs: .* went to health .*set again", friend.log_text())
    for line in drifts:
        print("friend:", line, flush=True)
    args.extra["health_set_again"] = len(drifts)
    if off:
        raise Failure(f"copy health scenario: 30 s after the rejoin, copies' health differs from the host's "
                      f"(host, friend): {off}")
    watch.compared.add("copyhealth")
def locks_of(copy):
    return {k.split(" ", 1)[1]: v for k, v in parse_items(copy.lab.ask("labstate locks")).items()
            if k.startswith("lock ")}


def lock_view(v):
    return (v.get("locked"), v.get("open")) if v else None


def wait_lock(host, friend, ref, want, seconds, what):
    """Wait until both games show the lock ref as want (locked, open) and stay so for 2 s; fail if not."""
    end, since, h, f = time.time() + seconds, None, None, None
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h, f = lock_view(locks_of(host).get(ref)), lock_view(locks_of(friend).get(ref))
        if h == f and h and (h[0] == want[0] or (want[0] == "locked" and h[0] != "0")) and want[1] in (None, h[1]):
            since = since or time.time()
            if time.time() - since >= 2:
                print(f"  {ref} {what}: both games show locked={h[0]} open={h[1]}", flush=True)
                return
        else:
            since = None
        time.sleep(0.5)
    dist = locks_of(friend).get(ref, {}).get("dist")
    raise Failure(f"locks scenario: {ref} {what}: host shows {h}, friend {f}, wanted {want} in both "
                  f"(locked, open); the friend is {dist} from it")


def wait_party_match(host, friend, seconds, what):
    end = time.time() + seconds
    while time.time() < end:
        h, f = party(host), party(friend)
        if h["xp"] == f["xp"] and h["karma"] == f["karma"]:
            return h
        time.sleep(0.5)
    raise Failure(f"locks scenario: XP or karma differ after {what}: host {party(host)}, friend {party(friend)}")


def wait_quiet(host, friend, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        time.sleep(0.5)


def go_to(copy, ref, host, friend, offset=""):
    print(f"  {copy.role} goes to {ref} {offset}:", copy.lab.ask(f"player.moveto {ref} {offset}".strip()), flush=True)
    wait_quiet(host, friend, 4)
    print(f"  {copy.role} is {locks_of(copy).get(ref, {}).get('dist')} from it", flush=True)


def quest_stage(copy, quest):
    v = parse_items(copy.lab.ask(f"labstate quests {quest}")).get(f"quest {quest}", {})
    return int(v.get("stage", -99))


def wait_stage(host, friend, quest, want, seconds, what):
    end = time.time() + seconds
    while time.time() < end:
        h, f = quest_stage(host, quest), quest_stage(friend, quest)
        if h == f == want:
            print(f"  quest {quest} {what}: stage {want} in both games", flush=True)
            return
        time.sleep(0.5)
    raise Failure(f"locks scenario: quest {quest} {what}: host stage {quest_stage(host, quest)}, friend "
                  f"{quest_stage(friend, quest)}, wanted {want} in both")


SUITE = "Lucky38SuiteFloor22"   # doors that stay in the cell and a terminal, nobody hostile


OWNER_NPC = "VFSSilverRushWarehouseNCRTrooper"   # an NCR trooper: in NCRFactionNV
OWNER_FACTION = "NCRFactionNV"


def owned_line(host, ref, since):
    """The host's line for an owned lock the friend opened, after log offset since: (karma, seen, attack)."""
    m = None
    for m in re.finditer(rf"Locks: {ref} is owned by \w+ \((?:not )?evil\): (-?\d+) karma; (no one|\d+ of theirs saw)"
                         rf"[^\r\n]*", host.log_text()[since:]):
        pass
    return (int(m.group(1)), m.group(2) != "no one", "they attack" in m.group(0)) if m else None


def face_friend(host, witness, standin):
    """Turn the host's NPC witness to face the friend's character standin, from where both are in the host's game."""
    print(f"  the witness {witness} turns to the friend's character:", host.lab.ask(f"labface {witness} {standin}"),
          flush=True)


def owned_pick(host, friend, door, what, witness=None):
    """The friend picks door, which the host's game locked; the host's line and the karma both games show. A witness
    (the host's ref) is turned to face the friend's character first."""
    go_to(friend, door, host, friend)
    if witness:
        standin = next((v["ref"] for k, v in parse_items(host.lab.ask("labstate standins")).items()
                        if k.startswith("standin ")), None)
        if standin:
            # a placed trooper walks off on its own package: back to the door first
            print(f"  the witness {witness} comes back to {door}:", host.lab.ask(f"on {witness} moveto {door}"),
                  flush=True)
            # look turns only its head: turn its body to face where the friend stands, as a guard watching would.
            # Once the two have settled apart (moved onto the same door, they start in one spot), and again after
            print(f"  the witness {witness} looks at the friend's character {standin}:",
                  host.lab.ask(f"on {witness} look {standin}"), flush=True)
            for _ in range(2):
                time.sleep(1.5)
                face_friend(host, witness, standin)
            print("  its heading to it:", host.lab.ask(f"on {witness} getheadingangle {standin}"), "distance:",
                  host.lab.ask(f"on {witness} getdistance {standin}"), flush=True)
    before = wait_party_match(host, friend, 10, f"before {what}")
    since = len(host.log_text())
    print(f"friend picks {door} ({what})", friend.lab.ask(f"labpick {door}"), flush=True)
    wait_lock(host, friend, door, ("0", None), 12, f"picked by the friend ({what})")
    end, line = time.time() + 10, None
    while time.time() < end and not line:
        line = owned_line(host, door, since)
        time.sleep(0.5)
    if not line:
        raise Failure(f"locks scenario: no owned-lock line in the host's log for {what}")
    wait_quiet(host, friend, 2)
    after = wait_party_match(host, friend, 10, what)
    print(f"  {what}: host says {line[0]} karma, seen={line[1]}, attack={line[2]}; party karma {before['karma']} -> "
          f"{after['karma']}", flush=True)
    return line, before, after


def owned_locks(host, friend, args, d2, d3):
    """An owned door picked by the friend, unseen (karma only) and seen by the owner's people (karma, a crime; caught
    again the same day, they attack the friend's character)."""
    out = args.extra.setdefault("owned", {})
    # unseen, owned by an NPC who isn't here: karma as the game's table says, no crime
    print("host makes", d3, "owned by", OWNER_NPC, host.lab.ask(f"on {d3} setownership {OWNER_NPC}"), "and locks it",
          host.lab.ask(f"on {d3} lock 25"), flush=True)
    wait_lock(host, friend, d3, ("1", None), 10, "owned and locked by the host")
    line, before, after = owned_pick(host, friend, d3, "an owned lock, unseen")
    if line[1] or line[2]:
        raise Failure(f"locks scenario: an unseen owned pick was taken as seen ({line})")
    if after["karma"] - before["karma"] != line[0] or line[0] > 0:
        raise Failure(f"locks scenario: karma for an unseen owned pick: host's line says {line[0]}, party went "
                      f"{before['karma']} -> {after['karma']}")
    out["unseen_karma"] = line[0]

    # seen: d2 owned by the NCR, with a trooper standing at it, who sees the friend pick it
    go_to(host, d2, host, friend)
    if locks_of(host).get(d2, {}).get("open") == "1":
        print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
        wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")
    npcs_before = {k for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc ")}
    print("host places a trooper at", d2, host.lab.ask(f"on {d2} placeatme {OWNER_NPC} 1"), flush=True)
    print("host makes", d2, "owned by", OWNER_FACTION, host.lab.ask(f"on {d2} setownership {OWNER_FACTION}"),
          "and locks it", host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d2, ("1", "0"), 10, "owned and locked by the host")
    time.sleep(4)   # the trooper's detection catches up
    witness = sorted({k for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc ")} - npcs_before)
    print("  the trooper:", witness, flush=True)
    trooper = witness[0].split(" ", 1)[1] if witness else None
    line, before, after = owned_pick(host, friend, d2, "an owned lock, seen", trooper)
    if not line[1] or line[2]:
        raise Failure(f"locks scenario: the trooper at {d2} didn't see the friend's pick, or attacked at once ({line})")
    if after["karma"] - before["karma"] != line[0] or line[0] >= 0:
        raise Failure(f"locks scenario: karma for a seen owned pick: host's line says {line[0]}, party went "
                      f"{before['karma']} -> {after['karma']}")
    out["seen_karma"] = line[0]

    # caught again the same game day: the trooper attacks the friend's character
    go_to(host, d2, host, friend)
    if locks_of(host).get(d2, {}).get("open") == "1":
        print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
        wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")
    print("host locks", d2, "again", host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d2, ("1", "0"), 10, "locked again by the host")
    line, before, after = owned_pick(host, friend, d2, "an owned lock, seen again", trooper)
    if not line[2]:
        raise Failure(f"locks scenario: caught again the same day, but the trooper didn't attack ({line})")
    out["attack"] = True
    for w in witness:   # end the fight before the last comparison
        ref = w.split(" ", 1)[1]
        print("host takes the trooper away:", host.lab.ask(f"on {ref} disable"), host.lab.ask(f"on {ref} markfordelete"),
              flush=True)
    wait_quiet(host, friend, 6)


def scenario_locks(host, friend, args, watch):
    """The host's game decides doors, locks, terminals and quests; the friend's shows them. Each player opens and
    closes a door and the host locks and unlocks one (the friend's console lock and unlock are refused); each
    player picks a lock and the friend hacks a terminal (the host's game opens it and pays the XP); the friend's
    console SetStage is refused, a quest stage from a script of the game's near the friend is run by the host's
    game, and a forged one is refused; the host's own SetStage shows in both. States and XP must match."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 8)
    # 1. quests, at the start
    found = [v for k, v in parse_items(friend.lab.ask("labstate questscripts")).items() if k.startswith("qs ")]
    print("scripts near the friend that name a quest the host runs:", found, flush=True)
    if not found:
        raise Failure("locks scenario: no object script near the friend names a quest the host runs")
    q = found[0]
    quest, stage, nxt = q["quest"], int(q["stage"]), int(q["next"])
    if quest_stage(host, quest) != stage:
        raise Failure(f"locks scenario: quest {quest} at stage {quest_stage(host, quest)} in the host's game, "
                      f"{stage} in the friend's")
    print("friend's console sets", quest, "stage", nxt, friend.lab.ask(f"setstage {quest} {nxt}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_stage(host, friend, quest, stage, 10, "after the friend's console SetStage (refused)")
    other = next(k.split(" ", 1)[1] for k in parse_items(friend.lab.ask("labstate npcs"))
                 if k.startswith("npc ") and k.split(" ", 1)[1] != q["source"])
    print("a forged one (the script on a reference that doesn't carry it):",
          friend.lab.ask(f"labquest {q['script']} {other} {quest} {nxt}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_stage(host, friend, quest, stage, 10, "after a forged quest command (refused)")
    print(f"friend's script {q['script']} on {q['source']} sets {quest} stage {nxt}:",
          friend.lab.ask(f"labquest {q['script']} {q['source']} {quest} {nxt}"), flush=True)
    wait_stage(host, friend, quest, nxt, 15, "set by the friend's script, run by the host's game")
    args.extra["quest"] = {"quest": quest, "from": stage, "to": nxt, "script": q["script"], "source": q["source"]}
    q2 = next((x for x in found if x["quest"] != quest), None)
    if q2:
        print(f"host's console sets {q2['quest']} stage {q2['next']}:",
              host.lab.ask(f"setstage {q2['quest']} {q2['next']}"), flush=True)
        wait_stage(host, friend, q2["quest"], int(q2["next"]), 15, "set by the host")

    # the start (Primm) has no door that stays in its cell, nor a terminal: both go into the Lucky 38 suite
    for c in (host, friend):
        print(f"{c.role} goes to {SUITE}:", c.lab.ask(f"coc {SUITE}"), flush=True)
    for c in (host, friend):
        c.wait_status(r"world loaded.*co-op", 120, f"{c.role} in {SUITE}")
    wait_quiet(host, friend, 10)
    h, f = locks_of(host), locks_of(friend)
    print("host's locks:", h, flush=True)
    print("friend's locks:", f, flush=True)
    both = sorted(set(h) & set(f))
    doors = [r for r in both if h[r].get("kind") == "door" and h[r].get("away") == "0" and h[r].get("key") == "0"
             and h[r].get("locked") == "0"]
    terminals = [r for r in both if h[r].get("kind") == "terminal"]
    print(f"doors {doors}, terminals {terminals}", flush=True)
    if len(doors) < 3:
        raise Failure(f"locks scenario: fewer than three plain unlocked doors in {SUITE} ({doors})")
    d1, d2, d3 = doors[:3]
    args.extra["refs"] = {"doors": [d1, d2, d3]}

    # 2. doors: each player opens and closes one; the other game shows it
    go_to(friend, d1, host, friend)
    print("friend opens", d1, friend.lab.ask(f"on {d1} activate player"), flush=True)
    wait_lock(host, friend, d1, ("0", "1"), 10, "opened by the friend")
    go_to(friend, d1, host, friend)   # the door swinging open can push a player standing in it
    print("friend closes", d1, friend.lab.ask(f"on {d1} activate player"), flush=True)
    wait_lock(host, friend, d1, ("0", "0"), 10, "closed by the friend")
    go_to(host, d2, host, friend)
    print("host opens", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
    wait_lock(host, friend, d2, ("0", "1"), 10, "opened by the host")
    go_to(host, d2, host, friend)
    print("host closes", d2, host.lab.ask(f"on {d2} activate player"), flush=True)
    wait_lock(host, friend, d2, ("0", "0"), 10, "closed by the host")

    # 3. locks: the host locks and unlocks; the friend's own console lock and unlock are not the friend's to do
    print("host locks", d1, host.lab.ask(f"on {d1} lock 25"), flush=True)
    wait_lock(host, friend, d1, ("1", "0"), 10, "locked by the host")
    print("friend unlocks it by console", friend.lab.ask(f"on {d1} unlock"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d1, ("1", "0"), 10, "after the friend's console unlock (refused)")
    print("friend's game opens it alone", friend.lab.ask(f"labdoor {d1} 1"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d1, ("1", "0"), 10, "after the friend opened it while locked here (refused)")
    print("friend locks", d3, "by console", friend.lab.ask(f"on {d3} lock 25"), flush=True)
    wait_quiet(host, friend, 3)
    wait_lock(host, friend, d3, ("0", "0"), 10, "after the friend's console lock (refused)")
    print("host unlocks", d1, host.lab.ask(f"on {d1} unlock"), flush=True)
    wait_lock(host, friend, d1, ("0", "0"), 10, "unlocked by the host")

    # 4. picks: each player picks a lock the host locked; the host's game opens it and pays the XP
    print("host locks", d1, "and", d2, host.lab.ask(f"on {d1} lock 25"), host.lab.ask(f"on {d2} lock 25"), flush=True)
    wait_lock(host, friend, d1, ("1", "0"), 10, "locked by the host")
    wait_lock(host, friend, d2, ("1", "0"), 10, "locked by the host")
    start = wait_party_match(host, friend, 10, "the start")
    print("friend picks", d1, friend.lab.ask(f"labpick {d1}"), flush=True)
    wait_lock(host, friend, d1, ("0", "1"), 12, "picked by the friend")
    after = wait_party_match(host, friend, 10, "the friend's pick")
    print("  party:", start, "->", after, flush=True)
    if after["xp"] <= start["xp"]:
        raise Failure(f"locks scenario: the host's game paid no XP for the friend's pick ({start} -> {after})")
    args.extra["xp_for_the_friends_pick"] = after["xp"] - start["xp"]
    go_to(host, d2, host, friend)
    print("host picks", d2, host.lab.ask(f"labpick {d2}"), flush=True)
    wait_lock(host, friend, d2, ("0", "1"), 12, "picked by the host")
    after2 = wait_party_match(host, friend, 10, "the host's pick")
    args.extra["xp_for_the_hosts_pick"] = after2["xp"] - after["xp"]
    if after2["xp"] <= after["xp"]:
        raise Failure(f"locks scenario: no XP for the host's pick ({after} -> {after2})")

    # a pick of a lock locked in the friend's game alone: refused, no XP
    go_to(friend, d3, host, friend)
    print("friend locks", d3, "in its game alone:", friend.lab.ask(f"on {d3} lock 25"),
          "and picks it at once:", friend.lab.ask(f"labpick {d3}"), flush=True)
    wait_quiet(host, friend, 4)
    wait_lock(host, friend, d3, ("0", None), 10, "after a pick of a lock the host's game hasn't locked")
    after3 = wait_party_match(host, friend, 10, "the refused pick")
    if after3["xp"] != after2["xp"]:
        raise Failure(f"locks scenario: XP paid for a pick of a lock the host's game hasn't locked ({after2} -> "
                      f"{after3})")

    # 5. terminals: the friend hacks one the host locked
    if terminals:
        t = terminals[0]
        args.extra["refs"]["terminal"] = t
        if h[t].get("locked") == "0":
            print("host locks terminal", t, host.lab.ask(f"on {t} lock 2"), flush=True)   # a terminal's lock is its tier
        wait_lock(host, friend, t, ("locked", "0"), 10, "locked in the host's game")
        go_to(friend, t, host, friend)
        before = wait_party_match(host, friend, 10, "before the hack")
        print("friend hacks", t, friend.lab.ask(f"labhack {t}"), flush=True)
        wait_lock(host, friend, t, ("0", "0"), 12, "hacked by the friend")
        hacked = wait_party_match(host, friend, 10, "the friend's hack")
        if hacked["xp"] <= before["xp"]:
            raise Failure(f"locks scenario: the host's game paid no XP for the friend's hack ({before} -> {hacked})")
        args.extra["xp_for_the_friends_hack"] = hacked["xp"] - before["xp"]
    else:
        args.extra["terminal"] = "none near the start"
        print("no terminal near the start: hack not tested here", flush=True)

    # 6. owned locks: the host's game charges the friend's pick as the lockpicking screen charges its own player's
    owned_locks(host, friend, args, d2, d3)

    sample(host, friend, args, watch, 8)
    wait_party_match(host, friend, 10, "the end")
    for c in (host, friend):
        refused = len(re.findall(r"Locks: .* stays as it is here|Doors: .* not done here|Quests: .*: (?:not from|that "
                                 r"script|what ran|they aren't|no such stage)", c.log_text()))
        print(f"{c.role}'s log: {refused} refusals", flush=True)
    watch.compared.add("locks")


# the friend crash at +52B276 (wiki: "Far-area leftovers"): a Legion Mongrel patrols to its linked ref, a Recruit
# Legionary; switching the Legionary off (as the friend does to put in its copy of the host's roll) leaves the dog
# travelling to a patrol point that is gone
PATROL_CELL = (14, -9)
PATROL_DOG, PATROL_POINT = "0012542C", "001252F9"


def scenario_patrolgone(host, friend, args, watch):
    """Both games stand by the dog and its Legionary; the friend's game switches the Legionary off and on again
    (Disable, as the mod's copy does) until --seconds run out. Fails on a crash."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    for c in (host, friend):
        c.lab.ask(f"cow WastelandNV {PATROL_CELL[0]} {PATROL_CELL[1]}")
    sample(host, friend, args, watch, 15)
    end = time.time() + args.seconds
    times = 0
    while time.time() < end:
        print("friend:", friend.lab.ask(f"on {PATROL_POINT} disable"), flush=True)
        times += 1
        sample(host, friend, args, watch, 20)
        friend.lab.ask(f"on {PATROL_POINT} enable")
        sample(host, friend, args, watch, 10)
    args.extra["patrol_point_switched_off"] = times
    watch.compared.add("patrolgone")


# WastelandNV rows of cells with many campfires and cactuses (objects with a script and saved data): y, first x, last x
SCRIPT_ROWS = [(-18, -4, 10), (-15, -4, 10), (20, 8, 21), (11, -2, 11), (2, -4, 10), (28, -7, 5)]
CELL = 4096
SCRIPT_HEIGHT = 20000   # above the land, with collision off


def scenario_scriptload(host, friend, args, watch):
    """The crash at +1E11DC (2026-12-19 and 21): the loading thread goes through a loaded object's script with the
    script runner the main thread is using. Travelling loads the cells on the main thread; the ones that come after,
    as the player moves on, load on the loading thread. So the host travels to a row of cells with campfires and
    cactuses and moves along it, there and back and there again (an object has saved data once it was loaded before),
    then travels to the next row, until --seconds run out. The friend is outdoors far away in odd runs and indoors in
    even ones. --script-ms keeps the host's main thread running tiny scripts for that long each frame, to make a rare
    overlap common. --script-guard off, --cell-wait off, --cancel-hold off and --ray-lock off leave the game's code as it was. The same
    trip crosses into cells still being read, where the game's own wait can freeze it for good (cell_wait.cpp), and
    cancels loads of distant land (task_cancel.cpp); --cancel-late on cancels those only once they have begun, to make
    that crash common. Fails on a crash or a freeze, or if nothing was loaded on the loading thread."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")

    def tell(line):   # a frozen game's lab channel answers "timeout: ..."
        for _ in range(3):
            reply = host.lab.ask(line)
            if not reply.startswith("timeout:"):
                return reply
        raise Failure(f"the host's game froze (three times no answer to {line!r})")

    inside = args.run_number % 2 == 0
    friend.lab.ask(f"coc {INTERIORS[0]}" if inside else "cow WastelandNV -18 3")
    host.lab.ask("farareas on")
    host.lab.ask("tcl")
    print("host:", host.lab.ask(f"scriptguard {args.script_guard}"), flush=True)
    print("host:", host.lab.ask(f"cellwait {args.cell_wait}"), flush=True)
    host.lab.ask(f"cancelhold {args.cancel_hold}")
    print("host:", host.lab.ask(f"cancellate {args.cancel_late}"), flush=True)
    print("host:", host.lab.ask(f"raylock {args.ray_lock}"), flush=True)
    print("host:", host.lab.ask(f"physwatch {args.phys_watch}"), flush=True)
    rows = [SCRIPT_ROWS[int(i)] for i in args.rows.split(",")] if args.rows else SCRIPT_ROWS
    host.lab.ask(f"labscripts {args.script_ms}")
    end = time.time() + args.seconds
    travels = 0
    cells = 0
    counts = ""
    try:
        while time.time() < end:
            y, first, last = rows[(args.run_number - 1 + travels) % len(rows)]
            host.lab.ask(f"cow WastelandNV {first} {y}")
            travels += 1
            sample(host, friend, args, watch, 5)
            x = (first + 0.5) * CELL
            for goal in (last, first, last):
                goal = (goal + 0.5) * CELL
                while abs(goal - x) > 1 and time.time() < end:
                    x += max(-CELL / 4, min(CELL / 4, goal - x))
                    tell(f"player.setpos x {x:.0f}")
                    tell(f"player.setpos z {SCRIPT_HEIGHT}")
                    cells += 0.25
                    time.sleep(args.step)
                counts = " ".join(tell(line) for line in ("scriptguard", "cellwait", "cancelhold", "raylock", "physwatch"))
                sample(host, friend, args, watch, 1)
    finally:
        args.extra["scriptload"] = {"travels": travels, "cells_moved": round(cells), "friend_inside": inside,
                                    "counts": counts}
    if not int(re.search(r"loading=(\d+)", counts).group(1)):
        raise Failure("no object with a script was loaded on the loading thread: nothing was tested")
    watch.compared.add("scriptload")


def find_line(copy, kind):
    """A game line whose result script does only <kind> (labfindline): (line id, end flag, description)."""
    reply = copy.lab.ask(f"labfindline {kind}")
    m = re.match(r"line ([0-9A-F]{8}) end=(\d)", reply)
    if not m:
        raise Failure(f"dialogue scenario: no {kind} line in the game data ({reply})")
    return m.group(1), m.group(2), reply


def player_items(copy):
    """The player's items in its own game (labstate box on the player): {item: count}."""
    reply = copy.lab.ask("labstate box 14")
    return {m.group(1): int(m.group(2)) for m in re.finditer(r"item ([0-9A-F]{8}) x(-?\d+)", reply)}


def item_change(before, after):
    return {k: after.get(k, 0) - before.get(k, 0) for k in set(before) | set(after) if after.get(k, 0) != before.get(k, 0)}


def calm_shared_npc(host, friend, used):
    """An NPC both games have, alive and shown near the friend, that fights no one in the host's game."""
    for key, v in living_shared(friend):
        if key in used or key.startswith("FF"):
            continue
        if host.lab.ask(f"labtarget {key}") == "none":
            return key, v
    raise Failure("dialogue scenario: no calm NPC both games have near the friend")


def friend_player_id(friend):
    ids = re.findall(r"Joined .* as player (\d+)", friend.log_text())
    return ids[-1] if ids else "1"


def scenario_dialogue(host, friend, args, watch):
    """The host's game decides dialogue results. Each player says a line whose result script gives the player items
    to an NPC both games have: the items must reach the player who said it, once, and nobody else. Then each says a
    line whose result script starts a fight with the player: in the host's game the NPC must go for the player who
    said it (the friend's stand-in for the friend), not the host. The friend says a line that gives and equips an
    item: the friend must wear it, the host not. The friend's game must run neither line's script
    itself (its log), and the host's game must run each of the friend's lines once."""
    for c in (host, friend):
        c.lab.ask("tgm")
    sample(host, friend, args, watch, 10)
    item_line, item_end, item_text = find_line(host, "item")
    combat_line, combat_end, combat_text = find_line(host, "combat")
    print("item line:", item_text, flush=True)
    print("combat line:", combat_text, flush=True)
    args.extra["lines"] = {"item": item_text, "combat": combat_text}

    used = set()
    key, v = calm_shared_npc(host, friend, used)
    gains = {}
    for who, other in ((host, friend), (friend, host)):
        before_who, before_other = player_items(who), player_items(other)
        print(f"{who.role} says the item line to {v.get('name')} {key}:",
              who.lab.ask(f"labline {key} {item_line} {item_end}"), flush=True)
        sample(host, friend, args, watch, 6)
        got, other_got = item_change(before_who, player_items(who)), item_change(before_other, player_items(other))
        print(f"{who.role} got {got}; {other.role} got {other_got}", flush=True)
        if not got:
            raise Failure(f"dialogue scenario: the item line said by the {who.role} gave the {who.role} nothing")
        if other_got:
            raise Failure(f"dialogue scenario: the item line said by the {who.role} changed the {other.role}'s "
                          f"items ({other_got})")
        gains[who.role] = got
    if gains["host"] != gains["friend"]:
        raise Failure(f"dialogue scenario: the same line gave the host {gains['host']} and the friend "
                      f"{gains['friend']}")
    args.extra["item_line_gave"] = gains

    targets = {}
    for who, expect in ((host, "host"), (friend, f"player {friend_player_id(friend)}")):
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print(f"{who.role} says the combat line to {v.get('name')} {key}:",
              who.lab.ask(f"labline {key} {combat_line} {combat_end}"), flush=True)
        target, end = "none", time.time() + 8
        while target == "none" and time.time() < end:
            host.check_alive()
            friend.check_alive()
            time.sleep(0.5)
            target = host.lab.ask(f"labtarget {key}")
        print(f"in the host's game {key} goes for: {target} (should be {expect})", flush=True)
        targets[who.role] = target
        if target != expect:
            raise Failure(f"dialogue scenario: the combat line said by the {who.role} made {key} go for {target} "
                          f"in the host's game, not {expect}")
        print("stop the fight:", host.lab.ask(f"on {key} stopcombat"), flush=True)
        sample(host, friend, args, watch, 8)
    args.extra["combat_line_targets"] = targets

    # a line that gives the player an item and equips it: said by the friend, the host's game sends both to the
    # friend's game, which must then wear it (a Pip-Boy-slot item equipped through the game's equip queue closed
    # it: wiki, "Dialogue decided by the host"), and the host must not
    want_here = ["nothing", "nothing"]
    friend_worn = friend.lab.ask("labworn").split()[1:]
    m, equip_reply = None, "none"
    for skip in range(10):   # one whose item the friend doesn't wear yet
        equip_reply = host.lab.ask(f"labfindline equip {skip}")
        m = re.match(r"line ([0-9A-F]{8}) end=(\d).* equips=([0-9A-F]{8})", equip_reply)
        if not m or m.group(3) not in friend_worn:
            break
    if m and m.group(3) not in friend_worn:
        equip_line, equip_end, equip_item = m.groups()
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print("equip line:", equip_reply, flush=True)
        host_worn = host.lab.ask("labworn").split()[1:]
        print(f"friend says the equip line to {v.get('name')} {key}:",
              friend.lab.ask(f"labline {key} {equip_line} {equip_end}"), flush=True)
        worn, end = [], time.time() + 8
        while equip_item not in worn and time.time() < end:
            sample(host, friend, args, watch, 1)
            worn = friend.lab.ask("labworn").split()[1:]
        sample(host, friend, args, watch, 4)
        host_after = host.lab.ask("labworn").split()[1:]
        print(f"friend wears {worn}; host wore {host_worn}, now {host_after}", flush=True)
        args.extra["lines"]["equip"] = equip_reply
        args.extra["equip_line_worn"] = {"friend": equip_item in worn, "host": equip_item in host_after}
        if equip_item not in worn:
            raise Failure(f"dialogue scenario: the equip line said by the friend didn't make the friend wear "
                          f"{equip_item} ({worn})")
        if equip_item in host_after and equip_item not in host_worn:
            raise Failure(f"dialogue scenario: the equip line said by the friend made the host wear {equip_item}")
        ran = re.findall(r"Dialogue: our line .* run here: (.*?) \(", friend.log_text())
        want_here.append(ran[-1] if ran else "?")
    else:
        print("no equip line in the game data:", equip_reply, flush=True)

    # a line with ifs, whose topic or message part the friend's game runs and the rest the host's: its script runs
    # in both games, each with the other's part masked, and neither may stop or crash
    branch_reply = friend.lab.ask("labfindline branch")
    if branch_reply.startswith("line "):
        branch_line, branch_end = branch_reply.split()[1], branch_reply.split()[2].split("=")[1]
        key, v = calm_shared_npc(host, friend, used)
        used.add(key)
        print("branch line:", branch_reply, flush=True)
        print(f"friend says the branch line to {v.get('name')} {key}:",
              friend.lab.ask(f"labline {key} {branch_line} {branch_end}"), flush=True)
        sample(host, friend, args, watch, 8)
        want_here.append("its screen, topic or message part")
        args.extra["lines"]["branch"] = branch_reply
        # the branch line found so far equips the Pimp-Boy 3 Billion, a Pip-Boy-slot item: the friend must wear it
        m = re.search(r" equips=([0-9A-F]{8})", branch_reply)
        if m and m.group(1) != "00000000":
            worn = friend.lab.ask("labworn").split()[1:]
            print(f"friend wears {worn} after the branch line (it equips {m.group(1)})", flush=True)
            args.extra["branch_line_worn"] = m.group(1) in worn
            if m.group(1) not in worn:
                raise Failure(f"dialogue scenario: the branch line said by the friend didn't make the friend wear "
                              f"{m.group(1)} ({worn})")
    else:
        print("no branch line in the game data:", branch_reply, flush=True)

    said = len(re.findall(r"Dialogue: our line .* sent to the host's game", friend.log_text()))
    ran_here = re.findall(r"Dialogue: our line .* run here: (.*?) \(", friend.log_text())
    ran_for_friend = len(re.findall(r"Dialogue: ran .*'s line ", host.log_text()))
    print(f"friend said {said} lines, ran here: {ran_here}; the host ran {ran_for_friend} of the friend's",
          flush=True)
    if said != len(want_here) or ran_for_friend != len(want_here) or ran_here != want_here:
        raise Failure(f"dialogue scenario: the friend said {said} lines (run here: {ran_here}), the host ran "
                      f"{ran_for_friend}; want {len(want_here)}, {want_here}, {len(want_here)}")
    watch.compared.add("dialogue")


# the lines the quest scenarios say, all in the game's own conversation screen
LINDSAY = "00104A39"   # a Boomer child at Nellis; her script variable 1 (Bear) says how her quest stands
LINDSAY_BEAR = "00104A2D"   # Mister Cuddles, a quest item: the line that hands it over wants exactly one
LINDSAY_FIRST = {"00105186", "00105187"}   # her first greeting, said once
LINDSAY_AGAIN = "00105188"   # hers from then on, even with the bear back: the game puts it before her thanks
LINDSAY_ONLY_BEFORE = "0015DA01"   # an answer to her offered only while Bear is 0; the first answer sets it to 1
LINDSAY_WHO, LINDSAY_WILL_LOOK, LINDSAY_NO_TIME, LINDSAY_HERE = "00105184", "0010518B", "00105181", "00105185"
JASON = "000834C0"   # Jason Bright; the line below is offered while VMS01.NightkinQuest is 2 and sets it to 3
JASON_QUEST, JASON_VAR, JASON_DEMONS_GONE = "00080664", 25, "0008D1B3"
JASON_JOURNEY, JASON_DEMONS = "000CD84E", "0008D1AC"   # each makes the next one's topic known, then the line above


class Conversation:
    """What one conversation did: the NPC's lines, the options each time they were shown, whether it's still open."""

    def __init__(self):
        self.lines, self.offered, self.open = [], [], True


def talk_state(who):
    reply = who.lab.ask("labtalk")
    if reply == "closed":
        return "closed", None, {}
    m = re.match(r"state=(\S+) goodbye=\d with=\S+ line=([0-9A-F]{8})", reply)
    if not m:
        raise Failure(f"labtalk on the {who.role} says {reply!r}")
    options = {o.split(" ", 1)[0]: o.split(" ", 1)[-1] for o in reply.split(" | ")[1:]}
    return m.group(1), m.group(2), options


def converse(who, host, friend, npc, picks, seconds=60):
    """<who> uses the NPC and picks these lines one after another. Ends when the conversation closes, or with it open
    at the options after the last pick. A pick the screen doesn't offer is a Failure."""
    talk, picks = Conversation(), list(picks)
    print(f"{who.role} talks to {npc}:", who.lab.ask(f"activate {npc}"), flush=True)
    end, opened, picked = time.time() + seconds, False, False
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        state, line, options = talk_state(who)
        if state == "closed":
            if opened:
                talk.open = False
                if picks:
                    raise Failure(f"the {who.role}'s conversation with {npc} closed before {picks}; it said "
                                  f"{talk.lines}")
                return talk
        else:
            opened = True
            if line != "00000000" and (not talk.lines or talk.lines[-1] != line):
                talk.lines.append(line)
            if state == "options" and options:
                if not talk.offered or picked:
                    talk.offered.append(options)
                    picked = False
                    print(f"  {who.role} heard {talk.lines}, may say {options}", flush=True)
                if not picks:
                    return talk
                if picks[0] not in options:
                    raise Failure(f"the {who.role} isn't offered {picks[0]} by {npc} (heard {talk.lines}, may say "
                                  f"{options})")
                if who.lab.ask(f"labtalk pick {picks[0]}") == "picked":
                    print(f"  {who.role} says {picks.pop(0)}", flush=True)
                    picked = True
            elif state == "speech":
                who.lab.ask("labtalk next")   # as a player who skips the voice: the host has the least time
        time.sleep(0.25)
    raise Failure(f"the {who.role}'s conversation with {npc} {'did not end' if opened else 'never opened'} within "
                  f"{seconds} s (heard {talk.lines})")


def end_talk(who, host, friend):
    who.lab.ask("closemenu")
    end = time.time() + 10
    while time.time() < end and talk_state(who)[0] != "closed":
        time.sleep(0.5)
    wait_quiet(host, friend, 3)


def script_var(copy, form, var, value=None):
    reply = copy.lab.ask(f"labvar {form} {var}" + ("" if value is None else f" {value}"))
    m = re.match(r"var \S+ \d+ = (\S+)", reply)
    if not m:
        raise Failure(f"no script variable {var} of {form} in the {copy.role}'s game: {reply}")
    return float(m.group(1))


def wait_var(host, friend, form, var, want, problems, what, seconds=6):
    end = time.time() + seconds
    while time.time() < end:
        values = script_var(host, form, var), script_var(friend, form, var)
        if values == (want, want):
            break
        time.sleep(0.5)
    print(f"  {what}: {form} variable {var} is {values[0]:g} on the host, {values[1]:g} on the friend", flush=True)
    if values != (want, want):
        problems.append(f"{what}: {form} variable {var} is {values}, wanted {want} in both games")


def both_near(host, friend, npc, inside=None, offset=""):
    """inside: someone the game always knows in the same building, for an NPC it knows only once that is loaded.
    offset: "x y z" from the NPC, for one who stands where players may not."""
    for c in (host, friend):
        if inside:
            go_to(c, inside, host, friend)
        go_to(c, npc, host, friend, offset)
    end = time.time() + 40
    while time.time() < end:
        if npc in {k for k, _ in living_shared(friend)}:
            wait_quiet(host, friend, 5)
            return
        time.sleep(1)
    raise Failure(f"both players stand by {npc} but the friend has no living copy of it")


def times_run(copy, line):
    """How often this game ran a line of the friend's for it, start and end apart."""
    return {part: len(re.findall(rf"Dialogue: ran .*'s line {line} \(.*, {part}\) said by", copy.log_text()))
            for part in ("start", "end")}


def scenario_talkbring(host, friend, args, watch):
    """Each player in turn stands in an open conversation while the other, far off, brings them over with the
    teleporter: the conversation closes first, they arrive, and nobody's game crashes. --talk-travel off: as before,
    out of the open conversation, so it fails (the crash itself came once in the breaker and needs more than this)."""
    problems, seen = [], args.extra.setdefault("talkbring", [])
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        print(f"  {c.role}:", c.lab.ask(f"talktravel {args.talk_travel}"), flush=True)
    for talker, other in ((friend, host), (host, friend)):
        both_near(host, friend, LINDSAY)
        go_to(other, JASON, host, friend)
        converse(talker, host, friend, LINDSAY, [])
        menu = talker.lab.ask("inmenu")
        if talk_state(talker)[0] == "closed":
            raise Failure(f"the {talker.role}'s conversation closed by itself, so nothing was tested")
        went = len(re.findall(r"Teleporter: went to ", talker.log_text()))
        closed = len(re.findall(r"Dialogue: closed, as we are brought elsewhere", talker.log_text()))
        print(f"  {talker.role} talks ({menu}); {other.role} uses the teleporter:", other.lab.ask("teleporter"), flush=True)
        end, picked = time.time() + 10, "nothing to pick"
        while picked == "nothing to pick" and time.time() < end:
            time.sleep(0.25)
            picked = other.lab.ask("teleport 1")   # the first other player's "Bring"
        print(f"  {other.role}: {picked}", flush=True)
        if not picked.startswith("bringing"):
            raise Failure(f"the {other.role}'s teleporter didn't ask whom to bring: {picked}")
        end = time.time() + 20
        while time.time() < end and len(re.findall(r"Teleporter: went to ", talker.log_text())) == went:
            host.check_alive()
            friend.check_alive()
            time.sleep(0.25)
        moved = len(re.findall(r"Teleporter: went to ", talker.log_text())) > went
        wait_quiet(host, friend, 6)
        host.check_alive()
        friend.check_alive()
        state = talk_state(talker)[0]
        shut = len(re.findall(r"Dialogue: closed, as we are brought elsewhere", talker.log_text())) - closed
        (space, at), (there, to) = own_place(talker), own_place(other)
        dist = round(math.dist(at, to)) if space == there else None
        seen.append({"who": talker.role, "in_talk": menu, "moved": moved, "talk_after": state, "closed_first": shut,
                     "from_the_other": dist})
        print(f"  {seen[-1]}", flush=True)
        if not moved or dist is None or dist > 1000:
            problems.append(f"the {talker.role} wasn't brought over ({seen[-1]})")
        if state != "closed":
            problems.append(f"the {talker.role}'s conversation is still open after the move")
            end_talk(talker, host, friend)
        if not shut:
            problems.append(f"the {talker.role} was moved out of an open conversation")
    watch.compared.add("talkbring")
    if problems:
        raise Failure("talkbring scenario: " + " | ".join(problems))


def scenario_questtalk(host, friend, args, watch):
    """The friend carries quest conversations forward in the game's own conversation screen, the host's game
    deciding. Lindsay: the first greeting (said once), then an answer whose script changes what may be said next: the
    very next options must follow it. The next talk must go on from there, not start over. Jason Bright: two questions, each
    making the next topic known, then a line offered only while a quest variable is 2 sets it to 3 and ends the talk; it must not be offered again, and the
    host's game must have run it once."""
    problems = []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    both_near(host, friend, LINDSAY)
    first = converse(friend, host, friend, LINDSAY, [LINDSAY_WHO, LINDSAY_WILL_LOOK])
    if not set(first.lines) & LINDSAY_FIRST:
        problems.append(f"the first talk didn't start with her first greeting ({first.lines})")
    if len(first.offered) > 1 and LINDSAY_ONLY_BEFORE in first.offered[1]:
        problems.append(f"the options after {LINDSAY_WHO} are those from before its script ran ({first.offered[1]})")
    wait_quiet(host, friend, 3)
    wait_var(host, friend, LINDSAY, 1, 1.0, problems, "after the friend's first talk")
    second = converse(friend, host, friend, LINDSAY, [])
    end_talk(friend, host, friend)
    args.extra["lindsay"] = {"first": first.lines, "second": second.lines}
    if LINDSAY_AGAIN not in second.lines or set(second.lines) & LINDSAY_FIRST:
        problems.append(f"the friend's second talk starts over ({second.lines}, wanted {LINDSAY_AGAIN})")
    if any(LINDSAY_HERE in o for o in second.offered):
        problems.append("the friend may hand over the bear that nobody has")

    both_near(host, friend, JASON)
    for c in (host, friend):
        script_var(c, JASON_QUEST, JASON_VAR, 2)
    talk = converse(friend, host, friend, JASON, [JASON_JOURNEY, JASON_DEMONS, JASON_DEMONS_GONE])
    if talk.open:
        end_talk(friend, host, friend)
    args.extra["jason"] = {"heard": talk.lines}
    wait_var(host, friend, JASON_QUEST, JASON_VAR, 3.0, problems, "after the friend's line")
    again = converse(friend, host, friend, JASON, [])
    if again.open:
        end_talk(friend, host, friend)
    if any(JASON_DEMONS_GONE in o for o in again.offered):
        problems.append("the line the friend said is offered in the next talk too")
    runs = times_run(host, JASON_DEMONS_GONE)
    args.extra["jason"]["host_ran"] = runs
    if runs["end"] != 1:
        problems.append(f"the host's game ran the friend's line {runs}, wanted its end once")
    late = len(re.findall(r"Dialogue: no answer from the host", friend.log_text()))
    args.extra["answers_late"] = late
    if late:
        problems.append(f"{late} of the friend's lines got no answer in time")
    watch.compared.add("questtalk")
    if problems:
        raise Failure("questtalk scenario: " + " | ".join(problems))


CAPS = "0000000F"
CASHIER = "00158619"   # the Atomic Wrangler's cashier; the second line pays a cap for every chip its script counts
WRANGLER_OWNER = "0010D8E8"
CASHIER_COUNTER = "170 0 0"   # the customers' side: in the booth the casino's guards shoot trespassers
WRANGLER_CHIP = "00144C3E"
CASHIER_TURN_IN, CASHIER_IN_CAPS = "00145C75", "00145C6C"


def scenario_cashout(host, friend, args, watch):
    """A line that works out what to take and give from what the player talking has: chips for caps. The friend twice,
    then the host. Whoever talks must lose exactly their own chips and get that many caps, once, and the other
    player's chips and caps must stay as they were."""
    problems = []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    both_near(host, friend, CASHIER, WRANGLER_OWNER, CASHIER_COUNTER)
    for c, chips in ((host, 11), (friend, 100)):
        print(f"{c.role} gets {chips} chips:", c.lab.ask(f"player.additem {WRANGLER_CHIP} {chips}"), flush=True)
    wait_quiet(host, friend, 3)

    def purse(copy):
        items = player_items(copy)
        return items.get(WRANGLER_CHIP, 0), items.get(CAPS, 0)

    def cash_in(who, other, what):
        mine, theirs = purse(who), purse(other)
        if converse(who, host, friend, CASHIER, [CASHIER_TURN_IN, CASHIER_IN_CAPS]).open:
            end_talk(who, host, friend)
        wait_quiet(host, friend, 4)
        now, other_now = purse(who), purse(other)
        print(f"  {what}: (chips, caps) {mine} -> {now}; the {other.role}'s {theirs} -> {other_now}", flush=True)
        args.extra[what] = {"talker": [mine, now], "other": [theirs, other_now]}
        if now != (0, mine[1] + mine[0]):
            problems.append(f"{what}: (chips, caps) {mine} -> {now}, wanted {(0, mine[1] + mine[0])}")
        if other_now != theirs:
            problems.append(f"{what}: the {other.role}'s (chips, caps) changed {theirs} -> {other_now}")

    cash_in(friend, host, "the friend cashes in")
    friend.lab.ask(f"player.additem {WRANGLER_CHIP} 37")
    wait_quiet(host, friend, 3)
    cash_in(friend, host, "the friend cashes in again")
    cash_in(host, friend, "the host cashes in")
    watch.compared.add("cashout")
    if problems:
        raise Failure("cashout scenario: " + " | ".join(problems))


SIMON, SIMON_SEARCHED = "001185D4", 4   # the Silver Rush's guard, and his variable that says the player was searched
RUSH_OUTSIDE, RUSH_INSIDE = "00111510", "0010F57E"   # the shop's door from the street, and from the shop
SIMON_ASKS, SIMON_GO_AHEAD, SIMON_STOWED = "00159A4C", "00159A50", "00159A4B"
PISTOL = "0000434F"   # 10mm pistol: a weapon a search takes


def space_of(copy):
    state = read_state(copy, [])
    return next((v.get("space") for k, v in state.items() if k.startswith("me ")), None)


def wait_space(who, host, friend, want, seconds=30):
    """Waits until the space <who> is in passes <want>; returns the space it's in at the end."""
    end = time.time() + seconds
    while time.time() < end:
        wait_quiet(host, friend, 1)
        try:
            space = space_of(who)
        except Failure:
            continue   # loading
        if space and want(space):
            wait_quiet(host, friend, 3)
            return space_of(who)
    return space_of(who)


def scenario_silverrush(host, friend, args, watch):
    """A guard stops whoever uses a door, with a conversation the door's script starts on a topic of its own, takes
    their weapons and lets them in. Each player is searched on their own: only their weapons go, and come back when
    they leave, whatever the other does. Alone, both inside and leaving in either order, and with the host inside
    when the host saves and loads in the middle of the friend's search."""
    problems = []

    def setup():
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
    setup()
    both_near(host, friend, SIMON)
    for c, count in ((host, 1), (friend, 2)):
        print(f"{c.role} gets {count} pistols:", c.lab.ask(f"player.additem {PISTOL} {count}"), flush=True)
    wait_quiet(host, friend, 3)

    def pistols():
        return {c.role: player_items(c).get(PISTOL, 0) for c in (host, friend)}

    own, street = pistols(), {c.role: space_of(c) for c in (host, friend)}
    inside = set()
    print(f"  pistols {own}, in {street}", flush=True)

    def check(what, seconds=10):
        """Those inside have no pistol and are known as searched in their own game; the others have all of theirs."""
        want = {c.role: 0 if c.role in inside else own[c.role] for c in (host, friend)}
        searched = {c.role: 1.0 if c.role in inside else 0.0 for c in (host, friend)}
        end = time.time() + seconds
        while time.time() < end:
            held = pistols()
            known = {c.role: script_var(c, SIMON, SIMON_SEARCHED) for c in (host, friend)}
            if held == want and known == searched:
                break
            time.sleep(1)
        args.extra[what] = {"inside": sorted(inside), "pistols": held, "searched": known}
        print(f"  {what}: inside {sorted(inside)}, pistols {held}, searched {known}", flush=True)
        if held != want:
            problems.append(f"{what}: pistols {held}, wanted {want}")
        if known != searched:
            problems.append(f"{what}: searched {known}, wanted {searched}")

    def go_in(who, what):
        other = friend if who is host else host
        before = space_of(other)
        go_to(who, RUSH_OUTSIDE, host, friend)
        try:
            talk = converse(who, host, friend, RUSH_OUTSIDE, [SIMON_GO_AHEAD], seconds=40)
        except Failure:
            if who.lab.ask("labtalk") != "closed":
                end_talk(who, host, friend)
            raise
        if talk.lines[:1] != [SIMON_ASKS] or SIMON_STOWED not in talk.lines:
            problems.append(f"{what}: the guard said {talk.lines}, wanted {SIMON_ASKS} ... {SIMON_STOWED}")
        place = wait_space(who, host, friend, lambda s: s != street[who.role])
        if place == street[who.role]:
            raise Failure(f"silverrush scenario: {what}: still in the street after the search")
        if space_of(other) != before:
            problems.append(f"{what}: the {other.role} was moved from {before} to {space_of(other)}")
        inside.add(who.role)
        check(what)

    def go_out(who, what):
        print(f"  {who.role} leaves:", who.lab.ask(f"activate {RUSH_INSIDE}"), flush=True)
        place = wait_space(who, host, friend, lambda s: s == street[who.role])
        if place != street[who.role]:
            raise Failure(f"silverrush scenario: {what}: in {place}, wanted the street")
        inside.discard(who.role)
        check(what)

    try:
        for who in (friend, host):
            go_in(who, f"the {who.role} goes in alone")
            go_out(who, f"the {who.role} leaves alone")
        for first, second in ((friend, host), (host, friend)):
            go_in(friend, f"both in, {first.role} to leave first: the friend goes in")
            go_in(host, f"both in, {first.role} to leave first: the host goes in")
            go_out(first, f"the {first.role} leaves, the {second.role} stays")
            go_out(second, f"the {second.role} leaves last")
        go_in(host, "before the save: the host goes in")
        go_in(friend, "before the save: the friend goes in")
        go_out(friend, "before the save: the friend leaves")
        # Saved while the guard waits for the friend's answer: the host's variables are the friend's then
        go_to(friend, RUSH_OUTSIDE, host, friend)
        print("friend uses the door again:", friend.lab.ask(f"activate {RUSH_OUTSIDE}"), flush=True)
        end = time.time() + 20
        while time.time() < end and talk_state(friend)[0] == "closed":
            time.sleep(0.5)
        if talk_state(friend)[0] == "closed":
            problems.append("before the save: the guard didn't stop the friend")
        end_talk(friend, host, friend)
        soak_save_load(host, friend, args, watch, "nvtest-search")
        for what in ("kept our own values", "our own values are back"):
            if what not in host.log_text():
                problems.append(f"the save in the friend's turn: the host's log doesn't say \"{what}\"")
        setup()
        wait_quiet(host, friend, 10)
        check("after the load", 20)
        go_out(host, "after the load: the host leaves")
        # Saved with the friend's weapons held: whoever loads that starts unsearched, with their weapons back
        go_in(friend, "before the second save: the friend goes in")
        soak_save_load(host, friend, args, watch, "nvtest-search2")
        setup()
        inside.discard("friend")
        check("loaded with the friend's weapons held", 30)
        if '"nvtest-search2" has' not in host.log_text():
            problems.append("the second save: the host's log doesn't say the guard's last line was said to the friend")
        theirs = re.findall(r"Saved: (.*nvtest-search2)(?:\.fos)?", friend.log_text())
        if not theirs:
            raise Failure("the friend's game has no save of its own to go with nvtest-search2")
        rejoin(host, friend, args, theirs[-1].strip())
        setup()
        check("joined again from that save", 30)
    except Failure as e:
        problems.append(str(e))
    watch.compared.add("silverrush")
    if problems:
        raise Failure("silverrush scenario: " + " | ".join(problems))


# where a guard takes weapons: the door from the street, the door out, and the script variable of whoever was searched
CASINOS = {"tops": ("0013BADA", "00128590", "00128588", 1),
           "ultraluxe": ("0013BABC", "001182E4", "0010D2C6", 53),
           "gomorrah": ("0013BB08", "0010EC63", "0010C721", 10)}


def hand_over(who, host, friend, held, seconds=90):
    """Talks to the guard who stops <who>, saying each line offered once, until <held>() is 0 and the talk is over."""
    end, said, heard = time.time() + seconds, [], []
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        state, line, options = talk_state(who)
        if state == "closed":
            if heard and held() == 0:
                wait_quiet(host, friend, 2)
                if talk_state(who)[0] == "closed":
                    return heard
        else:
            if line != "00000000" and line not in heard[-1:]:
                heard.append(line)
            if state == "options" and options:
                left = [o for o in options if o not in said]
                if not left:
                    raise Failure(f"the {who.role} said everything to the guard ({heard}) and has {held()} pistols")
                pick = left[-1] if held() == 0 else left[0]   # goodbyes are last
                if who.lab.ask(f"labtalk pick {pick}") == "picked":
                    print(f"  {who.role} heard {heard}, says {pick} of {options}", flush=True)
                    said.append(pick)
            elif state == "speech":
                who.lab.ask("labtalk next")
        time.sleep(0.25)
    raise Failure(f"no guard took the {who.role}'s weapons within {seconds} s (heard {heard}, said {said})")


def scenario_casino(name):
    def run(host, friend, args, watch):
        """A casino's guard searches each player on their own: alone, and both inside, leaving in either order."""
        outside, way_out, form, var = CASINOS[name]
        problems, inside = [], set()
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        for c, count in ((host, 1), (friend, 2)):
            go_to(c, outside, host, friend)
            c.lab.ask(f"player.additem {PISTOL} {count}")
        wait_quiet(host, friend, 5)

        def pistols(c):
            return player_items(c).get(PISTOL, 0)
        own, street = {c.role: pistols(c) for c in (host, friend)}, {c.role: space_of(c) for c in (host, friend)}
        print(f"  pistols {own}, in {street}", flush=True)

        def check(what, seconds=20):
            end = time.time() + seconds
            want = {c.role: (0, True) if c.role in inside else (own[c.role], False) for c in (host, friend)}
            while True:
                seen = {c.role: (pistols(c), script_var(c, form, var) != 0) for c in (host, friend)}
                if inside == {"friend"}:   # the host's game may keep the friend's value while the host is out
                    seen["host"] = (seen["host"][0], False)
                if seen == want or time.time() > end:
                    break
                time.sleep(1)
            controls = {c.role: c.lab.ask("GetPlayerControlsDisabled 1 1 1 1 1 1 1") for c in (host, friend)}
            args.extra[what] = {"inside": sorted(inside), "seen": seen, "controls": controls}
            print(f"  {what}: inside {sorted(inside)}, (pistols, searched) {seen}, controls {controls}", flush=True)
            if seen != want:
                problems.append(f"{what}: (pistols, searched) {seen}, wanted {want}")

        def move(who, door, there, what):
            other = friend if who is host else host
            before = space_of(other)
            print(f"  {what}:", who.lab.ask(f"activate {door}"), flush=True)
            place = wait_space(who, host, friend, there)
            if not there(place):
                raise Failure(f"{what}: in {place}")
            if space_of(other) != before:
                problems.append(f"{what}: the {other.role} was moved from {before} to {space_of(other)}")

        def go_in(who, what):
            go_to(who, outside, host, friend)
            move(who, outside, lambda s: s != street[who.role], what)
            args.extra[f"{what}: heard"] = hand_over(who, host, friend, lambda: pistols(who))
            inside.add(who.role)
            check(what)

        def go_out(who, what):
            go_to(who, way_out, host, friend)
            move(who, way_out, lambda s: s == street[who.role], what)
            inside.discard(who.role)
            check(what)

        try:
            for first, second in ((friend, host), (host, friend)):
                # the guard speaks to the friend before the host's game runs the place: they must still ask afterwards
                late = f"farwait {10000 if first is friend else 0}"
                if host.lab.ask(late) != late:
                    raise Failure(f"the host's game didn't take {late!r}")
                go_in(first, f"the {first.role} goes in first")
                host.lab.ask("farwait 0")
                if first is friend and "they ask again once they are here" not in friend.log_text():
                    problems.append("the guard didn't speak to the friend before the host's game ran the place: not tested")
                go_in(second, f"the {second.role} goes in with the {first.role} inside")
                go_out(first, f"the {first.role} leaves, the {second.role} stays")
                go_out(second, f"the {second.role} leaves last")
        except Failure as e:
            problems.append(str(e))
        watch.compared.add(name)
        if problems:
            raise Failure(f"{name} scenario: " + " | ".join(problems))
    return run


def scenario_questitem(host, friend, args, watch):
    """A conversation that needs a quest item the other player holds, both ways, and one both were given. Lindsay's line that hands over her
    bear needs one bear: with the bear in the other player's inventory the talking player must be offered the line,
    the bear must be taken from the one who has it, nobody may end up with a bear, and the quest must move on once
    in both games."""
    problems, gains = [], {}
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    both_near(host, friend, LINDSAY)

    def bears():
        return tuple(player_items(c).get(LINDSAY_BEAR, 0) for c in (host, friend))

    for talker, holder in ((host, friend), (friend, host), (friend, None)):
        what = f"{talker.role} talks, {holder.role + ' has the bear' if holder else 'both were given a bear'}"
        for c in (host, friend):
            script_var(c, LINDSAY, 1, 1)
        try:
            first = converse(talker, host, friend, LINDSAY, [])   # her first greeting, if it's still to come
            end_talk(talker, host, friend)
            # what the host's game gives its player outside a conversation, a friend is given too
            print(f"{what}:", (holder or host).lab.ask(f"player.additem {LINDSAY_BEAR} 1"), flush=True)
            wait_quiet(host, friend, 4)
            if holder is host:
                friend.lab.ask(f"player.removeitem {LINDSAY_BEAR} 1")
                wait_quiet(host, friend, 4)
            had, xp = bears(), party(host)["xp"]
            if had != (int(holder is not friend), int(holder is not host)):
                raise Failure(f"{had} bears (host, friend) before the talk")
            talk = converse(talker, host, friend, LINDSAY, [LINDSAY_HERE])
            wait_quiet(host, friend, 5)
            now = bears()
            gains[what] = party(host)["xp"] - xp
            print(f"  bears (host, friend) {had} -> {now}, party XP +{gains[what]}", flush=True)
            args.extra[what] = {"greeted": first.lines, "heard": talk.lines, "bears": [had, now],
                                "xp": gains[what]}
            if now != (0, 0):
                problems.append(f"{what}: bears (host, friend) after the talk {now}, wanted none")
            wait_var(host, friend, LINDSAY, 1, 2.0, problems, what)
            for c in (host, friend):
                after = converse(c, host, friend, LINDSAY, [])
                if after.lines[:1] != [LINDSAY_AGAIN]:
                    problems.append(f"{what}: then she greets the {c.role} with {after.lines}, wanted "
                                    f"{LINDSAY_AGAIN}")
                if any(LINDSAY_HERE in o for o in after.offered):
                    problems.append(f"{what}: the {c.role} can hand the bear over again")
                if after.open:
                    end_talk(c, host, friend)
                wait_quiet(host, friend, 3)
        except Failure as e:
            if any(c.lab.ask("labtalk") != "closed" for c in (host, friend)):
                for c in (host, friend):
                    end_talk(c, host, friend)
            problems.append(f"{what}: {e}")
        for c, count in zip((host, friend), bears()):   # the next part starts with none
            if count:
                c.lab.ask(f"player.removeitem {LINDSAY_BEAR} {count}")
        wait_quiet(host, friend, 3)
    if len(gains) == 3 and (min(gains.values()) <= 0 or len(set(gains.values())) != 1):
        problems.append(f"the same line paid the party differently or not at all ({gains})")
    watch.compared.add("questitem")
    if problems:
        raise Failure("questitem scenario: " + " | ".join(problems))


GUN, GUN_AMMO = "000E3778", "0008ED03"   # 9mm pistol and rounds
ITEM = "000CCEF2"   # Super Stimpak: none lie around the start save at Primm, and it has no condition
ITEMS_EACH = 10
ITEMS_SETTLE = 3.0   # seconds the counts must hold once they agree
ITEMS_WAIT = 20.0


AWAY = "000E7795"             # the 188 Trading Post's


def screen(copy):
    """The sky's weather and the screen effects active in this game: (sky, [effects])."""
    items = parse_items(copy.lab.ask("labstate screen"))
    return items.get("sky all", {}), [v for k, v in items.items() if k.startswith("effect ")]


def picture(copy, args, label):
    """The game's own screenshot (Print Screen; needs bAllowScreenShot=1 and no multisampling), moved into the run
    folder. Returns its average brightness, 0 to 255, or None when the game made none."""
    bring_to_front(copy.pid)
    time.sleep(3)
    before = set(copy.folder.glob("ScreenShot*.bmp"))
    copy.lab.ask("TapKey 183")
    end = time.time() + 12
    while time.time() < end:
        new = sorted(set(copy.folder.glob("ScreenShot*.bmp")) - before)
        if new:
            time.sleep(2)   # the game writes it in one go; give it time to close the file
            target = args.out_dir / f"{label}.bmp"
            shutil.move(str(new[-1]), str(target))
            data = target.read_bytes()
            pixels = data[int.from_bytes(data[10:14], "little"):]
            light = round(sum(pixels) / max(1, len(pixels)), 1)
            print(f"  picture {target.name}: brightness {light}", flush=True)
            return light
        time.sleep(0.5)
    print(f"  picture {label}: none made", flush=True)
    return None


STORM = "000E3792"            # HVDustStorm, Hidden Valley's weather for the night
STORM_AREA = "00175A70"      # one of the areas that start it, once a day: at the map marker of Hidden Valley
# Out of it towards Black Mountain, not through an area that ends it. Not all the way: a few more jumps like these
# freeze or crash the game's cell loading now and then, on main too.
STORM_WAY = [(-13000, -2000, 9000), (-9500, 1500, 11000)]


def go_through_storm(host, friend, walkers, found, what, args):
    """The walkers start the dust storm before 6:00, then leave it on foot in the morning, when it must have ended."""
    host.lab.ask("set gamehour to 23.98")   # the areas start it once a day
    wait_quiet(host, friend, 6)
    host.lab.ask("set gamehour to 4.5")
    wait_quiet(host, friend, 7)
    shots = found.setdefault("pictures", {})

    def pictures(when):
        if what != "friend alone again":
            for c in walkers:
                label = f"storm {what} {when} {c.role}".replace(" ", "-")
                shots[label] = picture(c, args, label)

    pictures("1 before")
    for c in walkers:
        c.lab.ask(f"player.moveto {STORM_AREA}")
    wait_quiet(host, friend, 6)
    for c in walkers:
        end = time.time() + 25   # a game that is slow to load the place starts it later
        while (sky := screen(c)[0]).get("override") != STORM and time.time() < end:
            wait_quiet(host, friend, 1)
        if sky.get("override") != STORM:
            raise Failure(f"darkening scenario: {what}: the dust storm didn't start for the {c.role}: {sky}")
    pictures("2 during")
    for c in walkers:
        c.lab.ask("tcl")   # flying; an area doesn't notice a player without collision
    for x, y, z in STORM_WAY:
        for c in walkers:
            for axis, v in zip("zyx", (z, y, x)):
                c.lab.ask(f"player.setpos {axis} {v}")
        wait_quiet(host, friend, 6)
    for c in walkers:
        c.lab.ask("tcl")
    host.lab.ask("set gamehour to 8.4")
    wait_quiet(host, friend, 12)
    got = {c.role: screen(c)[0] for c in walkers}
    found[what] = {role: {k: sky.get(k) for k in ("weather", "override", "hour")} for role, sky in got.items()}
    print(f"  {what}: {found[what]}", flush=True)
    pictures("3 after")
    if not all(sky.get("weather") for sky in got.values()):
        raise Failure(f"darkening scenario: {what}: a game doesn't tell its weather (frozen?): {found[what]}")
    return [role for role, sky in got.items() if STORM in (sky.get("override"), sky.get("weather"))]


def scenario_darkening(host, friend, args, watch):
    """Hidden Valley's dust storm is a weather for the night, black by day. The door and areas there start it for the
    player who uses them; it must end for that player when they leave, alone and with the host, every time."""
    found = args.extra["darkening"] = {}
    for c in (host, friend):
        c.lab.ask("tgm")
    host.lab.ask("grouptravel off")
    host.lab.ask(f"player.moveto {AWAY}")
    bad = go_through_storm(host, friend, [friend], found, "friend alone", args)
    bad += go_through_storm(host, friend, [host, friend], found, "both", args)
    bad += go_through_storm(host, friend, [friend], found, "friend alone again", args)
    # both from one spot, looking the same way: how bright a picture is depends on what is in it
    light = {}
    for c, side in ((host, 0), (friend, 200)):   # side by side, neither in the other's way
        c.lab.ask("tcl")
        for what, v in zip(("setpos z", "setpos y", "setpos x", "setangle x", "setangle z"),
                           (STORM_WAY[-1][2] + 600, STORM_WAY[-1][1], STORM_WAY[-1][0] + side, 0, 0)):
            c.lab.ask(f"player.{what} {v}")
    host.lab.ask("set gamehour to 8.4")
    wait_quiet(host, friend, 8)
    for c in (host, friend):
        light[c.role] = picture(c, args, f"after-storm-same-view-{c.role}")
    found["brightness"] = light
    print(f"  brightness {light}", flush=True)
    if bad:
        raise Failure(f"darkening scenario: the dust storm stays on for: {bad}; {light}")
    if light["host"] and light["friend"] and light["friend"] < 0.5 * light["host"]:
        raise Failure(f"darkening scenario: the friend's picture is much darker than the host's: {light}")
    watch.compared.add("darkening")


CATEYE = "0007EA1B"
CATEYE_EFFECT = "0007EA1A"


STEALTH_SUIT, STIMPAK, MED_X = "00C12F", "00015169", "00050F8F"   # the suit's number within Old World Blues
SUIT_QUEST, SUIT_TESTS = "00BE3D", "NVDLC03X13Setup"
SUIT_SAYS, SUIT_QUIET = 29, 47   # its quest's variables bSayDelay and bOverride
AUTO_INJECT = "00917C"        # Lonesome Road's auto-inject stimpak: its number within that file
SUIT_UPGRADES = (20, 30, 40, 50)   # the tests' objectives, each of which adds an effect to the suit
SUIT_VALUES = ("Sneak", "Perception", "Agility")


def scenario_stealthsuit(host, friend, args, watch):
    """Old World Blues' stealth suit does the same for a friend as for the host: what it adds while they sneak, before
    and after its upgrades, its voice, and the stimpaks and Med-X it gives its wearer, and nobody else, in a fight.
    Lonesome Road's auto-inject stimpaks ask the same way about a fight."""
    blues, road = (int(number_from(friend, f'GetModIndex "{f}.esm"')) for f in ("OldWorldBlues", "LonesomeRoad"))
    inject = f"{road:02X}{AUTO_INJECT}"
    suit, quest = f"{blues:02X}{STEALTH_SUIT}", f"{blues:02X}{SUIT_QUEST}"
    found, problems = args.extra.setdefault("stealthsuit", {}), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")   # what a player loses here is what the scenario takes
        c.lab.ask(f"cow WastelandNV {AGGRO_SPOT[0]} {AGGRO_SPOT[1]}")
    sample(host, friend, args, watch, 10)

    def note(what, value, ok):
        found[what] = value
        print(f"  {what}: {value}{'' if ok else '  <-- wrong'}", flush=True)
        if not ok:
            problems.append(f"{what}: {value}")

    def values(c):
        return [round(number_from(c, f"player.GetActorValue {v}")) for v in SUIT_VALUES]

    def more(now, before):
        return [a - b for a, b in zip(now, before)]

    def has(c, item, count):
        c.lab.ask(f"player.removeitem {item} {max(1, player_items(c).get(item, 0))}")
        if count:
            c.lab.ask(f"player.additem {item} {count}")

    bare = {}
    for c in (friend, host):
        for _ in range(3):
            if number_from(c, "player.IsSneaking"):
                break
            c.lab.ask("TapControl 8")
            time.sleep(1.5)
        bare[c.role] = values(c)
        c.lab.ask(f"player.additem {suit} 1")
        time.sleep(1.5)
        if not player_items(c).get(suit):
            raise Failure(f"stealthsuit scenario: the {c.role} has no suit")
        c.lab.ask(f"player.equipitemalt {suit}")
        spoke, end = False, time.time() + 8
        while time.time() < end and not spoke:
            spoke = script_var(c, quest, SUIT_SAYS) == 1
            time.sleep(0.3)
        note(f"the {c.role}'s suit speaks when put on", spoke, spoke)
    for c in (friend, host):
        sneaks, gained = bool(number_from(c, "player.IsSneaking")), more(values(c), bare[c.role])
        note(f"the {c.role} sneaks in the suit, and gains {SUIT_VALUES}", [sneaks, gained], sneaks and gained == [15, 0, 0])
    for o in SUIT_UPGRADES:
        host.lab.ask(f"SetObjectiveDisplayed {SUIT_TESTS} {o} 1")
        host.lab.ask(f"SetObjectiveCompleted {SUIT_TESTS} {o} 1")
    sample(host, friend, args, watch, 8)
    for c in (friend, host):
        done = [int(number_from(c, f"GetObjectiveCompleted {SUIT_TESTS} {o}")) for o in SUIT_UPGRADES]
        gained = more(values(c), bare[c.role])
        note(f"the {c.role}'s upgrades, and gains {SUIT_VALUES}", [done, gained], all(done) and gained == [27, 1, 1])   # a point of Agility is 2 of Sneak

    before = set(parse_items(host.lab.ask("labstate npcs")))
    for k in before:   # nobody else in the fight
        if k.startswith("npc "):
            host.lab.ask(f"on {k[4:]} disable")
    host.lab.ask(f"player.placeatme {AGGRO_BASE} 1")
    enemy = wait_until(lambda: next((k[4:] for k, v in parse_items(friend.lab.ask("labstate npcs")).items()
                                     if k.startswith("npc FF") and k not in before and v.get("local")), None), 20)
    if not enemy:
        raise Failure("stealthsuit scenario: the friend never saw the enemy the host spawned")
    for line in ("setav health 5000", "setav confidence 4", "setav aggression 2"):
        host.lab.ask(f"on {enemy} {line}")
    standin = parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]["ref"]
    names = {"host": "host", "friend": f"player {friend_player_id(friend)}"}

    def stock(item, count):   # the host's first: its console lines are a script's to the mod, and friends follow them
        for c in (host, friend):
            has(c, item, count)
            time.sleep(1)

    def fights(who):
        """Whether the enemy fights this player, who otherwise hits it: it doesn't see one who sneaks."""
        if host.lab.ask(f"labtarget {enemy}") == names[who.role]:
            return True
        if who is host:
            host.lab.ask(f"labhurt {enemy} 20")
        else:
            row = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {enemy}", {})
            friend.lab.ask(f"friendhit 20 {row.get('name', '')}")
        host.lab.ask(f"on {enemy} startcombat {'player' if who is host else standin}")
        return False

    def drawn(who):
        if not wait_until(lambda: time.sleep(0.5) or fights(who), 30):
            raise Failure(f"stealthsuit scenario: the enemy never fought the {who.role}")

    def hurt(who, other, what, items):
        """Low on health in a fight: which of <items> what they wear or carry uses, what it does, what the other loses."""
        for item in (STIMPAK, MED_X, inject):
            stock(item, 2 if item in items else 0)
        for c in (host, friend):
            c.lab.ask("player.dispelallspells")
            c.lab.ask("player.ResetHealth")
            for limb in ("LeftMobilityCondition", "RightMobilityCondition"):
                c.lab.ask(f"player.RestoreActorValue {limb} 100")
        drawn(who)
        full = number_from(who, "player.GetActorValue Health")
        start = {c.role: [player_items(c).get(i, 0) for i in items] for c in (host, friend)}
        who.lab.ask("tgm")   # nothing hurts in god mode, but only this may
        who.lab.ask(f"player.DamageActorValue Health {round(full * 0.7)}")
        if MED_X in items:
            who.lab.ask("player.DamageActorValue LeftMobilityCondition 90")
        who.lab.ask("tgm")
        low, best, fought, used = number_from(who, "player.GetActorValue Health"), 0, 0, [0]
        drugged, end = MED_X not in items, time.time() + 30
        while time.time() < end and not (min(used) and best > low and drugged):
            fought += fights(who)
            used = [a - player_items(who).get(i, 0) for a, i in zip(start[who.role], items)]
            drugged = drugged or bool(number_from(who, "player.HasMagicEffect ChemIncDmgResistPsycho"))
            best = max(best, number_from(who, "player.GetActorValue Health"))
            time.sleep(1)
        others = [a - player_items(other).get(i, 0) for a, i in zip(start[other.role], items)]
        if not fought or low > full * 0.45:
            raise Failure(f"stealthsuit scenario: the {who.role} was in no fight, or not hurt ({low} of {full} health)")
        note(f"the {who.role}, hurt in a fight, is given {what}",
             {"used": used, "health": [round(full), round(low), round(best)], "med-x works": drugged},
             min(used) >= 1 and best > low and drugged)
        note(f"meanwhile the {other.role} lost", others, not any(others))

    for who, other in ((friend, host), (host, friend)):
        hurt(who, other, "the suit's stimpaks and Med-X", (STIMPAK, MED_X))
        hurt(who, other, "an auto-inject stimpak", (inject,))
        stock(inject, 0)
        stock(STIMPAK, 6)
        drawn(who)
        if problem := go_down(host, friend, who.role):
            raise Failure(f"stealthsuit scenario: {problem}")
        for _ in range(8):   # a stimpak helps nobody who is down
            host.lab.ask(f"on {enemy} startcombat {'player' if who is host else standin}")
            time.sleep(1)
        lost = 6 - player_items(who).get(STIMPAK, 0)
        revive(host, friend, who.role)
        note(f"stimpaks the {who.role}'s suit used up while they were down", lost, lost <= 1)
    # the pick-up that starts the scorpions keeps the suit quiet for 27 s, and only the host's quest ends that
    held = script_var(friend, quest, SUIT_QUIET, 1)
    start = time.time()
    while script_var(friend, quest, SUIT_QUIET) and time.time() - start < 50:
        sample(host, friend, args, watch, 2)
    quiet = round(time.time() - start)
    note("the friend's suit, told to be quiet, works again after (s)", quiet, held == 1 and 20 <= quiet <= 45)
    host.lab.ask(f"on {enemy} disable")
    if problems:
        raise Failure("stealthsuit scenario: " + "; ".join(problems))
    watch.compared.add("stealthsuit")


def scenario_owneffects(host, friend, args, watch):
    """A drug's screen effect (Cateye) is on the screen of the player who took it, and nobody else's."""
    found = args.extra["owneffects"] = {}
    bad = []
    for taker, other in ((friend, host), (host, friend)):
        if "couldn't" in taker.lab.ask(f"labtake {CATEYE}"):   # a script giving and using it would do so for both
            raise Failure(f"owneffects scenario: the {taker.role} couldn't take Cateye")
        wait_quiet(host, friend, 3)
        has = {c.role: any(v.get("of") == CATEYE_EFFECT for v in screen(c)[1]) for c in (host, friend)}
        found[f"taken by the {taker.role}"] = has
        print(f"  Cateye taken by the {taker.role}: on screen {has}", flush=True)
        if not has[taker.role] or has[other.role]:
            bad.append(taker.role)
        for c in (host, friend):
            c.lab.ask("player.dispelallspells")
            c.lab.ask(f"rimod {CATEYE_EFFECT}")
        wait_quiet(host, friend, 2)
    if bad:
        raise Failure(f"owneffects scenario: Cateye taken by {bad} isn't on their own screen only: {found}")
    watch.compared.add("owneffects")


ARTILLERY = "000FF806"       # the Boomers' shelling area nearest their gate (NellisArtilleryScript)
VOLARE = "000FF5DF"           # the quest Pearl gives, which ends the shelling for the player
PLAYER = "00000014"
SHELLED = 40                  # seconds watched: a round of 30 s, then a pause of 15 s


def artillery(copy):
    """The shelling area's own variables in this game: on or off, whom it aims at (refs), and the player's health."""
    reply = copy.lab.ask(f"labrefvars {ARTILLERY}")
    v = dict(re.findall(r"(\w+)=(\S+)", reply))
    if "iArtilleryFiring" not in v:
        return {"on": False, "aims": [], "health": float(v.get("health", "0"))}   # not loaded here
    aims = [v[n].split("/")[1] for n in ("CurrentActor1", "CurrentActor2", "CurrentActor3")]
    return {"on": v["iArtilleryFiring"].startswith("1"), "aims": [a for a in aims if a != "00000000"],
            "health": float(v["health"])}


def watch_artillery(host, friend, seconds, what, found):
    """Look at the area every second in both games. For each game: seconds it fired, whom it aimed at, how much
    health its player lost."""
    seen = {c.role: {"on": 0, "aims": set(), "lost": 0.0, "last": artillery(c)["health"]} for c in (host, friend)}
    end = time.time() + seconds
    while time.time() < end:
        for c in (host, friend):
            c.check_alive()
            now, was = artillery(c), seen[c.role]
            was["on"] += now["on"]
            was["aims"].update(now["aims"] if now["on"] else [])
            was["lost"] += max(0.0, was["last"] - now["health"])
            was["last"] = now["health"]
        time.sleep(1)
    out = {role: {"fired_s": v["on"], "aims": sorted(v["aims"]), "lost": round(v["lost"])} for role, v in seen.items()}
    print(f"  {what}: {out}", flush=True)
    found[what] = out
    return out


def artillery_start(host, friend):
    host.lab.ask("grouptravel off")
    for c in (host, friend):
        c.lab.ask("player.setav health 20000")
        c.lab.ask("player.restoreav health 20000")
        c.lab.ask(f"player.moveto {AWAY}")
    wait_quiet(host, friend, 6)
    stage = quest_stage(host, VOLARE)
    if stage > 0:   # -1: not begun
        raise Failure(f"artillery scenario: the start save is already at stage {stage} of the Boomers' quest")


def artillery_pictures(host, friend, args, label, shelled):
    """Both screens in the shelling area. While it is shelled, once the area fires in that game."""
    for c in (host, friend):
        end = time.time() + 25
        while shelled and not artillery(c)["on"] and time.time() < end:
            wait_quiet(host, friend, 1)
        for i in (1, 2):
            picture(c, args, f"artillery-{label}-{c.role}-{i}")


def artillery_settled(host, friend, found, what):
    """No game fires at anyone, and neither player is hurt, once the quest is on."""
    got = watch_artillery(host, friend, SHELLED, what, found)
    bad = {role: v for role, v in got.items() if v["fired_s"] or v["lost"]}
    if bad:
        raise Failure(f"artillery scenario: {what}, after it was settled, it still fires: {bad}")


def scenario_artillery(host, friend, args, watch):
    """The Boomers shell both players until the host settles it with Pearl, while the friend is in the shelling area.
    From then on it stops for both, also when the friend leaves and comes back, with and without the host."""
    found = args.extra["artillery"] = {}
    artillery_start(host, friend)
    friend.lab.ask(f"player.moveto {ARTILLERY}")
    got = watch_artillery(host, friend, 30, "friend alone, not settled", found)
    if not got["friend"]["fired_s"] or not got["friend"]["lost"]:
        raise Failure(f"artillery scenario: the friend isn't shelled before it is settled: {got}")
    host.lab.ask(f"player.moveto {ARTILLERY}")
    got = watch_artillery(host, friend, 30, "both, not settled", found)
    if any(not v["fired_s"] or not v["lost"] for v in got.values()):
        raise Failure(f"artillery scenario: not both are shelled before it is settled: {got}")
    artillery_pictures(host, friend, args, "1-shelled", True)
    host.lab.ask(f"player.moveto {AWAY}")
    wait_quiet(host, friend, 5)
    host.lab.ask(f"setstage {VOLARE} 20")
    wait_stage(host, friend, VOLARE, 20, 15, "started by the host")
    wait_quiet(host, friend, 8)   # shells already falling
    artillery_settled(host, friend, found, "friend was in it")
    friend.lab.ask(f"player.moveto {AWAY}")
    wait_quiet(host, friend, 5)
    for c in (host, friend):
        c.lab.ask(f"player.moveto {ARTILLERY}")
    wait_quiet(host, friend, 5)
    artillery_settled(host, friend, found, "both back")
    artillery_pictures(host, friend, args, "2-settled", False)
    watch.compared.add("artillery")


def scenario_artillerylate(host, friend, args, watch):
    """The host settles it before the friend was ever there; the friend comes later, with the host there too."""
    found = args.extra["artillery"] = {}
    artillery_start(host, friend)
    host.lab.ask(f"setstage {VOLARE} 20")
    wait_stage(host, friend, VOLARE, 20, 15, "started by the host")
    for c in (host, friend):
        c.lab.ask(f"player.moveto {ARTILLERY}")
    wait_quiet(host, friend, 5)
    artillery_settled(host, friend, found, "friend came later")
    watch.compared.add("artillery")


def item_count_in(copy, ref):
    m = re.search(rf"item {ITEM} x(\d+)", copy.lab.ask(f"labstate box {ref}"))
    return int(m.group(1)) if m else 0


def item_counts(copy, box=None, body=None):
    """The test item in this game: in our player's inventory, lying near us, in the container and the body."""
    r = parse_items(copy.lab.ask(f"labstate items {ITEM}"))
    world = {k.split(" ", 1)[1]: v for k, v in r.items() if k.startswith("world ")}
    out = {"inv": int(r.get(f"inv {ITEM}", {}).get("count", 0)), "world": sum(int(v["count"]) for v in world.values()),
           "refs": world}
    if box:
        out["box"] = item_count_in(copy, box)
    if body:
        out["body"] = item_count_in(copy, body)
    return out


def at_once(*calls):
    """Runs (copy, line) pairs together, so that neither game hears of the other's first."""
    replies = [None] * len(calls)

    def one(i, copy, line):
        replies[i] = copy.lab.ask(line)
    threads = [threading.Thread(target=one, args=(i, c, l)) for i, (c, l) in enumerate(calls)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    return replies


class ItemBook:
    """Every test item is in one player's inventory, or lies in the host's world, container or body: the total never
    changes, and the friend's game shows the same world, container and body counts as the host's."""

    def __init__(self, host, friend, total):
        self.host, self.friend, self.total = host, friend, total
        self.places = {"host": {}, "friend": {}}
        self.failed = []
        self.steps = []

    def where(self, name, host_ref, friend_ref):
        self.places["host"][name] = host_ref
        self.places["friend"][name] = friend_ref

    def counts(self):
        return item_counts(self.host, **self.places["host"]), item_counts(self.friend, **self.places["friend"])

    def problems(self, h, f):
        out = []
        held = h["inv"] + f["inv"] + h["world"] + h.get("box", 0) + h.get("body", 0)
        if held != self.total:
            out.append(f"{held} in all, should be {self.total}")
        for k in ("world", "box", "body"):
            # a living NPC's items show in the friend's game only while its screen is open there (scenario companion)
            if k in f and h.get(k) != f.get(k):
                out.append(f"{k}: host {h.get(k)}, friend {f.get(k)}")
        hosts = [v.get("host") for v in f["refs"].values()]
        twice = {x for x in hosts if x and x != "00000000" and hosts.count(x) > 1}
        if twice:
            out.append(f"the friend shows the host's {sorted(twice)} more than once")
        return out

    def step(self, what, *calls, seconds=ITEMS_WAIT):
        replies = at_once(*calls) if len(calls) > 1 else calls[0][0].lab.ask(calls[0][1])
        print(f"items: {what}: {replies}", flush=True)
        end, agreed_at, last = time.time() + seconds, None, []
        while True:
            self.host.check_alive()
            self.friend.check_alive()
            h, f = self.counts()
            last = self.problems(h, f)
            if not last:
                agreed_at = agreed_at or time.time()
                if time.time() - agreed_at >= ITEMS_SETTLE:
                    break
            else:
                agreed_at = None
            if time.time() > end:
                break
            time.sleep(0.5)
        row = {"step": what, "host": {k: v for k, v in h.items() if k != "refs"},
               "friend": {k: v for k, v in f.items() if k != "refs"}}
        if last:
            row["problems"] = last
            self.failed.append(f"{what}: " + "; ".join(last))
            print(f"items: FAILED after {what}: {'; '.join(last)}", flush=True)
            # carry on from what the games hold now, so that each later step is judged on its own
            self.total = h["inv"] + f["inv"] + h["world"] + h.get("box", 0) + h.get("body", 0)
        self.steps.append(row)
        return h, f


def scenario_items(host, friend, args, watch):
    """Items move between the players, the world, a container and a body; the host's game decides each move and the
    friend's shows it. Each player drops, picks up, puts in and takes out, alone and both at once on the same item.
    After each step the counts must match in both games, with nothing doubled or lost."""
    for c in (host, friend):
        c.lab.ask("tgm")
        print(f"{c.role} gets {ITEMS_EACH}:", c.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}"), flush=True)
    time.sleep(3)
    h, f = item_counts(host), item_counts(friend)
    book = ItemBook(host, friend, h["inv"] + f["inv"] + h["world"])
    args.extra["item_steps"] = book.steps
    book.step("start", (host, "note items start"))

    # the world: drops and pick-ups, one item at a time
    for who in (host, host, friend, friend):
        book.step(f"{who.role} drops 1", (who, f"player.drop {ITEM} 1"))
    h, f = book.counts()
    if h["refs"]:
        book.step("host picks one up", (host, f"activate {list(h['refs'])[-1]}"))
    h, f = book.counts()
    if f["refs"]:
        book.step("friend picks one up", (friend, f"activate {next(iter(f['refs']))}"))
    h, f = book.counts()
    both = [(k, v["host"]) for k, v in f["refs"].items() if v.get("host") in h["refs"]]
    if both:
        ours, theirs = both[0]
        book.step("both pick up the same one at once", (host, f"activate {theirs}"), (friend, f"activate {ours}"))
    else:
        book.failed.append("no item lying in both games to pick up at once")
    book.step("host drops 1, friend drops 1 at once", (host, f"player.drop {ITEM} 1"),
              (friend, f"player.drop {ITEM} 1"))
    friend.lab.ask(f"player.drop {ITEM} 1")   # one game's lab channel takes one line at a time
    book.step("friend drops 1 twice in a row", (friend, f"player.drop {ITEM} 1"))
    for who in (host, friend, host, friend):
        refs = book.counts()[0 if who is host else 1]["refs"]
        if refs:
            book.step(f"{who.role} picks one up", (who, f"activate {next(iter(refs))}"))

    # a container both games have (placed in the game's data, not made while playing)
    boxes = [(k.split(" ", 1)[1], float(v["dist"])) for k, v in parse_items(host.lab.ask("labstate boxes")).items()
             if k.startswith("box ") and v.get("locked") == "0" and not k.split(" ", 1)[1].startswith("FF")]
    if not boxes:
        book.failed.append("no unlocked container near the start")
    else:
        box = boxes[0][0]
        print(f"items: container {box}, {boxes[0][1]:.0f} away", flush=True)
        book.where("box", box, box)
        book.step("both look in the container", (host, "note box"))
        for who, n in ((host, 2), (friend, 2), (host, -1), (friend, -1)):
            who.lab.ask(f"activate {box}")
            time.sleep(1)
            book.step(f"{who.role} {'puts' if n > 0 else 'takes'} {abs(n)} {'in' if n > 0 else 'out'}",
                      (who, f"boxmove {box} {ITEM} {n}"))
            who.lab.ask("closemenu")
        have = item_count_in(host, box)
        for who in (host, friend):
            who.lab.ask(f"activate {box}")
        time.sleep(1)
        book.step(f"both take all {have} at once", (host, f"boxmove {box} {ITEM} -{have}"),
                  (friend, f"boxmove {box} {ITEM} -{have}"))
        book.step("both put 1 in at once", (host, f"boxmove {box} {ITEM} 1"), (friend, f"boxmove {box} {ITEM} 1"))
        for who in (host, friend):
            who.lab.ask("closemenu")
        book.step("friend takes 1 with the screen closed", (friend, f"boxmove {box} {ITEM} -1"))

        # trades: goods and caps move together, so the host's game takes both or neither
        def caps():
            def held(c):
                return int(parse_items(c.lab.ask(f"labstate items {CAPS}")).get(f"inv {CAPS}", {}).get("count", 0))
            m = re.search(rf"item {CAPS} x(\d+)", host.lab.ask(f"labstate box {box}"))
            n = re.search(rf"item {CAPS} x(\d+)", friend.lab.ask(f"labstate box {box}"))
            return held(host) + held(friend) + (int(m.group(1)) if m else 0), (m and m.group(1)), (n and n.group(1))

        print("friend gets 200 caps:", friend.lab.ask(f"player.additem {CAPS} 200"), flush=True)
        time.sleep(1)
        for who in (host, friend):
            who.lab.ask(f"activate {box}")
        time.sleep(1)
        book.step("host stocks the container with 2", (host, f"boxmove {box} {ITEM} 2"))
        start = caps()
        for what, calls in (("friend buys 1 for 50 caps", [(friend, f"trade {box} {ITEM} 1 50")]),
                            ("friend buys 1 for 50 caps while the host takes all", [
                                (host, f"boxmove {box} {ITEM} -{max(item_count_in(host, box), 1)}"),
                                (friend, f"trade {box} {ITEM} 1 50")])):
            book.step(what, *calls)
            end = time.time() + ITEMS_WAIT
            while True:
                now = caps()
                problems = ([f"{now[0]} caps in all, should be {start[0]}"] if now[0] != start[0] else []) +                     ([f"caps in the container: host {now[1]}, friend {now[2]}"] if now[1] != now[2] else [])
                if not problems or time.time() > end:
                    break
                time.sleep(1)
            if problems:
                book.failed.append(f"{what}: " + "; ".join(problems))
                print(f"items: FAILED caps after {what}: {'; '.join(problems)}", flush=True)
                start = now
        for who in (host, friend):
            who.lab.ask("closemenu")

    # a body: an NPC the host spawns and kills, so that the friend has a copy
    before = set(parse_items(host.lab.ask("labstate npcs")))
    print("items: host spawns an NPC:", host.lab.ask("player.placeatme 001689C1 1"), flush=True)
    time.sleep(3)
    spawned = [k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs")) if k not in before
               and k.startswith("npc FF")]
    if not spawned:
        book.failed.append("the host's spawned NPC wasn't seen")
    else:
        key = spawned[0]
        print("items: host kills it:", host.lab.ask(f"on {key} kill"), flush=True)
        end, local = time.time() + 20, None
        while time.time() < end and not local:
            v = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}")
            if v and v.get("dead") != "0" and v.get("local"):
                local = v["local"]
            else:
                time.sleep(1)
        if not local:
            book.failed.append(f"the host's body {key} never showed dead in the friend's game")
        else:
            book.where("body", key, local)
            book.step("body: both look", (host, "note body"))
            for who, n in ((host, 2), (friend, 2), (host, -1), (friend, -1)):
                ref = key if who is host else local
                who.lab.ask(f"activate {ref}")
                time.sleep(1)
                book.step(f"body: {who.role} {'puts' if n > 0 else 'takes'} {abs(n)}",
                          (who, f"boxmove {ref} {ITEM} {n}"))
                who.lab.ask("closemenu")
            have = item_count_in(host, key)
            host.lab.ask(f"activate {key}")
            friend.lab.ask(f"activate {local}")
            time.sleep(1)
            book.step(f"body: both take all {have} at once", (host, f"boxmove {key} {ITEM} -{have}"),
                      (friend, f"boxmove {local} {ITEM} -{have}"))
            for who in (host, friend):
                who.lab.ask("closemenu")

    watch.compared.add("items")
    if book.failed:
        raise Failure(f"{len(book.failed)} item steps failed: " + " | ".join(book.failed))


MARK_SAVED_WAIT = 60.0   # seconds from a press to the mark in both games' folders (20 s of it is kept after the press)
MARK_APART_MS = 250   # the two games' times for one press, on the shared clock
MARK_PRIVATE = re.compile(r"Tester[AB]|\\Users\\(?!\(user\))|\b\d{1,3}(?:\.\d{1,3}){3}\b|7656119\d{10}")


def read_marks(folder):
    """The whole marks in a NVCoop-marks folder: {id: (folder, mark.json)}. One without mark.json isn't finished."""
    marks = {}
    for f in sorted(Path(folder).glob("*-mark-*/mark.json")):
        m = json.loads(f.read_text(encoding="utf-8"))
        marks[m["id"]] = (f.parent, m)
    return marks


def host_time(mark, ms):
    """A time in one PC's bundle, on the host's clock."""
    return ms + (mark["clock"]["add_for_host_ms"] if mark["clock"]["known"] else 0)


def mark_problems(host_mark, friend_mark):
    """What is wrong with one mark's two bundles, each (folder, mark.json)."""
    problems = []
    (hf, h), (ff, f) = host_mark, friend_mark
    for key in ("number", "by"):
        if h[key] != f[key]:
            problems.append(f"{key}: the host's has {h[key]}, the friend's {f[key]}")
    if h["this_pc_only"] or f["this_pc_only"]:
        problems.append("one says it is on one PC only")
    if not f["clock"]["known"]:
        problems.append("the friend's game never measured the clocks")
    apart = host_time(f, f["at_ms"]) - host_time(h, h["at_ms"])
    if abs(apart) > MARK_APART_MS:
        problems.append(f"the press is {apart} ms apart")
    for role, folder in (("host", hf), ("friend", ff)):
        log = folder / "log.txt"
        text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
        if not text.strip():
            problems.append(f"the {role}'s has no log lines")
        rows = folder / "rows.jsonl"
        details = rows.read_text(encoding="utf-8", errors="replace") if rows.is_file() else ""
        if details.count("\n") < 5:
            problems.append(f"the {role}'s has hardly any rows of detail")
        text += details
        found = sorted(set(MARK_PRIVATE.findall(text)))
        if found:
            problems.append(f"the {role}'s has private text: {found}")
    return problems


def wait_mark(host, friend, seen, what):
    """The next mark both games have saved: (host's, friend's), each (folder, mark.json)."""
    end = time.time() + MARK_SAVED_WAIT
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h, f = read_marks(host.marks), read_marks(friend.marks)
        new = (set(h) & set(f)) - seen
        if new:
            seen.update(new)
            mark = new.pop()
            return h[mark], f[mark]
        time.sleep(0.5)
    raise Failure(f"mark scenario: {what}: not in both games' folders after {MARK_SAVED_WAIT:.0f} s "
                  f"(host {sorted(set(h) - seen)}, friend {sorted(set(f) - seen)})")


def scenario_markcrash(host, friend, args, watch):
    """The friend presses the mark key and their game crashes 3 s later. The host's mark must be whole; the friend's is
    made when their game starts again, with the same ID and number, saying it ended in a crash. Then a crash with no
    mark running must leave one of its own."""
    sample(host, friend, args, watch, 15)
    found = {}
    for step in ("mark", "crash"):
        before = {p.name for p in friend.marks.glob("*")} if friend.marks.is_dir() else set()
        if step == "mark":
            print("the friend presses:", friend.lab.ask("labmark 0"), flush=True)
            time.sleep(3)
        try:
            friend.lab.ask("crashtest")
        except Failure:
            pass   # the game died while answering
        end = time.time() + DUMP_WAIT
        while time.time() < end and not re.search(DUMP_DONE, friend.log_text()):
            time.sleep(0.5)
        friend.leave()
        crashed_log = friend.log_text()
        friend.pid = None
        friend.start(keep_logs=True)
        friend.lab.connect(120)
        friend.safe_to_load()
        friend.wait_status(r"world not loaded", 180, "the main menu")
        new = [p for p in sorted(friend.marks.glob("*")) if p.name not in before and (p / "mark.json").is_file()]
        if len(new) != 1:
            raise Failure(f"markcrash scenario: {len(new)} new marks after the {step} crash, not 1")
        m = json.loads((new[0] / "mark.json").read_text(encoding="utf-8"))
        log = (new[0] / "log.txt").read_text(encoding="utf-8", errors="replace")
        rows = (new[0] / "rows.jsonl").read_text(encoding="utf-8", errors="replace").splitlines()
        found[step] = {"folder": new[0].name, "ended": m["ended"], "number": m["number"], "rows": len(rows)}
        print(json.dumps(found[step]), flush=True)
        if m["ended"] != "crash" or "ERROR CRASH:" not in log or "ERROR CRASH:" not in crashed_log:
            raise Failure(f"markcrash scenario: the friend's {step} doesn't show the crash: {found[step]}")
        if len(rows) < 20:
            raise Failure(f"markcrash scenario: only {len(rows)} rows of detail before the {step} crash")
        if step == "mark":
            end = time.time() + MARK_SAVED_WAIT
            while m["id"] not in read_marks(host.marks) and time.time() < end:
                host.check_alive()
                time.sleep(0.5)
            pair = read_marks(host.marks).get(m["id"])
            if not pair:
                raise Failure("markcrash scenario: the host never saved the mark")
            problems = mark_problems(pair, (new[0], m))
            if problems:
                raise Failure(f"markcrash scenario: {problems}")
            friend.lab.ask(f'load "{SAVE_NAME}"')
            friend.wait_status(r"world loaded.*co-op joined", 300, "joining the host again")
            time.sleep(15)
    args.extra["marks"] = found


def menus_of(copy):
    return copy.lab.ask("labmarks").partition(" menus=")[2]


def wait_menus(copy, want, what):
    """Waits until a menu is up (want: text in its name, "" for any) or, with want None, none is."""
    end = time.time() + 15
    while time.time() < end:
        copy.check_alive()
        now = menus_of(copy)
        if (not now) if want is None else (now and want.lower() in now.lower()):
            return now
        time.sleep(0.5)
    raise Failure(f"mark scenario: {what} in the {copy.role}'s game (menus: {now or 'none'})")


RECORDER = "NVCoopVideo.exe"
RECORDER_GONE = 20.0   # seconds after the game is gone until its recorder must be too


def video_state(copy, what="state"):
    reply = copy.lab.ask(f"labvideo {what}")
    return {k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)", reply)}


def wait_video(copy, want, what, seconds=30):
    end, s = time.time() + seconds, {}
    while time.time() < end:
        copy.check_alive()
        s = video_state(copy)
        if want(s):
            return s
        time.sleep(0.5)
    raise Failure(f"video scenario: {what} in the {copy.role}'s game ({s})")


def video_problems(folder, m, since_ms, only_after=0):
    """What is wrong with a mark's video: it must run from since_ms (when recording began) to the mark's end, no holes.
    only_after: leave out the pieces that ended before it."""
    pieces = sorted((int(a), int(b), f) for f in folder.glob("video/*.mp4") for a, b in [f.stem.split("-")]
                    if int(a) + int(b) > only_after)
    if not pieces:
        return ["no video"]
    out = [f"{f.name} has only {f.stat().st_size} bytes" for _, _, f in pieces if f.stat().st_size < 20000]
    if pieces[0][0] > max(m["from_ms"], since_ms) + 2000:
        out.append(f"begins {(pieces[0][0] - max(m['from_ms'], since_ms)) / 1000:.1f} s late")
    if not m["ended"] and pieces[-1][0] + pieces[-1][1] < m["to_ms"]:
        out.append(f"ends {(m['to_ms'] - pieces[-1][0] - pieces[-1][1]) / 1000:.1f} s early")
    out += [f"a hole of {b[0] - a[0] - a[1]} ms after {a[2].name}" for a, b in zip(pieces, pieces[1:]) if b[0] - a[0] - a[1] > 300]
    return out


def game_gone(pid, what):
    """On a busy PC the process of a closed game stays for a good while (9 to 15 s and more, also when nothing records it),
    and its recorder can't know before it is gone."""
    t0 = time.time()
    while alive(pid):
        if time.time() > t0 + 90:
            raise Failure(f"video scenario: {what}, and its process is still there after 90 s")
        time.sleep(0.1)
    print(f"{what}: its process was gone after {time.time() - t0:.1f} s", flush=True)


def recorder_gone(pid, what):
    end = time.time() + RECORDER_GONE
    t0 = time.time()
    while time.time() < end:
        if not alive(pid):
            print(f"{what}: its recorder was gone after {time.time() - t0:.1f} s", flush=True)
            return
        time.sleep(0.25)
    raise Failure(f"video scenario: {what}, and its recorder still runs after {RECORDER_GONE:.0f} s")


def recorders_in(folder):
    """Recorders whose program is inside this folder."""
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {RECORDER}", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    pids = [int(m) for m in re.findall(r'^"[^"]+","(\d+)"', out, re.M)]
    return [p for p in pids if (image := process_image(p)) and folder.resolve() in Path(image).resolve().parents]


def scenario_video(host, friend, args, watch):
    """Both games record their window; a mark must hold the video of its time on both PCs. Never two recorders for one
    game; one that finds too little room says so and closes; and the recorder goes with its game: after a crash (whose
    video the next start keeps), after the game is quit the normal way and after it is ended from outside."""
    sample(host, friend, args, watch, 10)
    for c in (host, friend):
        if video_state(c)["running"]:
            raise Failure(f"video scenario: the {c.role}'s game records without being asked to")
    began = {}
    for c in (host, friend):
        video_state(c, "on")
        wait_video(c, lambda s: s["state"] == 1 and s["frames"] > 0, "recording never began")
        began[c.role] = int(time.time() * 1000)
        print(f"the {c.role}'s sign shown:", c.lab.ask('eval GetUIFloat "HUDMainMenu/NVCoopRec/visible"'), flush=True)
    first = {c.role: (time.time(), video_state(c)["frames"]) for c in (host, friend)}
    time.sleep(35)
    rate = {c.role: round((video_state(c)["frames"] - first[c.role][1]) / (time.time() - first[c.role][0]), 1)
            for c in (host, friend)}
    problems, seen = [f"the {role}'s has only {r} pictures a second" for role, r in rate.items() if r < 15], set()
    print("the friend presses:", friend.lab.ask("labmark 0"), flush=True)
    pair = wait_mark(host, friend, seen, "with video")
    time.sleep(23)   # the last piece is finished after the mark
    for role, (folder, m) in zip(("host", "friend"), pair):
        problems += [f"the {role}'s: {p}" for p in video_problems(folder, m, began[role])]
    args.extra["video"] = {c.role: {**video_state(c), "pictures a second": rate[c.role]} for c in (host, friend)}
    print(json.dumps(args.extra["video"]), problems, flush=True)
    exe = friend.folder / "Data" / "NVSE" / "Plugins" / RECORDER
    second = subprocess.run([str(exe), str(friend.pid), "0", str(friend.folder / "NVCoop-video")], timeout=20)
    if second.returncode != 3:
        problems.append(f"a second recorder for the friend's game ended with {second.returncode}, not 3")

    video_state(friend, "off")
    wait_video(friend, lambda s: not s["running"], "recording didn't end when turned off")
    video_state(friend, "leastfree 10000000")
    video_state(friend, "on")
    wait_video(friend, lambda s: not s["running"] and s["why"] == 4, "it didn't stop for want of room")
    end = time.time() + 5   # the log's last lines may still be on their way to the file
    while time.time() < end and "less than 10 GB is free" not in friend.log_text():
        time.sleep(0.25)
    if "less than 10 GB is free" not in friend.log_text():
        problems.append("nothing said there is too little room")
    if (said := len(re.findall(r"Video: .*less than 10 GB is free", friend.log_text()))) > 1:
        problems.append(f"it said {said} times there is too little room")
    video_state(friend, "off")
    time.sleep(1.5)
    video_state(friend, "leastfree 1")
    video_state(friend, "on")
    wait_video(friend, lambda s: s["state"] == 1 and s["frames"] > 0, "recording didn't begin again")
    again = int(time.time() * 1000)
    s = wait_video(friend, lambda s: s["state"] == 1 and s["pieces"] >= 2, "recording didn't begin again", 60)
    before = {p.name for p in friend.marks.glob("*")}
    try:
        friend.lab.ask("crashtest")
    except Failure:
        pass   # the game died while answering
    recorder_gone(s["process"], "the friend's game crashed")
    end = time.time() + DUMP_WAIT
    while time.time() < end and not re.search(DUMP_DONE, friend.log_text()):
        time.sleep(0.5)
    friend.leave()
    friend.pid = None
    friend.start(keep_logs=True)
    friend.lab.connect(120)
    friend.safe_to_load()
    friend.wait_status(r"world not loaded", 180, "the main menu")
    new = [p for p in friend.marks.glob("*") if p.name not in before and (p / "mark.json").is_file()]
    if len(new) != 1:
        raise Failure(f"video scenario: {len(new)} new marks after the crash, not 1")
    m = json.loads((new[0] / "mark.json").read_text(encoding="utf-8"))
    problems += [f"the crash's: {p}" for p in video_problems(new[0], m, again, again)]
    if list((friend.folder / "NVCoop-video").glob("*.mp4")):
        problems.append("the crashed game's pieces are still there after its mark has them")

    friend.lab.ask(f'load "{SAVE_NAME}"')
    friend.wait_status(r"world loaded.*co-op joined", 300, "joining again")
    if not video_state(friend)["running"]:
        video_state(friend, "on")
    s = wait_video(friend, lambda s: s["state"] == 1 and s["pieces"] >= 2, "it didn't record after the crash", 60)
    crashes = friend.log_text().count("ERROR CRASH:")
    try:
        friend.lab.ask("qqq")
    except Failure:
        pass   # the game quit while answering
    game_gone(friend.pid, "the friend quit the game the normal way")
    recorder_gone(s["process"], "the friend quit the game the normal way")
    if friend.log_text().count("ERROR CRASH:") > crashes:
        problems.append("the friend's game crashed as it quit")
    friend.pid = None

    s = video_state(host)
    if not s["running"]:
        problems.append("the host's recorder stopped on the way")
    terminate(host.pid)
    game_gone(host.pid, "the host's game was ended from outside")
    recorder_gone(s["process"], "the host's game was ended from outside")
    host.pid = None
    if left := recorders_in(host.folder) + recorders_in(friend.folder):
        problems.append(f"recorders still running at the end: {left}")
    if problems:
        raise Failure(f"video scenario: {problems}")
    watch.compared.add("video")


def scenario_mark(host, friend, args, watch):
    """The mark key, pressed from each side in play, with the Pip-Boy open, while talking, and by
    the friend as its game loads another place. Each time both games' folders must get the same mark, complete, at
    the same time on the shared clock and with nothing private in it. The frames that took long around a mark are
    reported."""
    sample(host, friend, args, watch, 10)
    for c in (host, friend):
        c.lab.ask("tgm")
    seen, marks = set(), []

    def mark(who, where, note=None):
        print(f"{where}, the {who.role} presses:", who.lab.ask("labmark 0"), flush=True)
        time.sleep(1.5)
        if note:
            print("a note:", who.lab.ask(f"labnote {note}"), flush=True)
        h, f = wait_mark(host, friend, seen, f"{where}, pressed by the {who.role}")
        problems = mark_problems(h, f)
        if note:
            for role, (folder, _) in (("host", h), ("friend", f)):
                notes = folder / "notes.txt"
                if not notes.is_file() or note not in notes.read_text(encoding="utf-8"):
                    problems.append(f"the {role}'s has no note")
        marks.append({"where": where, "by": who.role, "number": h[1]["number"], "problems": problems})
        print(json.dumps(marks[-1]), flush=True)

    mark(host, "in play", "the door is open here only")
    mark(friend, "in play", "and shut here")
    for who in (host, friend):
        who.lab.ask("TapKey 15")   # Tab: the Pip-Boy
        wait_menus(who, "", "the Pip-Boy didn't open")
        mark(who, "in the Pip-Boy")
        who.lab.ask("TapKey 15")
        wait_menus(who, None, "the Pip-Boy didn't close")
    for c in (host, friend):
        c.lab.ask("grouptravel off")
    both_near(host, friend, LINDSAY)
    for who in (host, friend):
        converse(who, host, friend, LINDSAY, [])
        mark(who, "talking")
        end_talk(who, host, friend)
    print("the friend goes indoors, pressing on the way:", friend.lab.ask("labmark 300"),
          friend.lab.ask("coc GSDocMitchellHouse"), flush=True)
    h, f = wait_mark(host, friend, seen, "loading, pressed by the friend")
    marks.append({"where": "loading", "by": "friend", "number": h[1]["number"], "problems": mark_problems(h, f)})
    args.extra["marks"] = marks
    args.extra["hitches"] = {c.role: re.findall(r"^\S+ INFO +Hitch: .*", c.log_text(), re.M)[-20:] for c in (host, friend)}
    bad = [m for m in marks if m["problems"]]
    if bad:
        raise Failure(f"mark scenario: {len(bad)} of {len(marks)} marks are wrong: {json.dumps(bad)}")


def wait_desync(friend, since, pattern, seconds, what):
    """The friend's log line about it, after `since`; how long it took."""
    t0 = time.time()
    while time.time() - t0 < seconds:
        friend.check_alive()
        if m := re.search(pattern, friend.log_text()[since:], re.M):
            print(f"  {what}, after {time.time() - t0:.0f} s: {m.group(0)[:300]}", flush=True)
            return round(time.time() - t0)
        time.sleep(1)
    raise Failure(f"outofstep scenario: {what}: not in the friend's log within {seconds} s")


def scenario_outofstep(host, friend, args, watch):
    """The regular check sees a quest's stage and a script variable that stay behind in the friend's game, and only
    those: the friend's copy is told to ignore the host's word on one quest, the host's moves on, then the friend's
    may follow again. The same for a weather and a screen effect forced in the friend's game. In step, nothing may be
    reported."""
    sample(host, friend, args, watch, 70)   # past the longest wait before a report
    before = re.findall(r"^.*Desync: .*", friend.log_text(), re.M)
    args.extra["reported_in_step"] = before
    found = [v for k, v in parse_items(friend.lab.ask("labstate questscripts")).items() if k.startswith("qs ")]
    if not found:
        raise Failure("outofstep scenario: no object script near the friend names a quest the host runs")
    quest, nxt = found[0]["quest"], int(found[0]["next"])
    took = args.extra["took"] = {}
    was = script_var(friend, JASON_QUEST, JASON_VAR)
    since = len(friend.log_text())
    friend.lab.ask(f"labkeepours {JASON_QUEST}")
    script_var(host, JASON_QUEST, JASON_VAR, was + 1)
    took["variable"] = wait_desync(friend, since, rf"Desync: script variable of {JASON_QUEST}.*", 45, "the variable")
    since = len(friend.log_text())
    friend.lab.ask(f"labkeepours {quest}")
    script_var(host, JASON_QUEST, JASON_VAR, was + 2)
    took["variable over"] = wait_desync(friend, since, rf"Desync over: script variable of {JASON_QUEST}.*", 45,
                                        "the variable followed")
    since = len(friend.log_text())
    print(f"host's console sets {quest} stage {nxt}:", host.lab.ask(f"setstage {quest} {nxt}"), flush=True)
    took["quest"] = wait_desync(friend, since, rf"Desync: quest {quest}.*", 100, "the quest")
    since = len(friend.log_text())
    friend.lab.ask("labkeepours 0")
    took["quest over"] = wait_desync(friend, since, rf"Desync over: quest {quest}.*", 120, "the quest followed")
    since = len(friend.log_text())
    print("the friend's game gets a weather and an effect:", friend.lab.ask(f"fw {STORM} 1"),
          friend.lab.ask(f"labtake {CATEYE}"), flush=True)
    time.sleep(5)
    sky, effects = screen(friend)
    if sky.get("override") != STORM or not any(v.get("of") == CATEYE_EFFECT for v in effects):
        raise Failure(f"outofstep scenario: the weather or the effect didn't take: {sky}, {effects}")
    # one dose is on the screen for 116 s, the check waits 120: a drug alone is never reported, so a second dose
    sample(host, friend, args, watch, 60)
    if "couldn't" in friend.lab.ask(f"labtake {CATEYE}"):
        raise Failure("outofstep scenario: the friend couldn't take a second Cateye")
    took["weather"] = 65 + wait_desync(friend, since, rf"Desync: weather {STORM}.*", 90, "the weather")
    took["effect"] = wait_desync(friend, since, rf"Desync: screen effect {CATEYE_EFFECT}.*", 30, "the effect")
    since = len(friend.log_text())
    friend.lab.ask("ReleaseWeatherOverride")
    friend.lab.ask("player.dispelallspells")
    friend.lab.ask(f"rimod {CATEYE_EFFECT}")
    took["weather over"] = wait_desync(friend, since, rf"Desync over: weather {STORM}.*", 40, "the weather is let go")
    took["effect over"] = wait_desync(friend, since, rf"Desync over: screen effect {CATEYE_EFFECT}.*", 40, "the effect ends")
    if before:
        raise Failure(f"outofstep scenario: {len(before)} reports while nothing was made to differ: {before[:5]}")


def desync_lines(texts):
    """What the regular check reported in these logs, each once: a rejoin's log can be there twice."""
    return list(dict.fromkeys(m for t in texts for m in re.findall(r"^\S+ (?:INFO|WARN) +Desync\b.*", t, re.M)))


def scenario_instep(host, friend, args, watch):
    """Ordinary play by two games that agree: the soak (travel together, the host in and out of buildings, a save and
    load, the friend joining again, the host far away), then a drug each and other hours of the day, long enough for
    the slowest report. The regular check may not report anything."""
    args.seconds = max(args.seconds, INSTEP_SECONDS)
    scenario_soak(host, friend, args, watch)
    for c in (friend, host):
        if "couldn't" in c.lab.ask(f"labtake {CATEYE}"):
            raise Failure(f"instep scenario: the {c.role} couldn't take Cateye")
        sample(host, friend, args, watch, 15)
    for hour in (22, 6):
        host.lab.ask(f"set gamehour to {hour}")
        sample(host, friend, args, watch, 20)
    sample(host, friend, args, watch, 100)   # with the hours above past the longest wait before a report, 120 s
    logs = [args.out_dir / "b-NVCoop-before-rejoin.log"]
    texts = [log.read_text(encoding="utf-8", errors="replace") for log in logs if log.is_file()]
    said = desync_lines(texts + [host.log_text(), friend.log_text()])
    if said:
        raise Failure(f"instep scenario: {len(said)} reports in ordinary play: {said[:8]}")
    watch.compared.add("instep")


INSTEP_SECONDS = 240   # three rounds of the soak or more: one of each kind


DOWNED_ANIM = "dlcpittlayingonfloorinpain.kf"
STANDING_HEAD = 75.0   # units from a character's feet to its head: about 110 standing; well below this lying down
UP_AGAIN_WAIT = 12.0   # seconds a revived or reloaded player gets to stand on both screens
PISTOL, PISTOL_AMMO = "000E3778", "0008ED03"


def lying(row):
    """What in a player's row (labstate self or standins) says that they are down or look down; "" when standing."""
    if not row:
        return "not there"
    said = []
    if row.get("downed") != "0":
        said.append("counted as down")
    if DOWNED_ANIM in row.get("playing", ""):
        said.append("plays the downed animation")
    head = float(row.get("head", -1))
    if 0 <= head < STANDING_HEAD:
        said.append(f"head {head:.0f} above the feet")
    return ", ".join(said)


def players_seen(host, friend):
    """Both players on both screens: {(whose, on whose screen): row}."""
    seen = {}
    for copy, other in ((host, friend), (friend, host)):
        copy.check_alive()
        seen[copy.role, copy.role] = parse_items(copy.lab.ask("labstate self")).get("self 0")
        standins = parse_items(copy.lab.ask("labstate standins"))
        seen[other.role, copy.role] = next(iter(standins.values()), None)
    return seen


def wait_players(host, friend, wrong, seconds, hold=0.0):
    """Waits until wrong(seen) is "" and stays so for hold seconds; the last thing wrong when it never does."""
    end, since, last = time.time() + seconds, None, ""
    while True:
        now, last = time.time(), wrong(players_seen(host, friend))
        since = (since or now) if not last else None
        if since and now - since >= hold:
            return ""
        if now > end and not since:
            return last
        time.sleep(0.25)


def not_standing(locked):
    """A check for wait_players: everyone stands on both screens, and has the controls they started with."""
    def wrong(seen):
        out = [f"the {who} on the {screen}'s screen: {lying(row)}" for (who, screen), row in seen.items() if lying(row)]
        out += [f"the {role}'s controls are {seen[role, role]['locked']}, were {was}" for role, was in locked.items()
                if seen[role, role] and seen[role, role]["locked"] != was]
        return "; ".join(out)
    return wrong


def scenario_downed(host, friend, args, watch):
    """Who is down, and who looks down, on both screens: after a revive, a weapon reload right after it, a save the
    host loads while someone is down, a save made while down, a game over, and a friend joining again. Every case runs;
    the run fails at the end with each that left someone lying."""
    copies = {"host": host, "friend": friend}
    ids = {"host": "0", "friend": friend_player_id(friend)}
    failed = []

    def arm():
        for c in (host, friend):
            for line in (f"player.additem {PISTOL} 1", f"player.additem {PISTOL_AMMO} 60", f"player.equipitem {PISTOL}"):
                c.lab.ask(line)
            c.lab.ask("coop draw 1")

    arm()
    sample(host, friend, args, watch, 5)
    start = players_seen(host, friend)
    print("downed: at the start:", start, flush=True)
    locked = {role: start[role, role]["locked"] for role in copies}
    standing = not_standing(locked)
    if problem := standing(start):
        raise Failure(f"downed scenario: not standing at the start: {problem}")

    def down(*roles):
        for role in roles:
            copies[role].lab.ask("player.damageav health 9999")
        screens = [(who, screen) for who in roles for screen in copies]
        problem = wait_players(host, friend, lambda seen: ", ".join(f"the {w} on the {s}'s screen" for w, s in screens
                               if not seen[w, s] or seen[w, s].get("downed") != "1"
                               or DOWNED_ANIM not in seen[w, s].get("playing", "")), 15, 1)
        if problem:
            raise Failure(f"downed scenario: never lay down: {problem}")
        print("downed: down:", players_seen(host, friend), flush=True)

    def revive(role):
        by = friend if role == "host" else host
        by.lab.ask(f"healhold {ids[role]} 2800")

    def game_overs():
        return len(re.findall(r"Game over: ", host.log_text()))

    def check(what, seconds=UP_AGAIN_WAIT, overs=None):
        """overs: how many game overs there were before the case; one more, and its reload, stood them up instead."""
        problem = wait_players(host, friend, standing, seconds, 4)
        if not problem and overs is not None and game_overs() != overs:
            problem = "someone bled out before they stood"
        print(f"downed: {what}: {'FAILED: ' + problem if problem else 'all standing'}", flush=True)
        if not problem:
            return
        print("downed: seen:", players_seen(host, friend), flush=True)
        failed.append(f"{what}: {problem}")
        for role in copies:   # so that the next case starts with everyone up
            if players_seen(host, friend)[role, role]["downed"] != "0":
                revive(role)
                time.sleep(4)

    def loaded(what):
        time.sleep(3)
        host.wait_status(r"world loaded.*co-op hosting", 240, f"hosting after {what}")
        friend.wait_status(r"world loaded.*co-op joined", 240, f"the friend after {what}")
        host.wait_status(r"\(1 others\)", 240, f"the friend back after {what}")
        wait_players(host, friend, lambda seen: "" if all(seen.values()) else "someone isn't there", 60)

    def save(name):
        print(f"downed: host saves {name}:", host.lab.ask(f'save "{name}"'), flush=True)
        time.sleep(6)   # the friend's own save follows the host's

    for role in copies:
        down(role)
        revive(role)
        check(f"the {role} is revived")
        down(role)
        copies[role].lab.ask("player.setcurrentammorounds 2")
        revive(role)
        wait_players(host, friend, lambda seen: "" if seen[role, role]["downed"] == "0" else "down", 10)
        copies[role].lab.ask("coop draw 1")
        time.sleep(1)
        print(f"downed: the {role} reloads:", copies[role].lab.ask("labkey 13 100"), flush=True)
        check(f"the {role} is revived and reloads the gun")

    # a player the other is told has no health for a moment only, as around a load: up again before the pose has started
    for role in copies:
        for ms in (100, 200, 300, 500, 800, 1300):
            copies[role].lab.ask(f"labzero {ms}")
            time.sleep(ms / 1000 + 0.5)
            check(f"the {role} is down for {ms} ms")

    # the pose left on for whatever reason, by a player who is up: the other's game must see to it by itself
    for role, screen in (("host", "friend"), ("friend", "host")):
        ref = players_seen(host, friend)[role, screen]["ref"]
        print(f"downed: the {role}'s character put in the pose:", copies[screen].lab.ask(f"labpose {ref}"), flush=True)
        time.sleep(1)
        check(f"the {role} is up but lies on the {screen}'s screen")

    save("nvtest-downed")
    host.lab.ask('load "nvtest-downed"')
    loaded("the load")
    for _ in range(6):
        host.lab.ask("labzero 200")
        time.sleep(0.7)
    check("the host is down for moments right after a load")
    for role in copies:
        down(role)
        overs = game_overs()
        print("downed: host loads:", host.lab.ask('load "nvtest-downed"'), flush=True)
        loaded("the load")
        check(f"the host loads a save while the {role} is down", overs=overs)

    down("host")
    save("nvtest-downed2")
    revive("host")
    time.sleep(4)
    host.lab.ask('load "nvtest-downed2"')
    loaded("loading the save made while down")
    check("the host loads a save made while down")

    host.lab.ask('load "nvtest-downed"')   # whatever that save left: everyone whole again
    loaded("loading the first save")
    check("the first save loaded again")
    save("nvtest-downed3")
    loads = len(re.findall(r"Loading a save:", host.log_text()))
    for c in (host, friend):
        c.lab.ask("player.damageav health 9999")
    host.wait_log(r"Game over: everyone is down", 20, "the game over")
    end = time.time() + 60
    while len(re.findall(r"Loading a save:", host.log_text())) == loads:
        if time.time() > end:
            raise Failure("downed scenario: the host's game never loaded its last save after the game over")
        time.sleep(0.5)
    loaded("the game over")
    check("a game over loads the last save")

    down("host")   # the friend leaving then means that everyone is down: the host's game loads its last save
    rejoin(host, friend, args)
    ids["friend"] = friend_player_id(friend)
    check("the friend leaves while the host is down and joins again")
    down("host")
    revive("host")
    check("the host is revived by a friend who joined again")

    watch.compared.add("downed")
    if failed:
        raise Failure(f"{len(failed)} downed cases failed: " + " | ".join(failed))
BOONE = ("00096BCE", "00092BD2")   # Boone: his reference and his base
GIFT_ARMOUR = "00126500"   # reinforced combat armour: better than what he wears
GIFT_GUN = "0008F21C"   # anti-materiel rifle: better than what he holds
GIFT_AMMO = "0008ECFF"
SCREEN_STEAL, SCREEN_COMPANION = 2, 3


def holds(copy, key):
    """What an NPC holds and wears in this game, by the host's id (labholds)."""
    reply = copy.lab.ask(f"labholds {key}")
    m = re.match(r"weapon=(\w+) teammate=(\d) open=(\d) worn=(.*)", reply)
    if not m:
        return {"weapon": "", "teammate": False, "open": False, "worn": []}
    return {"weapon": m.group(1), "teammate": m.group(2) == "1", "open": m.group(3) == "1",
            "worn": [w for w in m.group(4).split(",") if w]}


def wait_until(check, seconds):
    end = time.time() + seconds
    while True:
        got = check()
        if got or time.time() > end:
            return got
        time.sleep(0.5)


def scenario_companion(host, friend, args, watch):
    """The items of living NPCs. A companion's: each player gives and takes, alone and both at once, by the game's
    own screen; what the friend gives must be in the host's game (and worn and held there), survive a save and
    reload and a rejoin, and lie on the body when the companion dies. Then the friend pickpockets another NPC. The
    total of the test item never changes."""
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}")
    host.lab.ask("tcai")   # no fights: the companion neither runs off after convicts nor uses up its rounds
    key, base = BOONE
    print("companion comes:", host.lab.ask(f"on {key} enable"), host.lab.ask(f"on {key} moveto player"),
          host.lab.ask(f"on {key} setplayerteammate 1"), flush=True)

    def local_of(ref):
        v = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {ref}")
        return v.get("local") if v and v.get("shown") == "1" else None

    local = wait_until(lambda: local_of(key), 40)
    if not local:
        raise Failure("companion scenario: the companion never showed in the friend's game")
    time.sleep(8)   # the friend's copy gets its gear
    h, f = item_counts(host, body=key), item_counts(friend)
    book = ItemBook(host, friend, h["inv"] + f["inv"] + h["world"] + h["body"])
    args.extra["item_steps"] = book.steps
    book.places["host"]["body"] = key
    args.extra["holds_at_start"] = {"host": holds(host, key), "friend": holds(friend, key)}
    print("companion at the start:", args.extra["holds_at_start"], flush=True)

    def open_screen(who, ref, mode):
        mine = ref if who is host else local
        who.lab.ask(f"labopen {ref} {mode}")
        if not wait_until(lambda: holds(who, ref)["open"], 8):
            book.failed.append(f"the {who.role}'s screen on {ref} never opened")
            print(f"companion: the {who.role}'s screen on {ref} never opened", flush=True)
            return mine
        if who is friend:
            book.places["friend"]["body"] = local
        return mine

    def close_screen(who):
        book.places["friend"].pop("body", None) if who is friend else None
        who.lab.ask("closemenu")
        time.sleep(1)

    def move(who, ref, n, mode, what):
        mine = open_screen(who, ref, mode)
        time.sleep(1)
        book.step(f"{what}: {who.role} {'puts' if n > 0 else 'takes'} {abs(n)}", (who, f"boxmove {mine} {ITEM} {n}"))
        close_screen(who)
        book.step(f"{what}: {who.role}'s screen closed", (who, "note closed"))

    for who, n in ((host, 3), (friend, 3), (host, -1), (friend, -1)):
        move(who, key, n, SCREEN_COMPANION, "companion")
    have = item_count_in(host, key)
    for who in (host, friend):
        open_screen(who, key, SCREEN_COMPANION)
    time.sleep(1)
    book.places["friend"].pop("body", None)   # the host's change may close the friend's screen
    book.step(f"companion: both take all {have} at once", (host, f"boxmove {key} {ITEM} -{have}"),
              (friend, f"boxmove {local} {ITEM} -{have}"))
    for who in (host, friend):
        close_screen(who)
    move(friend, key, 4, SCREEN_COMPANION, "companion again")

    # armour and a gun from the friend: the host's companion has and uses them, and the friend sees that
    gifts = {GIFT_ARMOUR: 1, GIFT_GUN: 1, GIFT_AMMO: 20}
    for item, n in gifts.items():
        friend.lab.ask(f"player.additem {item} {n}")
    time.sleep(1)
    open_screen(friend, key, SCREEN_COMPANION)
    for item, n in gifts.items():
        print(f"friend gives {n} of {item}:", friend.lab.ask(f"boxmove {local} {item} {n}"), flush=True)
    time.sleep(2)
    close_screen(friend)

    def gifts_there():
        reply = host.lab.ask(f"labstate box {key}")
        return {i: int(m.group(1)) if (m := re.search(rf"item {i} x(\d+)", reply)) else 0 for i in gifts}

    def in_use(copy):
        now = holds(copy, key)
        return now["weapon"] == GIFT_GUN and GIFT_ARMOUR in now["worn"]

    def check_gifts(when):
        there = wait_until(lambda: (g := gifts_there()) == gifts and g, 15) or gifts_there()
        used = {c.role: bool(wait_until(lambda c=c: in_use(c), 25)) for c in (host, friend)}
        args.extra.setdefault("gifts", {})[when] = {"there": there, "used": used, "host": holds(host, key),
                                                    "friend": holds(friend, key)}
        print(f"companion: gifts {when}:", args.extra["gifts"][when], flush=True)
        if there != gifts:
            book.failed.append(f"gifts {when}: the host's companion has {there}, should be {gifts}")
        for role, ok in used.items():
            if not ok:
                book.failed.append(f"gifts {when}: not worn and held in the {role}'s game")

    check_gifts("given")

    soak_save_load(host, friend, args, watch, "nvtest-companion")
    host.lab.ask(f"on {key} moveto player")
    wait_until(lambda: local_of(key), 40)
    time.sleep(8)
    book.step("companion: after the host's save and load", (host, "note loaded"))
    check_gifts("after the load")
    move(friend, key, 1, SCREEN_COMPANION, "companion after the load")

    kept = item_count_in(host, key)
    rejoin(host, friend, args)
    host.lab.ask(f"on {key} moveto player")
    if not wait_until(lambda: local_of(key), 40):
        book.failed.append("the companion never showed after the rejoin")
    time.sleep(8)
    if item_count_in(host, key) != kept:
        book.failed.append(f"the rejoin changed the companion's items: {kept} before, {item_count_in(host, key)} after")
    # the friend is back with the items of its own save
    friend.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}")
    time.sleep(1)
    h, f = book.counts()
    book.total = h["inv"] + f["inv"] + h["world"] + h["body"]
    check_gifts("after the rejoin")
    move(friend, key, -1, SCREEN_COMPANION, "companion after the rejoin")

    print("companion dies:", host.lab.ask(f"setessential {base} 0"), host.lab.ask(f"on {key} kill"), flush=True)
    if not wait_until(lambda: dead_in(friend, key), 20):
        book.failed.append("the companion's death never showed in the friend's game")
    book.places["friend"]["body"] = local
    book.step("companion: dead", (host, "note dead"))
    move(friend, key, -1, 1, "companion's body")
    if gifts_there()[GIFT_ARMOUR] != 1:
        book.failed.append(f"the body has {gifts_there()}, should still have the armour")

    # pickpocketing: an ordinary NPC both games have
    key, v = calm_shared_npc(host, friend, {key})
    local = v["local"]
    book.places["host"]["body"] = key
    book.places["friend"].pop("body", None)
    h, f = book.counts()
    book.total = h["inv"] + f["inv"] + h["world"] + h["body"]
    print(f"pickpocket: {v.get('name')} {key}", flush=True)
    move(friend, key, 2, SCREEN_STEAL, "pickpocket")
    move(friend, key, -1, SCREEN_STEAL, "pickpocket")

    watch.compared.add("companion")
    if book.failed:
        raise Failure(f"{len(book.failed)} companion steps failed: " + " | ".join(book.failed))
LEFTOVER_SAVE = "nvtest-older"
LEFTOVER_COMPANION = "00096BCE"   # Boone
LEFTOVER_LOADS = 3


def linked_save(friend, name):
    found = list(friend.saves.rglob(f"Co-op - *{name}*.fos"))
    return found[0] if found else None


def marker_count(copy):
    return int(parse_items(copy.lab.ask(f"labstate items {ITEM}")).get(f"inv {ITEM}", {}).get("count", 0))


def scenario_leftovers(host, friend, args, watch):
    """What a load or the session's end must not leave behind. A companion follows the friend through several loads
    of one save. The friend's save that goes with the host's can't be written again: when the host loads, the friend
    must keep its character, be told, and the older file must stay as it was. The host quits while its script holds
    the friend's controls: the friend gets them back."""
    failed = []
    for c in (host, friend):
        c.lab.ask("tgm")
    host.lab.ask("tcai")
    key = LEFTOVER_COMPANION
    print("companion comes:", host.lab.ask(f"on {key} moveto player"), host.lab.ask(f"on {key} setplayerteammate 1"),
          flush=True)
    time.sleep(5)
    print("friend: follow me:", friend.lab.ask(f"labfollow {key}"), flush=True)
    host.wait_log(rf"Companions: .*{key}\) now follows", 15, "the companion following the friend")
    print("host saves:", host.lab.ask(f'save "{LEFTOVER_SAVE}"'), flush=True)
    friend.wait_log(rf'ours is saved \(".*{LEFTOVER_SAVE}', 90, "the friend's save that goes with the host's")
    aims = []
    for n in range(LEFTOVER_LOADS):
        print(f"load {n + 1}:", host.lab.ask(f'load "{LEFTOVER_SAVE}"'), flush=True)
        time.sleep(5)
        host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
        host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
        friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")
        time.sleep(12)
        aims = re.findall(r"follow package ([0-9A-F]{8}) aims at ([0-9A-F]{8})", host.log_text())
        standin = re.search(r"standin \d+ ref=([0-9A-F]{8})", host.lab.ask("labstate standins"))
        row = {"packages": len(aims), "aims_at": aims[-1][1] if aims else None,
               "standin": standin.group(1) if standin else None}
        args.extra.setdefault("follow", []).append(row)
        print("follow package:", row, flush=True)
        if len(aims) != n + 2 or row["aims_at"] != row["standin"]:
            failed.append(f"load {n + 1}: the companion got no follow package of its own for the friend ({row})")

    # The friend's save that goes with the host's newest is missing and an older one of the same name is there, as when
    # it couldn't be written: the earlier files are put back over the later ones.
    save = linked_save(friend, LEFTOVER_SAVE)
    if not save:
        raise Failure("leftovers scenario: the friend's linked save isn't there")
    earlier = args.out_dir / "earlier"
    earlier.mkdir(exist_ok=True)
    kept = [f for f in save.parent.iterdir() if f.stem == save.stem and f.suffix.lower() in (".fos", ".nvse")]
    for f in kept:
        shutil.copy2(f, earlier / f.name)

    def print_of(f):
        return hashlib.sha256(f.read_bytes()).hexdigest(), f.stat().st_mtime_ns

    earlier_count = marker_count(friend)
    friend.lab.ask(f"player.additem {ITEM} 7")
    time.sleep(12)
    have = marker_count(friend)
    saves_before = len(re.findall(r'ours is saved \(".*' + LEFTOVER_SAVE, friend.log_text()))
    print("host saves again:", host.lab.ask(f'save "{LEFTOVER_SAVE}"'), flush=True)
    end = time.time() + 60
    while len(re.findall(r'ours is saved \(".*' + LEFTOVER_SAVE, friend.log_text())) == saves_before:
        if time.time() > end:
            raise Failure("leftovers scenario: the friend's second save was never written")
        time.sleep(0.5)
    time.sleep(3)
    for f in kept:
        shutil.copy2(earlier / f.name, f)
    before = {f.name: print_of(f) for f in kept}
    print("host loads:", host.lab.ask(f'load "{LEFTOVER_SAVE}"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")
    time.sleep(8)
    now, told = marker_count(friend), "is older" in friend.log_text()
    untouched = all(f.exists() and print_of(f) == before[f.name] for f in kept)
    args.extra["older_save"] = {"items_in_older_save": earlier_count, "items_before": have, "items_after": now,
                                "told": told, "kept": untouched}
    print("older save:", args.extra["older_save"], flush=True)
    if have == earlier_count:
        raise Failure("leftovers scenario: the two saves can't be told apart")
    if now != have or not told:
        failed.append(f"the friend's older character was loaded ({have} items before, {now} after; told: {told})")
    if not untouched:
        failed.append("the friend's older save was changed")

    # the host goes while its script holds the friend's controls
    host.lab.ask("DisablePlayerControls 1 1 1 1 1 1 1")
    held = wait_leftover(friend, lambda off: off != "00", 10)
    print("friend's controls held:", held, flush=True)
    if held == "00":
        failed.append("the host's script never held the friend's controls")
    host.leave()
    back = wait_leftover(friend, lambda off: off == "00", 45)
    args.extra["controls"] = {"held": held, "after_the_host_left": back}
    print("friend's controls once the host has gone:", back, flush=True)
    if back != "00":
        failed.append(f"the friend's controls stay off after the host has gone ({back})")
    watch.compared.add("leftovers")
    if failed:
        raise Failure(" | ".join(failed))


def wait_leftover(copy, done, seconds):
    end = time.time() + seconds
    while True:
        off = copy.lab.ask("labcontrols").replace("off=", "")
        if done(off) or time.time() > end:
            return off
        time.sleep(0.5)
USANAGI, JULIE = "000ED4DD", "00115C5F"
WITHDRAWAL = "00033067"   # what a doctor's addiction cure takes away: Jet's
DOCTOR_VISITS = (   # doctor, the line that pays, its price, what it cures
    (USANAGI, "0014CCB9", 100, "health"),
    (USANAGI, "0014EA24", 50, "addiction"),
    (USANAGI, "0014CCAD", 100, "rads"),
    (JULIE, "001290BD", 75, "health"),   # her own script heals "player", not the doctors' quest
    (JULIE, "00125413", 100, "rads"),
)


def number_from(copy, expression):
    reply = copy.lab.ask(f"eval {expression}")
    m = re.search(r"-?\d+(?:\.\d+)?\s*$", reply)
    if not m:
        raise Failure(f"eval {expression} on the {copy.role}: {reply}")
    return float(m.group(0))


def condition_of(copy):
    return {"health": number_from(copy, "player.GetActorValue Health"),
            "rads": number_from(copy, "player.GetActorValue RadiationRads"),
            "addiction": number_from(copy, "player.IsSpellTarget WithdrawalJet"),
            "caps": player_items(copy).get(CAPS, 0)}


CANTEEN, CANTEEN_QUEST, STORY_REST = "001735D2", "00174095", "001768BC"
SINK_DRINK = "00F082"   # Old World Blues: the sink's line whose script gives the one who talks a drink


def scenario_canteen(host, friend, args, watch):
    """Spells that scripts cast on "the player". The Vault 13 canteen's sips go to the one who carries it and to nobody
    else, the story's rest goes to everyone, and what a friend's own line casts goes to that friend."""
    both_near(host, friend, USANAGI)
    blues = int(number_from(friend, 'GetModIndex "OldWorldBlues.esm"'))
    steps, problems = args.extra.setdefault("canteen", []), []

    def step(what, do, wait, gains):
        for c in (host, friend):
            c.lab.ask("player.ResetHealth")
            c.lab.ask("player.DamageActorValue Health 80")
        sample(host, friend, args, watch, 2)
        before = [number_from(c, "player.GetActorValue Health") for c in (host, friend)]
        do()
        sample(host, friend, args, watch, wait)
        got = [round(number_from(c, "player.GetActorValue Health") - b) for c, b in zip((host, friend), before)]
        steps.append({"what": what, "gained": {"host": got[0], "friend": got[1]}})
        print(steps[-1], flush=True)
        for c, n, wanted in zip((host, friend), got, gains):
            if (n > 0) != wanted:
                problems.append(f"{what}: the {c.role} gained {n} health")

    def without(who):
        have = player_items(who).get(CANTEEN, 0)
        if have:
            who.lab.ask(f"player.removeitem {CANTEEN} {have}")

    def carries(who, other):
        # the host's first: its console lines are a script's to the mod, so the friend's game follows them
        give = lambda: who.lab.ask(f"player.additem {CANTEEN} 1")
        for part in ((give, lambda: without(other)) if who is host else (lambda: without(other), give)):
            part()
            time.sleep(1.5)

    # the game looks every 5 minutes, and a new delay counts only from the next look: wait for that one
    for c in (host, friend):
        c.lab.ask(f"player.additem {CANTEEN} 1")
        c.lab.ask(f"setquestdelay {CANTEEN_QUEST} 3")
        c.lab.ask("player.ResetHealth")
        c.lab.ask("player.DamageActorValue Health 80")
    low = {c.role: number_from(c, "player.GetActorValue Health") for c in (host, friend)}
    first, start = {}, time.time()
    while len(first) < 2 and time.time() - start < 360:
        sample(host, friend, args, watch, 5)
        for c in (host, friend):
            if c.role not in first and number_from(c, "player.GetActorValue Health") > low[c.role]:
                first[c.role] = round(time.time() - start)
    print("first sip after:", first, flush=True)
    args.extra["canteen_first"] = first
    # who carries it changes before anything is measured: the one who gives it up may still sip until then
    for who, other, gains in ((friend, host, (False, True)), (host, friend, (True, False))):
        carries(who, other)
        sample(host, friend, args, watch, 4)
        holds = [player_items(c).get(CANTEEN, 0) for c in (host, friend)]
        if [n > 0 for n in holds] != list(gains):
            raise Failure(f"canteen scenario: the {who.role} alone should carry it, but host and friend have {holds}")
        step(f"the {who.role} carries the canteen", lambda: None, 12, gains)
    for c in (host, friend):
        without(c)
        c.lab.ask(f"setquestdelay {CANTEEN_QUEST} 300")
    step("the story lets everyone rest", lambda: host.lab.ask(f"player.CastImmediateOnSelf {STORY_REST}"), 4, (True, True))
    line = f"{blues:02X}{SINK_DRINK}"
    step("the friend's own line gives a drink", lambda: print(friend.lab.ask(f"labline {USANAGI} {line} 0"),
         friend.lab.ask(f"labline {USANAGI} {line} 1"), flush=True), 6, (False, True))
    refused = re.findall(r"couldn't do the host's command \d+ \(\w+", friend.log_text())
    if refused:
        problems.append(f"the friend was sent {len(refused)} commands it can't do: {sorted(set(refused))}")
    if problems:
        raise Failure("; ".join(problems))
    watch.compared.add("canteen")


def scenario_doctor(host, friend, args, watch):
    """Both players are hurt, irradiated and addicted; one pays a doctor. That player, and only that player, must be
    cured of what was paid for and lose the price once; the screen fade and held controls of the treatment are theirs
    too, and are given back."""
    problems, visits = [], []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask(f"player.additem {CAPS} 2000")
    there = None
    for doctor, line, price, cures in DOCTOR_VISITS:
        if doctor != there:
            both_near(host, friend, doctor)
            there = doctor
        for payer, other in ((friend, host), (host, friend)):
            what = f"{payer.role} pays {doctor} for {cures}"
            for c in (host, friend):
                c.lab.ask(f"player.RemoveSpell {WITHDRAWAL}")
            wait_quiet(host, friend, 1)
            for c in (host, friend):
                if number_from(c, "player.IsSpellTarget WithdrawalJet"):
                    raise Failure(f"doctor scenario: RemoveSpell doesn't end the {c.role}'s withdrawal, so no doctor could")
                for hurt in ("player.ResetHealth", "player.RestoreActorValue RadiationRads 1000",
                             "player.DamageActorValue Health 50", "player.DamageActorValue RadiationRads 150",
                             f"player.CastImmediateOnSelf {WITHDRAWAL}"):
                    c.lab.ask(hurt)
            wait_quiet(host, friend, 2)
            before = {c.role: condition_of(c) for c in (host, friend)}
            for c in (host, friend):
                b = before[c.role]
                if b["rads"] < 100 or b["addiction"] != 1:
                    raise Failure(f"doctor scenario: the {c.role} isn't ill enough to cure ({b})")
            # after a treatment a doctor may walk off, and one who leaves the cell stops treating: a real talk holds them
            host.lab.ask(f"on {doctor} moveto player")
            time.sleep(0.5)
            print(f"{what}:", payer.lab.ask(f"labline {doctor} {line} 0"), payer.lab.ask(f"labline {doctor} {line} 1"),
                  flush=True)
            held, end = {"host": False, "friend": False}, time.time() + 16
            while time.time() < end:
                for c in (host, friend):
                    c.check_alive()
                    held[c.role] |= c.lab.ask("labcontrols") != "off=00"
                time.sleep(0.25)
            for c in (host, friend):   # she may start the next talk
                c.lab.ask("closemenu")
            wait_quiet(host, friend, 2)
            after = {c.role: condition_of(c) for c in (host, friend)}
            stuck = [c.role for c in (host, friend) if c.lab.ask("labcontrols") != "off=00"]
            visits.append({"visit": what, "before": before, "after": after, "held": held, "stuck": stuck})
            print(f"  before {before}\n  after {after}\n  controls held {held}, still held {stuck}", flush=True)
            for c in (payer, other):
                b, a = before[c.role], after[c.role]
                wanted = c is payer
                cured = {"health": a["health"] > b["health"] + 25, "rads": a["rads"] < 1, "addiction": not a["addiction"]}
                for kind, done in cured.items():
                    if done != (wanted and kind == cures):
                        problems.append(f"{what}: the {c.role}'s {kind} {'was' if done else 'was not'} cured "
                                        f"({b[kind]:g} -> {a[kind]:g})")
                paid = b["caps"] - a["caps"]
                if paid != (price if wanted else 0):
                    problems.append(f"{what}: the {c.role} paid {paid}")
            if held[other.role]:
                problems.append(f"{what}: the {other.role}'s controls were held too")
            if stuck:
                problems.append(f"{what}: controls still held: {stuck}")
    args.extra["visits"] = visits
    watch.compared.add("doctor")
    if problems:
        raise Failure(f"doctor scenario, {len(problems)} faults: " + " | ".join(problems))


GUARD, GUARD_HIRE, GUARD_SEND_OFF = "0010E70C", "0010E6DC", "0015BC42"   # Freeside's bodyguard at the north gate
GUARD_PRICE, FREESIDE_QUEST, GUARDS_NOW = 100, "0010E195", 43
FREESIDE_NORTH_GATE = "00116424"   # out to the Mojave; its script ends every guard's job


ORRIS, ORRIS_HIRE, ORRIS_QUEST, ORRIS_GATE = "00115C60", "00115C2C", "0010E196", 22


def scenario_orris(host, friend, args, watch):
    """The friend hires Orris (the quest G.I. Blues) with the host in the Mojave. The host says no: the caps come back and he
    can be hired again. The host says yes: the host is brought there, and he walks both to the south gate, with the
    staged fight on the way; the quest goes on in both games."""
    play = SecondWorldPlay(host, friend, args, watch, "orris", "cow FreesideNorthWorld 1 1", "")
    no_level_ups(host, friend)
    both = (host, friend)
    host.lab.ask("secondworld on")
    for c in both:
        c.lab.ask("tgm")
    host.lab.ask(f"setstage {ORRIS_QUEST} 10")
    host.lab.ask(f"setobjectivedisplayed {ORRIS_QUEST} 10 1")
    friend.lab.ask(f"player.additem {CAPS} 1000")
    wait_quiet(host, friend, 15)
    caps = lambda: tuple(player_items(c).get(CAPS, 0) for c in both)
    hired = lambda: tuple(script_var(c, ORRIS, 1) for c in both)

    def objective(number):
        """In each game: 0 not shown, 1 shown, 2 done."""
        return tuple(2 if number_from(c, f"GetObjectiveCompleted {ORRIS_QUEST} {number}") else
                     number_from(c, f"GetObjectiveDisplayed {ORRIS_QUEST} {number}") for c in both)

    def spot(copy, who="me"):
        rows = parse_items(copy.lab.ask("labstate npcs"))
        row = next((v for k, v in rows.items() if k.startswith(who + " ")), None) if who == "me" else rows.get(f"npc {who}")
        return row and (row["space"], [float(v) for v in row["pos"].split(",")])

    def beside(copy, back=120):
        row = parse_items(copy.lab.ask("labstate npcs")).get(f"npc {ORRIS}")
        ref = row and (row.get("local") if copy is friend else ORRIS)
        if ref:
            copy.lab.ask(f"player.moveto {ref} 0 {back} 20")
        return ref

    def hire():
        if not beside(friend):
            raise Failure("orris scenario: the friend doesn't see Orris")
        wait_quiet(host, friend, 3)
        for end in (0, 1):
            print("  the friend's line:", friend.lab.ask(f"labline {ORRIS} {ORRIS_HIRE} {end}"), flush=True)

    start, away = caps(), spot(host)
    hire()
    if ORRIS_GATE < len(host.lab.ask("gate").split(" | ")) - 1:
        play.note("the host is asked", wait_for(host, friend, 20, lambda: gate(host, ORRIS_GATE)["phase"] == "asking" and
                  gate(host, ORRIS_GATE)["box"])[0], host=gate(host, ORRIS_GATE))
        play.note("hired and paid for", hired()[0] == 1 and start[1] - caps()[1] == 200, hired=hired(), caps=caps(), was=start)
        host.lab.ask("gatebutton 1")
        play.note("the host says no", wait_for(host, friend, 20, lambda: gate(friend, ORRIS_GATE)["why"] == "said no")[0])
        wait_quiet(host, friend, 5)
        play.note("the caps are back", caps() == start, caps=caps(), was=start)
        play.note("he is free, and to be hired again", hired() == (0, 0) and objective(20) == (0, 0) and
                  objective(26) == (1, 1) and script_var(host, FREESIDE_QUEST, GUARDS_NOW) == 0,
                  hired=hired(), walk=objective(20), again=objective(26))
        play.note("the host stayed", spot(host)[0] == away[0], now=spot(host))
        hire()
        play.note("asked again", wait_for(host, friend, 20, lambda: gate(host, ORRIS_GATE)["phase"] == "asking" and
                  gate(host, ORRIS_GATE)["box"])[0])
        for c in both:
            c.lab.ask("grouptravel on")
        wait_quiet(host, friend, 5)
        host.lab.ask("gatebutton 0")
        play.note("everyone is there", wait_for(host, friend, 100, lambda: gate(host, ORRIS_GATE)["phase"] == "started")[0] and
                  spot(host)[0] == spot(friend)[0], host=spot(host), friend=spot(friend))
        wait_quiet(host, friend, 3)
    play.note("hired, paid once, and the quest says to follow", hired() == (1, 1) and
              (start[0] - caps()[0], start[1] - caps()[1]) == (0, 200) and objective(20) == (1, 1), hired=hired(),
              caps=caps(), was=start, walk=objective(20))

    # both go behind him, each in their own game, and the host clicks through what he says
    together = spot(host)[0] == spot(friend)[0]
    begun, seen, stop, last, moved_at = spot(host, ORRIS), set(), time.time() + 480, None, time.time()
    while time.time() < stop and objective(20)[0] != 2:
        stage, shots = script_var(host, ORRIS, 4), script_var(host, ORRIS, 6)
        at = spot(host, ORRIS)
        if (stage, shots) not in seen:
            seen.add((stage, shots))
            print(f"  Orris: detour {stage:g}, fight {shots:g}, at {at}, hired {hired()}, host at {spot(host)}", flush=True)
        if at != last:
            last, moved_at = at, time.time()
        state, _, options = talk_state(host)
        if state == "options" and options:
            print("  the host answers", options, flush=True)
            host.lab.ask(f"labtalk pick {next(iter(options))}")
        elif state != "closed":
            host.lab.ask("labtalk next")
        elif hired()[0] == 1:
            if together:   # through the gate between Freeside's two parts too
                host.lab.ask(f"player.moveto {ORRIS} 0 120 20")
            if at and spot(friend)[0] == at[0]:   # else the group's own following brings the friend
                beside(friend)
        if time.time() - moved_at > 60:
            break
        time.sleep(1.5)
    now = spot(host, ORRIS)
    play.note("he walked", bool(begun and now) and (begun[0] != now[0] or math.dist(begun[1], now[1]) > 3000),
              start=begun, now=now)
    play.note("his staged fight was had", any(shots > 0 for _, shots in seen), seen=sorted(seen))
    wait_quiet(host, friend, 5)
    play.note("at the south gate the quest goes on in both games", objective(20) == (2, 2) and
              max(objective(25)[0], objective(30)[0]) == 1 and objective(25) == tuple(objective(25)[:1] * 2) and
              objective(30) == tuple(objective(30)[:1] * 2), walk=objective(20), nothing=objective(25), learned=objective(30))
    watch.compared.add("orris")
    if play.bad:
        raise Failure(" | ".join(play.bad))


def scenario_bodyguard(host, friend, args, watch):
    """The friend hires a bodyguard in north Freeside with the host in the Mojave: it stays, follows and fights for
    them, also when the host comes by and leaves through the gate, until the friend sends it off or leaves Freeside.
    Then the friend pays Julie Farkas there: the friend is healed, the host isn't."""
    play = SecondWorldPlay(host, friend, args, watch, "bodyguard", "cow FreesideNorthWorld 1 1", "")
    host.lab.ask("secondworld on")
    wait_quiet(host, friend, 15)
    host.lab.ask(f"on {GUARD} enable")
    friend.lab.ask(f"player.additem {CAPS} 1000")
    hired = lambda: (script_var(host, GUARD, 1), script_var(friend, GUARD, 1))
    count = lambda: script_var(host, FREESIDE_QUEST, GUARDS_NOW)
    standin = lambda: parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]["ref"]

    def distance():
        """Between the guard and the friend: the host's guard, the friend's own place; far when in two worlds."""
        guard = parse_items(host.lab.ask("labstate npcs")).get(f"npc {GUARD}")
        me = next(v for k, v in parse_items(friend.lab.ask("labstate npcs")).items() if k.startswith("me "))
        if not guard or guard.get("space") != me.get("space"):
            return 1e9
        return math.dist(*([float(v) for v in r["pos"].split(",")] for r in (guard, me)))

    def beside_guard():
        row = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {GUARD}")
        if not row or not row.get("local"):
            raise Failure(f"bodyguard scenario: the friend doesn't see the guard ({row})")
        friend.lab.ask(f"player.moveto {row['local']} 0 120 20")
        wait_quiet(host, friend, 3)

    def says(line):
        print("  the friend's line:", friend.lab.ask(f"labline {GUARD} {line} 0"),
              friend.lab.ask(f"labline {GUARD} {line} 1"), flush=True)

    street = [-1500]

    def follows(what):
        """The friend goes 1500 units down the street, the next time up again: the guard comes along."""
        friend.lab.ask(f"player.moveto {GUARD} 0 {street[0]} 20")
        street[0] = -street[0]
        wait_quiet(host, friend, 2)
        start = distance()
        near, took = wait_for(host, friend, 40, lambda: distance() < 500)
        play.note(what, near and start > 600 and hired() == (1, 1), start=start, now=distance(), after=took, hired=hired())

    def hire(what):
        beside_guard()
        caps = player_items(friend).get(CAPS, 0), player_items(host).get(CAPS, 0)
        says(GUARD_HIRE)
        wait_quiet(host, friend, 12)   # its own package would have ended the job by now
        paid = caps[0] - player_items(friend).get(CAPS, 0), caps[1] - player_items(host).get(CAPS, 0)
        play.note(what, hired() == (1, 1) and paid == (GUARD_PRICE, 0) and count() == 1, hired=hired(), paid=paid, guards=count())

    hire("hired, and still so after 12 s")
    follows("the guard follows the friend")

    # somebody attacks the friend: the guard helps
    before = set(parse_items(host.lab.ask("labstate npcs")))
    host.lab.ask(f"on {GUARD} placeatme {AGGRO_BASE} 1")
    wait_quiet(host, friend, 4)
    enemy = next((k.split(" ")[1] for k in parse_items(host.lab.ask("labstate npcs"))
                  if k.startswith("npc FF") and k not in before), None)
    if play.note("an enemy is there", enemy, enemy=enemy):
        friend.lab.ask("tgm")
        for line in ("setav health 5000", "setav confidence 4", "setav aggression 0"):
            host.lab.ask(f"on {enemy} {line}")
        targets = []

        def on_the_friend():
            """The street's own people fight the enemy too: it is turned on the friend again until it goes for them."""
            targets.append(host.lab.ask(f"labtarget {enemy}").strip())
            if targets[-1] == f"player {friend_player_id(friend)}":
                return True
            host.lab.ask(f"on {enemy} stopcombat")
            host.lab.ask(f"labattack {enemy} {standin()}")
            time.sleep(1)
            return False

        attacked, _ = wait_for(host, friend, 30, on_the_friend)
        play.note("the enemy goes for the friend", attacked, targets=targets)
        helped, took = wait_for(host, friend, 10, lambda: host.lab.ask(f"labtarget {GUARD}").endswith(enemy))
        play.note("the guard fights it", helped, after=took, target=host.lab.ask(f"labtarget {GUARD}"))
        host.lab.ask(f"on {enemy} kill")
        wait_quiet(host, friend, 8)
    follows("after the fight the guard follows again")

    host.lab.ask("cow FreesideNorthWorld 1 1")
    wait_quiet(host, friend, 15)
    follows("the host is there too: it still follows the friend")
    host.lab.ask(f"player.moveto {FREESIDE_NORTH_GATE}")
    wait_quiet(host, friend, 2)
    print("  the host uses the gate:", host.lab.ask(f"activate {FREESIDE_NORTH_GATE}"), flush=True)
    wait_quiet(host, friend, 25)
    play.note("the host left through the gate", number_from(host, "player.GetInWorldspace WastelandNV") == 1)
    play.note("the job goes on", hired() == (1, 1) and count() == 1, hired=hired(), guards=count())
    follows("and the guard follows the friend")

    beside_guard()
    says(GUARD_SEND_OFF)
    wait_quiet(host, friend, 5)
    play.note("sent off", hired() == (0, 0) and count() == 0, hired=hired(), guards=count())
    friend.lab.ask(f"player.moveto {GUARD} 0 -1500 20")
    wait_quiet(host, friend, 12)
    play.note("it doesn't follow any more", distance() > 700, now=distance())

    hire("hired again")
    friend.lab.ask(SECOND_HOST)
    wait_quiet(host, friend, 15)
    play.note("the friend left Freeside: the job is over", hired()[0] == 0 and count() == 0, hired=hired(), guards=count())

    friend.lab.ask("cow FreesideFortWorld 1 0")
    wait_quiet(host, friend, 15)
    row, _ = wait_for(host, friend, 20, lambda: parse_items(friend.lab.ask("labstate npcs")).get(f"npc {JULIE}"))
    if play.note("Julie is there", row and row.get("local"), row=row):
        friend.lab.ask(f"player.moveto {row['local']} 0 120 20")
        for c in (host, friend):
            c.lab.ask("player.ResetHealth")
            c.lab.ask("player.DamageActorValue Health 50")
        wait_quiet(host, friend, 3)
        was = {c.role: condition_of(c) for c in (host, friend)}
        for end in (0, 1):
            friend.lab.ask(f"labline {JULIE} 001290BD {end}")
        held, stop = {"host": False, "friend": False}, time.time() + 16
        while time.time() < stop:
            for c in (host, friend):
                held[c.role] |= c.lab.ask("labcontrols") != "off=00"
            time.sleep(0.25)
        for c in (host, friend):
            c.lab.ask("closemenu")
        wait_quiet(host, friend, 2)
        now = {c.role: condition_of(c) for c in (host, friend)}
        healed = {r: now[r]["health"] > was[r]["health"] + 25 for r in was}
        play.note("the friend pays Julie and is healed, the host isn't", healed == {"host": False, "friend": True} and
                  not held["host"] and was["friend"]["caps"] - now["friend"]["caps"] == 75 and
                  was["host"]["caps"] == now["host"]["caps"], before=was, after=now, held=held)
    watch.compared.add("bodyguard")
    if play.bad:
        raise Failure(" | ".join(play.bad))


DOORFLAG_CELL = "RepconHQ02"   # its security doors set their own destroyed flag every frame by the player's Perception
DOORFLAG_DOORS = {"000E7A16", "000E7A17", "000E7A18", "000E7F86", "000E8439"}   # those seen shut for a friend
DOORFLAG_SETS = 100             # flags the friend's game may set in a minute there


def scenario_doorflag(host, friend, args, watch):
    """REPCON headquarters' security doors answer to the local player's Perception, so with the players on either side
    of 8 the two games' scripts disagree for good: the friend's game must not keep setting the host's flag."""
    for c, perception in ((host, 5), (friend, 9)):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask(f"player.forceav perception {perception}")
    for c in (host, friend):
        print(f"{c.role} to {DOORFLAG_CELL}:", c.lab.ask(f"coc {DOORFLAG_CELL}"), flush=True)
    time.sleep(8)   # then no scanner to start a conversation: while one is up the doors' scripts stand still
    for c in (host, friend):
        c.lab.ask("on 000E7518 disable")
    time.sleep(7)
    start = len(friend.log_text()), len(host.log_text())
    end = time.time() + 125   # two of the once a minute summaries
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        time.sleep(1)
    said, hosts = friend.log_text()[start[0]:], host.log_text()[start[1]:]
    sets = [int(n) for n in re.findall(r"(\d+) destroyed flags set", said)]
    noted = [int(n) for n in re.findall(r"Objects: (\d+) script changes noted", hosts)]
    lines = len(re.findall(r"Objects: \w+ set (?:not )?destroyed", said))
    args.extra["doorflag"] = {"sets_a_minute": sets, "lines": lines, "host_noted": noted}
    print("doorflag:", args.extra["doorflag"], flush=True)
    if not sets or not noted or max(noted) < 500:
        raise Failure(f"doorflag scenario: the doors' scripts weren't running here (noted {noted}, sets {sets})")
    wrong = []
    if sets[-1] > DOORFLAG_SETS:
        wrong.append(f"the friend's game set the doors' flags {sets[-1]} times in a minute ({lines} log lines)")

    # and a door the host's game opens and shuts does so for a friend whose own script calls it destroyed
    host.lab.ask("player.forceav perception 9")
    friend.lab.ask("player.forceav perception 5")
    time.sleep(8)

    def doors(c):
        found = re.findall(r"lock ([0-9A-F]{8}) kind=door [^;]*?open=(\d)[^;]*", c.lab.ask("labstate locks"))
        return {ref: is_open for ref, is_open in found if ref in DOORFLAG_DOORS}

    shared = sorted(set(doors(host)) & set(doors(friend)))
    print("doorflag: security doors in both games:", shared, "friend's:", [m for m in re.findall(
        r"lock [^;]*", friend.lab.ask("labstate locks")) if m[5:13] in shared], flush=True)
    if not shared:
        raise Failure("doorflag scenario: no security door loaded in both games")
    for want in ("1", "0", "1"):
        for ref in shared:
            host.lab.ask(f"labdoor {ref} {want}")
        time.sleep(8)
        h, f = doors(host), doors(friend)
        for ref in shared:
            if h.get(ref) != want:
                wrong.append(f"the host's own door {ref} didn't go to {want}")
            elif f.get(ref) != want:
                wrong.append(f"door {ref} is {'open' if want == '1' else 'shut'} for the host and not for the friend")
        print(f"doorflag: set to {want}: host {h}, friend {f}", flush=True)
    if wrong:
        raise Failure(" | ".join(wrong))
    watch.compared.add("doorflag")


PLACE_NEAR = 16.0     # units the two games may show a resting item apart
PLACE_STILL = 4.0     # units a resting item may move and still count as lying still
REACH = 150.0         # units: a player further from an item steps up to it before taking hold of it
DROP_JUMP = 32.0      # units a dropped item may move at once after it has come to rest


def lying_items(copy, base=None):
    """The test items lying near our player: this game's ref -> (the host's ref, (x, y, z))."""
    out = {}
    for k, v in parse_items(copy.lab.ask(f"labstate items {base or ITEM}")).items():
        if k.startswith("world "):
            out[k.split(" ", 1)[1]] = (v["host"], tuple(float(n) for n in v["pos"].split(",")))
    return out


def apart(a, b):
    return sum((x - y) ** 2 for x, y in zip(a, b)) ** 0.5


def moves_made(copy):
    m = re.search(r"sent=(\d+) applied=(\d+) carrying=(\w+)", copy.lab.ask("labstate itemmoves"))
    return int(m.group(1)), int(m.group(2)), m.group(3)


def place_of(copy, host_ref):
    """Where this game shows the host's item, or None."""
    return next((at for h, at in lying_items(copy).values() if h == host_ref), None)


def ref_of(copy, host_ref):
    return next((ref for ref, (h, _) in lying_items(copy).items() if h == host_ref), None)


def rest_together(host, friend, host_ref, seconds=20.0, still=3.0):
    """Waits until the item lies still at the same place in both games: (what is wrong or None, that place)."""
    end, since, last, wrong = time.time() + seconds, None, None, "not seen"
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h, f = place_of(host, host_ref), place_of(friend, host_ref)
        if h is None or f is None:
            wrong, since = f"the host shows it at {h}, the friend at {f}", None
        elif apart(h, f) > PLACE_NEAR:
            wrong, since = f"{apart(h, f):.0f} units apart: host {h}, friend {f}", None
        elif last and (apart(h, last[0]) > PLACE_STILL or apart(f, last[1]) > PLACE_STILL):
            wrong, since = "still moving", None
        else:
            since = since or time.time()
            if time.time() - since >= still:
                return None, h
        last = (h, f) if h and f else None
        time.sleep(0.4)
    return wrong, None


def watch_drop(host, friend, dropper, seconds=9.0):
    """One player drops an item: what its own game shows of it from then on, and what is wrong with that."""
    before = set(lying_items(dropper))
    dropper.lab.ask(f"player.drop {ITEM} 1")
    ref, track, wrong = None, [], []
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        now = lying_items(dropper)
        new = [r for r in now if r not in before]
        if ref is None and new:
            ref = new[0]
        if ref is not None:
            track.append(now.get(ref, (None, None))[1])
            if len(new) != 1:
                wrong.append(f"{len(new)} new items shown at once")
            elif new[0] != ref:
                wrong.append(f"{ref} was replaced by {new[0]}")
        time.sleep(0.15)
    if ref is None:
        return None, ["the dropped item never lay there"]
    if None in track:
        wrong.append("the dropped item vanished")
    # once it has lain still for a second it must not move again
    seen = [t for t in track if t]
    rest = next((i for i in range(6, len(seen)) if apart(seen[i], seen[i - 6]) <= PLACE_STILL), None)
    if rest is not None:
        jump = max(apart(seen[rest], t) for t in seen[rest:])
        if jump > DROP_JUMP:
            wrong.append(f"it moved {jump:.0f} units after it had come to rest")
    host_ref = lying_items(dropper).get(ref, (None, None))[0]
    if not host_ref or host_ref == "00000000":
        if not wrong:
            wrong.append("the friend's item was never matched with the host's")
        rest_of = [h for r, (h, _) in lying_items(dropper).items() if r not in before]
        host_ref = rest_of[0] if rest_of and rest_of[0] != "00000000" else None
    return host_ref, sorted(set(wrong))


def take_hold(who, ref):
    """The player turns to it and takes hold of it. The first grab only turns them: the game carries a thing at the
    point the player looks at, and lets go when they are still turning. One try, whatever comes of it."""
    who.lab.ask(f"labgrab {ref}")
    who.lab.ask("labletgo")
    time.sleep(0.3)
    return who.lab.ask(f"labgrab {ref}")


def step_up_to_item(who, at):
    """The player walks up to an item that lies out of reach: one just thrown can lie far off."""
    me = next((v for k, v in read_state(who, []).items() if k.startswith("me ")), None)
    if not me or "pos" not in me:
        raise Failure(f"the {who.role}'s place couldn't be read")
    if not at or apart(at, [float(v) for v in me["pos"].split(",")]) < REACH:
        return
    print(f"  the {who.role} steps up to the item at {at}", flush=True)
    for axis, to in zip("xyz", (at[0] - 70, at[1], at[2] + 20)):
        who.lab.ask(f"player.setpos {axis} {to:.0f}")
    time.sleep(2)


def scenario_itemmoves(host, friend, args, watch):
    """One game leads an item's place at a time. A fresh drop stays where it lands in both games; an item that moves
    in the friend's game alone goes back to the host's place and the host's never moves; each player carries and
    throws an item and the other sees it; and nothing is sent once all lies still."""
    failed, steps = [], []
    args.extra["item_moves"] = steps

    def note(what, wrong, **more):
        steps.append({"step": what, **more, **({"problems": wrong} if wrong else {})})
        print(f"itemmoves: {'FAILED ' if wrong else ''}{what}: {wrong or 'good'} {more or ''}", flush=True)
        failed.extend(f"{what}: {w}" for w in wrong)

    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}")
    time.sleep(3)

    dropped = []
    for who in (friend, friend, host):
        host_ref, wrong = watch_drop(host, friend, who)
        if host_ref:
            apart_, _ = rest_together(host, friend, host_ref)
            wrong += [apart_] if apart_ else []
            dropped.append(host_ref)
        note(f"{who.role} drops one", wrong)
    if not dropped:
        raise Failure("itemmoves scenario: nothing could be dropped")

    # a drop picked up again before the host can have answered: one item throughout, back with the friend's player
    start = item_counts(host), item_counts(friend)
    known = set(lying_items(friend))
    friend.lab.ask(f"player.drop {ITEM} 1")
    fresh, end = None, time.time() + 3
    while not fresh and time.time() < end:
        fresh = next((r for r in lying_items(friend) if r not in known), None)
    if fresh:
        friend.lab.ask(f"activate {fresh}")
    time.sleep(10)
    after = item_counts(host), item_counts(friend)
    wrong = [f"{side.role} {k}: {b[k]} before, {a[k]} after" for side, b, a in zip((host, friend), start, after)
             for k in ("inv", "world") if b[k] != a[k]]
    note("the friend drops one and picks it up at once", wrong if fresh else ["it never lay there"])

    # the friend's own physics moves an item no player touched
    ref = dropped[0]
    for n, (x, y, z) in enumerate(((90, 0, 20), (0, -90, 20)), 1):
        at = place_of(host, ref)
        friend.lab.ask(f"labshift {ref_of(friend, ref)} {x} {y} {z}")
        worst, end = 0.0, time.time() + 8
        while time.time() < end:
            now = place_of(host, ref)
            worst = max(worst, apart(at, now) if now else 9999.0)
            time.sleep(0.3)
        wrong = [f"the host's item was moved {worst:.0f} units"] if worst > PLACE_NEAR else []
        after, _ = rest_together(host, friend, ref)
        wrong += [after] if after else []
        note(f"moved in the friend's game alone, {n}", wrong)

    # each player carries an item round and lets go, then throws it
    for who, other in ((friend, host), (host, friend)):
        for how in ("carries", "throws"):
            start = place_of(host, ref)
            mine = ref_of(who, ref)
            if not start or not mine:
                note(f"{who.role} {how} it", ["the item isn't in both games"])
                continue
            wrong = []
            step_up_to_item(who, place_of(who, ref))
            got = take_hold(who, mine)
            time.sleep(1)
            if got != "carrying" or moves_made(who)[2] != mine:
                note(f"{who.role} {how} it", [f"it couldn't be picked up to carry ({got})"])
                who.lab.ask("labletgo")
                continue
            for _ in range(6):
                who.lab.ask("labturn 20")
                time.sleep(0.4)
            if how == "carries":
                time.sleep(2.5)
                a, b = place_of(who, ref), place_of(other, ref)
                if not a or not b or apart(a, b) > 2 * PLACE_NEAR:
                    wrong.append(f"while carried it is at {a} for the {who.role}, {b} for the {other.role}")
            else:
                for _ in range(3):
                    who.lab.ask("labturn 25")
                    time.sleep(0.05)
            who.lab.ask("labletgo")
            after, at = rest_together(host, friend, ref)
            wrong += [after] if after else []
            moved = apart(start, at) if at else None
            if at and moved < 2 * PLACE_NEAR:
                wrong.append(f"it lies only {moved:.0f} units from where it was: it was not carried")
            note(f"{who.role} {how} it", wrong, moved=moved and round(moved))

    # both carry the same one: the host's player keeps it
    for c in (host, friend):
        step_up_to_item(c, place_of(c, ref))
    take_hold(host, ref)
    time.sleep(1.5)
    mine = ref_of(friend, ref)
    take_hold(friend, mine)
    time.sleep(5)
    wrong = []
    if moves_made(host)[2] != ref:
        wrong.append("the host's player lost it")
    if moves_made(friend)[2] == mine:
        wrong.append("the friend's player still carries it too")
    host.lab.ask("labletgo")
    friend.lab.ask("labletgo")
    after, _ = rest_together(host, friend, ref)
    note("both carry it", wrong + ([after] if after else []))

    time.sleep(4)
    before = moves_made(host)[:2], moves_made(friend)[:2]
    time.sleep(15)
    after = moves_made(host)[:2], moves_made(friend)[:2]
    note("all lies still", [f"moves went on: (sent, applied) host {before[0]} to {after[0]}, friend {before[1]} to "
                            f"{after[1]}"] if after != before else [])

    watch.compared.add("itemmoves")
    if failed:
        # with every frame over 50 ms (a busy PC) the game's world hardly moves, and an item held hangs still
        frames = [int(n) for c in (host, friend) for n in re.findall(r"over (\d+) frames", c.log_text())[2:]]
        slow = f" (a busy PC: only {min(frames)} frames in 30 s)" if frames and min(frames) < 900 else ""
        raise Failure(f"{len(failed)} item places wrong{slow}: " + " | ".join(failed))


BODY_NEAR = 16.0     # units a resting body's bones may be apart between the two games
EYES = 115.0         # units from a player's feet to their eyes
BODY_DRAG = 60.0     # units a dragged body's middle must move for the drag to count
BONE_NAMES = ("Pelvis", "Head", "L Hand", "R Hand", "L Foot", "R Foot")


def bones_of(copy, ref):
    """Where the body's bones are in this game: name -> (x, y, z)."""
    out = {}
    for name, pos in re.findall(r"bone Bip01 ([\w ]+?) pos=(\S+)", copy.lab.ask(f"labstate body {ref}")):
        out[name] = tuple(float(n) for n in pos.split(","))
    return out


def bones_apart(a, b):
    """How far apart the bones are that are furthest apart."""
    shared = [n for n in BONE_NAMES if n in a and n in b]
    return max((apart(a[n], b[n]) for n in shared), default=9999.0)


def body_rests_together(host, friend, key, local, seconds=20.0, still=3.0):
    """Waits until the body lies still in the same pose in both games: what is wrong, or None."""
    end, since, last, wrong = time.time() + seconds, None, None, "not seen"
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h, f = bones_of(host, key), bones_of(friend, local)
        gap = bones_apart(h, f)
        if gap > BODY_NEAR:
            wrong, since = (f"its bones are up to {gap:.0f} units apart (middle: host {h.get('Pelvis')}, friend "
                            f"{f.get('Pelvis')})"), None
        elif last and max(bones_apart(h, last[0]), bones_apart(f, last[1])) > PLACE_STILL:
            wrong, since = "still moving", None
        else:
            since = since or time.time()
            if time.time() - since >= still:
                return None
        last = (h, f)
        time.sleep(0.4)
    return wrong


def poses_made(copy):
    m = re.search(r"poses sent=(\d+) heard=(\d+)", copy.lab.ask("labstate bodyposes"))
    return (int(m.group(1)), int(m.group(2))) if m else (0, 0)


def step_up_to_body(who, ref):
    """The player stands beside the body, as near as the game lets them take hold of one."""
    middle = bones_of(who, ref).get("Pelvis")
    if middle:
        for axis, at in zip("xyz", (middle[0] - 70, middle[1], middle[2] + 50)):
            who.lab.ask(f"player.setpos {axis} {at:.0f}")
        time.sleep(1.5)


def aim_at(who, at):
    """The player looks straight at a point (x, y, z)."""
    me = next((v for k, v in read_state(who, []).items() if k.startswith("me ")), {})
    if "pos" not in me:
        return
    dx, dy, dz = (a - b for a, b in zip(at, (float(v) for v in me["pos"].split(","))))
    who.lab.ask(f"player.setangle z {math.degrees(math.atan2(dx, dy)) % 360:.1f}")
    who.lab.ask(f"player.setangle x {math.degrees(math.atan2(EYES - dz, math.hypot(dx, dy))):.1f}")


def body_shape(bones):
    """How far each bone is from the body's middle: a stretched body has one far beyond the others' reach."""
    return {n: round(apart(p, bones["Pelvis"])) for n, p in bones.items() if n != "Pelvis"} if "Pelvis" in bones else {}


def look_at_drag(dragger, other, viewer, refs, args):
    """--shots, for people to look at: one game's view of a body while it is dragged, let go and at rest."""
    label = f"drag-by-{dragger.role}-seen-by-{viewer.role}"
    mine, seen = refs[dragger.role], refs[viewer.role]
    step_up_to_body(dragger, mine)
    middle = bones_of(viewer, seen).get("Pelvis")
    if viewer is not dragger and middle:
        for axis, at in zip("xyz", (middle[0] + 60, middle[1] + 230, middle[2] + 60)):
            viewer.lab.ask(f"player.setpos {axis} {at:.0f}")
    bring_to_front(viewer.pid)
    time.sleep(4)
    viewer.lab.ask("CloseAllMenus")
    before, notes, start = set(viewer.folder.glob("ScreenShot*.bmp")), [], time.time()

    def shot(phase):
        viewer.check_alive()
        bones = bones_of(viewer, seen)
        if viewer is not dragger and "Pelvis" in bones:
            aim_at(viewer, bones["Pelvis"])
            time.sleep(0.1)
        notes.append((phase, round(time.time() - start, 1), [round(v) for v in bones.get("Pelvis", ())],
                      round(min((p[2] for p in bones.values()), default=0)), body_shape(bones)))
        viewer.lab.ask("TapKey 183")
        time.sleep(0.3)

    if viewer is dragger and middle:
        aim_at(viewer, middle)
    shot("before")
    got = take_hold(dragger, mine)
    for _ in range(18):
        dragger.lab.ask("labturn 10")
        shot("dragged")
    dragger.lab.ask("labletgo")
    for _ in range(6):
        shot("let go")
    time.sleep(4)
    if "Pelvis" in bones_of(viewer, seen):
        aim_at(viewer, bones_of(viewer, seen)["Pelvis"])
    shot("at rest")
    time.sleep(2)
    made = sorted(set(viewer.folder.glob("ScreenShot*.bmp")) - before,
                  key=lambda f: int(re.sub(r"\D", "", f.stem) or 0))
    for n, f in enumerate(made):
        shutil.move(str(f), str(args.out_dir / f"{label}-{n:02d}.bmp"))
    print(f"   LOOK {label}: {got}; {len(made)} screenshots of {len(notes)} asked", flush=True)
    for n, note in enumerate(notes):
        print(f"      {n:02d} phase, s, middle, lowest bone, bones from the middle: {note}", flush=True)


def scenario_bodydrag(host, friend, args, watch):
    """A body lies in the same pose in both games; each player drags it and the other sees it follow; if both drag it
    the host's player keeps it; it can still be looted afterwards; and nothing is sent once it lies still."""
    failed, steps = [], []
    args.extra["body_steps"] = steps

    def note(what, wrong, **more):
        steps.append({"step": what, **more, **({"problems": wrong} if wrong else {})})
        print(f"bodydrag: {'FAILED ' if wrong else ''}{what}: {wrong or 'good'} {more or ''}", flush=True)
        failed.extend(f"{what}: {w}" for w in wrong)

    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask(f"player.additem {ITEM} {ITEMS_EACH}")
    before = set(parse_items(host.lab.ask("labstate npcs")))
    host.lab.ask("player.placeatme 001689C1 1")
    time.sleep(3)
    key = next((k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))
                if k not in before and k.startswith("npc FF")), None)
    if not key:
        raise Failure("bodydrag scenario: the host's spawned NPC wasn't seen")
    host.lab.ask(f"on {key} kill")
    end, local = time.time() + 20, None
    while time.time() < end and not local:
        v = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}")
        if v and v.get("dead") != "0" and v.get("local"):
            local = v["local"]
        else:
            time.sleep(1)
    if not local:
        raise Failure(f"bodydrag scenario: the host's body {key} never showed dead in the friend's game")
    refs = {"host": key, "friend": local}
    after = body_rests_together(host, friend, key, local)
    note("killed: lies in the same pose", [after] if after else [])

    for who, other in ((host, friend), (friend, host), (host, friend)):
        wrong = []
        mine, theirs = refs[who.role], refs[other.role]
        step_up_to_body(who, mine)
        start_mine, start_theirs = bones_of(who, mine), bones_of(other, theirs)
        got = take_hold(who, mine)
        if got != "carrying":
            note(f"{who.role} drags it", [f"it couldn't be taken hold of ({got})"])
            continue
        sent = poses_made(who)[0]
        for turn in range(36):   # further when it caught on something and still lies near where it was
            who.lab.ask("labturn 10")
            time.sleep(0.4)
            at = bones_of(who, mine).get("Pelvis") if turn >= 13 else None
            if at and apart(start_mine["Pelvis"], at) > 1.5 * BODY_DRAG:
                break
        time.sleep(1.5)
        if " carrying=1" not in who.lab.ask(f"labstate body {mine}"):
            wrong.append("it was let go of on the way")
        gap = bones_apart(bones_of(who, mine), bones_of(other, theirs))
        if gap > 3 * BODY_NEAR:
            wrong.append(f"while dragged its bones are up to {gap:.0f} units apart")
        who.lab.ask("labletgo")
        after = body_rests_together(host, friend, key, local)
        wrong += [after] if after else []
        at_mine, at_theirs = bones_of(who, mine), bones_of(other, theirs)
        moved = [apart(a["Pelvis"], b["Pelvis"]) for a, b in ((start_mine, at_mine), (start_theirs, at_theirs))]
        if moved[0] < BODY_DRAG:
            wrong.append(f"the drag moved it only {moved[0]:.0f} units")
        elif moved[1] < BODY_DRAG / 2:
            wrong.append(f"it moved {moved[0]:.0f} units for the {who.role} and {moved[1]:.0f} for the {other.role}")
        note(f"{who.role} drags it", wrong, moved=[round(m) for m in moved], poses=poses_made(who)[0] - sent)

    step_up_to_body(friend, local)
    step_up_to_body(host, key)
    take_hold(friend, local)
    time.sleep(1.5)
    take_hold(host, key)
    time.sleep(4)
    wrong = []
    if " carrying=1" not in host.lab.ask(f"labstate body {key}"):
        wrong.append("the host's player lost it")
    if " carrying=1" in friend.lab.ask(f"labstate body {local}"):
        wrong.append("the friend's player still drags it too")
    host.lab.ask("labletgo")
    friend.lab.ask("labletgo")
    after = body_rests_together(host, friend, key, local)
    note("both drag it", wrong + ([after] if after else []))

    if getattr(args, "shots", False):
        for dragger, other in ((host, friend), (friend, host)):
            for viewer in (other, dragger):
                look_at_drag(dragger, other, viewer, refs, args)
        wrong = body_rests_together(host, friend, key, local)
        note("dragged for the screenshots: lies in the same pose", [wrong] if wrong else [])

    # looting still works, each way
    h, f = item_counts(host), item_counts(friend)
    book = ItemBook(host, friend, h["inv"] + f["inv"] + h["world"] + item_count_in(host, key))
    book.where("body", key, local)
    for who, n in ((host, 2), (friend, -1), (friend, 1), (host, -1)):
        ref = refs[who.role]
        who.lab.ask(f"activate {ref}")
        time.sleep(1)
        book.step(f"body: {who.role} {'puts' if n > 0 else 'takes'} {abs(n)}", (who, f"boxmove {ref} {ITEM} {n}"))
        who.lab.ask("closemenu")
    note("looted by both", book.failed)

    time.sleep(3)
    before = poses_made(host), poses_made(friend)
    time.sleep(15)
    after = poses_made(host), poses_made(friend)
    note("all lies still", [f"poses went on: (sent, heard) host {before[0]} to {after[0]}, friend {before[1]} to "
                            f"{after[1]}"] if after != before else [])

    watch.compared.add("bodydrag")
    if failed:
        raise Failure(f"{len(failed)} things wrong with the body: " + " | ".join(failed))


VAULT_DOOR_IN, VAULT_DOOR_OUT = "000E6485", "000E5F86"   # Vault 11's door from the Mojave (cell 6, 5), and from inside


def scenario_doorahead(host, friend, args, watch):
    """The friend goes out through a door, and the host after them into a cell the mod already runs around the friend:
    at once, then once all the cells round there run, then right behind the friend, so that the cell is attached while
    the host is on the way. The host's own body must be drawn, in third person. First the host goes out alone, as it is
    without us."""
    rows, bad = args.extra.setdefault("own_body", []), []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
    host.lab.ask("farareas on")
    friend.lab.ask(f"coc {VAULT}")
    host.lab.ask("cow WastelandNV 6 5")
    wait_quiet(host, friend, 10)
    host.lab.ask("TapKey 33")   # F: third person
    if not wait_until(lambda: re.search(r"third=\d*1", host.lab.ask("labstate mybody")), 5):
        raise Failure(f"doorahead scenario broken, no result: still first person: {host.lab.ask('labstate mybody')}")

    def through(c, door, what):
        trips = len(re.findall(r"We went (?:through a door )?to place", c.log_text()))
        c.lab.ask(f"activate {door}")
        if not wait_until(lambda: len(re.findall(r"We went (?:through a door )?to place", c.log_text())) > trips, 30):
            raise Failure(f"doorahead scenario broken, no result: the {c.role} didn't go {what}")

    behind = {f"{n / 10:.1f} s behind": n / 10 for n in range(13)}
    for what in ("alone", "at once", "later", *behind):
        if what == "0.0 s behind":   # as in the session: in first person, with the gun out
            host.lab.ask("TapKey 33")
            time.sleep(1)
            host.lab.ask("TapKey 19")
            time.sleep(2)
        through(host, VAULT_DOOR_IN, "in")
        wait_quiet(host, friend, 6)
        since = len(host.log_text())
        ran = lambda: len(re.findall(r"Far cells: cell \S+ \S+ attached around a friend", host.log_text()[since:]))
        if what in behind:
            friend.lab.ask(f"activate {VAULT_DOOR_OUT}")
            time.sleep(behind[what])
        elif what != "alone":
            through(friend, VAULT_DOOR_OUT, "out")
            wanted = 1 if what == "at once" else 9
            if not wait_until(lambda: "cell 6, 5 attached around a friend" in host.log_text()[since:]
                              and ran() >= wanted, 40):
                raise Failure(f"doorahead scenario broken, no result: {ran()} cells ran around the friend, not {wanted}")
        through(host, VAULT_DOOR_OUT, "out")
        wait_quiet(host, friend, 4)
        said = host.lab.ask("labstate mybody")
        handed = "cell 6, 5 is one of the player's grid cells now" in host.log_text()[since:]
        rows.append({"when": what, "is": said, "cells": ran(), "handed": handed})
        print(f"doorahead: {what}: {rows[-1]}", flush=True)
        take_shot(host, args, f"doorahead-{what.replace(' ', '-')}")
        n = dict(re.findall(r"(\w+)=(\S*)", said))
        over = said.partition("over=")[2].split("/")   # what his body hangs from, up to the scene's root
        if what == "alone":
            root = over[-1]
        if what in behind:
            if n["incell"] != "1" or n["arms"] != "1":
                bad.append(f"{what}: he isn't in the scene ({said})")
        elif said == "mybody none" or n["drawn"] == "0" or "*" in "".join(over) or int(n["flags"], 16) & 1:
            bad.append(f"{what}: his body isn't drawn ({said})")
        elif not 0 <= int(n["unseen"]) < 10 or float(n["fade"]) < 0.9 or float(n["faint"]) < 0.9:
            bad.append(f"{what}: his body isn't seen ({said})")
        elif over[-1] != root or n["incell"] != "1":
            bad.append(f"{what}: his body isn't in the scene ({said})")
        if what != "alone":
            through(friend, VAULT_DOOR_IN, "in")
    # what the log says when his own character isn't drawn, in both views, and when he presses the mark key
    for view in ("first", "third"):
        if view == "third":
            host.lab.ask("TapKey 33")
            time.sleep(2)
        since = len(host.log_text())
        time.sleep(3)
        if "Our own character isn't drawn" in host.log_text()[since:]:
            bad.append(f"the log says he isn't drawn when he is ({view} person)")
        since = len(host.log_text())
        host.lab.ask("hidebody on")
        time.sleep(3)
        take_shot(host, args, f"doorahead-hidden-{view}")
        host.lab.ask("hidebody off")
        lines = re.findall(r"Our own character isn't drawn.*", host.log_text()[since:])
        rows.append({"when": f"hidden, {view} person", "log": lines})
        print("doorahead:", rows[-1], flush=True)
        if len(lines) != 1 or f"({view} person)" not in lines[0]:
            bad.append(f"hidden in {view} person, the log said {lines}")
        time.sleep(1)
    watch.compared.add("own body")
    if bad:
        raise Failure(" | ".join(bad))


PALADINS = ("000E2973", "000E2975", "000E2979")   # at Hidden Valley's bunker: their AI wants the weapon out
BROTHERS = PALADINS + ("000E280A", "000E280E", "000A41DA", "000E280F", "000E2808", "0010A6FF")   # others near them


def scenario_paladins(host, friend, args, watch):
    """Both players stand with the Paladins at Hidden Valley. The friend's copies must hold their weapon as the host's
    do, also when the game here wants them out: first with the guard off (it draws them again each time we put them
    away), then with it on."""
    rows, bad = args.extra.setdefault("paladins", []), []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask(f"player.moveto {PALADINS[1]} 200 0 20")
    wait_quiet(host, friend, 15)

    def out(c, ref):
        got = c.lab.ask(f"evalon {ref} IsWeaponOut").split()
        return got and got[-1].startswith("1")
    for guard in ("off", "on"):
        friend.lab.ask(f"weaponwish {guard}")
        time.sleep(5)
        since, asked, seen = len(friend.log_text()), 0, {ref: 0 for ref in BROTHERS}
        end = time.time() + 30
        while time.time() < end:
            for c in (host, friend):
                c.check_alive()
            for ref in BROTHERS:
                if not out(host, ref):   # what their package does now and then: the game here wants it out
                    asked += 1
                    friend.lab.ask(f"on {ref} SetAlert 1")
                    seen[ref] += bool(out(friend, ref))
            time.sleep(1)
        again = len(re.findall(rf"\((?:{'|'.join(BROTHERS)})\): its weapon is out but should be away", friend.log_text()[since:]))
        rows.append({"guard": guard, "asked": asked, "told_again": again, "out_but_not_on_host": seen})
        print("paladins:", rows[-1], flush=True)
    watch.compared.add("weapons out")
    if rows[1]["told_again"] > 3 or max(rows[1]["out_but_not_on_host"].values()) > 3:
        raise Failure(f"the Paladins' weapons are not as on the host: {rows[1]}")
    if rows[0]["told_again"] < 5 or rows[1]["asked"] < 5:
        raise Failure(f"paladins scenario broken, no result: nothing was wrong without the guard either, or nobody was asked: {rows}")


NECK_LONGEST = 35       # a whole one is 23
NECK_BODIES = 5


def neck_of(copy, ref):
    """How far the head is from the top of the back, in this game."""
    b = bones_of(copy, ref)
    return apart(b["Spine2"], b["Head"]) if "Spine2" in b and "Head" in b else None


def scenario_neckstretch(host, friend, args, watch):
    """NPCs lose their heads in the host's game only (copies are never cut). The host's loose head rolls away; the
    friend's whole body must keep its own on its neck."""
    for c in (host, friend):
        c.lab.ask("tgm")
    rows = args.extra["necks"] = []
    for n in range(NECK_BODIES):
        before = set(parse_items(host.lab.ask("labstate npcs")))
        host.lab.ask("player.placeatme 001689C1 1")
        time.sleep(4)
        key = next((k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))
                    if k not in before and k.startswith("npc FF")), None)
        local = key and wait_until(lambda: parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}", {}).get("local"), 15)
        if not local:
            raise Failure("neckstretch scenario broken, no result: the spawned NPC never showed in the friend's game")
        whole = neck_of(friend, local)
        cut = host.lab.ask(f"labcut {key} 1")
        end, longest, off = time.time() + 12, 0.0, 0.0
        while time.time() < end:
            for c in (host, friend):
                c.check_alive()
            longest = max(longest, neck_of(friend, local) or 0)
            off = max(off, neck_of(host, key) or 0)
            time.sleep(0.2)
        rows.append({"body": key, "host": cut, "neck_before": whole and round(whole), "longest_neck": round(longest),
                     "neck_at_the_end": round(neck_of(friend, local) or 0), "hosts_head_away": round(off)})
        print("neckstretch:", rows[-1], flush=True)
        if args.shots:
            head = bones_of(friend, local)["Head"]
            for axis, at in zip("xyz", (head[0] + 50, head[1] + 60, head[2] + 40)):
                friend.lab.ask(f"player.setpos {axis} {at:.0f}")
            time.sleep(1)
            aim_at(friend, head)
            take_shot(friend, args, f"neck-friend-{n + 1}")
    watch.compared.add("necks")
    if not all(r["host"].endswith("0002") for r in rows):   # the head's node stays: only its physics body rolls away
        raise Failure(f"neckstretch scenario broken, no result: no head came off in the host's game: {rows}")
    bad = [r for r in rows if r["longest_neck"] > NECK_LONGEST]
    if bad:
        raise Failure(f"stretched necks in the friend's game: {bad}")


VAULT = "Vault11a"
VAULT_HALL = (1536, -470, 7425)      # the corridor beside the bathroom door
VAULT_CORNER = (1300, -372)          # behind the corner a player went through
VAULT_VOID = (848, -323, 7000)       # outside the rooms, above nothing


def scenario_fellout(host, friend, args, watch):
    """The friend falls out of an interior and the game puts them back at its entrance; the host must stay where he
    is. The other way round too."""
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask(f"coc {VAULT}")
    wait_quiet(host, friend, 10)
    for c in (host, friend):
        put_at(c, VAULT_HALL)
    wait_quiet(host, friend, 3)
    walks = args.extra["corner"] = []
    for name, y in (("into the corner", -372), ("into the corner", -390), ("beside it", -420)):
        friend.lab.ask(f"labwalk {VAULT_CORNER[0]},{y}")
        time.sleep(4)
        friend.lab.ask("labwalk stop")
        walks.append({"walk": name, "y": y, "ends": [round(v) for v in own_place(friend)[1]]})
        print("fellout:", walks[-1], flush=True)
        put_at(friend, VAULT_HALL)
        time.sleep(2)
    for c in (host, friend):
        c.lab.ask("grouptravel on")
    time.sleep(6)
    bad = []
    for faller, stayer in ((friend, host), (host, friend)):
        put_at(stayer, VAULT_HALL)
        time.sleep(6)
        start = own_place(stayer)[1]
        put_at(faller, VAULT_VOID)
        end, back = time.time() + 20, None
        while time.time() < end and not back:
            at = own_place(faller)[1]
            back = at if at[1] > 2000 else None
            time.sleep(0.1)
        if not back:
            raise Failure(f"fellout scenario broken, no result: the {faller.role} was never put back: {at}")
        time.sleep(9)
        moved = math.dist(start, own_place(stayer)[1])
        print(f"fellout: the {faller.role} fell and was put back at {back}; the {stayer.role} moved {moved:.0f}", flush=True)
        if moved > 500:
            bad.append(f"the {faller.role} fell out and the {stayer.role} was moved {moved:.0f} units after them")
    watch.compared.add("fell out")
    if bad:
        raise Failure(" | ".join(bad))


# The Novac motel's stairs (x, y, z): ground, up the stairs, along the balcony. Through the middles of the edges
# between the game's navmesh triangles there, so a straight line from one to the next stays on walkable ground.
STAIRS_ROUTE = [(23212, -31423, 6982), (23232, -31364, 6982), (23232, -31163, 6982), (23097, -31053, 6984),
                (23052, -31154, 6984), (23030, -31204, 6984), (22988, -31366, 7106), (22928, -31506, 7227),
                (22910, -31564, 7231), (22882, -31556, 7231), (22825, -31556, 7234), (22790, -31406, 7233),
                (22829, -31330, 7230), (22875, -31260, 7233), (22897, -31150, 7235), (22926, -31027, 7233),
                (22976, -30951, 7233), (23039, -30805, 7233)]
STAIRS_FLAT = STAIRS_ROUTE[:3] + STAIRS_ROUTE[1::-1]
STAIRS_WATCHER = (23400, -31400, 6990)   # beside the route, not on it
STAIRS_GROUND = 6985
HALF_FLOOR = 120.0   # the two floors are 246 apart; a character on the stairs behind its player is off by less
WRONG_FLOOR_SECONDS = 2.0   # how long a character may be off by more than that
STAIRS_LAGS = ("off", "120 2")   # one per run, in turn


class FloorWatch:
    """How long a friend's character stays more than half a floor above or below its player."""

    def __init__(self):
        self.longest = self.total = 0.0
        self.worst = 0.0
        self.since = self.last = None
        self.recent = []
        self.path = []   # from 2 s before it first left its player's floor to 1 s after: (s, character, player)

    def add(self, pos, want, now):
        if not self.path or now < self.path_until:
            self.recent.append((now, [round(v) for v in pos], [round(v) for v in want]))
            self.recent = [r for r in self.recent if r[0] > now - 3]
            if not self.path and abs(pos[2] - want[2]) > HALF_FLOOR:
                self.path, self.path_until = True, now + 1
        elif self.path is True:
            self.path = [(round(t - self.path_until + 1, 2), a, b) for t, a, b in self.recent]
        apart = pos[2] - want[2]
        if abs(apart) > abs(self.worst):
            self.worst = apart
        if abs(apart) > HALF_FLOOR:
            if self.since is None:
                self.since = now
            else:
                self.total += now - self.last
            self.longest = max(self.longest, now - self.since)
        else:
            self.since = None
        self.last = now


def standin_of(copy):
    """The friend's character in this game: its row, where it is and where its player says they are."""
    row = next((v for k, v in parse_items(copy.lab.ask("labstate standins")).items() if k.startswith("standin ")), None)
    if not row or "want" not in row:
        raise Failure(f"stairs scenario: no friend's character in the {copy.role}'s game")
    return row, [float(v) for v in row["pos"].split(",")], [float(v) for v in row["want"].split(",")]


def put_backs(copy):
    """(times put back for height, times put back in all) for the friend's character, from the log so far."""
    text = copy.log_text()
    return (len(re.findall(r"'s character: on another floor", text)),
            sum(int(n) for n in re.findall(r"'s character: off by .*?put back (\d+) times", text)))


def walk_and_watch(walker, watcher, route, what, stand=3.0):
    """The walker walks the route and stands still at its end; the watcher's copy of them is followed throughout."""
    w = FloorWatch()
    before = put_backs(watcher)
    walker.lab.ask("labwalk " + " ".join(f"{x},{y}" for x, y, _ in route))
    end = time.time() + 25
    arrived = None
    while arrived is None or time.time() < arrived + stand:
        for c in (walker, watcher):
            c.check_alive()
        said = walker.lab.ask("labwalk")
        if arrived is None and said.startswith("arrived"):
            arrived = time.time()
        if arrived is None and time.time() > end:
            # snagged on something: put at the end, so the next walk starts right; the run fails at its end
            walker.lab.ask("labwalk stop")
            put_at(walker, route[-1])
            time.sleep(2)
            return {"what": what, "snagged": said, "longest_wrong_floor": round(w.longest, 1),
                    "worst_height": round(w.worst), "height_put_backs": put_backs(watcher)[0] - before[0]}
        _, pos, want = standin_of(watcher)
        w.add(pos, want, time.time())
        time.sleep(0.05)
    z = float(said.split("pos=")[1].split(",")[2])
    if abs(z - route[-1][2]) > HALF_FLOOR:
        raise Failure(f"stairs scenario: the {walker.role} itself is at height {z:.0f} after {what}, "
                      f"not {route[-1][2]}")
    return {"what": what, "longest_wrong_floor": round(w.longest, 1), "worst_height": round(w.worst),
            "height_put_backs": put_backs(watcher)[0] - before[0]}


def put_at(copy, spot):
    """Our player to a spot in the loaded area ("coop goto:" can't be used here: the console splits it at a minus)."""
    for axis, v in zip("xyz", (spot[0], spot[1], spot[2] + 15)):
        copy.lab.ask(f"player.setpos {axis} {v}")


def scenario_stairs(host, friend, args, watch):
    """Each player in turn walks up the Novac motel's stairs, along the balcony and down again (every other run
    with lag); the other game's copy of them must be on the same floor. Then the copy is put on the floor below by hand
    (what cutting a corner on the stairs does) and must come back up."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        print(f"{c.role} to Novac:", c.lab.ask("cow WastelandNV 5 -8"), flush=True)
    wait_quiet(host, friend, 15)
    walks = args.extra["walks"] = []
    drops = args.extra["dropped_a_floor"] = []
    up, down = STAIRS_ROUTE, STAIRS_ROUTE[::-1]
    for walker, watcher in ((friend, host), (host, friend)):
        put_at(watcher, STAIRS_WATCHER)
        put_at(walker, STAIRS_ROUTE[0])
        wait_quiet(host, friend, 5)
        for lag in (STAIRS_LAGS[(args.run_number - 1) % len(STAIRS_LAGS)],):
            for c in (host, friend):
                c.lab.ask(f"coop fakelag {lag}")
            for route, way in ((STAIRS_FLAT, "on the flat"), (up, "up")):
                walks.append(walk_and_watch(walker, watcher, route, f"{walker.role} {way}, lag {lag}"))
                print("  ", walks[-1], flush=True)
            row, pos, _ = standin_of(watcher)
            watcher.lab.ask(f"on {row['ref']} setpos z {STAIRS_GROUND}")
            w = FloorWatch()
            end = time.time() + 4
            while time.time() < end:
                watcher.check_alive()
                _, pos, want = standin_of(watcher)
                w.add(pos, want, time.time())
                time.sleep(0.05)
            drops.append({"walker": walker.role, "lag": lag, "longest_wrong_floor": round(w.longest, 1),
                          "height_after": round(pos[2] - want[2])})
            print("   dropped:", drops[-1], flush=True)
            walks.append(walk_and_watch(walker, watcher, down, f"{walker.role} down, lag {lag}"))
            print("  ", walks[-1], flush=True)
    for c in (host, friend):
        c.lab.ask("coop fakelag off")
    args.extra["put_backs"] = {c.role: put_backs(c) for c in (host, friend)}
    watch.compared.add("floors")
    wrong = [w["what"] for w in walks if w["longest_wrong_floor"] > WRONG_FLOOR_SECONDS]
    stuck = [f"{d['walker']}, lag {d['lag']}" for d in drops if d["longest_wrong_floor"] > WRONG_FLOOR_SECONDS]
    flat = [w["what"] for w in walks if "flat" in w["what"] and w["height_put_backs"]]
    snagged = [w["what"] for w in walks if "snagged" in w]
    if wrong or stuck or flat or snagged:
        raise Failure(f"stairs scenario: walks not finished: {snagged}; on the wrong floor while walking: {wrong}; left on the floor below: {stuck}; "
                      f"put back for height on flat ground: {flat}")


ROOM_CELL = "NovacPlayersRoom"   # the motel room upstairs; its door opens onto the balcony
ROOM_DOOR = "000B97D6"   # its outside, on the balcony
WASTELAND = "000DA726"
STAIRS_BALCONY = (22897, -31150, 7235)   # on the route, a few steps from that door
STAIRS_UNDER = (22829, -31330, 6985)   # on the ground, right under the balcony


def own_place(copy):
    """Where this game's own player is: (space, [x, y, z])."""
    me = next(v for k, v in parse_items(copy.lab.ask("labstate npcs")).items() if k.startswith("me "))
    return me["space"], [float(v) for v in me["pos"].split(",")]


def must_be_at(copy, z, what):
    """Without this a player who fell or never left a room looks like a character on the wrong floor."""
    space, pos = own_place(copy)
    if space != WASTELAND or abs(pos[2] - z) > HALF_FLOOR:
        raise Failure(f"stairsplay scenario broken, no result: the {copy.role}'s own player is at {pos} in {space} {what}")


def watch_floor(copies, seconds, until=None):
    """Each game's copy of the other player, for this long: {role: FloorWatch}. A game still loading is left out."""
    seen = {c.role: FloorWatch() for c in copies}
    end = time.time() + seconds
    while time.time() < end:
        for c in copies:
            c.check_alive()
            row = next((v for k, v in parse_items(c.lab.ask("labstate standins")).items()
                        if k.startswith("standin ")), None)
            if row and "want" in row and row.get("space") == row.get("wantspace"):
                seen[c.role].add([float(v) for v in row["pos"].split(",")],
                                 [float(v) for v in row["want"].split(",")], time.time())
        if until and until():
            end, until = min(end, time.time() + 3), None
        time.sleep(0.05)
    return seen


def scenario_stairsplay(host, friend, args, watch):
    """The Novac motel's stairs as two players use them; nothing is put on the wrong floor by hand. Coming out of the
    room upstairs while the other is on the balcony, and the other way round; climbing and coming down together; one
    walking along the balcony over the other's head."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask("cow WastelandNV 5 -8")
    wait_quiet(host, friend, 15)
    lag = STAIRS_LAGS[(args.run_number - 1) % len(STAIRS_LAGS)]
    for c in (host, friend):
        c.lab.ask(f"coop fakelag {lag}")
    seen = args.extra["seen"] = []

    def note(what, watches):
        for role, w in watches.items():
            seen.append({"what": what, "in_the_game_of": role, "lag": lag, "longest_wrong_floor": round(w.longest, 1),
                         "worst_height": round(w.worst), "seen": w.last is not None})
            print("  ", seen[-1], flush=True)

    def walk(copy, route):
        copy.lab.ask("labwalk " + " ".join(f"{x},{y}" for x, y, _ in route))

    def arrived(*copies):
        return all(c.lab.ask("labwalk").startswith("arrived") for c in copies)

    for one, other in ((host, friend), (friend, host)):
        put_at(other, STAIRS_BALCONY)
        one.lab.ask(f"coc {ROOM_CELL}")
        wait_quiet(host, friend, 6)
        one.lab.ask(f"player.moveto {ROOM_DOOR}")
        note(f"{one.role} comes out onto the balcony, {other.role} is there", watch_floor((one, other), 12))
        must_be_at(one, STAIRS_BALCONY[2], "after coming out")
        put_at(other, STAIRS_ROUTE[0])
        one.lab.ask(f"coc {ROOM_CELL}")
        wait_quiet(host, friend, 6)
        walk(other, STAIRS_ROUTE)
        wait_quiet(host, friend, 10)
        one.lab.ask(f"player.moveto {ROOM_DOOR}")
        note(f"{one.role} comes out, {other.role} climbed the stairs meanwhile", watch_floor((one, other), 10))
        must_be_at(one, STAIRS_BALCONY[2], "after coming out again")
        must_be_at(other, STAIRS_BALCONY[2], "after climbing alone")
        for first, second in ((one, other), (other, one)):
            for route, way in ((STAIRS_ROUTE, "up"), (STAIRS_ROUTE[::-1], "down")):
                put_at(first, route[1])
                put_at(second, route[0])
                time.sleep(2)
                walk(first, route[1:])
                walk(second, route[:-1])
                note(f"{way} together, {first.role} first",
                     watch_floor((one, other), 25, lambda: arrived(one, other)))
                for c in (one, other):
                    must_be_at(c, route[-1][2], f"after going {way} together, {first.role} first")
        put_at(other, STAIRS_UNDER)
        put_at(one, STAIRS_ROUTE[8])
        time.sleep(2)
        walk(one, STAIRS_ROUTE[8:])
        note(f"{one.role} walks over {other.role}'s head", watch_floor((other,), 20, lambda: arrived(one)))
        must_be_at(one, STAIRS_BALCONY[2], "after walking overhead")
        must_be_at(other, STAIRS_GROUND, "under the balcony")
    for c in (host, friend):
        c.lab.ask("labwalk stop")
        c.lab.ask("coop fakelag off")
    args.extra["put_backs"] = {c.role: put_backs(c) for c in (host, friend)}
    watch.compared.add("floors")
    unseen = [f"{s['what']} ({s['in_the_game_of']}'s game)" for s in seen if not s["seen"]]
    if unseen:
        raise Failure(f"stairsplay scenario broken, no result: the other player's character never seen: {unseen}")
    wrong = [f"{s['what']} ({s['in_the_game_of']}'s game)" for s in seen if s["longest_wrong_floor"] > WRONG_FLOOR_SECONDS]
    if wrong:
        raise Failure(f"stairsplay scenario: a character on the wrong floor: {wrong}")


STAIRS_ROUNDS = 5
LOOK_EVERY = 0.35   # seconds later into the climb for each picture
LOOK_CLIMBS = 14
STAIRS_LOOK_END = 10   # the visual check's climb ends here, on the balcony over the stairs' foot, in view from beside them


def look(watcher, args, label, seen_from):
    """One screenshot of the other player's character, our player turned to it. A screenshot stops the game for about
    half a second, and past 250 ms the character's own AI takes its legs, so there is one a walk: what it shows is
    from before the stop. Returns where the character and its player were, and the longest frame before it."""
    row, pos, want = standin_of(watcher)
    watcher.lab.ask(f"labface 14 {row['ref']}")
    before = set(watcher.folder.glob("ScreenShot*.bmp"))
    slow = max(map(int, re.findall(r"Hitch: a frame took (\d+) ms", watcher.log_text()[seen_from:])), default=0)
    watcher.lab.ask("TapKey 183")
    end = time.time() + 5
    while time.time() < end and not (made := set(watcher.folder.glob("ScreenShot*.bmp")) - before):
        time.sleep(0.1)
    if made:
        time.sleep(1)   # written in full
        shutil.move(str(made.pop()), str(args.out_dir / f"{label}.bmp"))
        return [round(v) for v in pos], [round(v) for v in want], slow
    return None


def look_at_stairs(walker, watcher, args):
    """For people to look at, from beside the stairs: the walker's character climbs them with lag, over and over, with
    one screenshot a climb, each later into it; then it is set on the floor below by hand and corrected."""
    route = STAIRS_ROUTE[:STAIRS_LOOK_END]
    put_at(watcher, STAIRS_WATCHER)
    bring_to_front(watcher.pid)
    time.sleep(4)
    watcher.lab.ask("CloseAllMenus")
    watcher.lab.ask("player.setangle x -8")   # up a little: the balcony is over our head
    good = True

    def note(part, n, after, got):
        print(f"   LOOK {watcher.role}'s game, {part} {n:02d}, {after:.2f} s: "
              + (f"character {got[0]}, player {got[1]}, longest frame before {got[2]} ms" if got else "no picture"),
              flush=True)
        return got is not None and got[2] < 250

    for n in range(LOOK_CLIMBS):
        put_at(walker, route[0])
        time.sleep(2)
        seen_from, start = len(watcher.log_text()), time.time()
        walker.lab.ask("labwalk " + " ".join(f"{x},{y}" for x, y, _ in route))
        time.sleep(max(0.0, start + n * LOOK_EVERY - time.time()))
        after = time.time() - start
        good &= note("climb", n, after, look(watcher, args, f"look-{watcher.role}s-game-climb-{n:02d}", seen_from))
        end = time.time() + 15
        while time.time() < end and not walker.lab.ask("labwalk").startswith("arrived"):
            time.sleep(0.1)
        must_be_at(walker, route[-1][2], "after a climb for the screenshots")
    for n, wait in enumerate((0.0, 0.3, 0.6, 1.0, 2.0)):
        time.sleep(3)
        row, _, _ = standin_of(watcher)
        seen_from, start = len(watcher.log_text()), time.time()
        watcher.lab.ask(f"on {row['ref']} setpos z {STAIRS_GROUND}")
        time.sleep(max(0.0, start + wait - time.time()))
        after = time.time() - start
        good &= note("correction", n, after,
                     look(watcher, args, f"look-{watcher.role}s-game-correction-{n:02d}", seen_from))
    return good


def scenario_stairspair(host, friend, args, watch):
    """Both climb the Novac motel's stairs together and come down again, over and over, each going first in turn."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask("cow WastelandNV 5 -8")
    wait_quiet(host, friend, 15)
    lag = STAIRS_LAGS[(args.run_number - 1) % len(STAIRS_LAGS)]
    for c in (host, friend):
        c.lab.ask(f"coop fakelag {lag}")
    seen = args.extra["seen"] = []
    for n in range(STAIRS_ROUNDS):
        for first, second in ((host, friend), (friend, host)):
            for route, way in ((STAIRS_ROUTE, "up"), (STAIRS_ROUTE[::-1], "down")):
                put_at(first, route[1])
                put_at(second, route[0])
                time.sleep(2)
                for c, part in ((first, route[1:]), (second, route[:-1])):
                    c.lab.ask("labwalk " + " ".join(f"{x},{y}" for x, y, _ in part))
                watches = watch_floor((host, friend), 25, lambda: all(
                    c.lab.ask("labwalk").startswith("arrived") for c in (host, friend)))
                for c in (host, friend):
                    must_be_at(c, route[-1][2], f"after going {way} together, {first.role} first")
                for role, w in watches.items():
                    row = {"round": n + 1, "way": way, "first": first.role, "in_the_game_of": role, "lag": lag,
                           "longest_wrong_floor": round(w.longest, 1), "worst_height": round(w.worst),
                           "seen": w.last is not None}
                    print("  ", row, flush=True)
                    if w.path and w.path is not True:
                        print("   PATH", w.path[::3], flush=True)
                    seen.append(row)
    if args.shots:
        for c in (host, friend):
            c.lab.ask("coop fakelag 120 2")
        looked = [look_at_stairs(walker, watcher, args) for walker, watcher in ((friend, host), (host, friend))]
        if not all(looked):
            print("   LOOK: some screenshots are missing, or were taken after a long frame", flush=True)
    for c in (host, friend):
        c.lab.ask("labwalk stop")
        c.lab.ask("coop fakelag off")
    args.extra["put_backs"] = {c.role: put_backs(c) for c in (host, friend)}
    watch.compared.add("floors")
    if not all(s["seen"] for s in seen):
        raise Failure("stairspair scenario broken, no result: a player's character was never seen on a walk")
    wrong = [s for s in seen if s["longest_wrong_floor"] > WRONG_FLOOR_SECONDS]
    print(f"   SUMMARY {len(wrong)} of {len(seen)} walks on the wrong floor; put back {args.extra['put_backs']}", flush=True)
    if wrong:
        raise Failure(f"stairspair scenario: a character on the wrong floor on {len(wrong)} of {len(seen)} walks")


FLOOR_SUNK = 5.0      # units an item may lie lower in one game than in the other before it counts as in the floor
BODY_SUNK = 15.0     # units a dead body's bones may be below where its feet stood
FLOOR_FACING = {"host": 178.3, "friend": 178.3}   # as the start save faces, for builds that can't tell
FLOOR_KINDS = ("000E9C3B", "00004333", "000CD53A", "0000434F", "0000421C")   # long and short guns, a bat


def scenario_deadgun(host, friend, args, watch):
    """A body has the same weapon on in both games. In the host's game most weapons fall from the body at death and
    some stay on, so NPCs are killed until two have kept theirs (12 at most)."""
    failed, bodies = [], []
    args.extra["dead_guns"] = bodies

    def held(c, ref):
        return c.lab.ask(f"labstate held {ref}")

    def nodes_of(c, ref):
        return c.lab.ask(f"labstate weaponnodes {ref}")

    def place(c):
        me = next((v for k, v in read_state(c, []).items() if k.startswith("me ")), {})
        return [float(v) for v in me["pos"].split(",")]

    for c in (host, friend):
        c.lab.ask("tgm")
    friend.lab.ask(f"player.setpos x {place(friend)[0] + 110:.0f}")   # neither stands in the other's view
    time.sleep(3)
    while len(bodies) < 12 and sum(b["kept"] for b in bodies) < 2:
        n = len(bodies) + 1
        before = set(parse_items(host.lab.ask("labstate npcs")))
        host.lab.ask("player.placeatme 001689C1 1")
        time.sleep(4)
        key = next((k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))
                    if k not in before and k.startswith("npc FF")), None)
        local = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}", {}).get("local")
        if not key or not local:
            raise Failure(f"deadgun scenario: NPC {n} wasn't seen in both games")
        alive = (held(host, key), held(friend, local))
        nodes = [("alive", nodes_of(host, key), nodes_of(friend, local))]
        host.lab.ask(f"on {key} kill")
        time.sleep(8)
        dead = (held(host, key), held(friend, local))
        nodes.append(("dead", nodes_of(host, key), nodes_of(friend, local)))
        for when, h, f in nodes:
            print(f"deadgun: body {n} {when} NODES host {h}\ndeadgun: body {n} {when} NODES friend {f}", flush=True)
        kept = not dead[0].endswith("00000000")
        # worn, and its model on the body and drawn: the picture alone can't tell when the body lies on it
        shown = [bool(re.search(rf"\({dead[0].split()[1]}\)' on 'Weapon' hidden=0", at)) for at in nodes[-1][1:]]
        good = dead[0] == dead[1] and (not kept or all(shown))
        bodies.append({"alive": alive, "dead": dead, "kept": kept, "shown": shown, "same": good})
        print(f"deadgun: {'' if good else 'FAILED '}body {n}: alive host {alive[0]}, friend {alive[1]}; dead host "
              f"{dead[0]}, friend {dead[1]}", flush=True)
        if not good:
            failed.append(f"body {n}: host {dead[0]}, friend {dead[1]}, model shown {shown}")
        if kept and getattr(args, "shots", False):
            for c, ref in ((host, key), (friend, local)):
                at = next(iter(bones_of(c, ref).values()), None)
                view = max(12.0, min(75.0, 75.0 * 130 / max(apart(at, place(c)), 1.0))) if at else 75.0
                c.lab.ask(f"fov {view:.0f}")
                if c.lab.ask(f"lablook {ref}") == "looking":
                    time.sleep(0.7)
                    take_shot(c, args, f"deadgun {n} {c.role}")
                c.lab.ask("fov 75")
    if not any(b["kept"] for b in bodies):
        raise Failure(f"deadgun scenario: none of {len(bodies)} bodies kept its weapon in the host's game, so nothing "
                      "was tested")
    watch.compared.add("deadgun")
    if failed:
        raise Failure("bodies with another weapon on for the friend: " + " | ".join(failed))


def scenario_floorclip(host, friend, args, watch):
    """Nothing ends up in the floor. Items of awkward shapes, dropped by the friend, carried by the friend and dropped by
    the host, lie as high in one game as in the other, the host's looked at first; a body lies on the ground it stood
    on in both."""
    failed, steps = [], []
    args.extra["floor_steps"] = steps

    def note(what, wrong, **more):
        steps.append({"step": what, **more, **({"problems": wrong} if wrong else {})})
        print(f"floorclip: {'FAILED ' if wrong else ''}{what}: {wrong or 'good'} {more or ''}", flush=True)
        failed.extend(f"{what}: {w}" for w in wrong)

    def spots(ref, base):
        """The host's item in each game, or None: (host's, friend's)."""
        return [next((at for h, at in lying_items(c, base).values() if h == ref), None) for c in (host, friend)]

    def ref_of_kind(c, base, host_ref):
        return next((r for r, (h, _) in lying_items(c, base).items() if h == host_ref), None)

    def level(ref, base, dropper, seconds=12.0):
        """Waits for it to lie still: what is wrong, and how much lower the other game shows it than the dropper's."""
        end, last, since = time.time() + seconds, None, time.time()
        while time.time() < end:
            host.check_alive()
            friend.check_alive()
            now = spots(ref, base)
            if None in now or not last or None in last or max(apart(a, b) for a, b in zip(now, last)) > PLACE_STILL:
                since = time.time()
            last = now
            if time.time() - since > 3:
                break
            time.sleep(0.4)
        if None in last:
            return [f"it isn't there for the {'host' if last[0] is None else 'friend'}"], None
        lower = (last[1][2] - last[0][2]) * (1 if dropper is friend else -1)
        return ([f"it lies {lower:.0f} units lower for the {'host' if dropper is friend else 'friend'}: host "
                 f"{last[0]}, friend {last[1]}"] if lower > FLOOR_SUNK else []), round(lower, 1)

    for c in (host, friend):
        c.lab.ask("tgm")
        for base in FLOOR_KINDS:
            c.lab.ask(f"player.additem {base} 3")
    time.sleep(3)
    # carrying turns the player: turned back before each drop, or the next ones go over the ledge and out of reach
    def heading(c):
        now = re.search(r"faces (-?[0-9.]+)", c.lab.ask("labturn 0"))
        return float(now[1]) if now else None

    faced = {c.role: heading(c) for c in (host, friend)}
    print("floorclip: facing", faced, flush=True)

    def turn_back(c):
        if faced[c.role] is None:   # a build that can't tell the heading: the start save's
            c.lab.ask(f"player.setangle z {FLOOR_FACING[c.role]}")
        else:
            c.lab.ask(f"labturn {faced[c.role] - heading(c):.1f}")

    def pictures(what, refs, base=None):
        """--shots: how it lies in each game, seen by its own player, who zooms in on an item that lies further off
        (moving the player there reloads the land around them)."""
        if not getattr(args, "shots", False):
            return
        for c, ref in zip((host, friend), refs):
            if not ref:
                continue
            view = 75.0
            if base:
                me = next((v for k, v in read_state(c, []).items() if k.startswith("me ")), {})
                at = lying_items(c, base).get(ref, (None, None))[1]
                if at and "pos" in me:
                    away = apart(at, [float(v) for v in me["pos"].split(",")])
                    view = max(8.0, min(75.0, 75.0 * 160 / max(away, 1.0)))
                    print(f"  {what}: {away:.0f} units from the {c.role}, field of view {view:.0f}", flush=True)
            if view < 75:
                c.lab.ask(f"fov {view:.0f}")
            if c.lab.ask(f"lablook {ref}") == "looking":
                time.sleep(0.7)
                take_shot(c, args, f"{what} {c.role}")
            if view < 75:
                c.lab.ask("fov 75")

    for base in FLOOR_KINDS:
        for who in (friend, host):
            turn_back(who)
            time.sleep(0.3)
            before = {h for h, _ in lying_items(host, base).values()}
            who.lab.ask(f"player.drop {base} 1")
            ref, end = None, time.time() + 8
            while not ref and time.time() < end:
                time.sleep(0.3)
                ref = next((r for r in lying_items(host, base) if r not in before), None)
            if not ref:
                note(f"{who.role} drops {base}", ["it never lay in the host's game"])
                continue
            time.sleep(2)
            wrong, lower = level(ref, base, who)
            note(f"{who.role} drops {base}", wrong, lower=lower)
            pictures(f"{base} dropped by the {who.role}", (ref, ref_of_kind(friend, base, ref)), base)
            if who is not friend:
                continue
            mine = next((r for r, (h, _) in lying_items(friend, base).items() if h == ref), None)
            if not mine or take_hold(friend, mine) != "carrying":
                note(f"friend carries {base}", ["it couldn't be picked up to carry"])
                continue
            for _ in range(5):
                friend.lab.ask("labturn 10")
                time.sleep(0.4)
            friend.lab.ask("labletgo")
            time.sleep(3)
            wrong, lower = level(ref, base, friend)
            note(f"friend carries {base}", wrong, lower=lower)
            pictures(f"{base} carried by the friend", (ref, ref_of_kind(friend, base, ref)), base)

    for n in range(3):
        before = set(parse_items(host.lab.ask("labstate npcs")))
        host.lab.ask("player.placeatme 001689C1 1")
        time.sleep(4)
        key = next((k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))
                    if k not in before and k.startswith("npc FF")), None)
        local = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {key}", {}).get("local")
        stood = bones_of(host, key) if key else {}
        if not key or not local or "L Foot" not in stood:
            note(f"body {n + 1}", ["the NPC wasn't seen standing in both games"])
            continue
        ground = min(stood["L Foot"][2], stood["R Foot"][2])
        host.lab.ask(f"on {key} kill")
        time.sleep(10)
        wrong = []
        for who, ref in ((host, key), (friend, local)):
            bones = bones_of(who, ref)
            low = min((p[2] for p in bones.values()), default=None)
            if low is None:
                wrong.append(f"no body for the {who.role}")
            elif low < ground - BODY_SUNK:
                wrong.append(f"a bone is {ground - low:.0f} units under the ground for the {who.role}")
        note(f"body {n + 1}", wrong)
        print(f"floorclip: body {n + 1} holds, host: {host.lab.ask(f'labstate box {key}')}", flush=True)
        print(f"floorclip: body {n + 1} holds, friend: {friend.lab.ask(f'labstate box {local}')}", flush=True)
        pictures(f"body {n + 1}", (key, local))
        print(f"floorclip: body {n + 1} holds, friend, once aimed at: {friend.lab.ask(f'labstate box {local}')}",
              flush=True)

    sank = [int(m.group(1)) for c in (host, friend)
            for m in [re.search(r"sank=(\d+)", c.lab.ask("labstate itemmoves"))] if m]
    args.extra["floor_sank"] = sank

    # the host saves and loads, the friend follows: what lay on the floor still lies there, in both games
    def lying():
        return {base: {h: at for h, at in lying_items(host, base).values()} for base in FLOOR_KINDS}

    lay = lying()
    soak_save_load(host, friend, args, watch, "nvtest-floor")
    for c in (host, friend):
        c.lab.ask("tgm")
    time.sleep(12)
    for base, items in lay.items():
        wrong = []
        for ref, at in items.items():
            for c, now in zip((host, friend), spots(ref, base)):
                if not now:
                    wrong.append(f"{ref} isn't there for the {c.role}")
                elif at[2] - now[2] > FLOOR_SUNK:
                    wrong.append(f"{ref} lies {at[2] - now[2]:.0f} units lower for the {c.role}: {at}, now {now}")
        note(f"{base} after a load", wrong, items=len(items))
        for ref in list(items)[:1]:
            pictures(f"{base} after a load", (ref, ref_of_kind(friend, base, ref)), base)
    watch.compared.add("floorclip")
    if failed:
        raise Failure(f"{len(failed)} things in the floor: " + " | ".join(failed))


def scenario_floormany(host, friend, args, watch):
    """floorclip's drops in numbers, for a fault that comes once in many: the friend drops 40 items all around, and no
    game shows one lower than the other, before or after the host saves and loads."""
    turns = range(0, 360, 45)
    friend.lab.ask("tgm")
    host.lab.ask("tgm")
    for base in FLOOR_KINDS:
        friend.lab.ask(f"player.additem {base} {len(turns)}")
    time.sleep(3)

    def places(c):
        return {h: (base, at) for base in FLOOR_KINDS for h, at in lying_items(c, base).values()}

    def compare(when, old=None):
        h, f = places(host), places(friend)
        wrong, gaps = [], []
        for ref, (base, _) in (old or h).items():
            if ref not in h or ref not in f:
                wrong.append(f"{base} {ref} isn't there for the {'host' if ref not in h else 'friend'}")
                continue
            # between the games, not with before the load: the items lie on each other, and a pile settles anew
            low = f[ref][1][2] - h[ref][1][2]
            gaps.append(abs(low))
            if abs(low) > FLOOR_SUNK:
                wrong.append(f"{base} {ref} lies {abs(low):.0f} units lower for the {'host' if low > 0 else 'friend'}")
        print(f"floormany: {when}: {len(gaps)} items, {len(wrong)} wrong, most {max(gaps, default=0):.0f} units "
              f"lower {wrong}", flush=True)
        args.extra[f"floormany {when}"] = {"items": len(gaps), "wrong": wrong}
        return h, wrong

    there = set(places(host))
    for turn in turns:
        friend.lab.ask(f"player.setangle z {turn}")
        for base in FLOOR_KINDS:
            friend.lab.ask(f"player.drop {base} 1")
            time.sleep(1.2)
        host.check_alive()
        friend.check_alive()
    time.sleep(12)
    lay, wrong = compare("dropped")
    lay = {ref: v for ref, v in lay.items() if ref not in there}
    if len(lay) < 30:
        raise Failure(f"floormany scenario: only {len(lay)} of 40 items lay in the host's game")
    soak_save_load(host, friend, args, watch, "nvtest-floor")
    time.sleep(15)
    wrong += compare("after a load", lay)[1]
    watch.compared.add("floormany")
    if wrong:
        raise Failure(f"{len(wrong)} of {len(lay)} items lower in one game: " + " | ".join(wrong))


LEFT_BEHIND_SECONDS = 2.0   # how long a character may stay in a place its player has left
LEFT_BEHIND_CELLS = ("RepconHQ01", "RepconHQ02")


def left_behind(rows, me_space):
    """Friends' characters standing in this player's place although their player is somewhere else."""
    return [k for k, v in rows.items() if k.startswith("standin ") and v.get("space") == me_space
            and v.get("wantspace") != me_space]


def scenario_leftbehind(host, friend, args, watch):
    """Both are in one interior; each in turn goes to another one and comes back, with the host's far areas on or
    off (by run). While they are apart, neither may see the other's character left in their own room; when they are
    together again, both must see it there."""
    far = "on" if args.run_number % 2 else "off"
    host.lab.ask(f"farareas {far}")
    home, other = LEFT_BEHIND_CELLS
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask(f"coc {home}")
    wait_quiet(host, friend, 8)
    trips = args.extra["trips"] = []
    for goer, stayer in ((host, friend), (friend, host)) * 2:
        for cell, together in ((other, False), (home, True)):
            goer.lab.ask(f"coc {cell}")
            start = time.time()
            since, longest, seen = None, 0.0, False
            while time.time() < start + 7:
                for c in (host, friend):
                    c.check_alive()
                me = parse_items(stayer.lab.ask("labstate npcs"))
                space = next(v["space"] for k, v in me.items() if k.startswith("me "))
                rows = parse_items(stayer.lab.ask("labstate standins"))
                if left_behind(rows, space):
                    since = since or time.time()
                    longest = max(longest, time.time() - since)
                else:
                    since = None
                seen = any(v.get("space") == v.get("wantspace") == space for v in rows.values())
                time.sleep(0.1)
            if (own_place(goer)[0] == own_place(stayer)[0]) != together:
                raise Failure(f"leftbehind scenario broken, no result: the {goer.role} did not get to {cell}")
            trips.append({"goes": goer.role, "to": cell, "far_areas": far, "left_behind_for": round(longest, 1),
                          "seen_at_the_end": seen, "should_be_seen": together})
            print("  ", trips[-1], flush=True)
    watch.compared.add("left behind")
    bad = [t for t in trips if t["left_behind_for"] > LEFT_BEHIND_SECONDS or t["seen_at_the_end"] != t["should_be_seen"]]
    if bad:
        raise Failure(f"leftbehind scenario: {bad}")


AGGRO_BASE = "001689C1"
AGGRO_SPOT = (-18, 3)
AGGRO_TURNS = 6.0   # seconds an enemy gets to turn to the player it should fight
AGGRO_SHARE = 0.7   # share of the time after that it must stay with them


def aggro_verdict(seen, want, turns=AGGRO_TURNS, share=AGGRO_SHARE):
    """What is wrong with whom an enemy fought: seen is [(seconds, target)] and want the target it should turn to."""
    first = next((t for t, target in seen if target == want), None)
    if first is None:
        return f"never went for {want}: {aggro_shares(seen)}"
    if first > turns:
        return f"went for {want} only after {first:.0f} s"
    after = [target for t, target in seen if t >= first]
    kept = after.count(want) / len(after)
    return "" if kept >= share else f"kept to {want} only {kept:.0%} of the time after turning: {aggro_shares(seen)}"


def aggro_still_on(seen, who, after):
    """The one who is down is left alone from so many seconds on."""
    late = [t for t, target in seen if t > after and target == who]
    return f"on {who}, who is down, {len(late)} times after {after:.0f} s (last at {late[-1]:.0f} s)" if late else ""


def aggro_shares(seen):
    names = [target for _, target in seen]
    return ", ".join(f"{n} {names.count(n) / len(names):.0%}" for n in sorted(set(names)))


def aggro_fighting(seen):
    """Only the looks at which it fought someone: moving the players about makes it lose them for a while, on main too."""
    return [(t, target) for t, target in seen if target != "none"]


def aggro_flips(seen):
    names = [target for _, target in seen if target != "none"]
    return sum(a != b for a, b in zip(names, names[1:]))


def scenario_aggro(host, friend, args, watch):
    """Whom an enemy goes for when the player it fights goes down, and when one has drawn it and the other shoots it
    or stands closer, in both directions. The host spawns one tough convict at a time where nothing else is; both
    players are kept at set distances from it. Hits go the way real ones do: the host's through its noted hits, the friend's to the host."""
    copies = {"host": host, "friend": friend}
    fid = friend_player_id(friend)
    target_of = {"host": "host", "friend": f"player {fid}"}
    failed, results = [], {}
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        c.lab.ask(f"cow WastelandNV {AGGRO_SPOT[0]} {AGGRO_SPOT[1]}")
    sample(host, friend, args, watch, 8)

    def clear(keep=""):
        """Nobody else in the fight: characters wander in, Victor among them."""
        for k, v in parse_items(host.lab.ask("labstate npcs")).items():
            if k.startswith("npc ") and v.get("dead") == "0" and k != f"npc {keep}":
                host.lab.ask(f"on {k.split(' ', 1)[1]} disable")

    def new_enemy():
        clear()
        before = set(parse_items(host.lab.ask("labstate npcs")))
        host.lab.ask(f"player.placeatme {AGGRO_BASE} 1")
        end = time.time() + 20
        while time.time() < end:
            made = [k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs")) if k.startswith("npc FF")
                    and k not in before]
            row = parse_items(friend.lab.ask("labstate npcs")).get(f"npc {made[0]}") if made else None
            if row and row.get("shown") == "1" and row.get("local"):
                for line in ("setav health 5000", "setav confidence 4", "setav aggression 2"):
                    host.lab.ask(f"on {made[0]} {line}")
                return made[0], row["local"], row.get("name", "")
            host.check_alive()
            friend.check_alive()
            time.sleep(0.5)
        raise Failure("aggro scenario: the friend never saw the enemy the host spawned")

    def place(enemy, away):
        """Each player that far from the enemy, the host to its east and the friend to its north (the
        console takes no minus sign here)."""
        host.lab.ask(f"player.moveto {enemy[0]} {away['host']} 0 60")
        friend.lab.ask(f"player.moveto {enemy[1]} 0 {away['friend']} 60")

    def hit(role, enemy, damage):
        if damage:
            answer = host.lab.ask(f"labhurt {enemy[0]} {damage}") if role == "host" else \
                friend.lab.ask(f"friendhit {damage} {enemy[2]}")
            if not re.match(r"hurt|hit", answer):
                print(f"aggro: the {role}'s hit didn't go: {answer}", flush=True)

    def fight(enemy, away, hits, seconds):
        """Both keep their distances and hit once a second; whom it fights, twice a second."""
        seen, t0, nexts = [], time.time(), 0
        while time.time() - t0 < seconds:
            t = time.time() - t0
            if t >= nexts:
                if nexts % 3 == 0:
                    place(enemy, away)
                for role in copies:
                    hit(role, enemy, hits[role])
                nexts += 1
            seen.append((t, host.lab.ask(f"labtarget {enemy[0]}")))
            host.check_alive()
            friend.check_alive()
            time.sleep(0.4)
        return seen

    def start(role, enemy, by_hit, others_at=2200):
        """The enemy fights role: by their hit, or because it saw them."""
        clear(enemy[0])
        place(enemy, {r: 600 if r == role else others_at for r in copies})
        standin = parse_items(host.lab.ask("labstate standins"))[f"standin {fid}"]["ref"]
        end, next_hit = time.time() + 14, 0
        while host.lab.ask(f"labtarget {enemy[0]}") != target_of[role]:
            if time.time() > end:
                return f"the {role} never drew it (it fights {host.lab.ask(f'labtarget {enemy[0]}')})"
            if time.time() >= next_hit:   # more than once: turning it to the one who hit can end its fight
                if by_hit:
                    hit(role, enemy, 20)
                else:   # one that already fights the other must stop first, and its stop ends a fight begun at once
                    if host.lab.ask(f"labtarget {enemy[0]}") != "none":
                        host.lab.ask(f"on {enemy[0]} stopcombat")
                        time.sleep(0.3)
                    host.lab.ask(f"on {enemy[0]} startcombat {'player' if role == 'host' else standin}")
                next_hit = time.time() + (1 if by_hit else 3)
            time.sleep(0.4)
        return ""

    # the one it fights goes down: it must turn to the one still standing, and come back to them once they are revived
    # and shoot it. By a hit and by sight, as only enemies someone has hit are weighed by the mod.
    for by_hit in (True, False):
        for drawer, other in (("friend", "host"), ("host", "friend")):
            what = f"{drawer} draws it by {'a hit' if by_hit else 'sight'} and goes down"
            enemy = new_enemy()
            for _ in range(4):   # it must be fighting them as they go down: it can lose them or turn by itself before
                problem = start(drawer, enemy, by_hit, 5000)   # the other comes near once they are down
                if not problem:
                    time.sleep(1.5)   # not moved again: that can make it lose them
                    if (now := host.lab.ask(f"labtarget {enemy[0]}")) == target_of[drawer]:
                        break
                    problem = f"not on the {drawer} just before they went down (on {now})"
            if not problem:
                copies[drawer].lab.ask("tgm")   # off: god mode would keep them up
                copies[drawer].lab.ask("player.damageav health 9999")
                end = time.time() + 8
                while parse_items(copies[drawer].lab.ask("labstate self"))["self 0"]["downed"] != "1":
                    if time.time() > end:
                        raise Failure(f"aggro scenario: the {drawer} never went down")
                    time.sleep(0.2)
                if other == "host":
                    host.lab.ask(f"player.moveto {enemy[0]} 900 0 60")
                else:
                    friend.lab.ask(f"player.moveto {enemy[1]} 0 900 60")
                seen, t0 = [], time.time()
                while time.time() - t0 < 14:
                    seen.append((time.time() - t0, host.lab.ask(f"labtarget {enemy[0]}")))
                    time.sleep(0.4)
                problem = aggro_verdict(seen, target_of[other], 4.0) or aggro_still_on(seen, target_of[drawer], 4.0)
                if not problem and aggro_flips(seen) > 3:
                    problem = f"changed target {aggro_flips(seen)} times in 14 s: {aggro_shares(seen)}"
                print(f"aggro: {what}: {aggro_shares(seen)}; senses:", host.lab.ask(f"labsenses {enemy[0]}"), flush=True)
                results[what] = aggro_shares(seen)
                for _ in range(3):   # they can be out of reach by the end of it
                    copies[other].lab.ask(f"healhold {'0' if drawer == 'host' else fid} 2800")
                    time.sleep(3.5)
                    up = parse_items(copies[drawer].lab.ask("labstate self"))["self 0"]["downed"] == "0"
                    if up:
                        break
                copies[drawer].lab.ask("tgm")
                if not up:
                    raise Failure(f"aggro scenario: the {drawer} wasn't revived")
                seen = fight(enemy, {drawer: 700, other: 1500}, {drawer: 30, other: 0}, 12)
                back = aggro_verdict(aggro_fighting(seen), target_of[drawer])
                print(f"aggro: {what}, revived and shooting: {aggro_shares(seen)}", flush=True)
                results[what + ", revived"] = aggro_shares(seen)
                problem = "; ".join(p for p in (problem, back and f"once revived {back}") if p)
            print(f"aggro: {what}: {'FAILED: ' + problem if problem else 'ok'}", flush=True)
            if problem:
                failed.append(f"{what}: {problem}")
            host.lab.ask(f"on {enemy[0]} kill")

    # name: how it was drawn, (the drawer's distance, the other's), (the drawer's hits a second, the other's), seconds
    cases = {"the other shoots": (True, (700, 2200), (0, 30), 15),
             "both shoot, the other more": (True, (700, 2200), (8, 40), 15),
             "the other shoots, drawn by sight": (False, (700, 2200), (0, 30), 15),
             "the other stands closer": (True, (2200, 400), (0, 0), 20),
             "the other stands closer, drawn by sight": (False, (2200, 400), (0, 0), 20),
             "both shoot the same": (True, (900, 900), (20, 20), 20)}
    for name, (by_hit, away, hits, seconds) in cases.items():
        for drawer, other in (("friend", "host"), ("host", "friend")):
            what = f"{drawer} draws it, {name}"
            enemy = new_enemy()
            problem = start(drawer, enemy, by_hit)
            if not problem:
                seen = fight(enemy, {drawer: away[0], other: away[1]}, {drawer: hits[0], other: hits[1]}, seconds)
                flips = aggro_flips(seen)
                if "same" in name:
                    problem = f"changed target {flips} times in {seconds} s" if flips > 4 else ""
                else:
                    turns = 14.0 if hits[1] == 0 else AGGRO_TURNS   # an old hit counts for some seconds
                    problem = aggro_verdict(aggro_fighting(seen), target_of[other], turns)
                results[what] = {"shares": aggro_shares(seen), "flips": flips}
                print(f"aggro: {what}: {aggro_shares(seen)}, {flips} changes; senses:",
                      host.lab.ask(f"labsenses {enemy[0]}"), flush=True)
            # with both up, whom it picks is as it was before: told, not judged
            print(f"aggro: {what}: {'noted: ' + problem if problem else 'ok'}", flush=True)
            host.lab.ask(f"on {enemy[0]} kill")

    args.extra["aggro"] = results
    watch.compared.add("aggro")
    if failed:
        raise Failure(f"{len(failed)} aggro cases failed: " + " | ".join(failed))


# places where someone could turn on the friend, and the factions there the party then goes to war with
NEVER_START = ("military police",)   # aggression 0: they fight only back, so the test makes them start at war
FACTION_PLACES = (("an NCR camp", "CampForlornHope02", ("NCRFactionNV",)),
                  ("the Strip's station, with Securitrons", "2ELVBStation", ("NCRFactionNV", "VStreetSecuritronFaction")),
                  ("military police", "1ECisternB", ("NCRFactionNV", "VNCRStreetMPFaction")),
                  ("Freeside", "FreesideAtomicWrangler", ()),
                  ("a Legion camp", "TechatticupMineInterior", ("VCaesarsLegionFaction",)))
NCR_COOK = "000E8F68"   # Corporal Farber at Camp McCarran, who talks to anyone


def regards(host, seconds):
    """Whom each NPC near the host would attack by the game's own rule, and whom any of them fights meanwhile."""
    would, fought, end = {}, {}, time.time() + seconds
    while time.time() < end:
        for key, v in parse_items(host.lab.ask("labstate npcs")).items():
            if not key.startswith("npc ") or v.get("dead") != "0" or v.get("shown") != "1":
                continue
            npc = key.split(" ", 1)[1]
            m = re.fullmatch(r"me (-?\d+) player \d+ (-?\d+)", host.lab.ask(f"labfight {npc}").strip())
            if m and "-1" not in m.groups():
                would[npc] = (v.get("name", ""), int(m.group(1)) > 0, int(m.group(2)) > 0)
            t = host.lab.ask(f"labtarget {npc}")
            if t == "host" or t.startswith("player "):
                fought.setdefault("host" if t == "host" else "friend", set()).add(npc)
        time.sleep(1)
    return would, {k: sorted(v) for k, v in fought.items()}


def scenario_regard(host, friend, args, watch):
    """NPCs regard the friend as they regard the host: at peace nobody turns on the friend alone, and those at war with
    the party would attack both. The friend can still talk to NCR people."""
    problems, seen = [], []
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
    for what, cell, enemies in FACTION_PLACES:
        for c in (host, friend):
            print(f"{c.role} goes to {cell}:", c.lab.ask(f"coc {cell}"), flush=True)
        for c in (host, friend):
            c.wait_status(r"world loaded.*co-op", 120, f"{c.role} in {cell}")
        wait_quiet(host, friend, 5)
        for war in (False, True) if enemies else (False,):
            for faction in enemies if war else ():
                host.lab.ask(f"SetEnemy PlayerFaction {faction} 0 0")
            if what in NEVER_START:
                for npc in regards(host, 1)[0]:
                    host.lab.ask(f"on {npc} setav aggression {int(war)}")
            time.sleep(2)
            would, fought = regards(host, 12)
            both = [n for n, (_, h, f) in would.items() if h and f]
            apart = {n: v for n, v in would.items() if v[1] != v[2]}
            case = {"place": what, "war": war, "npcs": len(would), "attack_both": len(both), "differ": apart,
                    "fought": fought}
            seen.append(case)
            print("  " + json.dumps(case), flush=True)
            when = f"{what}, at {'war' if war else 'peace'}"
            if not would:
                problems.append(f"{when}: nobody there to ask")
            if war and not any(h for _, h, _ in would.values()):
                problems.append(f"{when}: nobody would attack even the host")
            if apart:
                problems.append(f"{when}: {len(apart)} of {len(would)} regard the friend differently from the host: "
                                + ", ".join(f"{n} {v[0]}" for n, v in list(apart.items())[:4]))
            if not war and set(fought.get("friend", [])) - {n for n, v in would.items() if v[1]}:
                problems.append(f"{when}: {fought['friend']} fight the friend")
        for faction in enemies:   # 1 1: neutral
            host.lab.ask(f"SetEnemy PlayerFaction {faction} 1 1")
        for c in (host, friend):
            c.lab.ask("player.stopcombat")
    both_near(host, friend, NCR_COOK)
    talk = converse(friend, host, friend, NCR_COOK, [])
    if talk.open:
        end_talk(friend, host, friend)
    args.extra["regard"] = seen
    args.extra["ncr_talk"] = talk.lines
    if not talk.lines:
        problems.append("the friend can't talk to an NCR cook")
    watch.compared.add("regard")
    if problems:
        raise Failure(f"regard scenario, {len(problems)} faults: " + " | ".join(problems))





DISGUISE_CAMPS = {   # who is asked there: four NCR soldiers in a tent, or whoever stands in a Legion camp
    "ncr": ("CampForlornHope02", ("00123035", "00123036", "00123039", "00123037")),
    "legion": ("TechatticupMineInterior", ()),
}
NCR_ARMOUR, LEGION_ARMOUR = "000EE692", "000EE47C"
NCR_REPUTATION, NCR_REP_FORM = "RepNVNCR", "000F43DE"
DISGUISES = (   # where; whom the party is at war with; the armour of the host and of the friend; whom they should attack
    ("at war, no disguises", "ncr", "ncr", None, None, {"host", "friend"}),
    ("at war, the friend in NCR armour", "ncr", "ncr", None, NCR_ARMOUR, {"host"}),
    ("at war, the host in NCR armour", "ncr", "ncr", NCR_ARMOUR, None, {"friend"}),
    ("at war, both in NCR armour", "ncr", "ncr", NCR_ARMOUR, NCR_ARMOUR, set()),
    ("at war, the host in NCR and the friend in Legion armour", "ncr", "ncr", NCR_ARMOUR, LEGION_ARMOUR, {"friend"}),
    ("the same at a Legion camp", "legion", "legion", NCR_ARMOUR, LEGION_ARMOUR, {"host"}),
    ("at peace, no disguises", "ncr", None, None, None, set()),
    ("at peace, the friend in Legion armour", "ncr", None, None, LEGION_ARMOUR, {"friend"}),
    ("at peace, the host in Legion armour", "ncr", None, LEGION_ARMOUR, None, {"host"}),
)
DISGUISE_SAVE = "nvtest-disguise"


def reputation_of(copy, form):
    v = parse_items(copy.lab.ask("labstate rep")).get(f"rep {form}", {})
    return v.get("fame"), v.get("infamy")


def both_in(host, friend, cell):
    for c in (host, friend):
        print(f"{c.role} goes to {cell}:", c.lab.ask(f"coc {cell}"), flush=True)
    for c in (host, friend):
        c.wait_status(r"world loaded.*co-op", 120, f"{c.role} in {cell}")


def put_on(copy, armour):
    """Wears faction armour so that its own script runs. Plain EquipItem doesn't run it; how a player's click does."""
    copy.lab.ask(f"player.additem {armour} 1")
    time.sleep(1)
    copy.lab.ask(f"player.equipitemalt {armour}")
    time.sleep(1.5)
    if not number_from(copy, "GetQuestRunning DisguiseFactionPulseQuest"):
        raise Failure(f"disguise scenario: {armour}'s script doesn't run when the {copy.role} puts it on "
                      f"(worn: {copy.lab.ask('labworn')})")


def take_off(copy, armour):
    copy.lab.ask(f"player.unequipitemalt {armour}")
    time.sleep(1.5)
    copy.lab.ask(f"player.removeitem {armour} 1")


def party_war(host, enemy):
    # 0 0: at war; 1 1: neutral again, as the armours' own scripts leave it
    for side, factions in (("ncr", ("NCRFactionNV",)), ("legion", ("VCaesarsLegionFaction",))):
        for faction in factions:
            host.lab.ask(f"SetEnemy PlayerFaction {faction} " + ("0 0" if side == enemy else "1 1"))


def camp_attacks(host, friend, camp, seconds=6):
    """Both go to the camp: whom its people would attack by the game's own answer, most of the time. The Legion's dogs
    see through a disguise and alarm others, who are left out there (the officers scenario covers them)."""
    cell, people = DISGUISE_CAMPS[camp]
    log_start = len(host.log_text())
    both_in(host, friend, cell)
    time.sleep(3)
    answers, would, who_said, names, end = [], {}, {}, {}, time.time() + seconds
    while time.time() < end:
        near = {k.split(" ", 1)[1]: v for k, v in parse_items(host.lab.ask("labstate npcs")).items()
                if k.startswith("npc ") and v.get("dead") == "0" and v.get("shown") == "1"}
        names.update({k: v.get("name", "") for k, v in near.items()})
        asked = people or list(near)
        for npc in asked:
            m = re.fullmatch(r"me (-?\d+) player \d+ (-?\d+)", host.lab.ask(f"labfight {npc}").strip())
            if m and "-1" not in m.groups():
                key = ",".join(who for who, v in zip(("friend", "host"), reversed(m.groups())) if int(v) > 0) or "nobody"
                answers.append((npc, key))
                who_said.setdefault(key, set()).add(f"{npc} {names.get(npc, '')}".strip())
        host.check_alive()
        friend.check_alive()
        time.sleep(0.25)
    knowing = set() if people else set(re.findall(r"Disguises: (\w{8}) (?:sees through|is alarmed about)",
                                                  host.log_text()[log_start:]))
    for npc, key in answers:
        if npc not in knowing:
            would[key] = would.get(key, 0) + 1
    if not would:
        raise Failure(f"disguise scenario: nobody to ask in {cell}")
    mostly = max(would, key=would.get)
    if len(would) > 1:
        print("  answers differ:", {k: sorted(v) for k, v in who_said.items()}, flush=True)
    return set() if mostly == "nobody" else set(mostly.split(",")), would


def calm_camp(host, friend, camp):
    both_in(host, friend, SUITE)
    for npc in DISGUISE_CAMPS[camp][1]:   # no resurrect: on someone alive who still moves it crashes the game (+8A9600)
        host.lab.ask(f"on {npc} stopcombat")
    for c in (host, friend):
        c.lab.ask("player.stopcombat")


def go_down(host, friend, role):
    """Takes a player, who is in god mode, out of it and down, as the host sees it; what is wrong if they stay up."""
    who = {"host": host, "friend": friend}[role]
    who.lab.ask("tgm")
    who.lab.ask("player.damageav health 9999")
    problem = wait_players(host, friend, lambda seen: "" if seen[role, "host"].get("downed") == "1" else "not down", 15, 1)
    return f"the {role} never went down: {problem}" if problem else ""


def revive(host, friend, role):
    """The other player revives the one who is down, who goes back into god mode the moment they are up: whoever fought
    them is still there. Going down again unseen ends in bleeding out, the end of the game for both, and nothing after
    that would mean anything."""
    who, other = (host, friend) if role == "host" else (friend, host)

    def down():
        return parse_items(who.lab.ask("labstate self"))["self 0"]["downed"] != "0"

    for _ in range(3):
        other.lab.ask(f"healhold {'0' if role == 'host' else friend_player_id(friend)} 2800")
        end = time.time() + 4
        while (still := down()) and time.time() < end:
            time.sleep(0.1)
        if not still:
            break
    else:
        raise Failure(f"the {role} was not revived")
    who.lab.ask("tgm")
    time.sleep(2)
    if down() or any("Game over" in c.log_text() for c in (host, friend)):
        raise Failure(f"the {role} was revived but went down again")


def scenario_disguise(host, friend, args, watch):
    """Each player's faction armour decides for that player alone, whatever the other wears; it ends when it's taken
    off, and follows what they wear after going down, a load and a rejoin. Reputations never mix."""
    problems, cases = [], []

    def ready():
        for c in (host, friend):
            c.lab.ask("tgm")
            c.lab.ask("grouptravel off")

    def note(what, attacked, wanted, **more):
        case = {"case": what, "wanted": sorted(wanted), "attacked": sorted(attacked), **more}
        cases.append(case)
        print("  " + json.dumps(case), flush=True)
        problems.extend(f"{what}: the {name} is attacked" for name in sorted(attacked - wanted))
        problems.extend(f"{what}: the {name} is left alone" for name in sorted(wanted - attacked))

    def reps():
        return {c.role: reputation_of(c, NCR_REP_FORM) for c in (host, friend)}

    ready()
    both_in(host, friend, SUITE)
    host.lab.ask(f"SetReputation {NCR_REPUTATION} 1 10")
    host.lab.ask(f"SetReputation {NCR_REPUTATION} 0 20")
    wait_quiet(host, friend, 3)
    start = reps()
    if start["host"] != start["friend"]:
        raise Failure(f"disguise scenario: the reputations differ before it starts: {start}")
    # the host goes down among them: they may not turn to the friend, who wears their armour
    party_war(host, None)
    put_on(friend, NCR_ARMOUR)
    both_in(host, friend, DISGUISE_CAMPS["ncr"][0])
    time.sleep(4)
    party_war(host, "ncr")   # made here: they fight at once, which they don't when it was so before we came

    def targets():
        return {host.lab.ask(f"labtarget {npc}") for npc in DISGUISE_CAMPS["ncr"][1]}

    end = time.time() + 20
    for npc in DISGUISE_CAMPS["ncr"][1]:   # they start no fight by themselves
        host.lab.ask(f"on {npc} setav confidence 4")
    while "host" not in (fought := targets()) and time.time() < end:
        for npc in DISGUISE_CAMPS["ncr"][1]:
            host.lab.ask(f"on {npc} startcombat player")
        time.sleep(2)
    if "host" not in fought:
        problems.append(f"nobody fought the host before it went down: {fought}")
    if problem := go_down(host, friend, "host"):
        problems.append(problem)
    fought, end = set(), time.time() + 12
    while time.time() < end:
        fought |= targets()
        time.sleep(0.3)
    note("the host went down beside the friend in NCR armour",
         {"friend"} if any(t.startswith("player ") for t in fought) else set(), set(), fought=sorted(fought))
    revive(host, friend, "host")
    calm_camp(host, friend, "ncr")
    take_off(friend, NCR_ARMOUR)
    wait_quiet(host, friend, 12)

    for what, camp, enemy, hosts, friends, wanted in DISGUISES:
        party_war(host, enemy)
        worn = [(c, armour) for c, armour in ((host, hosts), (friend, friends)) if armour]
        for c, armour in worn:
            put_on(c, armour)
        attacked, would = camp_attacks(host, friend, camp)
        there = reps()
        calm_camp(host, friend, camp)
        for c, armour in worn:
            take_off(c, armour)
        wait_quiet(host, friend, 12 if friends else 4)   # the friend's game then takes the host's again
        after = reps()
        note(what, attacked, wanted, would=would, there=there, after=after)
        for c, armour in ((host, hosts), (friend, friends)):
            if not armour and there[c.role] != start[c.role]:
                problems.append(f"{what}: the {c.role}, not disguised, has reputation {there[c.role]}, not "
                                f"{start[c.role]}")
            if after[c.role] != start[c.role]:
                problems.append(f"{what}: the {c.role}'s reputation went {start[c.role]} -> {after[c.role]}")

    # what the friend's armour does through a save, going down, a load and a rejoin
    party_war(host, "ncr")
    put_on(friend, NCR_ARMOUR)
    if problem := go_down(host, friend, "friend"):
        problems.append(problem)
    revive(host, friend, "friend")
    attacked, _ = camp_attacks(host, friend, "ncr")
    note("the friend went down and was revived, still in NCR armour", attacked, {"host"})
    calm_camp(host, friend, "ncr")
    print("host saves:", host.lab.ask(f'save "{DISGUISE_SAVE}"'), flush=True)
    time.sleep(6)   # the friend's own save follows the host's
    take_off(friend, NCR_ARMOUR)
    attacked, _ = camp_attacks(host, friend, "ncr")
    note("the friend took it off again", attacked, {"host", "friend"})
    calm_camp(host, friend, "ncr")

    print("host loads:", host.lab.ask(f'load "{DISGUISE_SAVE}"'), flush=True)
    time.sleep(3)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    ready()
    wait_quiet(host, friend, 5)
    worn = NCR_ARMOUR.lstrip("0") in friend.lab.ask("labworn").upper()
    mixed = [f for f in ("ArmorNCRFactionNVEnemy", "ArmorNCRFactionNV") if number_from(host, f"player.GetInFaction {f}")]
    if mixed or number_from(host, "DisguiseFactionPulseQuest.bFactionArmorEquipped"):
        problems.append(f"the host's save has the friend's disguise in it (factions {mixed})")
    if reputation_of(host, NCR_REP_FORM) != start["host"]:
        problems.append(f"the host's save has reputation {reputation_of(host, NCR_REP_FORM)}, not {start['host']}")
    attacked, _ = camp_attacks(host, friend, "ncr")
    note(f"loaded a save made while the friend wore it (the friend {'wears' if worn else 'does not wear'} it now)",
         attacked, {"host"} if worn else {"host", "friend"})
    if not worn:
        problems.append("the friend's own save lost the armour they wore")
    calm_camp(host, friend, "ncr")

    rejoin(host, friend, args)   # from the start save: no armour
    ready()
    attacked, _ = camp_attacks(host, friend, "ncr")
    note("the friend left in NCR armour and joined again without it", attacked, {"host", "friend"})
    calm_camp(host, friend, "ncr")
    wait_quiet(host, friend, 4)
    if reps() != start:
        problems.append(f"at the end the reputations are {reps()}, not {start}")
    args.extra["disguises"] = cases
    watch.compared.add("disguise")
    if problems:
        raise Failure(f"disguise scenario, {len(problems)} faults: " + " | ".join(problems))


OFFICER_PLACE, OFFICER = "2ELVBStation", "0015ABE3"   # a ranger who sees through NCR armour, and troopers who don't
OFFICER_TROOPERS = ("00116843", "00116844", "00116845", "00116841", "00116842")
OFFICER_FAR = "00116845"   # more than 1000 units from the ranger; the game's own distance is 533
OFFICER_ARMOUR_FACTION = "00134B6C"
OFFICER_SAVE = "nvtest-officers"


def scenario_officers(host, friend, args, watch):
    """An officer sees through the friend's faction armour once the friend comes close, as with the host's; ordinary
    soldiers don't. It ends when the friend takes the armour off, and nothing of the officer changes in the host's
    game or save, where the host wears no armour all along."""
    problems, cases = [], []

    def ready():
        for c in (host, friend):
            c.lab.ask("tgm")
            c.lab.ask("grouptravel off")

    def hold():   # the answers are asked for at given distances, so nobody may walk
        for npc in (OFFICER, *OFFICER_TROOPERS):
            host.lab.ask(f"on {npc} setrestrained 1")

    def officer():
        row = parse_items(host.lab.ask("labstate npcs")).get(f"npc {OFFICER}")
        if not row or row.get("dead") != "0":
            raise Failure(f"officers scenario: the ranger isn't there alive ({row})")
        return row

    def fooled_faction():   # the game takes an officer out of it for good when they see through the host
        ranks = dict(f.split(":") for f in officer()["factions"].split(","))
        return int(ranks.get(OFFICER_ARMOUR_FACTION, "-1")) >= 0

    def distance():
        them = parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]
        a, b = ([float(v) for v in row["pos"].split(",")] for row in (them, officer()))
        return math.dist(a, b)

    def attack_friend(npc):
        m = re.fullmatch(r"me (-?\d+) player \d+ (-?\d+)", host.lab.ask(f"labfight {npc}").strip())
        return None if not m or m.group(2) == "-1" else int(m.group(2)) > 0

    def check(what, by_officer, by_troopers, near=None):
        """Whom the friend is an enemy to, 3 s after they got there."""
        time.sleep(3)
        away = round(distance())
        case = {"case": what, "distance": away, "officer": attack_friend(OFFICER),
                "troopers": [attack_friend(n) for n in OFFICER_TROOPERS], "in the fooled faction": fooled_faction()}
        cases.append(case)
        print("  " + json.dumps(case), flush=True)
        if near is not None and (away > 500 if near else away < 600):
            problems.append(f"{what}: the friend is {away} from the ranger, so this tests nothing")
        if case["officer"] is not by_officer:
            problems.append(f"{what}: would the ranger attack the friend: {case['officer']}, not {by_officer}")
        if any(v is not by_troopers for v in case["troopers"]):
            problems.append(f"{what}: would the troopers attack the friend: {case['troopers']}, not {by_troopers}")
        if not case["in the fooled faction"]:
            problems.append(f"{what}: the ranger was taken out of the armour's faction in the host's game")

    def far():
        go_to(friend, OFFICER_FAR, host, friend, "60 0 0")

    def close():
        go_to(friend, OFFICER, host, friend, "80 0 0")

    ready()
    both_in(host, friend, SUITE)
    party_war(host, "ncr")
    both_in(host, friend, OFFICER_PLACE)
    hold()
    go_to(host, OFFICER_FAR, host, friend, "-60 0 0")
    far()
    check("no disguise", True, True, near=False)
    put_on(friend, NCR_ARMOUR)
    check("in NCR armour, far from the ranger", False, False, near=False)
    close()
    check("close to the ranger", True, False, near=True)
    far()
    check("away again: the ranger remembers", True, False, near=False)
    take_off(friend, NCR_ARMOUR)
    check("taken off", True, True, near=False)
    put_on(friend, NCR_ARMOUR)
    check("put on again, far from the ranger", False, False, near=False)
    close()
    if problem := go_down(host, friend, "friend"):
        problems.append(problem)
    revive(host, friend, "friend")
    check("went down close to the ranger and was revived", True, False)

    print("host saves:", host.lab.ask(f'save "{OFFICER_SAVE}"'), flush=True)
    time.sleep(6)   # the friend's own save follows the host's
    print("host loads:", host.lab.ask(f'load "{OFFICER_SAVE}"'), flush=True)
    time.sleep(3)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    ready()
    wait_quiet(host, friend, 5)
    hold()
    far()
    if host.log_text().rfind("sees through") > host.log_text().rfind("now 01"):   # they load where they saved
        take_off(friend, NCR_ARMOUR)
        put_on(friend, NCR_ARMOUR)
    check("loaded a save made while the ranger saw through it", False, False, near=False)
    close()
    check("loaded, then close to the ranger", True, False, near=True)

    rejoin(host, friend, args)   # from the start save: no armour
    friend.lab.ask("tgm")
    friend.lab.ask("grouptravel off")
    friend.lab.ask(f"coc {OFFICER_PLACE}")
    friend.wait_status(r"world loaded.*co-op", 120, f"the friend in {OFFICER_PLACE}")
    wait_quiet(host, friend, 5)
    far()
    check("left and joined again without it", True, True, near=False)
    put_on(friend, NCR_ARMOUR)
    check("joined again, in NCR armour far from the ranger", False, False, near=False)
    args.extra["officers"] = cases
    watch.compared.add("officers")
    if problems:
        raise Failure(f"officers scenario, {len(problems)} faults: " + " | ".join(problems))


CAUGHT_VICTIMS = OFFICER_TROOPERS[:2]
CAUGHT_PLANTED = OFFICER_TROOPERS[2:4]
CAUGHT_SAVE = "nvtest-caught"
PLAIN_FIGHTS = 3   # for each player: who helps is partly chance
FRAG_GRENADE, FRAG_MINE = "00004330", "0000433C"


def box_text(copy):   # the message box that is open
    return copy.lab.ask("gatemessage").removeprefix("message").strip()


def sneak(who, wanted=True):
    for _ in range(4):
        if box_text(who):   # as one that tells of a new reputation: no key gets past it
            print("  a box:", box_text(who), who.lab.ask("messagepress 0"), flush=True)
            time.sleep(1)
        if bool(number_from(who, "player.IsSneaking")) == wanted:
            return
        who.lab.ask("TapControl 8")
        time.sleep(1.5)
    raise Failure(f"the {who.role} {'does not sneak' if wanted else 'keeps sneaking'} (menus: {menus_of(who) or 'none'})")


# a lone NCR sentry, a door 2200 units from him, a bin 4600 from him and 3800 from the door, and the others about
SENTRY, SENTRY_BASE, SENTRY_CELL = "000FCEB1", "000FCEB0", "cow WastelandNV -7 18"
SENTRY_NEAR, SENTRY_FAR = "000EEEE1", "000F9D82"
SENTRY_OTHERS = ("00160844", "000FF56B", "000FF56A", "000FF569")
# who else is about when the sentry dies, and whether the kill must cost the party its standing with the NCR
HIDDEN_KILLS = {"the other player looks on": False, "a trooper sees the killer": True,
                "a trooper sees only the other player": False}


# A murder that is seen costs 30. The game adds 2 to any kill while the host is in a fight and noticed by someone, also to
# a friend's kill: known, and left alone.
MINOR_CRIME = 2


RELOADS_SAVE = "nvtest-reloads"


def scenario_reloads(host, friend, args, watch):
    """The friend's crash of 2026-12-23 (+F154A, +159456): the host loads the same save again and again where it stands,
    with NPCs about that rolled differently in the two games, so the friend has copies of the host's. After each load no
    cell may still list an object the game has freed: running that cell's scripts crashed the friend's game seconds later."""
    for c in (host, friend):
        c.lab.ask("tgm")   # once: it turns over, and a load leaves it
        c.lab.ask("grouptravel off")
        c.lab.ask(SENTRY_CELL)
    wait_quiet(host, friend, 12)
    host.lab.ask("set gamehour to 12")
    print("host saves:", host.lab.ask(f'save "{RELOADS_SAVE}"'), flush=True)
    time.sleep(6)
    problems, seen = [], args.extra.setdefault("reloads", [])
    for n in range(1, 7):
        soak_save_load(host, friend, args, watch, RELOADS_SAVE, save=False)
        lists = {c.role: c.lab.ask("celllists") for c in (host, friend)}
        near, far = (host, friend) if n % 2 else (friend, host)
        near.lab.ask(f"player.moveto {SENTRY_NEAR} 0 -150 20")
        far.lab.ask(f"player.moveto {SENTRY_FAR if n > 2 else SENTRY_NEAR} 0 -400 20")
        time.sleep(10)
        for c in (host, friend):
            lists[f"{c.role}, 10 s on"] = c.lab.ask("celllists")
        print(f"load {n}: " + json.dumps(lists), flush=True)
        bad = {k: int(re.search(r"bad=(\d+)", v).group(1)) for k, v in lists.items()}
        seen.append(bad)
        problems += [f"load {n}: {b} freed objects are still listed ({k})" for k, b in bad.items() if b]
    watch.compared.add("reloads")
    if problems:
        raise Failure(f"reloads scenario, {len(problems)} faults: " + " | ".join(problems))


def scenario_hiddenkill(host, friend, args, watch):
    """The host and then the friend kill an NCR sentry from far off. That must cost reputation when a trooper sees the one
    who did it, and only then: another player who looks on is no witness, nor is a trooper who sees only that player."""
    problems, seen = [], {}

    def in_host(who):   # the player as the host's game has them
        return "14" if who is host else \
            parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]["ref"]

    def infamy():
        return float(reputation_of(host, NCR_REP_FORM)[1] or 0)

    def senses(watcher):   # whom it has noticed, and how things stand with each
        said = host.lab.ask(f"labsenses {watcher}")
        out = re.findall(r"player (\d+) distance=\d+ los=\d noticed=(\d)", said)
        return sorted("friend" if n == str(friend_player_id(friend)) else "host" for n, yes in out if yes == "1"), said

    def place(near, away):   # a new trooper
        there = lambda: {k.split(" ", 1)[1] for k in parse_items(host.lab.ask("labstate npcs"))}
        before = there()
        host.lab.ask(f"on {near} placeatme {SENTRY_BASE} 1 {away}")
        if not wait_until(lambda: there() - before, 10):
            raise Failure(f"hiddenkill scenario: no trooper came at {near}")
        return sorted(there() - before)[0]

    def kill(who, what):
        other = friend if who is host else host
        host.lab.ask(f"setreputation {NCR_REP_FORM} 0 0")
        looks_on = what == "the other player looks on"
        go_to(who, SENTRY_NEAR, host, friend, "0 -150 20")
        go_to(other, SENTRY_NEAR if looks_on else SENTRY_FAR, host, friend, "0 -400 20" if looks_on else "0 -150 20")
        by = None if looks_on else who if what == "a trooper sees the killer" else other
        for c in (host, friend):
            sneak(c, c is not by)
        victim = place(SENTRY, 10)
        host.lab.ask(f"on {victim} setrestrained 1")
        placed, looks, said = [victim], [], ""
        if by:
            spots = ("0 -200 20", "200 -100 20", "-200 -100 20", "0 -350 40")
            for n, spot in enumerate(spots * 2):   # something may be in between, or the trooper or the player badly placed
                if n == len(spots):
                    go_to(by, SENTRY_NEAR if by is who else SENTRY_FAR, host, friend, "0 -450 20")
                if n:
                    host.lab.ask(f"on {placed[-1]} disable")
                trooper = place(in_host(by), 150)
                placed.append(trooper)
                host.lab.ask(f"on {trooper} moveto {in_host(by)} {spot}")
                for _ in range(8):   # until it has noticed that player and no other
                    host.lab.ask(f"labface {trooper} {in_host(by)}")
                    time.sleep(1)
                    looks, said = senses(trooper)
                    if looks == [by.role]:
                        break
                print(f"  the trooper at {spot}:", said, flush=True)
                if looks == [by.role]:
                    break
        for c in (host, friend):
            if menus_of(c):
                problems.append(f"{what}, the {who.role}: a menu holds the {c.role}'s game ({menus_of(c)}), so this tests nothing")
        if not wait_until(lambda: friend.lab.ask("labstate npcs").find(victim) >= 0, 15):
            raise Failure(f"hiddenkill scenario: the friend has no copy of the sentry {victim}")
        start = infamy()
        print("  ", host.lab.ask(f"on {victim} kill player") if who is host else
              friend.lab.ask(f"labkill {victim}"), flush=True)
        if not wait_until(lambda: dead_in(host, victim), 10):
            raise Failure(f"hiddenkill scenario: the sentry lives ({what}, the {who.role})")
        time.sleep(3)
        out = {"infamy": round(infamy() - start, 2), "before": start, "the trooper noticed": looks}
        print("  " + json.dumps(out), flush=True)
        if box_text(host):
            print("  a box:", box_text(host), host.lab.ask("messagepress 0"), flush=True)
        for ref in placed:
            host.lab.ask(f"on {ref} disable")
        time.sleep(3)
        return out

    no_level_ups(host, friend)   # for the kills
    for c in (host, friend):
        c.lab.ask("tgm")
        c.lab.ask("grouptravel off")
        c.lab.ask(SENTRY_CELL)
    wait_quiet(host, friend, 12)
    host.lab.ask("set gamehour to 12")
    for n in (SENTRY, *SENTRY_OTHERS):
        host.lab.ask(f"on {n} disable")
    for what, costs in HIDDEN_KILLS.items():
        for who in (host, friend):
            print(f"{what}: the {who.role} kills", flush=True)
            out = seen.setdefault(what, {})[who.role] = kill(who, what)
            if (out["infamy"] > MINOR_CRIME) != costs or who is host and not costs and out["infamy"]:
                problems.append(f"{what}: the {who.role}'s kill gave {out['infamy']} infamy")
            if out["before"]:
                problems.append(f"{what}, the {who.role}: infamy was {out['before']} before the kill, not 0")
            other = friend if who is host else host
            wanted = [] if what == "the other player looks on" else [who.role if costs else other.role]
            if out["the trooper noticed"] != wanted:
                problems.append(f"{what}, the {who.role}: the trooper noticed {out['the trooper noticed']}, so this tests nothing")
    args.extra["hiddenkill"] = seen
    watch.compared.add("hiddenkill")
    h, f = (seen["a trooper sees the killer"][r]["infamy"] for r in ("host", "friend"))
    if abs(h - f) > MINOR_CRIME:
        problems.append(f"a kill that is seen costs {f} for the friend, {h} for the host")
    if problems:
        raise Failure(f"hiddenkill scenario, {len(problems)} faults: " + " | ".join(problems))


SHOP_CHESTS = {"the Gun Runners' Vendortron": "000ED4D0", "Chet in Goodsprings": "00104C7B", "an NCR trader": "00167AC9"}
WORLD_BOX = "00167A1E"   # a gun cabinet
CHESTS_EACH = 60


def scenario_shopstock(host, friend, args, watch):
    """Fills many of a few shops' chests and of a gun cabinet, with the game's own balance and with co-op balanced. Shops
    must have as many kinds of guns, armour and other goods as in the plain game but fewer of ammo, food and medicine, and
    the cabinet less of everything."""
    problems, seen = [], {}
    # the Vendortron sells next to no ammo, food or medicine
    bases = {**SHOP_CHESTS, "a gun cabinet": WORLD_BOX}

    def stock(base):
        said = host.lab.ask(f"labstock {base}")
        m = re.fullmatch(r"stock boxes=(\d+) gear=(\d+) supplies=(\d+) other=(\d+)", said.strip())
        if not m:
            raise Failure(f"shopstock scenario: {said}")
        return [int(v) for v in m.groups()]

    for mode in ("off", "on"):
        print("co-op balanced", mode + ":", host.lab.ask(f"labbalance {mode}"), flush=True)
        for name, base in bases.items():
            before = stock(base)
            for _ in range(CHESTS_EACH // 20):
                host.lab.ask(f"player.placeatme {base} 20 200")
                time.sleep(0.5)
            if not wait_until(lambda: stock(base)[0] - before[0] >= CHESTS_EACH, 20):
                raise Failure(f"shopstock scenario: only {stock(base)[0] - before[0]} chests of {name} came")
            time.sleep(1)
            got = [a - b for a, b in zip(stock(base), before)]
            seen.setdefault(name, {})[mode] = dict(zip(("boxes", "gear", "supplies", "other"), got))
            print(f"  {name}: {seen[name][mode]}", flush=True)
    args.extra["shopstock"] = seen
    watch.compared.add("shopstock")

    def kept(name, kind):
        return seen[name]["on"][kind] / max(1, seen[name]["off"][kind])

    for name in bases:
        for kind in ("gear", "supplies", "other"):
            of = seen[name]["off"][kind]
            if of < 100:   # too few to tell
                continue
            share, shop = kept(name, kind), name in SHOP_CHESTS
            print(f"  {name}: {share:.2f} of the {kind} left", flush=True)
            if shop and kind != "supplies" and not 0.85 < share < 1.15:
                problems.append(f"{name} has {share:.2f} of the {kind} it has in the plain game")
            if (not shop or kind == "supplies") and share > 0.8:
                problems.append(f"{name} still has {share:.2f} of the {kind}, which should be scarce")
    for name, kind in (("the Gun Runners' Vendortron", "gear"), ("Chet in Goodsprings", "supplies"), ("a gun cabinet", "gear")):
        if seen[name]["off"][kind] < 100:
            problems.append(f"{name} has {seen[name]['off'][kind]} of the {kind} in the plain game, so this tests nothing")
    if problems:
        raise Failure(f"shopstock scenario, {len(problems)} faults: " + " | ".join(problems))


def scenario_caught(host, friend, args, watch):
    """The host and then the friend do the same at an NCR station: caught twice in one day picking a pocket, a live
    grenade and a mine put in a pocket, seen through in NCR armour by an officer. The host's people must treat the
    friend as they treated the host, and the karma and the reputation must change once."""
    problems, seen = [], {}
    people = (OFFICER, *OFFICER_TROOPERS)

    def ready():
        for c in (host, friend):
            c.lab.ask("tgm")
            c.lab.ask("grouptravel off")
            c.lab.ask("setgs fPickPocketActorSkillBase 1000")
            c.lab.ask(f"player.additem {ITEM} 5")

    def again():   # what one player did is undone for the other
        print("host loads:", host.lab.ask(f'load "{CAUGHT_SAVE}"'), flush=True)
        time.sleep(3)
        host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
        friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the load")
        host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
        ready()
        wait_quiet(host, friend, 5)

    def name_of(who):
        return "host" if who is host else f"player {friend_player_id(friend)}"

    def attackers(who):
        return sorted(n for n in people if host.lab.ask(f"labtarget {n}").strip() == name_of(who))

    def would(who):
        """Those who would attack this player, by the game's own rules."""
        out = []
        for n in people:
            m = re.fullmatch(r"me (-?\d+) player \d+ (-?\d+)", host.lab.ask(f"labfight {n}").strip())
            if m and int(m.group(1 if who is host else 2)) > 0:
                out.append(n)
        return sorted(out)

    def books():
        fame, infamy = (float(v or 0) for v in reputation_of(host, NCR_REP_FORM))
        karma = re.search(r"karma (-?\d+)", host.lab.ask("labstate rep"))
        return {"karma": int(karma.group(1)), "fame": fame, "infamy": infamy}

    def change(before):
        now = books()
        return {k: round(now[k] - before[k], 2) for k in now}

    def thief_ref(who):
        return "14" if who is host else \
            parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]["ref"]

    def in_pocket(who, victim, item):
        """Puts one in with a click, as the game does it: how many this player has less of it after."""
        other = friend if who is host else host
        go_to(other, OFFICER_FAR, host, friend, "-60 0 0")
        go_to(who, victim, host, friend, "0 60 0")
        for n in people:
            host.lab.ask(f"labface {n} {thief_ref(who)}")
        had = player_items(who).get(item, 0)
        who.lab.ask(f"labopen {victim} {SCREEN_STEAL}")
        if not wait_until(lambda: holds(who, victim)["open"], 8):
            raise Failure(f"caught scenario: the {who.role}'s screen on {victim} never opened")
        time.sleep(1)
        said = who.lab.ask(f"labclick {item} 1")
        time.sleep(1)
        who.lab.ask("closemenu")
        time.sleep(1)
        print(f"  {who.role} puts {item} in {victim}'s pocket: {said}", flush=True)
        if said.strip() != "clicked":
            raise Failure(f"caught scenario: {said}")
        return had - player_items(who).get(item, 0)

    def joining(who, seconds=15):   # when each was first seen fighting this player: bystanders come in one by one
        joined, start = {}, time.time()
        while time.time() - start < seconds:
            for n in attackers(who):
                joined.setdefault(n, round(time.time() - start, 1))
            time.sleep(0.2)
        return joined

    def plainly(who):
        """The same trooper attacks this player in the same way, without a theft: who joins then."""
        victim = CAUGHT_VICTIMS[1]
        go_to(friend if who is host else host, OFFICER_FAR, host, friend, "-60 0 0")
        go_to(who, victim, host, friend, "0 60 0")
        for n in people:
            host.lab.ask(f"labface {n} {thief_ref(who)}")
        time.sleep(3)
        print("  ", host.lab.ask(f"labattack {victim} {thief_ref(who)}"), flush=True)
        out = {"joined after": joining(who)}
        print("  " + json.dumps(out), flush=True)
        return out

    def pockets(who):
        who.lab.ask("setgs fPickPocketMaxChance 0")
        out = []
        for victim in CAUGHT_VICTIMS:
            before = books()
            gone = in_pocket(who, victim, ITEM)
            joined = joining(who)
            out.append({"lost": gone, "attackers": sorted(joined), "joined after": joined, "change": change(before)})
            print("  " + json.dumps(out[-1]), flush=True)
        return out

    def planted(who):
        who.lab.ask("setgs fPickPocketMaxChance 100")
        out = []
        for victim, item in zip(CAUGHT_PLANTED, (FRAG_GRENADE, FRAG_MINE)):
            if out:   # the first one hurt those around it
                again()
                who.lab.ask("setgs fPickPocketMaxChance 100")
            who.lab.ask(f"player.additem {item} 1")
            time.sleep(1)
            sneak(who)   # the game plants an explosive only for a player who sneaks
            gone = in_pocket(who, victim, item)
            dead = bool(wait_until(lambda: dead_in(host, victim), 15))
            in_box = f"item {item} " in host.lab.ask(f"labstate box {victim}")
            out.append({"lost": gone, "dead": dead, "dead for the friend": bool(wait_until(
                lambda: dead_in(friend, victim), 5)) if dead else False, "in the pocket": in_box})
            print("  " + json.dumps(out[-1]), flush=True)
        return out

    def refused():
        """The host's game can't plant it (there alone nobody may kill the target): the friend gets it back, once."""
        victim = CAUGHT_PLANTED[0]
        friend.lab.ask("setgs fPickPocketMaxChance 100")
        friend.lab.ask(f"player.additem {FRAG_GRENADE} 1")
        base = parse_items(host.lab.ask("labstate npcs"))[f"npc {victim}"]["base"]
        print("  can't be killed on the host:", base, host.lab.ask(f"SetEssential {base} 1"), flush=True)
        time.sleep(1)
        sneak(friend)
        had, start = player_items(friend).get(FRAG_GRENADE, 0), len(host.log_text())
        in_pocket(friend, victim, FRAG_GRENADE)
        wait_until(lambda: player_items(friend).get(FRAG_GRENADE, 0) >= had, 10)
        time.sleep(6)   # as long as one that was planted takes to go off, and a second one to be given back
        log = host.log_text()[start:]
        out = {"had": had, "has": player_items(friend).get(FRAG_GRENADE, 0), "dead": dead_in(host, victim),
               "refused": "not possible here, given back" in log,
               "in the pocket": f"item {FRAG_GRENADE} " in host.lab.ask(f"labstate box {victim}")}
        print("  " + json.dumps(out), flush=True)
        return out

    def no_menus(seconds):   # the host's own check of its armour stops while a talk or a message is open
        end = time.time() + seconds
        while time.time() < end:
            for c in (host, friend):
                if "a menu is open" in c.lab.ask("status"):
                    c.lab.ask("closemenu")
            time.sleep(0.5)

    def disguised(who):
        for n in people:   # the ranger's distance counts, so nobody may walk
            host.lab.ask(f"on {n} setrestrained 1")
        other = friend if who is host else host
        go_to(other, OFFICER_FAR, host, friend, "-60 0 0")
        go_to(who, OFFICER_FAR, host, friend, "60 0 0")
        put_on(who, NCR_ARMOUR)
        party_war(host, "ncr")
        no_menus(3)
        first = would(who)
        go_to(who, OFFICER, host, friend, "80 0 0")
        for n in people:
            host.lab.ask(f"labface {n} {thief_ref(who)}")
        no_menus(12)   # the ranger may greet the host first
        out = {"before": first, "seen through, no fight yet": would(who)}
        for n in people:   # the alarm goes with the start of the officer's fight
            host.lab.ask(f"on {n} setrestrained 0")
        fights = lambda: OFFICER in attackers(who)
        out["by itself"] = bool(wait_until(fights, 12))
        if not out["by itself"]:
            host.lab.ask(f"on {OFFICER} startcombat {'player' if who is host else thief_ref(who)}")
            wait_until(fights, 8)
        for n in people:
            host.lab.ask(f"labface {n} {thief_ref(who)}")
        time.sleep(4)
        print("  the ranger:", parse_items(host.lab.ask("labstate npcs")).get(f"npc {OFFICER}"), "host at",
              host.lab.ask("status"), flush=True)
        out.update({"seen through": would(who), "attackers": attackers(who)})
        print("  " + json.dumps(out), flush=True)
        return out

    ready()
    both_in(host, friend, OFFICER_PLACE)
    time.sleep(5)
    print("host saves:", host.lab.ask(f'save "{CAUGHT_SAVE}"'), flush=True)
    time.sleep(6)
    for _ in range(PLAIN_FIGHTS):
        for who in (host, friend):
            print(f"plainly: the {who.role}", flush=True)
            again()
            seen.setdefault("plainly", {}).setdefault(who.role, []).append(plainly(who)["joined after"])
    for what in (pockets, planted, disguised):
        for who in (host, friend):
            print(f"{what.__name__}: the {who.role}", flush=True)
            again()
            seen.setdefault(what.__name__, {})[who.role] = what(who)
    print("refused: the friend", flush=True)
    again()
    seen["refused"] = back = refused()
    args.extra["caught"] = seen
    watch.compared.add("caught")

    for n, (h, f) in enumerate(zip(*(seen["pockets"][r] for r in ("host", "friend"))), 1):
        if h["lost"] or f["lost"]:
            problems.append(f"caught {n}: an item was lost ({h['lost']} and {f['lost']})")
        if h["change"] != f["change"]:
            problems.append(f"caught {n}: karma and reputation changed by {f['change']} for the friend, {h['change']} "
                            "for the host")
        victim = CAUGHT_VICTIMS[n - 1]
        if (victim in h["attackers"]) != (victim in f["attackers"]):
            problems.append(f"caught {n}: {f['attackers']} attacked the friend, {h['attackers']} the host")
    if any(CAUGHT_VICTIMS[1] not in fight for r in ("host", "friend") for fight in seen["plainly"][r]):
        problems.append(f"a plain fight never started: {seen['plainly']}")
    h, f = (sum(OFFICER in fight for fight in seen["plainly"][r]) for r in ("host", "friend"))
    if f - h > 1:   # now and then the ranger helps against the host too
        problems.append(f"a trooper attacks without a theft: the ranger, who watches, fought the friend {f} times of "
                        f"{PLAIN_FIGHTS}, the host {h} times")
    if not seen["pockets"]["host"][1]["attackers"]:
        problems.append("nobody attacked the host caught twice, so this tests nothing")
    for what, h, f in zip(("grenade", "mine"), *(seen["planted"][r] for r in ("host", "friend"))):
        if h != f:
            problems.append(f"a {what} in a pocket: {f} for the friend, {h} for the host")
    if not back["refused"]:
        problems.append(f"the host's game never refused the grenade, so this tests nothing: {back}")
    if back["has"] != back["had"] or back["dead"] or back["in the pocket"]:
        problems.append(f"a grenade the host's game can't plant: {back}")
    if not seen["planted"]["host"][0]["dead"]:
        problems.append("the host's grenade didn't kill, so this tests nothing")
    h, f = (seen["disguised"][r] for r in ("host", "friend"))
    if h["before"] or f["before"]:
        problems.append(f"in armour, not seen through yet: {f['before']} would attack the friend, {h['before']} the host")
    for name, seen_by in (("host", h), ("friend", f)):
        if seen_by["seen through, no fight yet"] != [OFFICER]:
            problems.append(f"before the ranger fights, {seen_by['seen through, no fight yet']} would attack the {name}")
    if len(h["seen through"]) < 2:
        problems.append(f"only {h['seen through']} would attack the host seen through, so this tests nothing")
    if len(f["seen through"]) < 2:
        problems.append(f"seen through: {f['seen through']} would attack the friend, {h['seen through']} the host")
    if problems:
        raise Failure(f"caught scenario, {len(problems)} faults: " + " | ".join(problems))


# Where, who starts it, who is near, and whether the player hits the first one
GANGERS = ("000E81D3", "000D7036", "000A5AD7", "000A5ADA", "000D7037", "000E81D2")   # Eddie's room in the prison
ONLOOKER_FIGHTS = {"a settler attacks": ("cow WastelandNV -18 -1", ("00104F03", "00104C80", "00104F0A"), False),
                   "a Powder Ganger attacks": ("coc NCRPrisonAdministration", GANGERS, False),
                   "a Powder Ganger is hit": ("coc NCRPrisonAdministration", GANGERS, True)}
# groups whose script moves a quest too, and that quest
VAN_GRAFFS = ("0010D8E5", "0010D8E7", "001183A8", "001183AA", "001183AC", "001183AE", "001183B0")   # the Silver Rush
TROOPERS = ("0010C6D6", "001541C4", "0010C6D5", "0010C6DF", "0010C6DC")   # of the NCR, in Boulder City
GROUP_FIGHTS = {"Jean-Baptiste is hit": ("coc FreesideSilverRush", VAN_GRAFFS, True, "00124123"),
                "a trooper in Boulder City is hit": ("cow BoulderCityWorld 1 1", TROOPERS, True, "0010E908")}
# that quest is under way first; what moves is its bEnemyNCR, not its stage
QUEST_FIRST = {"0010E908": ("SetStage VMS20 10",)}
QUEST_VAR = {"0010E908": 37}
TALK_FIGHTS = {"a Powder Ganger in a talk is hit": ("coc NCRPrisonAdministration", GANGERS, True)}
GANGS = {GANGERS: 4, VAN_GRAFFS: 4, TROOPERS: 3}   # and how many must fight the host


def quest_state(copy, quest):
    """The quest's stage, and the variable that tells of the fight where the stage doesn't."""
    stage = quest_stage(copy, quest)
    return (stage, script_var(copy, quest, QUEST_VAR[quest])) if quest in QUEST_VAR else stage


def scenario_groupquests(host, friend, args, watch):
    """The same with groups whose script moves a quest when one of them starts to fight: the group must turn on the friend
    as on the host, and the quest must come as far in both games."""
    scenario_onlookers(host, friend, args, watch, GROUP_FIGHTS)


def scenario_talkhit(host, friend, args, watch):
    """The same with somebody who is hit while another NPC talks with them: they must fight the friend as the host."""
    scenario_onlookers(host, friend, args, watch, TALK_FIGHTS)


def scenario_onlookers(host, friend, args, watch, tried=ONLOOKER_FIGHTS):
    """Who joins a fight, for the host and then for the friend: a settler of Goodsprings attacks the player with two others
    near, one of a group of Powder Gangers does, and the player hits that one. The settlers must keep out of it for both, and
    the whole gang must turn on the friend as on the host."""
    problems, seen = [], args.extra.setdefault("onlookers", {})
    save = "nvtest-onlookers"
    for c in (host, friend):   # once: it turns over, and a load leaves it
        print("god mode:", c.lab.ask("tgm"), flush=True)

    def load(name):
        print("host loads:", host.lab.ask(f'load "{name}"'), flush=True)
        time.sleep(3)
        host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
        friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the load")
        host.wait_status(r"\(1 others\)", 240, "the friend back after the load")

    # Each fight begins in the same world: a group stays hostile, and the end of the Van Graffs' quest pleases the NCR,
    # whose troopers then let a hit pass.
    print("host saves:", host.lab.ask(f'save "{save}-start"'), flush=True)
    time.sleep(6)
    for number, what in enumerate(tried):
        if number:
            load(f"{save}-start")
        way, people, hit, *quest = tried[what]
        stages, hostile = {}, {}
        first = people[0]
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask(way)
        if people not in GANGS:
            host.lab.ask("set gamehour to 12")
        for q in quest:
            for line in QUEST_FIRST.get(q, ()):
                print("  ", line, host.lab.ask(line), flush=True)
            print("  the quest:", quest_state(host, q), flush=True)
        wait_quiet(host, friend, 12)
        print("host saves:", host.lab.ask(f'save "{save}"'), flush=True)
        time.sleep(6)
        for who in (host, friend):
            print(f"{what}: the {who.role}", flush=True)
            log_from = {c.role: len(c.log_text()) for c in (host, friend)}
            load(save)
            # Both are there, as in play; whom the NPCs fight must depend on who did it, not on who is near
            spots = {who.role: "0 150 20", (friend if who is host else host).role: "90 190 20"}
            senses = lambda n: [(float(d), los == "1") for d, los in re.findall(
                r"distance=(\d+) los=(\d)", host.lab.ask(f"labsenses {n}"))]
            away = lambda n: [d for d, _ in senses(n)]
            if people not in GANGS:   # they walk about, in and out of houses: brought to the players, who stand where they came in
                for _ in range(4):   # one may be put back where it was
                    for n, spot in zip(people, ("0 200 20", "350 250 20", "-350 250 20")):
                        if max(away(n), default=9999) > 450:
                            host.lab.ask(f"on {n} moveto player {spot}")
                    wait_quiet(host, friend, 4)
                    if all(max(away(n), default=9999) < 1000 for n in people):
                        break
            for turn in range(8 if people in GANGS else 1):
                # That one walks on, and just after a load the friend's game may still have it somewhere else. Someone who
                # is hit by a player it can't see may not fight back.
                if people in GANGS:
                    for c in (host, friend):   # from another side each time: they may be behind a wall
                        x, y, z = map(int, spots[c.role].split())
                        for _ in range(turn % 4):
                            x, y = -y, x
                        go_to(c, first, host, friend, f"{x} {y} {z}")
                me = "14" if who is host else \
                    parse_items(host.lab.ask("labstate standins"))[f"standin {friend_player_id(friend)}"]["ref"]
                for n in people:
                    host.lab.ask(f"labface {n} {me}")
                time.sleep(3)
                now = senses(first)
                if len(now) == 2 and max(d for d, _ in now) < 500 and now[0 if who is host else 1][1]:
                    break
            for n in people:
                near = away(n)
                if (n == first or people not in GANGS) and (len(near) != 2 or max(near) > (500 if n == first else 1500)):
                    problems.append(f"{what}, the {who.role}: {n} is {near} from the players, so this tests nothing")
            sides = {"host": "host", f"player {friend_player_id(friend)}": "friend"}
            fights = lambda: {n: sides[t] for n in people if (t := host.lab.ask(f"labtarget {n}").strip()) in sides}
            if early := fights():
                problems.append(f"{what}, the {who.role}: {early} fought before it began")
            before = quest_state(host, quest[0]) if quest else None
            print("  ", first, "at first:", host.lab.ask(f"labsenses {first}"), flush=True)
            if tried is TALK_FIGHTS:
                for talker in people[1:] * 2:
                    host.lab.ask(f"on {talker} startconversation {first} GREETING")
                    if talks := wait_until(lambda: host.lab.ask(f"labintalk {first}") == "yes", 4):
                        break
                print("   in a talk with", talker if talks else "nobody", flush=True)
                if not talks:
                    problems.append(f"{what}, the {who.role}: {first} is in no talk, so this tests nothing")
            print("  ", who.lab.ask(f"labhurt {first} 5") if hit else host.lab.ask(f"labattack {first} {me}"), flush=True)
            joined, whom, start = {}, {"host": set(), "friend": set()}, time.time()
            while time.time() - start < 20:
                for n, side in fights().items():
                    joined.setdefault(n, round(time.time() - start, 1))
                    whom[side].add(n)
                time.sleep(0.2)
            seen.setdefault(what, {})[who.role] = joined
            for q in quest:
                stages[who.role] = [before, *(quest_state(c, q) for c in (host, friend))]
                print("  the quest before, then the host's and the friend's:", stages[who.role], flush=True)
            print("  joined after", json.dumps(joined), "against", {k: len(v) for k, v in whom.items()}, flush=True)
            # Friends of the one attacked come to help in any case. A group that has turned would attack every player.
            hostile[who.role] = sorted(n for n in people if (would := [int(v) for v in re.findall(
                r"(?:me|player \d+) (\d+)", host.lab.ask(f"labfight {n}"))]) and len(would) == 2 and all(would))
            print("  would attack both players now:", hostile[who.role], flush=True)
            print("  ", first, "at last:", host.lab.ask(f"labsenses {first}"), flush=True)
            for n in people:   # who stood by, and why
                if n not in joined:
                    print("  ", n, "would attack", host.lab.ask(f"labfight {n}"), "|", host.lab.ask(f"labsenses {n}"), flush=True)
            for c in (host, friend):
                if re.search(r"Game over", c.log_text()[log_from[c.role]:]):
                    problems.append(f"{what}, the {who.role}: the {c.role}'s game was over, so this tests nothing")
            if first not in joined:
                rows = parse_items(host.lab.ask("labstate npcs"))
                print("  they are", {n: rows.get(f"npc {n}") for n in people}, flush=True)
        h, f = (set(seen[what][r]) for r in ("host", "friend"))
        gang = GANGS.get(people)   # they all turn on the player; the last one may still be on the way
        if first not in f or (len(f) < len(h) - 1 if gang else h != f):
            problems.append(f"{what}: {sorted(f)} joined the friend's fight, {sorted(h)} the host's")
        if gang and (len(hostile["host"]) < gang or set(hostile["friend"]) != set(hostile["host"])):
            problems.append(f"{what}: {hostile['friend']} are hostile to both players after the friend's fight, "
                            f"{hostile['host']} after the host's")
        if stages and (stages["host"] != stages["friend"] or len(set(stages["friend"][1:])) > 1):
            problems.append(f"{what}: the quest went {stages['friend']} for the friend, {stages['host']} for the host")
        if stages and stages["host"][0] == stages["host"][1]:
            problems.append(f"{what}: the quest didn't move for the host, so this tests nothing")
        if first not in h or gang and len(h) < gang:
            problems.append(f"{what}: only {sorted(h)} fought the host, so this tests nothing")
    watch.compared.add("onlookers")
    if problems:
        raise Failure(f"onlookers scenario, {len(problems)} faults: " + " | ".join(problems))


CLINIC_QUEST = "001474CB"
IMPLANT_COUNT, IMPLANT_LIMIT = 13, 14
IMPLANTS = {"strength": ("0014C128", "0014C069", 2), "endurance": ("0014C509", "0014C12E", 4),
            "perception": ("0014C50A", "0014C12D", 3)}   # line that sells it, perk, the clinic's variable
IMPLANT_PRICE = 4000
IMPLANT_SAVE = "nvtest-implants"


def implants_of(copy):
    out = {name: int(number_from(copy, f"player.HasPerk {perk}")) for name, perk in
           (("strength", "ImplantStrengthPerk"), ("endurance", "ImplantEndurancePerk"),
            ("perception", "ImplantPerceptionPerk"))}
    out["flags"] = {name: int(script_var(copy, CLINIC_QUEST, v[2])) for name, v in IMPLANTS.items()}
    out["count"] = int(script_var(copy, CLINIC_QUEST, IMPLANT_COUNT))
    out["full"] = int(script_var(copy, CLINIC_QUEST, IMPLANT_LIMIT))
    out["base"] = int(number_from(copy, "player.GetBaseActorValue Endurance"))
    return out


def scenario_implants(host, friend, args, watch):
    """Each player buys implants at the clinic. What the clinic remembers must be the buyer's own: the other can still
    buy the same one, and the limit counts against their own Endurance. The same after a save and a load, and after
    the friend leaves and joins again."""
    problems = []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask(f"player.additem {CAPS} 20000")
    # the friend's Endurance allows one, the host's more
    print("endurance:", friend.lab.ask("player.setav endurance 1"), host.lab.ask("player.setav endurance 5"), flush=True)
    both_near(host, friend, USANAGI)

    def check(what, wanted):
        end = time.time() + 8
        while time.time() < end:
            now = {c.role: implants_of(c) for c in (host, friend)}
            if all(is_right(now[role], wanted[role]) for role in now):
                break
            time.sleep(0.5)
        args.extra[what] = now
        print(f"  {what}: {now}", flush=True)
        for role in now:
            if not is_right(now[role], wanted[role]):
                problems.append(f"{what}: the {role} has {now[role]}, wanted {sorted(wanted[role]) or 'none'}")

    def is_right(now, names):
        return (all(now[n] == (n in names) and now["flags"][n] == (n in names) for n in IMPLANTS) and
                now["count"] == len(names) and now["full"] == (len(names) >= now["base"]))

    def buy(who, name):
        line = IMPLANTS[name][0]
        caps = {c.role: player_items(c).get(CAPS, 0) for c in (host, friend)}
        print(f"{who.role} buys {name}:", who.lab.ask(f"labline {USANAGI} {line} 0"),
              who.lab.ask(f"labline {USANAGI} {line} 1"), flush=True)
        wait_quiet(host, friend, 9)
        for c in (host, friend):
            c.lab.ask("closemenu")
            paid = caps[c.role] - player_items(c).get(CAPS, 0)
            if paid != (IMPLANT_PRICE if c is who else 0):
                problems.append(f"{who.role} buys {name}: the {c.role} paid {paid}")

    check("at first", {"host": set(), "friend": set()})
    buy(friend, "strength")
    check("the friend bought strength", {"host": set(), "friend": {"strength"}})
    buy(host, "strength")
    buy(host, "perception")
    have = {"host": {"strength", "perception"}, "friend": {"strength"}}
    check("the host bought strength and perception", have)

    print("host saves:", host.lab.ask(f'save "{IMPLANT_SAVE}"'), flush=True)
    friend.wait_log(rf'ours is saved \(".*{IMPLANT_SAVE}', 90, "the friend's save that goes with the host's")
    print("host loads:", host.lab.ask(f'load "{IMPLANT_SAVE}"'), flush=True)
    time.sleep(5)
    host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
    host.wait_status(r"\(1 others\)", 240, "the friend back after the load")
    friend.wait_status(r"world loaded.*co-op joined", 240, "the friend after the host's load")
    wait_quiet(host, friend, 8)
    check("after a load", have)
    rejoin(host, friend, args)
    wait_quiet(host, friend, 8)
    # rejoin loads the friend's first character, who never bought any
    check("after the friend joined again as another character", {"host": have["host"], "friend": set()})
    watch.compared.add("implants")
    if problems:
        raise Failure(f"implants scenario, {len(problems)} faults: " + " | ".join(problems))


# scenarios that pass or fail on crashes alone; their differences are kept as findings
REPORT_ONLY = {"breaker", "guarddoor", "listshrink", "bodydress", "batchquery", "addloop", "queueloop", "weaponclash", "farplanes", "farreload", "farcompany", "farbody", "damfloor", "damledge", "copychurn", "idlepair", "leftbodies", "bodyswap", "lostwalk", "lightqueue", "putback", "copyrace", "deadgroup", "gonegroup", "lostgroup", "lostfollower", "latehelmet", "nocell", "freeditem", "freeduser", "farground", "nobody", "farmem", "videotextures", "devicelost", "farahead", "alttab", "fartight", "far", "arrivebeside", "fargrid", "gridpush", "cellclash", "fightrevive", "patrolgone",
               "scriptload", "soak", "texturetable", "purgeclash", "instep", "followload", "itemload", "itemloadold", "farinterior", "halfloaded", "topsfloorlate", "nearbynumbers"}
REPEAT_SECONDS = 20
REPEATS_MAX = REPEAT_SECONDS // 2 + 2   # an animation played all the time counts once in 2 s


def log_since(copy, start, pattern):
    """The matches of pattern in the copy's log after start, counted by their first group."""
    found = {}
    for m in re.finditer(pattern, copy.log_text()[start:]):
        found[m.group(1)] = found.get(m.group(1), 0) + 1
    return found


def scenario_repeats(host, friend, args, watch):
    """Things the mod must not do over and over. Signs at Primm that a script animates every frame: the host may note
    each about once in 2 s. A door to another area that was locked in the friend's game alone and keeps that lock's
    level: the friend may set it right a few times, not at every look for as long as it is near. (Its open flag isn't
    tried: setting a door to another area open overflows the game's stack, so nothing may do that.)"""
    sample(host, friend, args, watch, 8)
    # 1. objects
    start = len(host.log_text())
    wait_quiet(host, friend, REPEAT_SECONDS)
    plays = log_since(host, start, r"Objects: a script played (\S+ \(\d+\) on [0-9A-F]{8})")
    args.extra["plays"] = plays
    print(f"plays the host noted in {REPEAT_SECONDS} s:", plays, flush=True)
    failed = [f"the host noted {n} plays of {what} in {REPEAT_SECONDS} s" for what, n in plays.items()
              if n > REPEATS_MAX]
    if not plays:
        failed.append("no object here is animated by a script: nothing tested")

    # 2. doors to another area
    h, f = locks_of(host), locks_of(friend)
    away = sorted((r for r in set(h) & set(f) if h[r].get("kind") == "door" and h[r].get("away") == "1"
                   and h[r].get("locked") == "0" and f[r].get("locked") == "0"), key=lambda r: float(f[r]["dist"]))
    print("doors to another area:", {r: (h[r], f[r]) for r in away[:4]}, flush=True)
    if not away:
        raise Failure("repeats scenario: no unlocked door to another area near both")
    level = away[0]
    start = len(friend.log_text())
    print("friend's game alone: door", level, "locked:", friend.lab.ask(f"on {level} lock 25"), flush=True)
    wait_quiet(host, friend, 10)
    f = locks_of(friend)
    print("friend's door after 10 s:", f.get(level), flush=True)
    sets = log_since(friend, start, r"Door ([0-9A-F]{8}) set ")
    args.extra["door_sets"] = sets
    print("doors the friend's game set in 10 s:", sets, flush=True)
    failed += [f"the friend's game set door {r} {n} times in 10 s" for r, n in sets.items() if n > 4]
    if not sets.get(level):
        failed.append(f"the friend's game never set door {level} as the host's: nothing tested")
    if f.get(level, {}).get("locked") != "0":
        failed.append(f"door {level} is still locked in the friend's game alone")
    if failed:
        raise Failure("repeats scenario: " + "; ".join(failed))
    sample(host, friend, args, watch, 8)
    watch.compared.add("repeats")


GLOBES = "0011A9F1"            # VDialogueLucky38Penthouse: Jane pays for each snow globe counted here
GLOBE_ITEM = "0015DB3D"       # one from the Strip
GLOBE_LYING = "0015E140"      # the one at Goodsprings' cemetery
GLOBE_DROPPED = "0015DB3A"    # that one in a pocket
VALLEY = "000E327C"           # VDialogueHiddenValley: the patrols' tapes found
PATROL_TAPE = "0015D9DB"
FORT = "00140C3A"             # VMS45
VAULT_BOX, VAULT_MK2, DAM_BATTLE = "00154238", "0017718A", "00133075"   # Hoover Dam: the Securitrons' vault
FORT_ARRIVAL = "00131F98"     # the box where one arrives at the Fort
FORLORN = "001295AC"          # a box that counts, once for 10 of the ears handed in
MORALE_QUEST = "001214AA"    # VMS30
TOPS_BENNY = "001190A6"      # a box in the Tops where one first sees Benny
BENNY_SEEN = "00118AC1"      # globals: VStoryEventBennySeen, VStoryEventKnowsKhansInvolved
KNOWS_KHANS = "00118ABE"
KHANS_NOTE = "0016189B"      # an item whose script sets the second one


def quest_value(copy, quest, name):
    v = {k.lower(): x for k, x in re.findall(r"(\w+)=(\S+)", copy.lab.ask(f"labrefvars {quest}"))}
    if name.lower() not in v:
        raise Failure(f"friendprogress scenario: no {name} in {quest}: {list(v)[:20]}")
    return round(float(v[name.lower()].split("/")[0]))


def scenario_friendprogress(host, friend, args, watch):
    """What the friend finds alone counts in the host's game as if the host had: snow globes, a patrol's tape, places
    walked into. Each once, whoever does it, and an item a script gives both players counts once too."""
    found = args.extra["friendprogress"] = {}
    bad = []

    def step(what, quest, name, change, do):
        before = [quest_value(c, quest, name) for c in (host, friend)]
        do()
        wait_quiet(host, friend, 6)
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")   # some finds come with a message, which stops the game until it is closed
        wait_quiet(host, friend, 1)
        after = [quest_value(c, quest, name) for c in (host, friend)]
        found[what] = {"variable": name, "before (host, friend)": before, "after": after, "wanted": before[0] + change}
        print(f"  {what}: {name} {before} -> {after}, wanted {before[0] + change}", flush=True)
        if after != [before[0] + change] * 2:
            bad.append(what)

    if args.friend_progress == "off":
        friend.lab.ask("labprogress off")
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    wait_quiet(host, friend, 12)

    def travels(c, place, seconds=12):
        """The game finds most references only once their cell is loaded."""
        print(f"  {c.role} travels ({place}):", c.lab.ask(place), flush=True)
        wait_quiet(host, friend, seconds)
        c.lab.ask("CloseAllMenus")

    def goes(c, ref):
        return lambda: print(f"  {c.role} goes to {ref}:", c.lab.ask(f"player.moveto {ref}"), flush=True)

    step("the friend gets a snow globe", GLOBES, "iSnowglobeCount", 1,
         lambda: friend.lab.ask(f"player.additem {GLOBE_ITEM} 1"))
    step("a script gives both a snow globe", GLOBES, "iSnowglobeCount", 1,
         lambda: host.lab.ask(f"player.additem {GLOBE_ITEM} 1"))
    step("the friend gets a patrol's tape", VALLEY, "PatrolsFound", 1,
         lambda: friend.lab.ask(f"player.additem {PATROL_TAPE} 1"))
    travels(friend, "cow WastelandNV -16 3", 15)
    step("the friend picks one up at Goodsprings", GLOBES, "iSnowglobeCount", 1,
         lambda: print("  friend takes it:", friend.lab.ask(f"on {GLOBE_LYING} activate player"), flush=True))
    host.lab.ask("set vFreeformForlornHope03.LegionEarTotal to 10")
    travels(friend, "coc CampForlornHope01")
    step("the friend walks into a box that counts once", MORALE_QUEST, "iForlornHopeMorale", 1, goes(friend, FORLORN))
    travels(host, "coc CampForlornHope01")
    step("then the host does", MORALE_QUEST, "iForlornHopeMorale", 0, goes(host, FORLORN))
    def sees_benny():
        travels(friend, "coc TopsCasino")   # may put them in the box already
        goes(friend, TOPS_BENNY)()

    step("the friend sees Benny in the Tops", BENNY_SEEN, "value", 1, sees_benny)
    # a script that went by another value than the host's has nothing to say about it
    host.lab.ask("set VStoryEventKnowsKhansInvolved to 5")
    step("the friend's story doesn't set the host's back", KNOWS_KHANS, "value", 0,
         lambda: friend.lab.ask(f"player.additem {KHANS_NOTE} 1"))
    rejoin(host, friend, args)
    wait_quiet(host, friend, 12)
    step("the friend leaves and joins again", GLOBES, "iSnowglobeCount", 0, lambda: None)
    if bad:
        raise Failure(f"friendprogress scenario: not counted right: {bad}; {found}")
    watch.compared.add("friendprogress")


BENNY_AT_FORT = "001344BF"
JACOBSTOWN = "0013BF54"         # VDialogueJacobstown
MERCENARY_BOX = "00148A30"      # the box in the lodge that brings Jacobstown's mercenaries
MERCENARIES = "00148A2E"
TOPS_AMBUSH = "0011750D"        # the box in the Tops' presidential suite
TOPS_GOON = "00117510"
BENNY_FLED = "00118AC3"         # global VStoryEventBennyFled
VICTOR_BOX = "00159816"         # the box near Goodsprings that brings Victor
VICTOR_GUARD = "00154151"       # VES01VictorGSMyBodyGuard


def switched_off(copy, ref):
    reply = copy.lab.ask(f"laboff {ref}")
    if reply not in ("on", "off"):
        raise Failure(f"laboff {ref} on the {copy.role}: {reply}")
    return reply == "off"


def area_visits(host, friend, args, name, places):
    """The friend goes to each place alone, then the host does. Returns what each game had before, between and after."""
    found = args.extra[name] = {}
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    for what, place, box, ready, look in places:
        host.lab.ask(f"player.moveto {AWAY}")
        wait_quiet(host, friend, 10)
        for line in ready:
            print(f"  {line}:", [c.lab.ask(line) for c in (host, friend)], flush=True)
        wait_quiet(host, friend, 3)
        seen = found[what] = {"before": {c.role: look(c) for c in (host, friend)}}
        for c in (friend, host):
            print(f"  the {c.role} travels ({place}):", c.lab.ask(place), flush=True)
            wait_quiet(host, friend, 15)
            c.lab.ask("CloseAllMenus")
            print(f"  the {c.role} goes to {box}:", c.lab.ask(f"player.moveto {box}"), flush=True)
            wait_quiet(host, friend, 25 if box == TOPS_AMBUSH and c is friend else 8)
            for one in (host, friend):
                one.lab.ask("CloseAllMenus")
            wait_quiet(host, friend, 1)
            seen[f"after the {c.role}"] = {one.role: look(one) for one in (host, friend)}
            c.lab.ask(f"player.moveto {AWAY}")
            wait_quiet(host, friend, 8)
        print(f"  {what}: {seen}", flush=True)
    return found


def scenario_hostscenes(host, friend, args, watch):
    """A place that waits for the host's player isn't used up by a friend who was there first."""
    found = area_visits(host, friend, args, "hostscenes", [
        ("Victor helps out", "cow WastelandNV -17 4", VICTOR_BOX, [],
         lambda c: quest_value(c, VICTOR_GUARD, "nVictorAttack"))])
    seen = found["Victor helps out"]
    got = [seen[k]["host"] for k in ("before", "after the friend", "after the host")]
    if got != [0, 0, 1] or not re.search(rf"script \w+ on {VICTOR_BOX} ran here", friend.log_text()):
        raise Failure(f"hostscenes scenario: the host's story should say 0, 0, 1 and says {got}; {found}")
    watch.compared.add("hostscenes")


def scenario_friendareas(host, friend, args, watch):
    """A friend alone walks into places that bring people in: the host's game plays them itself, once, also what they do
    some seconds later. The host's own visit afterwards does nothing twice."""
    found = area_visits(host, friend, args, "friendareas", [
        ("Benny at the Fort", "cow WastelandNV 23 9", FORT_ARRIVAL, ["set VStoryEventBennyFled to 1"],
         lambda c: [switched_off(c, BENNY_AT_FORT), quest_value(c, FORT, "bPlayerAtFort")]),
        ("Jacobstown's mercenaries", "coc JacobstownLodge", MERCENARY_BOX, [],
         lambda c: [switched_off(c, MERCENARIES), quest_value(c, JACOBSTOWN, "MercenaryTrouble")]),
        # the goons come and Benny is gone 15 seconds after one steps in
        ("the Tops' ambush", "coc 2ETopsPresidentialSuite", TOPS_AMBUSH,
         ["set VStoryEventBennyFled to 0", "set VMQTops.BennyAmbush to 2", "set VMQTops.BennyGoToPresidential to 1"],
         lambda c: [switched_off(c, TOPS_GOON), quest_value(c, BENNY_FLED, "value")]),
        # last: it starts a stretch of the final battle
        ("the Securitrons' vault", "cow WastelandNV 18 7", VAULT_BOX, ["set VHDBattleController.iBattleState to 3"],
         lambda c: [switched_off(c, VAULT_MK2), int(quest_value(c, DAM_BATTLE, "iCurrentZone") == 4)])])
    bad = []
    for what, seen in found.items():
        for when, role, want in (("before", "host", [True, 0]), ("after the friend", "host", [False, 1]),
                                 ("after the friend", "friend", [False, 1]), ("after the host", "host", [False, 1])):
            got = seen[when][role]
            if got != want and not (role == "friend" and got[0] == want[0]):   # its own copy of a global may lag
                bad.append(f"{what}, {when}, the {role}: {got}, wanted {want}")
    ran = {box: len(re.findall(rf"stepped into {box}; ran its script", host.log_text()))
           for box in (FORT_ARRIVAL, MERCENARY_BOX, TOPS_AMBUSH, VAULT_BOX)}
    args.extra["friendareas_ran"] = ran
    if min(ran.values()) < 1:
        bad.append(f"not run by the host: {ran}")
    if bad:
        raise Failure(f"friendareas scenario: {bad}; {found}")
    watch.compared.add("friendareas")


def scenario_friendtalks(host, friend, args, watch):
    """Someone's script starts a talk with "the player" in a place only the friend is in. The friend has it, once; the
    host, far away, gets none, and the one who talks stays there."""
    found, bad = args.extra.setdefault("friendtalks", {}), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")

    def talks(seconds):
        """How often a conversation of their own opened in each game; each is closed again after two seconds."""
        start, since = {c.role: len(c.log_text()) for c in (host, friend)}, {}
        end = time.time() + seconds
        while time.time() < end:
            for c in (host, friend):
                c.check_alive()
                if "dialog" not in menus_of(c).lower():
                    since.pop(c.role, None)
                elif time.time() - since.setdefault(c.role, time.time()) > 2:
                    c.lab.ask("CloseAllMenus")
            time.sleep(0.25)
        # the friend's game closes one it wasn't given yet, asks, and opens it again: that is one talk
        return {"host": len(re.findall("Dialogue: a conversation with", host.log_text()[start["host"]:])),
                "friend": len(re.findall(r"Dialogue: a conversation with .* opened \(ours\)",
                                         friend.log_text()[start["friend"]:]))}

    def place(ref):
        return [round(number_from(host, f"{ref}.getpos {a}")) for a in "xyz"]

    # a line's script runs in the host's game; a script's own variables go to the friend's too
    for what, ref, line, who, seconds in (
            ("Doctor Kemp", "DoctorKempREF", "on 000F3BD5 setav Variable01 1", (host,), 30),
            ("Watkins", "MelissaWatkinsREF", "set MelissaWatkinsREF.waiting to 1", (host, friend), 20)):
        host.lab.ask(f"player.moveto {AWAY}")
        print(f"  the friend goes to {what}:", friend.lab.ask(f"player.moveto {ref}"), flush=True)
        wait_quiet(host, friend, 20)
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
        early, before = talks(6), place(ref)   # a greeting of their own, before the script's
        print(f"  {line}:", [c.lab.ask(line) for c in who], flush=True)
        got = found[what] = {"before": early, "talks": talks(seconds), "at": [before, place(ref)]}
        print(f"  {what}: {got}", flush=True)
        if got["talks"] != {"host": 0, "friend": 1}:
            bad.append(f"{what}: talks opened {got['talks']}, wanted one, the friend's")
        friend.lab.ask(f"player.moveto {AWAY}")
        wait_quiet(host, friend, 8)
    if bad:
        raise Failure(f"friendtalks scenario: {bad}")
    watch.compared.add("friendtalks")


def scenario_farleave(host, friend, args, watch):
    """Janet of the Crimson Caravan goes to Jack, or dies under the artillery, once the player is 3000 away. The friend
    stands beside her, the host is far off: she stays. When the friend has left too, it happens."""
    janet, story = "000FE245", ("000FED44", 22)   # VFreeformNellis.iJackLoveStory
    found, bad = args.extra.setdefault("farleave", {}), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    host.lab.ask("secondworld on")
    print("  the friend goes to Janet:", friend.lab.ask(f"player.moveto {janet} 0 150 20"), flush=True)
    wait_quiet(host, friend, 20)

    def of_her(c, what):
        reply = c.lab.ask(f"evalon {janet} {what}")
        try:
            return float(reply.split()[-1])
        except (ValueError, IndexError):
            raise Failure(f"farleave scenario: {what} of Janet on the {c.role}: {reply}")

    def look(what):
        at = found[what] = {c.role: {"dead": of_her(c, "getdead"),
                            "at": [round(of_her(c, f"getpos {a}")) for a in "xyz"]} for c in (host, friend)}
        print(f"  {what}: {at}", flush=True)
        return at

    def here(now, first):
        return all(not now[r]["dead"] and max(abs(a - b) for a, b in zip(now[r]["at"], first["host"]["at"])) < 3000
                   for r in now)

    first = look("before")
    if not here(first, first):
        raise Failure(f"farleave scenario: Janet isn't there alive at first, so nothing would be tested: {first}")
    # 8 last and short: with it she also sets out on foot, and is through the gate after some 14 seconds
    for value, what, seconds in ((7, "she runs to the artillery", 10), (8, "she may go to Jack", 3)):
        for c in (host, friend):
            script_var(c, *story, value)
        wait_quiet(host, friend, seconds)
        if not here(look(f"{what}, the friend beside her"), first):
            bad.append(f"{what}: gone in front of the friend")
            break
        for c in (host, friend):
            script_var(c, *story, 0)
    else:
        for c in (host, friend):
            script_var(c, *story, 7)
        print("  the friend leaves:", friend.lab.ask("cow WastelandNVmini 2 5"), flush=True)
        if not wait_for(host, friend, 40, lambda: of_her(host, "getdead"))[0]:
            bad.append("she doesn't meet her end when both are away")
        look("the friend away too")
    if bad:
        raise Failure(f"farleave scenario: {bad}")
    watch.compared.add("farleave")


def scenario_rangerradio(host, friend, args, watch):
    """The ranger in Hidden Valley's bunker starts a talk by script when someone at his radio answers its box with "Leave
    the radio alone". Only the friend is there: they get that talk, once, and the host none."""
    ranger, radio, quest = "000ACD6F", "000ACDA3", "000E327C"   # VDialogueHiddenValley: HVState is its variable 3
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
        script_var(c, quest, 3, 3)
    host.lab.ask(f"player.moveto {AWAY}")
    print("  the friend goes to the radio:", friend.lab.ask(f"player.moveto {radio} 60 60 10"), flush=True)
    wait_quiet(host, friend, 15)
    for line in (f"on {ranger} enable", f"on {radio} enable", f"on {ranger} moveto HVRangerRadioREF 150 100 0"):
        print(f"  {line}:", host.lab.ask(line), flush=True)
    wait_quiet(host, friend, 12)
    for c in (host, friend):
        c.lab.ask("CloseAllMenus")
    since = {c.role: len(c.log_text()) for c in (host, friend)}
    text = ""
    for _ in range(6):   # not while he tinkers with it
        used = friend.lab.ask(f"activate {radio}")
        wait_quiet(host, friend, 3)   # a button pressed at once is lost
        text = friend.lab.ask("gatemessage")[len("message "):].strip()
        if text:
            break
        wait_quiet(host, friend, 5)
    pressed = friend.lab.ask("messagepress 0")

    def opened(c):
        return len(re.findall(r"Dialogue: a conversation with .*" + (r" opened \(ours\)" if c is friend else ""),
                              c.log_text()[since[c.role]:]))
    wait_for(host, friend, 15, lambda: opened(friend))
    wait_quiet(host, friend, 4)
    got = args.extra["rangerradio"] = {"used": used, "text": text, "pressed": pressed, "talk": friend.lab.ask("labtalk"),
                                       "friend": opened(friend), "host": opened(host)}
    print(f"  {got}", flush=True)
    friend.lab.ask("CloseAllMenus")
    if got["friend"] != 1 or got["host"]:
        raise Failure(f"rangerradio scenario: wanted one talk, the friend's: {got}")
    watch.compared.add("rangerradio")


def scenario_boxanswers(host, friend, args, watch):
    """A script's box that only the friend answers does its work in the host's game: the ranger's radio rigged, a solar
    array at Nellis repaired, a hostage in Nelson untied, a wounded trooper treated. The host has none of the skills and is
    far away, except at Nellis. No box, fade or cost reaches the host's player."""
    problems, got = [], args.extra.setdefault("boxanswers", {})
    for c in (host, friend):
        for line in ("grouptravel off", "tgm"):
            c.lab.ask(line)
    for skill in ("explosives", "repair", "science", "medicine"):
        host.lab.ask(f"player.setav {skill} 5")
        friend.lab.ask(f"player.setav {skill} {10 if skill == 'science' else 80}")

    def value(c, form, var):
        return script_var(c, form, var)

    def on(c, ref, what):
        m = re.search(r"-?\d+(\.\d+)?\s*$", c.lab.ask(f"evalon {ref} {what}"))
        return float(m.group(0)) if m else None

    def done_with_boxes():   # "The radio is rigged" and the like stay open until someone presses OK
        for _ in range(8):
            if friend.lab.ask("messageopen") != "open":
                return
            friend.lab.ask("messagepress 0")
            wait_quiet(host, friend, 2)

    def answer(name, ref, button, uses=6):
        done_with_boxes()
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
        shows = False
        for _ in range(uses):
            used = friend.lab.ask(f"activate {ref}")
            wait_quiet(host, friend, 3)   # a button pressed at once is lost
            shows = friend.lab.ask("messageopen") == "open"
            if shows:
                break
            wait_quiet(host, friend, 4)
        text = friend.lab.ask("gatemessage")[len("message "):].strip()   # the hostage's box has buttons only
        if not shows:
            problems.append(f"{name}: no box for the friend ({used})")
        pressed = friend.lab.ask(f"messagepress {button}")
        print(f"  {name}: {text[:70]!r}, button {button}: {pressed}", flush=True)
        wait_quiet(host, friend, 1)
        if host.lab.ask("messageopen") == "open":
            shown = host.lab.ask("gatemessage")[len("message "):].strip()
            problems.append(f"{name}: the host got a box: {shown[:80]!r}")
        done_with_boxes()   # what the script says next: left open, travelling closes it and it comes back later
        return text

    def expect(name, what, seconds=8):
        wait_for(host, friend, seconds, lambda: all(want == have() for _, want, have in what))
        for label, want, have in what:
            now = have()
            got[f"{name}: {label}"] = now
            if now != want:
                problems.append(f"{name}: {label} is {now}, not {want}")

    def go(ref, x=60, y=60, z=10, host_too=False):
        host.lab.ask(f"player.moveto {ref} {x} {-y} {z}" if host_too else f"player.moveto {AWAY}")
        friend.lab.ask(f"player.moveto {ref} {x} {y} {z}")
        wait_quiet(host, friend, 18)

    parts = args.areas.split(",") if args.areas else ["radio", "array", "hostage", "trooper"]
    if "radio" in parts:
        ranger, radio, quest = "000ACD6F", "000ACDA3", "000E327C"
        for c in (host, friend):
            script_var(c, quest, 3, 3)
        go(radio)
        for line in (f"on {ranger} enable", f"on {radio} enable", f"on {ranger} moveto HVRangerRadioREF 150 100 0"):
            host.lab.ask(line)
        wait_quiet(host, friend, 10)
        answer("radio", radio, 1)
        expect("radio", [("rigged at the host", 3, lambda: value(host, quest, 6)),
                         ("the radio's own step at the host", 3, lambda: value(host, radio, 2)),
                         ("rigged at the friend", 3, lambda: value(friend, quest, 6))])
    if "array" in parts:
        quest, broken, whole = "000FED44", "001064AE", "00105035"
        before, fixed = value(host, quest, 17), value(host, quest, 33)
        go(broken, 300, 300, 60, host_too=True)
        answer("array", broken, 1)
        expect("array", [("counted at the host", before + 1, lambda: value(host, quest, 17)),
                         ("arrays left at the host", fixed - 1, lambda: value(host, quest, 33)),
                         ("counted at the friend", before + 1, lambda: value(friend, quest, 17)),
                         ("the broken one gone at the host", 1, lambda: on(host, broken, "GetDisabled")),
                         ("the whole one there at the host", 0, lambda: on(host, whole, "GetDisabled")),
                         ("the whole one there at the friend", 0, lambda: on(friend, whole, "GetDisabled"))])
    if "hostage" in parts:
        quest, hostage = "00129445", "0011F917"
        before = value(host, quest, 15)
        go(hostage, 80, 80, 10)
        answer("hostage", hostage, 1)
        expect("hostage", [("freed at the host", 1, lambda: value(host, hostage, 2)),
                           ("counted at the host", before + 1, lambda: value(host, quest, 15)),
                           ("counted at the friend", before + 1, lambda: value(friend, quest, 15)),
                           ("untied at the host", 0, lambda: on(host, hostage, "GetRestrained"))])
    if "trooper" in parts:
        quest, trooper = "001214AA", "00122B74"
        kit = ("SurgicalTubing", "Morphine", "Whiskey")
        for c in (host, friend):
            script_var(c, quest, 4, 1)
            for item in kit:
                c.lab.ask(f"player.additem {item} 1")
        go(trooper, 60, 60, 10)
        before = value(host, quest, 1)
        carried = {(c.role, i): number_from(c, f"player.GetItemCount {i}") for c in (host, friend) for i in kit}
        answer("trooper", trooper, 2)
        expect("trooper", [("treated at the host", 1, lambda: value(host, trooper, 1)),
                           ("counted at the host", before + 1, lambda: value(host, quest, 1)),
                           ("counted at the friend", before + 1, lambda: value(friend, quest, 1))] +
               [(f"{i} left with the {c.role}", carried[c.role, i] - (c is friend),
                 lambda c=c, i=i: number_from(c, f"player.GetItemCount {i}")) for c in (host, friend) for i in kit], 20)
    print(f"  {got}", flush=True)
    if problems:
        raise Failure("boxanswers scenario: " + "; ".join(problems))
    watch.compared.add("boxanswers")


SHORT_CELL = "-16 2"           # Goodsprings Cemetery, open ground
SHORT_OFF = 2400               # more than counts as there already (1500), less than a teleport (3000)


def scenario_shortfollow(host, friend, args, watch):
    """The 53 s the friend's game stood still on 2026-12-23: one player fast travels to a spot near the other, whom the group
    then takes along over a short way. That is an arrival too: the leader must not wait for them until the gate gives up."""
    got = args.extra.setdefault("shortfollow", {})
    bad = []

    def waits():
        text = host.log_text()
        return text.count("Loading: waiting for"), text.count("Loading: everyone is here")

    for leader, follower in ((friend, host), (host, friend)):
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
        leader.lab.ask("cow WastelandNV 10 -7")
        follower.lab.ask(f"cow WastelandNV {SHORT_CELL}")
        wait_quiet(host, friend, 12)
        x = number_from(follower, "player.getpos x")
        print(f"  {follower.role} steps aside from x {x}:", follower.lab.ask(f"player.setpos x {x + SHORT_OFF}"), flush=True)
        wait_quiet(host, friend, 20)   # past the time in which a group that just moved isn't led elsewhere
        host.lab.ask("grouptravel on")
        before = waits()
        leader.lab.ask(f"cow WastelandNV {SHORT_CELL}")
        start, frozen = time.time(), None
        while time.time() - start < 75:
            wait_quiet(host, friend, 0.5)
            now = waits()
            if now[0] > before[0] and now[1] >= now[0]:
                frozen = round(time.time() - start, 1)
                break
        got[f"{leader.role} leads"] = {"everyone there after s": frozen, "waits": waits()[0] - before[0]}
        print(f"  {leader.role} leads: {got[f'{leader.role} leads']}", flush=True)
        if waits()[0] == before[0]:
            raise Failure(f"the group didn't wait for anyone as {leader.role} led: nothing was tested")
        if frozen is None or frozen > 25:
            bad.append(f"{leader.role} led and stood still for {frozen or 'over 75'} s")
    if bad:
        raise Failure("shortfollow scenario: " + " | ".join(bad))
    watch.compared.add("shortfollow")


def scenario_swimmers(host, friend, args, watch):
    """The host comes to a friend at Lake Mead, where animals swim, and leaves again, four times. Both games must go on.
    Tells how often the game's own table of swimmers' places would have run over a lock."""
    seen = args.extra.setdefault("swimmers", [])
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    for n in range(4):
        for who, where in ((friend, "22 22"), (host, "21 21")):
            print(f"  {n + 1}: the {who.role} travels:", who.lab.ask(f"cow WastelandNV {where}"), flush=True)
            wait_quiet(host, friend, 25)
        for c in (host, friend):
            said = c.lab.ask("labstate self")
            if "self 0" not in parse_items(said):
                raise Failure(f"swimmers scenario: visit {n + 1}: the {c.role}'s game stands still ({said})")
        seen.append({c.role: len(re.findall("a swimmer's place went past", c.log_text())) for c in (host, friend)})
        print(f"  {n + 1}: both go on; the table would have run over so far: {seen[-1]}", flush=True)
        host.lab.ask("cow WastelandNV -18 3")
        wait_quiet(host, friend, 10)
    watch.compared.add("swimmers")


# The areas the host runs for a friend (RunsForFriend): how to get there, and one box of each script. In pieces, for
# the length of a run.
SWEEP = {
    "a": [
        ("coc 2ENCREmbassy01", "0011C0C0"),
        ("coc 2ETopsBennysFloor", "00151E83"),
        ("coc 2ETopsPresidentialSuite", "0011750D"),
        ("coc CampForlornHopeCommandCenter", "001298AF"),
        ("coc CampMCTermInt02", "000FDA8D"),
        ("coc CampSearchlightHiddenCave", "0015EECC"),
        ("coc GSProspectorSaloonInterior", "0016AD06 0010521E"),
        ("coc Gomorrah01", "0012085F"),
        ("coc HiddenValley01", "000A46CE 00176269"),
        ("coc HiddenValleyBunker1", "0014F0F5 000E27FA 000A41B8"),
        ("coc HooverDamIntOliverArea", "00140CDB 00141199"),
        ("coc HooverDamIntPowerPlant01", "0017B593 0014C654"),
        ("coc HooverDamIntPowerPlant01b", "00157EF3 00161F09"),
        ("coc HooverDamIntPowerPlant04", "001735CA"),
        ("coc JacobstownLodge", "00148A30"),
        ("coc Lucky38CasinoFloor01", "0016B094"),
    ],
    "b": [
        ("coc SLprospectorsDenINT", "00173FA0"),
        ("coc ULRooms", "00116F15"),
        ("coc Vault34b", "00138B88"),
        ("coc Vault34c", "00138CAD"),
        ("cow WastelandNV -1 13", "001618CF"),
        ("cow WastelandNV -17 1", "00172FC6"),
        ("cow WastelandNV -19 16", "0017908A"),
        ("cow WastelandNV -3 17", "001287F7"),
        ("cow WastelandNV -5 -1", "0014F0FC"),
        # not 0013BF66 (Nipton): it hangs a thousand units over the ground, and nobody gets there
        ("cow WastelandNV -9 -6", "000D7F5E"),
        ("cow WastelandNV 16 5", "00133F28"),
        ("cow WastelandNV 17 6", "001377B8"),
        ("cow WastelandNV 18 7", "001377B6"),
        ("cow WastelandNV 19 6", "00133F21"),
    ],
    "c": [
        ("cow WastelandNV 20 5", "0015CE02"),
        ("cow WastelandNV 21 5", "001777C7"),
        ("cow WastelandNV 23 9", "00131F98"),
        ("cow WastelandNV 24 4", "001554E8"),
        ("cow WastelandNV 8 30", "000FF57A"),
        ("coc NVDLC01Lobby", "0100C73D"),
        ("coc NVDLC01PoliceStation", "01013A7E"),
        ("coc NVDLC01Vault", "010126A3"),
        ("coc NVDLC02EasternVirginAngelCave", "0200F30C"),
    ],
    "d": [
        ("coc NVDLC03ForbiddenZone", "03012D5A"),
        ("coc NVDLC04DivideSLWasteDisposal", "0400C82F"),
        ("coc NVDLC04DivideStartBldg", "0400D910"),
        ("coc NVDLC04DivideUlyssesTemple", "04009389"),
        ("coc NVDLC04Silo01", "0400A8F6 0400892B"),
        ("coc NVDLC04Silo02", "0400B6BD 0400DCD2 0400E10C"),
    ],
    # these need their quest to be further on than in the save (SWEEP_FIRST), or are in another outdoor world
    "e": [
        ("coc HooverDamIntPowerPlant01", "0014E965"),
        ("coc HooverDamIntPowerPlant01b", "00158642 00157F0A"),
        ("coc HooverDamIntPowerPlant02", "0014E9C3"),
        ("coc HooverDamIntPowerPlant03", "0014E992"),
        ("coc HooverDamIntPowerPlant04", "0014F0C1"),
        ("cow WastelandNV 16 6", "0014AE21 0014AE1E"),
        ("cow WastelandNV 17 7", "0014AE1C"),
        # not 00133073 (the Remnants' other way in): it lies thousands of units under the ground
        ("cow WastelandNV 19 6", "001480C5 0013854A"),
        ("cow WastelandNV 20 6", "001480C7"),
        ("cow WastelandNV 21 5", "001480C8"),
    ],
    "f": [
        ("coc VikkiAndVance", "000E8D23"),
        ("coc NVDLC03X8Main", "0300F089"),
        ("cow FreesideNorthWorld 0 -2", "00162932"),
        ("cow FreesideWorld -1 -3", "0012746C"),
        ("cow TheStripWorldNew -1 0", "00165BDB"),
        ("cow WastelandNVmini -1 -7", "000F62AB 000FD126"),
        ("cow WastelandNVmini 3 4", "001790F5"),
        ("cow NVDLC01VillaChristine -1 -1", "01013AA3"),
    ],
    "g": [
        ("cow NVDLC04DivideWorld -4 -1", "0400D790"),
        ("cow NVDLC04DivideWorld -4 0", "0400D78E"),
        ("cow NVDLC04DivideWorld 3 1", "04003E29"),
        ("cow NVDLC04DivideWorld 4 0", "0400DC6B 0400CF6F"),
        ("cow NVDLC04Road02World -1 0", "040086BF"),
        ("cow NVDLC04Road02World 1 0", "0400DC44"),
        ("cow NVDLC04Road02World 3 1", "0400DDD2"),
        ("cow NVDLC04Road02World 4 -2", "0400B649"),
    ],
    "h": [   # Zion; the end of its Three Marys and the end of Pine Creek are gatezion's
        ("cow NVDLC02ZionCanyon 3 4", "02010A43"),
        ("cow NVDLC02ZionCanyon -5 -8", "0200B3E6"),
        ("cow NVDLC02ZionCanyon -6 -6", "020095FB"),
        ("cow NVDLC02ZionCanyon -6 -7", "0200B3EB"),
        ("cow NVDLC02ZionCanyon -7 -7", "0200DA48"),
        ("cow NVDLC02ZionCanyon -8 -7", "020099CD"),
        ("cow NVDLC02ZionCanyon -8 -8", "02009ECF"),
        ("cow NVDLC02ZionCanyon -7 -8", "0200A369"),
        ("cow NVDLC02ZionCanyon 4 -3", "0200B742"),
        ("cow NVDLC02ZionCanyon 5 -4", "0200B743"),
        ("cow NVDLC02ZionCanyon 6 -4", "0200F8D5"),
    ],
}

DAM_FIGHT = "set VHDBattleController.iBattleState to 2"
# What a box needs before the friend goes there, in both games, and what its script must have done at the host
# afterwards: references that are on or off then
SWEEP_FIRST = {
    "0014E965": (["on 001465C5 enable"], {"001773F6": "on"}),
    "00158642": (["on 00158642 enable"], {"0015862B": "on"}),
    "00157F0A": (["on 00157EF5 enable"], {"00157F0C": "on"}),
    "0014E9C3": (["on 00146AB2 enable"], {"00177444": "on"}),
    "0014E992": (["on 00146C43 enable"], {}),   # these two make a new trooper
    "0014F0C1": (["on 00146C53 enable"], {}),
    "0014AE21": ([DAM_FIGHT, "on 0013A32F enable"], {"0014ADFD": "on"}),
    "0014AE1E": ([DAM_FIGHT, "on 0013A32F enable"], {"0013B176": "on"}),
    "0014AE1C": ([DAM_FIGHT, "on 0013A32F enable"], {"0014ADEC": "on"}),
    "001480C5": ([DAM_FIGHT, "on 001382A3 enable"], {"0013A348": "on"}),
    "0013854A": ([DAM_FIGHT, "on 001382A3 enable"], {"00137A82": "on"}),
    "001480C7": ([DAM_FIGHT, "on 001382A3 enable"], {"0013A349": "on"}),
    "001480C8": ([DAM_FIGHT, "on 001382A3 enable"], {"001480B0": "on"}),
    "000E8D23": (["on 0015A305 enable"], {"000E8D1E": "on"}),
    "0300F089": (["on 0300F089 enable"], {"0300F08A": "on", "03015744": "on"}),
    "00162932": ([], {"0016291F": "on", "0016292F": "on"}),
    "0012746C": (["set VMS21a.CarlitosInAlley to 1"], {}),
    "00165BDB": (["set VStoryEventVisitsLucky38 to 1"], {"0011909B": "on"}),
    "000F62AB": (["set VMS08.bCurtisInTower to 1"], {"000FC20A": "off", "000FC20C": "off"}),
    "000FD126": (["set VMS08.bCurtisInTower to 1", "set VMS08.bCurtisAmbush to 1"], {"000E790F 21": 2.0}),   # bAmbushTriggered
    "001790F5": (["setstage 00104EAE 100", "on 00104C7D resurrect", "set VDialogueCrimsonCaravan.bRingoGreetedPlayer to 0"],
                 {"001790F5": "off"}),
    "01013AA3": (["set NVDLC01Followers.bChristineAvailable to 1"], {"01013A91": "on"}),
    "0400D790": ([], {"0400D78B": "on"}),
    "0400D78E": ([], {"0400D78D": "on"}),
    "0400DC6B": ([], {"0400DC68": "on"}),
    "0400CF6F": ([], {"0400CF66": "off"}),
    "0400DC44": ([], {"0400DC3B": "on"}),
    "0400DDD2": ([], {"040086FD": "on"}),
    "0400B649": ([], {"0400B64A": "on"}),
    "02010A43": (["setstage 020094C3 40"], {"020094BF": "on", "02010B62": "on"}),
    "0200B3E6": (["on 0200B3E6 enable"], {"0200B3E9": "on"}),
    "020095FB": (["on 020095FB enable"], {"0200E902": "on"}),
    "0200B3EB": (["on 0200B3EB enable"], {"0200E903": "on"}),
    "0200DA48": (["on 0200DA48 enable"], {"0200A4AD": "on", "020099C4": "on"}),
    "020099CD": (["on 020099CD enable"], {"0200A4BA": "on"}),
    "02009ECF": (["on 02009ECF enable"], {"0200A4AE": "on", "0200A36B": "on"}),
    "0200A369": (["on 0200A369 enable"], {}),
    "0200B742": (["startquest NVDLC02MQ05"], {"0200B734": "on"}),
    "0200B743": (["startquest NVDLC02MQ05"], {"0200B735": "on"}),
    "0200F8D5": (["setstage 02008A37 20"], {"020093D7": "on", "02010EBF": "on"}),
}


def scenario_areasweep(host, friend, args, watch, piece):
    """The friend alone steps into one box of each area the host runs for a friend, a few seconds each. Each step must
    reach the host, do nothing to the host's player far away, and log no error. A box that is still switched off is
    listed as not tried; SWEEP_FIRST sets its quest that far."""
    found, bad = args.extra.setdefault("areasweep", {}), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    host.lab.ask("secondworld on")   # Zion too
    wait_quiet(host, friend, 8)

    def host_now():
        said = host.lab.ask("labstate self")
        me = parse_items(said).get("self 0")
        if not me:
            raise Failure(f"areasweep scenario: the host's game doesn't answer any more ({said}); so far {found}")
        return {"pos": [round(float(v)) for v in scene_state(host).get("pos", "0,0,0").split(",")],
                "locked": me["locked"], "downed": me.get("downed"),
                "menus": menus_of(host).replace("level up", "")}   # the test's player was nearly there

    trips = SWEEP[piece]
    if args.areas:   # just these boxes, in this order; one may come more than once
        way = {b: go for p in SWEEP.values() for go, boxes in p for b in boxes.split()}
        trips = [(way[b], b) for b in args.areas.split(",")]
    for go, boxes in trips:
        arrived = {c.role: len(c.log_text()) for c in (host, friend)}
        for box in boxes.split():   # before the trip: the friend may arrive in one of the boxes
            for c in (host, friend):
                for line in SWEEP_FIRST.get(box, ([], {}))[0]:
                    print(f"    {box}, {c.role}: {line}:", c.lab.ask(line), flush=True)
        print(f"  the friend travels ({go}):", friend.lab.ask(go), flush=True)
        wait_quiet(host, friend, 10)
        if go.startswith("cow") and go.split()[1] != "WastelandNV":
            wait_quiet(host, friend, 5)
            ran = host.lab.ask("labstate world2").partition(" ; ")[0]
            print(f"    the host runs: {ran}", flush=True)
            if "space=" not in ran or re.search(r"space=0+\b", ran):
                bad.append(f"{go}: the host doesn't run it: {ran}")
        for box in boxes.split():
            for c in (host, friend):
                c.lab.ask("CloseAllMenus")
            then = SWEEP_FIRST.get(box, ([], {}))[1]

            def read(c, what):   # a thing's on or off, or a quest variable ("<quest> <number>")
                return script_var(c, *what.split()) if " " in what else c.lab.ask(f"laboff {what}")
            off = {c.role: c.lab.ask(f"laboff {box}") for c in (host, friend)}
            before, start = host_now(), {c.role: len(c.log_text()) for c in (host, friend)}
            friend.lab.ask(f"player.moveto {box}")
            wait_quiet(host, friend, 6)
            for near_by in ("0 0 100", "0 0 -60", "0 300 50", "0 0 20"):   # some boxes are small, or in a wall
                if "off" in off.values() or f"we stepped into {box}" in friend.log_text()[arrived["friend"]:]:
                    break
                print(f"    no step yet; the friend is at {scene_state(friend).get('pos')}", flush=True)
                friend.lab.ask(f"player.moveto {box} {near_by}")
                wait_quiet(host, friend, 4)
            after = host_now()
            # the friend may have arrived in the box
            logs = {c.role: c.log_text()[arrived[c.role]:] for c in (host, friend)}
            stepped = re.search(rf"we stepped into {box}", logs["friend"])
            ran = re.search(rf"stepped into {box}; ran its script", logs["host"])
            got = "ran at the host" if ran else "over and done with at the host" if re.search(
                rf"stepped into {box}, which is over", logs["host"]) else "stepped, but not run" if stepped else \
                f"not tried: {off}" if "off" in off.values() else "no step"
            # a step that comes too late for a place just left isn't a fault; one that never ran is told below
            wrong = [w for c in (host, friend) for w in re.findall(r"(?m)^\S+ (?:ERROR .*|WARN  Areas: .*)$",
                                                                  c.log_text()[start[c.role]:])
                     if "isn't loaded here; not run" not in w]
            near = abs(before["pos"][0] - after["pos"][0]) + abs(before["pos"][1] - after["pos"][1]) < 200
            if not near or any(before[k] != after[k] for k in ("locked", "downed", "menus")):
                wrong.append(f"the host's player: {before} -> {after}")
            if got in ("stepped, but not run", "no step"):
                wrong.append(got)
            twice = set(re.findall(r"NPCs: (.* \(FF\w{6}\)) is near us but the host's game doesn't share it", logs["friend"]))
            # not the copies made of the host's people: those are held for a moment when the friend is taken away
            made = set(re.findall(r"NPCs: made (FF\w{6}) ", friend.log_text()))
            twice = {t for t in twice if t[-9:-1] not in made}
            twice |= set(re.findall(r"NPCs: our (\w{8}) came back on though the host's copy", logs["friend"]))
            if twice:
                wrong.append(f"there twice for the friend: {sorted(twice)}")
            if then:   # some scripts take a few seconds
                wait_for(host, friend, 8, lambda: all(read(host, r) == v for r, v in then.items()))
                now = {r: [read(c, r) for c in (host, friend)] for r in then}
                print(f"    afterwards, host and friend: {now}", flush=True)
                wrong += [f"{r} is {now[r][0]} at the host, not {v}" for r, v in then.items() if now[r][0] != v]
            found[box] = {"place": go, "result": got, "off": off, "wrong": wrong}
            print(f"  {box}: {got} {wrong or ''}", flush=True)
            if wrong:
                bad.append(f"{box} ({go}): {wrong}")
    if bad:
        raise Failure(f"areasweep scenario, piece {piece}: {bad}")
    watch.compared.add("areasweep")


SHOW = "UpgradeSecuritronsObjectREF"   # Lucky 38 basement: moves "the player" up to Mr. House after the Securitrons' show


# Places whose scripts take, hold or give back what "the player" has: who that is with two players
MCC_IN, MCC_OUT, MCC_LOCKER, MCC_SILUS = "000FB4DC", "000FB4E0", "00172434", "000F2DEF"   # McCarran's interrogation room: its two triggers
HV_GUARD, HV_STRIP_LINE, HV_CHEST = "000A41B4", "000E2849", "000E3669"   # "take it all off"
HV_RAMOS, HV_RAMOS_LINE, HV_RAMOS_BOX = "000E2807", "0015A93D", "000A46CC"   # led to the Elder
HV_ELDER, HV_COLLAR_LINE, HV_COLLAR = "000E2F87", "0016329B", "HVExplosiveCollar"
DUEL_BENNY, DUEL_LINE, DUEL_PIT, DUEL_LOCKER = "001344BF", "0014782B", "00136A1E", "00136A26"
DUEL_QUEST = "00129D1E"   # VMS34
DUEL_KIT = ("00167685", "00157CD2")


class Places:
    """The checks the three scenarios below share: each player's pistols, controls and place in their own game."""

    def __init__(self, name, host, friend, args, watch):
        self.name, self.host, self.friend, self.watch = name, host, friend, watch
        self.found, self.bad = args.extra.setdefault(name, {}), []
        for c in (host, friend):
            c.lab.ask("grouptravel off")
            c.lab.ask("tgm")
            print(f"{c.role} gets pistols:", c.lab.ask(f"player.additem {PISTOL} 2"), flush=True)
        self.away(host)
        self.away(friend)
        self.unmoved = [space_of(c) for c in (host, friend)]
        self.own = {c.role: player_items(c).get(PISTOL, 0) for c in (host, friend)}

    def away(self, who):
        who.lab.ask(f"player.moveto {AWAY}")
        wait_quiet(self.host, self.friend, 6)

    def look(self, who):
        return {"pistols": player_items(who).get(PISTOL, 0), "locked": parse_items(who.lab.ask("labstate self"))["self 0"]["locked"],
                "pos": [round(float(v)) for v in scene_state(who).get("pos", "0,0,0").split(",")], "space": space_of(who)}

    def both(self):
        return {c.role: self.look(c) for c in (self.host, self.friend)}

    def check(self, what, before=None, empty=(), stay=(), moved=(), seconds=12, kit=()):
        """empty: whose pistols are held now; stay and moved: who hasn't, or has, been moved since <before>. Everybody
        has their controls."""
        def wrong(now):
            out = []
            for c in (self.host, self.friend):
                r, n = c.role, now[c.role]
                want = 0 if c in empty else self.own[r]
                if n["pistols"] != want:
                    out.append(f"the {r} has {n['pistols']} pistols, wanted {want}")
                if n["locked"] != "0":
                    out.append(f"the {r} has no controls ({n['locked']})")
                if before:
                    far = now[r]["space"] != before[r]["space"] or max(
                        abs(a - b) for a, b in zip(now[r]["pos"], before[r]["pos"])) > 500
                    if c in stay and far:
                        out.append(f"the {r} was moved: {before[r]['space']} {before[r]['pos']} to {n['space']} {n['pos']}")
                    if c in moved and not far:
                        out.append(f"the {r} wasn't moved")
                if kit is not None:
                    held = [k for k in DUEL_KIT if player_items(c).get(k, 0) > 0]
                    if bool(held) != (c in kit):
                        out.append(f"the {r} has {held or 'none'} of the arena's gear")
            return out
        end = time.time() + seconds
        while True:
            wait_quiet(self.host, self.friend, 1)
            now = self.both()
            bad = wrong(now)
            if not bad or time.time() > end:
                break
        self.found[what] = {"now": now, "wrong": bad}
        print(f"  {what}: {now} {'WRONG: ' + '; '.join(bad) if bad else 'as it should be'}", flush=True)
        self.bad += [f"{what}: {b}" for b in bad]
        if bad:
            self.release()
        return now

    def release(self):
        """Puts right what a step got wrong, so that the next one starts clean."""
        for c in (self.host, self.friend):
            c.lab.ask("EnablePlayerControls")
            short = self.own[c.role] - player_items(c).get(PISTOL, 0)   # the host's first: they reach the friend too
            if short > 0:
                c.lab.ask(f"player.additem {PISTOL} {short}")
            elif short < 0:
                c.lab.ask(f"player.removeitem {PISTOL} {-short}")
            wait_quiet(self.host, self.friend, 2)
        for c in (self.host, self.friend):
            for locker in (MCC_LOCKER, HV_CHEST, DUEL_LOCKER):
                c.lab.ask(f"on {locker} removeitem {PISTOL} 1000")

    def say(self, who, npc, line, ends=(1,)):
        for end in ends:
            print(f"  the {who.role} says {line}:", who.lab.ask(f"labline {npc} {line} {end}"), flush=True)

    def done(self):
        if self.bad:
            raise Failure(f"{self.name} scenario: " + " | ".join(self.bad))
        self.watch.compared.add(self.name)


def scenario_mccarranroom(host, friend, args, watch):
    """McCarran's interrogation room takes the weapons of whoever walks in and gives them back at the way out: to each
    player their own, whoever else is there or not."""
    t = Places("mccarranroom", host, friend, args, watch)

    def in_building(who):   # the triggers are known only once their building is loaded; Silus always is
        go_to(who, MCC_SILUS, host, friend)
        go_to(who, MCC_OUT, host, friend)
        if space_of(who) in t.unmoved:
            raise Failure(f"mccarranroom scenario: the {who.role} isn't in the building")

    for who in (host, friend):
        in_building(who)
        go_to(who, MCC_IN, host, friend)
        t.check(f"the {who.role} goes in alone", empty=(who,))
        go_to(who, MCC_OUT, host, friend)
        t.check(f"the {who.role} comes out alone")
        t.away(who)
    for who in (host, friend):
        in_building(who)
    for who, other in ((host, friend), (friend, host)):
        go_to(who, MCC_IN, host, friend)
        go_to(other, MCC_IN, host, friend)
        t.check(f"both in, the {who.role} first", empty=(host, friend))
        go_to(who, MCC_OUT, host, friend)
        t.check(f"the {who.role} comes out, the {other.role} stays", empty=(other,))
        go_to(other, MCC_OUT, host, friend)
        t.check(f"the {other.role} comes out too")
    for who in (host, friend):
        t.away(host)
        t.away(friend)
        in_building(who)
        go_to(who, MCC_IN, host, friend)
        t.check(f"the {who.role} is in again", empty=(who,))
        t.away(who)
        t.check(f"the {who.role} leaves without passing the way out")
    t.done()


def scenario_hiddenvalley(host, friend, args, watch):
    """Hidden Valley strips whoever is led in and holds their controls on the way: that player, and not the other one,
    who is far away."""
    t = Places("hiddenvalley", host, friend, args, watch)

    def fresh():
        for c in (host, friend):
            c.lab.ask("set HVRamosTargetDialogTriggerREF.DoFade to 0")
            c.lab.ask("set HVTeleportToRamosTriggerREF.TeleportingToRamos to 0")
            c.lab.ask("set HVTeleportToRamosTriggerREF.Timer to 0")
            for push in ("LockedOuterDoor.PushScene", "LockedOuterDoor.PushSceneTimer",
                         "HVMcNamaraHardinConvoTriggerREF.OutWithRamos",
                         "HVMcNamaraHardinConvoTriggerREF.OutWithRamosTimer"):
                c.lab.ask(f"set {push} to 0")
        wait_quiet(host, friend, 1)

    def unpack(who):   # out of the chest by hand
        n = {m[0]: int(m[1]) for m in re.findall(r"item ([0-9A-F]{8}) x(-?\d+)", who.lab.ask(f"labstate box {HV_CHEST}"))}.get(PISTOL, 0)
        t.found.setdefault("in the chest", []).append([who.role, n])
        if n < t.own[who.role]:
            t.bad.append(f"the {who.role}'s pistols aren't in the chest ({n})")
        who.lab.ask("HVStripContainer.RemoveAllItems player")   # not additem: the host's console gives to both
        wait_quiet(host, friend, 2)

    # Ramos first: the friend is led to the Elder while the host is far away, then the host walks where it happened
    go_to(friend, HV_RAMOS, host, friend)
    go_to(friend, HV_RAMOS_BOX, host, friend)
    before = t.both()
    t.say(friend, HV_RAMOS, HV_RAMOS_LINE)
    wait_quiet(host, friend, 8)
    t.check("the friend is led to the Elder", before, stay=(host,), moved=(friend,))
    t.away(friend)
    go_to(host, HV_RAMOS_BOX, host, friend)
    t.check("the host walks there later", seconds=6)
    fresh()
    go_to(host, HV_RAMOS, host, friend)
    go_to(host, HV_RAMOS_BOX, host, friend)
    before = t.both()
    t.say(host, HV_RAMOS, HV_RAMOS_LINE)
    wait_quiet(host, friend, 8)
    t.check("the host is led to the Elder", before, empty=(host,), stay=(friend,), moved=(host,))
    unpack(host)
    # both in the building: the friend is led away, the host stands by
    t.away(friend)
    fresh()
    go_to(friend, HV_RAMOS_BOX, host, friend)
    go_to(host, HV_RAMOS, host, friend)
    before = t.both()
    t.say(friend, HV_RAMOS, HV_RAMOS_LINE)
    wait_quiet(host, friend, 8)
    t.check("the friend is led to the Elder, the host is near", before, stay=(host,), moved=(friend,))
    # the password's guard: "take it all off"
    for who, other in ((host, friend), (friend, host)):
        t.away(host)
        t.away(friend)
        fresh()
        for c in (host, friend):
            c.lab.ask(f"{HV_GUARD}.enable")
        go_to(who, HV_GUARD, host, friend)
        before = t.both()
        t.say(who, HV_GUARD, HV_STRIP_LINE)
        wait_quiet(host, friend, 6)
        t.check(f"the {who.role} takes it all off", before, empty=(who,), stay=(other,))
        unpack(who)
    # the Elder's errand: a collar, out of the door and a voice from the intercom that lets go of the controls
    for who, other in ((host, friend), (friend, host)):
        t.away(host)
        t.away(friend)
        fresh()
        go_to(who, HV_ELDER, host, friend)
        before = t.both()
        t.say(who, HV_ELDER, HV_COLLAR_LINE)
        for _ in range(15):   # the intercom's words, said with "goodbye" only: the player closes them
            wait_quiet(host, friend, 1)
            if talk_state(who)[0] != "closed":
                wait_quiet(host, friend, 4)
                print("  the intercom:", talk_state(who), flush=True)
                break
        print("  screens:", [menus_of(c) for c in (host, friend)], [talk_state(c)[:2] for c in (host, friend)], flush=True)
        t.check(f"the {who.role} is sent out with the collar", before, stay=(other,), moved=(who,), seconds=20)
        for c in (host, friend):
            c.lab.ask("closemenu")
            c.lab.ask(f"player.removeitem {HV_COLLAR} 10")
    t.done()


def arena_duel(host, friend, args, watch, name, by_friend):
    """Benny, freed to fight in the Fort's arena, fights whoever offered it: that player is put in the pit with the
    arena's gear and has their own back when he's dead. The other one, far away, keeps place, gear and controls.
    One duel a run: the game has one, and its timer's quest doesn't run a second time."""
    t = Places(name, host, friend, args, watch)
    who, other = (friend, host) if by_friend else (host, friend)
    for line in ("StartQuest VMS34", f"{DUEL_BENNY}.enable", f"{DUEL_BENNY}.resurrect"):
        print(f"  {line}:", host.lab.ask(line), flush=True)
    if by_friend:   # the friend's words need him near; the host's may be said from afar
        go_to(who, DUEL_BENNY, host, friend)
    wait_quiet(host, friend, 10)
    before = t.both()
    t.say(who, DUEL_BENNY, DUEL_LINE, (0, 1))
    wait_quiet(host, friend, 12)
    t.check(f"the {who.role} is put in the pit", before, empty=(who,), stay=(other,), moved=(who,), kit=(who,), seconds=20)
    print("  Benny dies:", host.lab.ask(f"on {DUEL_BENNY} kill player"), flush=True)
    wait_quiet(host, friend, 5)
    if quest_value(host, DUEL_QUEST, "BennyDefeated") != 1:
        raise Failure(f"{name} scenario: the arena's script doesn't see that Benny is dead")
    t.check(f"the {who.role} has won", seconds=20, kit=None)   # the game leaves the borrowed gear with them
    t.done()


def scenario_arenaduel(host, friend, args, watch):
    """The friend offers Benny the duel."""
    arena_duel(host, friend, args, watch, "arenaduel", True)


def scenario_arenaduelhost(host, friend, args, watch):
    """The host does."""
    arena_duel(host, friend, args, watch, "arenaduelhost", False)


def scenario_friendrooms(host, friend, args, watch):
    """The friend alone in a room whose script moves "the player": it's the friend's, and the host, far away, stays where
    they are, with their controls and no question on their screen. (Colonel Moore's last line asks both: gatebattle.)"""
    found, bad = args.extra.setdefault("friendrooms", {}), []

    def look():
        return {c.role: {"pos": [round(float(v)) for v in scene_state(c).get("pos", "0,0,0").split(",")],
                         "locked": parse_items(c.lab.ask("labstate self"))["self 0"]["locked"],
                         "menus": menus_of(c)} for c in (host, friend)}

    def moved(a, b, role):
        return max(abs(p - q) for p, q in zip(a[role]["pos"], b[role]["pos"])) > 500

    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    for what, room, lines in (
            ("the Securitrons' show", "Lucky38BasementFloorB2",
             ["SetObjectiveDisplayed VMQHouse1 27 1", f"set {SHOW}.bDoOnce to 1", f"set {SHOW}.Slide to 5",
              f"set {SHOW}.runtimer to 1"]),):
        friend.lab.ask(f"coc {room}")
        wait_quiet(host, friend, 15)
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
        wait_quiet(host, friend, 1)
        before = look()
        for line in lines:
            print(f"  {line}:", [c.lab.ask(line) for c in (host, friend)], flush=True)
        wait_quiet(host, friend, 10)
        after = look()
        found[what] = [before, after]
        print(f"  {what}: {before}\n    -> {after}", flush=True)
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
        if moved(before, after, "host"):
            bad.append(f"{what}: the host was moved")
        if not moved(before, after, "friend"):
            bad.append(f"{what}: the friend wasn't moved")
        for role in ("host", "friend"):
            if after[role]["locked"] != "0":
                bad.append(f"{what}: the {role} has no controls ({after[role]['locked']})")
            if after[role]["menus"] != before[role]["menus"]:
                bad.append(f"{what}: on the {role}'s screen: {after[role]['menus']}")
        friend.lab.ask(f"player.moveto {AWAY}")
        host.lab.ask(f"player.moveto {AWAY}")
        wait_quiet(host, friend, 10)
    if bad:
        raise Failure(f"friendrooms scenario: {bad}")
    watch.compared.add("friendrooms")


GUN_ROOM = "NovacGiftShop"
# weapon, ammunition: a bullet and a laser, which hit at once, and a flame
ROOM_GUNS = {"pistol": (PISTOL, PISTOL_AMMO), "laser": ("00004335", "00020772"), "flamer": ("0000432D", "00029371")}


def scenario_roomfight(host, friend, args, watch):
    """The friend alone in an interior with someone who shoots at them, the host far away outdoors. As the game does it
    every shot looks for its hit where the host is and the friend is never hurt; with ours each weapon hurts them."""
    found, bad = args.extra.setdefault("roomfight", {}), []
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"player.moveto {AWAY}")
    friend.lab.ask(f"coc {GUN_ROOM}")
    wait_quiet(host, friend, 15)
    fid = friend_player_id(friend)
    npcs = lambda c: parse_items(c.lab.ask("labstate npcs"))
    health = lambda: float(parse_items(friend.lab.ask("labstate self"))["self 0"]["health"])
    figures = lambda: dict(p.split("=") for p in host.lab.ask("ownshots").split())
    standin = parse_items(host.lab.ask("labstate standins"))[f"standin {fid}"]["ref"]
    before = set(npcs(host))
    print("the host's game places the enemy:", host.lab.ask(f"on {standin} placeatme {AGGRO_BASE} 1"), flush=True)
    end, enemy = time.time() + 20, None
    while not enemy:
        made = [k for k in npcs(host) if k.startswith("npc FF") and k not in before]
        row = npcs(friend).get(made[0]) if made else None
        if row and row.get("shown") == "1" and row.get("local"):
            enemy, local = made[0].split(" ", 1)[1], row["local"]
        elif time.time() > end:
            raise Failure(f"roomfight: the friend never saw the enemy ({made})")
        else:
            wait_quiet(host, friend, 0.5)
    for k in before:   # nobody else in the fight
        if k.startswith("npc ") and k.split(" ", 1)[1] != standin:
            host.lab.ask(f"on {k.split(' ', 1)[1]} disable")
    for line in ("setav health 5000", "setav confidence 4", "setav aggression 2", "setav guns 100",
                 "setav energyweapons 100", "setav bigguns 100"):
        host.lab.ask(f"on {enemy} {line}")
    friend.lab.ask("player.setav health 5000")
    friend.lab.ask("tgm")   # off: they must be able to be hurt

    def shot_at(own, seconds):
        """Until the friend is hurt, or so long: the health lost and the shots that looked elsewhere than our world."""
        host.lab.ask(f"ownshots {'on' if own else 'off'}")
        start, shots, end = health(), int(figures()["elsewhere"]), time.time() + seconds
        placed = 0
        while time.time() < end:
            if time.time() >= placed:
                friend.lab.ask(f"player.moveto {local} 0 200 20")
                if host.lab.ask(f"labtarget {enemy}") != f"player {fid}":
                    host.lab.ask(f"on {enemy} startcombat {standin}")
                placed = time.time() + 5
            wait_quiet(host, friend, 0.5)
            if own and health() < start - 1:
                break
        return round(start - health(), 1), int(figures()["elsewhere"]) - shots

    try:
        for what, (gun, ammo) in ROOM_GUNS.items():
            host.lab.ask("ownshots off")   # before the change of weapon: its first hits would count for the next figure
            for line in ("removeallitems", f"additem {ammo} 200", f"additem {gun} 1", f"equipitem {gun}"):
                host.lab.ask(f"on {enemy} {line}")
            wait_quiet(host, friend, 3)
            row = {"game": shot_at(False, 15), "ours": shot_at(True, 30)}
            found[what] = row
            print(f"  {what}: (health lost, shots) as the game does it {row['game']}, ours {row['ours']}", flush=True)
            if not row["game"][1] or not row["ours"][1]:
                bad.append(f"{what}: no shot was fired, so nothing was tested")
            elif row["game"][0] > 1:
                bad.append(f"{what}: it hurts the friend as the game does it too ({row['game'][0]})")
            elif row["ours"][0] <= 1:
                bad.append(f"{what}: {row['ours'][1]} shots and none hurt the friend")
    finally:
        host.lab.ask("ownshots on")
        friend.lab.ask("tgm")
    if bad:
        raise Failure(f"roomfight scenario: {bad}")
    watch.compared.add("roomfight")


def scenario_globedrop(host, friend, args, watch):
    """A snow globe the friend picks up and drops: the count goes up by one and down by one, in both games."""
    found = args.extra["globedrop"] = []
    look = lambda: [quest_value(c, GLOBES, "iSnowglobeCount") for c in (host, friend)]
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    start = look()
    friend.lab.ask("cow WastelandNV -16 3")
    wait_quiet(host, friend, 15)
    for what, line in (("takes", f"on {GLOBE_LYING} activate player"), ("drops", None)):
        if not line:
            print("  ", friend.lab.ask(f"player.drop {GLOBE_DROPPED} 1"), flush=True)
            wait_quiet(host, friend, 2)
            line = f"labdropped {GLOBE_DROPPED}"
        print(f"  the friend {what} it:", friend.lab.ask(line), flush=True)
        wait_quiet(host, friend, 6)
        for c in (host, friend):
            c.lab.ask("CloseAllMenus")
        wait_quiet(host, friend, 1)
        found.append([what, look()])
        print(f"  {found[-1]}", flush=True)
    if [v for _, v in found] != [[start[0] + 1] * 2, start]:
        raise Failure(f"globedrop scenario: from {start}: {found}")
    watch.compared.add("globedrop")


GUN = "000E3778"   # 9mm Pistol: it has a condition
CONDITION_ROUNDS = 5


def scenario_condition(host, friend, args, watch):
    """The friend takes a gun out of a container in the moment its condition changes in the host's game, so the kind
    the friend asks for isn't there. The gun is: the friend keeps it, and both containers end without one."""
    boxes = [k.split(" ", 1)[1] for k, v in parse_items(host.lab.ask("labstate boxes")).items()
             if k.startswith("box ") and v.get("locked") == "0" and not k.split(" ", 1)[1].startswith("FF")]
    if not boxes:
        raise Failure("no unlocked container near the start")
    box = boxes[0]

    def guns(c):
        m = re.findall(rf"item {GUN} x(\d+)(?: at=(\d+))?", c.lab.ask(f"labstate box {box}"))
        held = int(parse_items(c.lab.ask(f"labstate items {GUN}")).get(f"inv {GUN}", {}).get("count", 0))
        return held, sum(int(n) for n, _ in m), [int(a) for _, a in m if a]

    def settle(want, what, seconds=10):
        """Waits until want(host's guns, friend's guns) holds and has held for 2 seconds."""
        end, since = time.time() + seconds, None
        while True:
            h, f = guns(host), guns(friend)
            if not want(h, f):
                since = None
            elif not since:
                since = time.time()
            elif time.time() - since > 2:
                return True, h, f
            if time.time() > end:
                print(f"condition: {what}: host {h}, friend {f}", flush=True)
                return False, h, f
            time.sleep(0.4)

    start = len(host.log_text())
    host.lab.ask(f"player.additem {GUN} {CONDITION_ROUNDS}")
    problems, refunds = [], 0
    for n in range(1, CONDITION_ROUNDS + 1):
        for c in (host, friend):
            c.lab.ask(f"activate {box}")
        time.sleep(1)
        host.lab.ask(f"boxmove {box} {GUN} 1")
        ok, h, f = settle(lambda h, f: h[1] == f[1] == 1 and h[2] == f[2], "the gun never showed in both games")
        if not ok:
            raise Failure(f"round {n}: the gun put in by the host isn't in both games (host {h}, friend {f})")
        had = f[0]
        replies = at_once((host, f"boxcondition {box} {GUN} 40"), (friend, f"boxmove {box} {GUN} -1"))
        print(f"condition: round {n}: {replies}", flush=True)
        if replies != ["changed 1", "moved 1"]:
            raise Failure(f"round {n}: nothing tested, the games answered {replies}")
        ok, h, f = settle(lambda h, f: h[1] == f[1] == 0 and f[0] == had + 1, f"round {n}")
        if not ok:
            refunds += 1
            problems.append(f"round {n}: the friend has {f[0] - had} more guns, the container {h[1]} (host) and {f[1]} "
                            "(friend); should be 1, 0 and 0")
            host.lab.ask(f"boxmove {box} {GUN} -5")
            settle(lambda h, f: h[1] == f[1] == 0, "clearing the container")
        for c in (host, friend):
            c.lab.ask("closemenu")
        time.sleep(1)
    args.extra["condition"] = {"refused": refunds, "taken_instead": log_since(
        host, start, r"(taken instead)").get("taken instead", 0)}
    watch.compared.add("condition")
    if problems:
        raise Failure("condition scenario: " + " | ".join(problems))


HEALTH_PARTS = (1.0, 0.5, 0.15)   # of full health: whole, half, and low enough for the bar to be red


def hud_bar(viewer):
    """The first friend's health bar as the game's HUD has it now: shown, fill (of 100), red, and the name's shown."""
    def tile(name, trait):
        text = viewer.lab.ask(f'eval GetUIFloat "HUDMainMenu/{name}0/{trait}"')
        try:
            return float(text)
        except ValueError:
            raise Failure(f"healthbar scenario: {name}0/{trait} in the {viewer.role}'s HUD: {text}")
    return {"shown": tile("NVCoopHealth", "visible") > 0 and tile("NVCoopHealthBack", "visible") > 0,
            "fill": tile("NVCoopHealth", "width"), "red": tile("NVCoopHealth", "systemcolor") == 0,
            "name": tile("NVCoopMark", "visible") > 0}


@contextlib.contextmanager
def player_setting(copy, name, value):
    """One of the player's own switches (on by default) changed while the game runs, as its menu does; put back afterwards."""
    path = copy.folder / "Data" / "config" / "NVCoop.ini"
    old = path.read_bytes()
    new, n = re.subn(rb"(?m)^" + name.encode() + rb"=[^\r\n]*", f"{name}={value}".encode(), old)
    if not n:   # an older file: the setting's default until the menu writes it
        new, n = re.subn(rb"(?m)^\[Settings\]\r?\n", lambda m: m.group() + f"{name}={value}\r\n".encode(), old, count=1)
    if n != 1:
        raise Failure(f"{name}: {n} places for it in the {copy.role}'s settings")
    path.write_bytes(new)
    try:
        time.sleep(3)   # looked at every 2 s
        yield
    finally:
        path.write_bytes(new.replace(f"{name}={value}".encode(), f"{name}=1".encode()))   # a setting missing from the
        time.sleep(3)                                                      # file keeps its last value: on again first
        path.write_bytes(old)


def scenario_healthbar(host, friend, args, watch):
    """The bar over a friend: each player in turn at full, half and low health, then told to be down. Checks that the
    other game hears the health and what its HUD shows, and takes its picture of the bar for people to look at (needs
    no multisampling). Then with a chat line over the head, from further away, and with Friend Health Bars off."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
    sample(host, friend, args, watch, 5)
    host.lab.ask("set gamehour to 12")
    wait_quiet(host, friend, 7)
    bad, steps = [], args.extra.setdefault("healthbar", [])

    def stand_back(viewer, away):
        x, y, z = standin_of(viewer)[1]
        for axis, v in zip("xyz", (x, y - away, z + 40)):
            viewer.lab.ask(f"player.setpos {axis} {v:.0f}")
        wait_quiet(host, friend, 2)

    def show(hurt, viewer, what, want, before=lambda: None):
        """want: what the HUD must have, checked right before the picture."""
        at = standin_of(viewer)[1]
        aim_at(viewer, (at[0], at[1], at[2] + 130))
        bring_to_front(viewer.pid)
        viewer.lab.ask("CloseAllMenus")
        before()
        time.sleep(0.7)
        label = f"healthbar-{hurt.role}-{what}-seen-by-{viewer.role}"
        hud = hud_bar(viewer)
        wrong = {k: hud[k] for k, v in want.items() if (abs(hud[k] - v) > 2 if k == "fill" else hud[k] != v)}
        if wrong:
            bad.append(f"{label}: the HUD has {wrong}, not {want}")
        before()
        light = picture(viewer, args, label)
        steps.append({"who": hurt.role, "what": what, "hud": hud, "picture": light is not None})
        print(f"  {label}: {hud}", flush=True)
        if light is None:
            bad.append(f"{label}: no picture")

    for hurt, viewer in ((friend, host), (host, friend)):
        stand_back(viewer, 200)
        hurt.lab.ask("player.restoreav health 9999")
        time.sleep(1)
        full = float(parse_items(hurt.lab.ask("labstate self"))["self 0"]["health"])
        for part in HEALTH_PARTS:
            now = float(parse_items(hurt.lab.ask("labstate self"))["self 0"]["health"])
            if now > full * part:
                hurt.lab.ask(f"player.damageav health {now - full * part:.0f}")
            time.sleep(1)   # sent every 200 ms
            own = float(parse_items(hurt.lab.ask("labstate self"))["self 0"]["health"])
            heard = float(standin_of(viewer)[0]["health"])
            print(f"{hurt.role} at {part:.0%}: {own:.0f} of {full:.0f}, heard as {heard:.0f}", flush=True)
            if abs(own - full * part) > 3 or abs(heard - own) > 3:
                bad.append(f"{hurt.role} at {part:.0%}: {own:.0f} of {full:.0f}, heard as {heard:.0f}")
            show(hurt, viewer, f"{part * 100:.0f}", {"shown": True, "fill": own / full * 100, "red": part < 0.25, "name": True})
        show(hurt, viewer, "down", {"shown": False, "name": True}, lambda: hurt.lab.ask("labzero 5000"))
        time.sleep(5)
        hurt.lab.ask("player.restoreav health 9999")
        time.sleep(1)
        whole = {"shown": True, "fill": 100, "red": False, "name": True}
        said = []   # once: a second line would only start the first one's time again
        show(hurt, viewer, "chat", whole, lambda: said or said.append(hurt.lab.ask(
            "say This is a longer chat line, to see that it stays clear of the bar and of the name over the head")))
        with player_setting(viewer, "bFriendHealth", 0):
            show(hurt, viewer, "off", {"shown": False, "name": True})
        with player_setting(viewer, "bFriendMarkers", 0):
            show(hurt, viewer, "no-name", {"shown": True, "fill": 100})
        stand_back(viewer, 1500)
        show(hurt, viewer, "far", whole)
        stand_back(viewer, 200)
    if bad:
        raise Failure(f"healthbar scenario: {'; '.join(bad)}")


FARAHEAD_IN = ["NovacGiftShop", "NovacMotelLobby"]   # far from FARMEM_HOST; a name the game lacks is skipped


def screen_off_and_on(seconds):
    """This PC's screen off as after its idle time, then on again. No Windows setting is changed and no input is sent."""
    ctypes.windll.user32.PostMessageW(0xFFFF, 0x0112, 0xF170, 2)   # everyone, WM_SYSCOMMAND, SC_MONITORPOWER, off
    time.sleep(seconds)
    ctypes.windll.kernel32.SetThreadExecutionState(ctypes.c_uint(0x2 | 0x1))
    print(f"the screen was off for {seconds} s", flush=True)


def scenario_devicelost(host, friend, args, watch):
    """Both games are told their graphics device is lost, then ready for a reset, three times: does the picture come back,
    with every texture? What can happen in a window too: a driver restart, the display asleep. The screen and Windows are
    left alone. --shots: the picture before and after. With --ini TestVideoWatch=1 the log lists what was still in video
    memory when a reset was refused. --screen-off: this PC's screen goes off and on instead, for a PC nobody is at."""
    def house(when):   # the other player stands there too
        for c in (host, friend):
            c.lab.ask("coc GSDocMitchellHouse")
        time.sleep(20)
        for c in (host, friend):
            c.check_alive()
            take_shot(c, args, f"{c.role} in a house {when}")

    for c in (host, friend):
        c.lab.ask("tgm")
    house("before")
    for c in (host, friend):
        c.lab.ask("cow WastelandNV 4 -26")
    time.sleep(15)
    seen = args.extra.setdefault("device", {})
    for n in range(4):
        if n and args.screen_off:
            screen_off_and_on(30)
        elif n:
            for c in (host, friend):
                c.lab.ask("labdevice lose")
        time.sleep(10 if n else 0)
        for c in (host, friend):
            c.check_alive()
            seen.setdefault(c.role, []).append(c.lab.ask("labdevice"))
            print("  ", c.role, seen[c.role][-1], flush=True)
            take_shot(c, args, f"{c.role} after loss {n}")
    house("later")
    args.extra["textures"] = {c.role: c.lab.ask("labtextures") for c in (host, friend)}
    args.extra["told"] = {c.role: re.findall(r"Graphics device: .*", c.log_text())[:12] for c in (host, friend)}
    args.extra["left"] = [line[13:400] for line in host.log_text().splitlines() if "Video watch:" in line][-70:]
    watch.compared.add("devicelost")
    resets = "waiting=0 resets=" + ("" if args.screen_off else "3 failed=0")   # Windows may not take it away at all
    dead = [f"{who}: {a[-1]}" for who, a in seen.items() if resets not in a[-1] or "notback=0" not in a[-1]]
    if dead:
        raise Failure("the graphics device did not come back whole: " + "; ".join(dead))


def scenario_videotextures(host, friend, args, watch):
    """Are textures in video memory only when they should be (VideoTextures, Borderless and TestVideoMemoryMb of --ini)?
    In our borderless window, or when the player says so; and none any more once the graphics card is short."""
    ini = dict(s.split("=", 1) for s in args.ini)
    setting = ini.get("VideoTextures", "auto")
    wanted = setting == "1" or (setting != "0" and ini.get("Borderless", "1") != "0")
    short = int(ini.get("TestVideoMemoryMb", "0"))
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    seen = {}
    for x, y in ((4, -26), (-4, 20), (22, 22)):
        for c in (host, friend):
            c.lab.ask(f"cow WastelandNV {x} {y}")
        time.sleep(12)
        for c in (host, friend):
            c.check_alive()
            text = c.lab.ask("labtextures")
            made, before = map(int, re.match(r"(\d+) textures in video memory only, (\d+) as before", text).groups())
            card = {k: int(v) for k, v in re.findall(r"(used|may|room)=(\d+)", text)}
            seen.setdefault(c.role, []).append({"made": made, "before": before, **card, "free": memory_of(c)["free"]})
        print("  ", x, y, json.dumps(seen), flush=True)
    args.extra["videotextures"] = {"wanted": wanted, "short_of": short, "seen": seen,
                                   "log": re.findall(r"Textures: .*", host.log_text())[:12]}
    watch.compared.add("videotextures")
    for role, rows in seen.items():
        last = rows[-1]
        if not wanted and last["made"]:
            raise Failure(f"{role}: {last['made']} textures in video memory only, though they shouldn't be")
        if wanted and not short and (last["made"] < 100 or last["before"] > last["made"] // 10 or not last["may"]):
            raise Failure(f"{role}: textures not in video memory only: {last}")
        if wanted and short and (last["room"] or rows[-1]["made"] != rows[0]["made"] or rows[-1]["before"] <= rows[0]["before"]):
            raise Failure(f"{role}: went on in video memory though the card is short of it: {rows}")


def scenario_farahead(host, friend, args, watch):
    """The friend, far from the host, goes in and out of buildings by their doors. How long after the friend's loading
    screen the host's game has the place behind the door running, with loading ahead and without (farahead on, off)."""
    for c in (host, friend):
        c.lab.ask("grouptravel off")
        c.lab.ask("tgm")
    host.lab.ask(f"cow WastelandNV {FARMEM_HOST[0]} {FARMEM_HOST[1]}")
    host.lab.ask("farareas on")
    clock = lambda line: sum(float(v) * k for v, k in zip(line[:12].split(":"), (3600, 60, 1)))
    trips = args.extra.setdefault("trips", [])

    def through_door(ahead, inward):
        doors = []
        for one in friend.lab.ask("labstate locks").split(" ; "):
            m = re.search(r"lock ([0-9A-F]{8}) kind=door locked=0 .*away=1.* dist=(\d+)", one)
            if m:
                doors.append((float(m[2]), m[1]))
        if not doors:
            return None
        host_at, friend_at = len(host.log_text()), len(friend.log_text())
        door = min(doors)[1]
        friend.lab.ask(f"activate {door}")
        end = time.time() + 45
        arrived = None
        while time.time() < end and not arrived:
            host.check_alive()
            friend.check_alive()
            arrived = re.search(r"(?m)^(\S+).*We went (?:through a door )?to place", friend.log_text()[friend_at:])
            time.sleep(0.5)
        if not arrived:
            return None
        time.sleep(10)
        text = host.log_text()[host_at:]
        used = re.search(r"(?m)^(\S+).*our player used door", friend.log_text()[friend_at:])
        ran = re.findall(r"(?m)^(\S+).*(?:attached around a friend|attached for a friend)", text)
        t0 = clock(arrived[1])
        trip = {"ahead": ahead, "in": inward, "door": door, "loading_s": round(t0 - clock(used[1]), 1) if used else None,
                "first_s": round(clock(ran[0]) - t0, 1) if ran else None,
                "all_s": round(clock(ran[-1]) - t0, 1) if ran else None, "areas": len(ran)}
        trips.append(trip)
        print("  ", json.dumps(trip), flush=True)
        return trip

    n, end = args.run_number - 1, time.time() + args.seconds
    friend.lab.ask("cow WastelandNV 6 -8")   # first into a building this game has never loaded
    time.sleep(12)
    through_door(True, True)
    while time.time() < end:
        ahead = n % 2 == 0
        host.lab.ask(f"farahead {'on' if ahead else 'off'}")
        friend.lab.ask(f"coc {FARAHEAD_IN[(n // 2) % len(FARAHEAD_IN)]}")
        time.sleep(12)
        if through_door(ahead, False):
            time.sleep(12)   # the interior is let go after 10 s
            through_door(ahead, True)
        n += 1
    watch.compared.add("farahead")
    late = [t for t in trips if t["ahead"] and t["first_s"] is None]
    unseen = [t for t in trips if t["loading_s"] is None]   # not noted as a door: the group would be taken along
    slow = [t for t in trips if t["ahead"] and None not in (t["first_s"], t["loading_s"]) and
            t["loading_s"] + t["first_s"] > 1.0]   # from the door used to the first area running
    if len(trips) < 4 or late or slow or unseen:
        raise Failure(f"{len(trips)} trips; nothing run for the friend on {len(late)} of them; more than 1 s after "
                      f"the door was used on {len(slow)}; the door not noticed on {len(unseen)}")


# phantom: outdoor NPCs with a levelled look and an enable parent (Helios NCR troopers, NCRCF powder gangers), from the
# game's data. When one rolls differently in the friend's game, a copy of the host's stands for it.
PHANTOM_PLACES = [((5, -3), ["000E3627", "000E3628", "000E3629"]),
                  ((-9, -7), ["001543F7", "001543FB", "001543FC"])]
PHANTOM_AWAY = (-18, 3)
PHANTOM_SECONDS = 15


def scenario_phantom(host, friend, args, watch):
    """The friend's own NPC must be off while a copy of the host's stands for it, also when the NPC has an enable
    parent, which the game's Disable refuses. Before the fix both stood there, and ours fought unseen by the host."""
    for c in (host, friend):
        c.lab.ask("tgm")
    swapped, bad = [], []
    for (x, y), refs in PHANTOM_PLACES:
        start = len(friend.log_text())
        for c in (host, friend):
            c.lab.ask(f"cow WastelandNV {x} {y}")
        sample(host, friend, args, watch, 20)
        ours = [r for r in refs if re.search(rf"\({r}\) is [0-9A-F]{{8}} here but .* switched ours off",
                                             friend.log_text()[start:])]
        print(f"phantom: at {x}, {y} the friend's game made copies for {ours or 'none'}", flush=True)
        on = {r: 0 for r in ours}
        for _ in range(PHANTOM_SECONDS):
            for r in ours:
                m = re.search(r"-?\d+(\.\d+)?", friend.lab.ask(f"evalon {r} GetDisabled"))
                on[r] += not (m and float(m.group(0)) == 1)
            time.sleep(1)
        swapped += ours
        bad += [f"{r} on in {n} of {PHANTOM_SECONDS} looks" for r, n in on.items() if n]
    # Far from all of them the copies go. The friend's own must stay off there: switched on where nothing is loaded,
    # they can crash the game. Back without the host, so with no copies, they must be on as the game's data has them.
    # The host leaves first, as when a friend follows its fast travel 4 s later: its copies go before the friend does.
    # The host's command answers only once it has loaded, up to 20 s later, so it isn't waited for.
    away = "cow WastelandNV {} {}".format(*PHANTOM_AWAY)
    host_leaves = threading.Thread(target=host.lab.ask, args=(away,))
    host_leaves.start()
    time.sleep(4)
    friend.lab.ask(away)
    host_leaves.join()
    sample(host, friend, args, watch, 20)

    def is_off(r):
        m = re.search(r"-?\d+(\.\d+)?", friend.lab.ask(f"evalon {r} GetDisabled"))
        return bool(m) and float(m.group(0)) == 1

    early, lost = [r for r in swapped if not is_off(r)], []
    host.lab.ask("farareas off")
    for c in (host, friend):
        c.lab.ask("grouptravel off")
    for (x, y), refs in PHANTOM_PLACES:
        friend.lab.ask(f"cow WastelandNV {x} {y}")
        wait_quiet(host, friend, 30)
        lost += [r for r in swapped if r in refs and is_off(r)]
    args.extra["phantom"] = {"swapped": swapped, "still_on": bad, "on_while_away": early, "not_put_back": lost}
    if not swapped:
        raise Failure("phantom scenario: every NPC rolled the same in both games, so nothing was checked")
    watch.compared.add("phantom")
    if lost:
        raise Failure("phantom scenario: the friend's own NPC stays switched off afterwards: " + ", ".join(lost))
    if early:
        raise Failure("phantom scenario: the friend's own NPC is on where nothing is loaded: " + ", ".join(early))
    if bad:
        raise Failure("phantom scenario: the friend's own NPC is still there beside the copy: " + ", ".join(bad))


# ---------------------------------------------------------------- the breaker

# Long runs that push the suspected places on purpose. Everything random is drawn before the run from the seed alone, so a
# seed and its groups always give the same steps, whatever the games do. One step is one line of text (Breaker.STEPS).

BREAKER_MIX = "travel=8,fight=6,bodies=6,saves=2,tight=1,apart=2"
BREAKER_OVERHEAD = 200   # seconds of a run that aren't play: both games starting and joining, stopping, the checks after it
BREAKER_SHORTEST = 240   # a run shorter than this isn't worth the start of two games
BREAKER_COMPARE = 14     # after this many moves both players stand together, and the games are compared
BREAKER_LAST = 10        # steps shown before a crash
# outdoor cells with people or creatures: Goodsprings, Camp Forlorn Hope, the south, Primm's road, ghouls, Helios, NCRCF,
# NCR troopers, the Legion camp, Novac
BREAKER_CELLS = [(-18, 3), (10, -10), (4, -26), (0, 0), (22, 22), (5, -3), (-9, -7), (4, 0), (14, -9), (6, -8), (-4, 20)]
BREAKER_INSIDE = ["GSDocMitchellHouse", "GSProspectorSaloonInterior", "NovacGiftShop", "NovacMotelLobby", "TOPSCasino", "Gomorrah00",
                  "RepconHQ01", "RepconHQ02"]
BREAKER_AREAS = [("FreesideWorld", 0, 0), ("FreesideWorld", 2, 3), ("TheStripWorldNew", 0, 0), ("TheStripWorldNew", 0, 2)]
BREAKER_AREAS += [(world, *cell) for world, _, cell in SECOND_PLACES.values()]
# where a player is after going there: the place in its row of the game's state (a cell indoors, a world outdoors)
# Zion: places with people about (seen on 2026-12-23), and -4 -11 without any, where the ending at Three Marys starts
BREAKER_ZION = [(-4, -11), (-5, -7), (-7, -9), (-6, -6), (3, 8), (1, 7), (5, -4), (6, -8)]
BREAKER_APART = ("cell WastelandNV 7 7", "cell WastelandNV 10 7", "cell WastelandNV -18 3")   # friend, host, and where the host
                        # goes from there: crashed the host in 4 of 4 runs of another scenario (2026-12-23)
BREAKER_SPACES = {"GSDocMitchellHouse": 0x103DF9, "GSProspectorSaloonInterior": 0x106185, "NovacGiftShop": 0xB1670,
                  "NovacMotelLobby": 0xB83FE, "TOPSCasino": 0x10D2D4, "Gomorrah00": 0x10D629, "RepconHQ01": 0xE5A84,
                  "RepconHQ02": 0xE5A8D, "WastelandNV": 0xDA726, "FreesideWorld": 0x10BEEA, "TheStripWorldNew": 0x13B308,
                  **{world: int(low, 16) for world, low, _ in SECOND_PLACES.values()}}   # without the plugin's place
# tour: the cells of the Mojave's map markers, and interiors with many people, small and large
TOUR_CELLS = [
    (-28, 27), (-27, 23), (-22, -16), (-21, -25), (-21, -21), (-20, 19), (-19, -12), (-19, 7), (-19, 16), (-19, 23), (-18, -21),
    (-18, -8), (-18, 0), (-18, 11), (-17, -25), (-17, -15), (-17, 22), (-16, -27), (-16, -5), (-16, 3), (-15, 9), (-15, 15),
    (-14, -19), (-14, -13), (-14, -1), (-13, -24), (-13, 4), (-13, 13), (-13, 21), (-12, 0), (-11, 17), (-11, 27), (-10, -18),
    (-10, -10), (-10, 20), (-9, -26), (-9, -7), (-9, -3), (-9, 3), (-9, 9), (-9, 25), (-8, -13), (-8, 16), (-6, -28), (-6, -20),
    (-6, 13), (-6, 25), (-5, -2), (-5, 18), (-4, -27), (-4, -15), (-4, 7), (-3, -8), (-3, 3), (-3, 20), (-3, 27), (-2, -21),
    (-1, -4), (-1, 6), (0, 26), (1, -26), (1, -18), (1, -13), (1, 21), (2, 0), (4, 18), (4, 29), (5, -13), (5, -3), (6, -24),
    (6, 5), (7, -12), (7, 2), (7, 7), (7, 25), (8, -29), (8, -17), (8, 30), (9, -25), (9, 20), (10, -5), (10, 0), (11, 23),
    (12, -28), (12, 5), (12, 15), (13, -18), (13, -9), (14, -26), (14, -3), (14, 13), (15, -22), (16, -17), (16, -6), (16, 18),
    (18, -27), (18, 6), (19, 13), (22, 11), (22, 17), (24, 23)]
TOUR_INSIDE = {
    "HooverDamIntPowerPlant01": 0x1206D8, "OVCentralSewers01": 0x12BE12, "Vault34a": 0x129E5B, "Gomorrah01": 0x10CC8F,
    "Vault11c": 0xE6A6E, "HiddenValley01": 0xD7506, "HiddenValley02": 0xD7505, "Vault22c": 0xE6090, "FreesideKingsHouse": 0x10E03B,
    "OVNorthSewers01": 0x12BE35, "Vault3a": 0xEC3A2, "NellisHangar2": 0x105238, "VikkiAndVance": 0xD7845, "ULGourmand": 0x1188ED,
    "FreesideAtomicWrangler": 0x110F2B, "NiptonTownHallInterior": 0x130C7C, "TechatticupMineInterior": 0xE70AA, "Vault19c": 0x13BC28,
    "Lucky38BasementFloorB2": 0x1221C4, "CampMCTermInt01": 0xF1893, "JacobstownLodge": 0x13CA81, "BisonSteve01": 0xD6FAF,
    "2ENCREmbassy01": 0x113C66, "MojaveOutpostBarracks01": 0x141AA5}
TOUR_STOPS = 110        # stops before the same ones come again: about an hour and a half
TOUR_MEMORY = 5         # stops between two readings of the memory
BREAKER_SPACES.update(TOUR_INSIDE)
BREAKER_HURRY = 10.0    # an order this soon after the one before may have come before the game carried that one out
BREAKER_BLASTS = ["000179DA", "000E397F", "0007078B"]   # the game's own frag grenade, dynamite and frag mine
FALL_STEP = 1500.0      # game units an NPC drops between two looks, nearly straight down: it is falling through the ground
FALL_ASIDE = 1000.0
FALL_LOOKS = 4.0        # seconds two looks may be apart for that
FALL_ELSEWHERE = 4 * 4096.0   # an NPC this far from where it was first seen was moved, and the ground is another there (Aurelius
                        # of Phoenix, from the mountains to his post at Cottonwood Cove, 2026-12-23)
FALL_STAYS = 2.0        # seconds an NPC first seen far below must stay there: the game can show one there for a moment
                        # while it puts it somewhere else (a raven at 1024 and a second later on the ground, 2026-12-22)
FROZEN_ASKS = ANSWER_TRIES         # times 30 s without an answer from a game


def build_name(dll):
    """Which DLL this was, to compare builds: its name and the start of its hash."""
    return f"{dll.stem} {hashlib.sha256(dll.read_bytes()).hexdigest()[:8]}"


class BreakerDraw:
    """Draws moves: each is a few steps that belong together, all numbers in them settled here."""

    def __init__(self, rng):
        self.rng = rng
        self.stops, self.stop = [], 0   # tour

    def who(self):
        return self.rng.choice(("host", "friend"))

    def other(self, who):
        return "friend" if who == "host" else "host"

    def wait(self, low, high):
        return f"wait {self.rng.uniform(low, high):.1f}"

    def cell(self):
        return "cell WastelandNV {} {}".format(*self.rng.choice(BREAKER_CELLS))

    def beside(self, cell, most=3):
        _, world, x, y = cell.split()
        dx, dy = self.rng.choice([(a, b) for a in range(-most, most + 1) for b in range(-most, most + 1) if a or b])
        return f"cell {world} {int(x) + dx} {int(y) + dy}"

    def inside(self):
        return f"in {self.rng.choice(BREAKER_INSIDE)}"

    def place(self):
        return self.inside() if self.rng.random() < 0.3 else self.cell()

    def cross(self, who, first, second):
        """The other player goes while this one is loading, or just after."""
        return f"cross {who} {first} {self.other(who)} {second} {self.rng.choice((0, 0.2, 0.5, 1, 2, 4)):g}"

    # travel: places loaded and left in quick turn, by both, while the other one loads

    def travel(self):
        r, who = self.rng, self.who()
        kind = r.choice(("cross", "cross", "bounce", "near", "indoors", "walk"))
        if kind == "cross":
            return [self.cross(who, self.place(), self.place()), self.wait(0.5, 10)]
        if kind == "bounce":   # away again before the 25 cells around a far player are all there
            out = []
            for _ in range(r.randint(2, 4)):
                out += [f"go {who} {self.cell()}", self.wait(0.5, 7)]
            return out
        if kind == "near":   # the far cells become the host's own grid cells and the other way round
            at = self.cell()
            return [self.cross(who, at, self.beside(at)), self.wait(2, 12), f"go {who} {self.beside(at)}", self.wait(1, 8)]
        if kind == "indoors":   # the host indoors keeps its grid while far cells come and go
            at = self.cell()
            return [self.cross(who, at, self.beside(at)), self.wait(3, 12), f"go {who} {self.inside()}", self.wait(1, 14),
                    f"go {who} {self.beside(at)}", self.wait(1, 6)]
        at = self.cell()
        return [self.cross(who, at, self.beside(at, 1)), self.wait(3, 8),
                f"walk {r.choice(('host', 'friend', 'both'))} {r.randrange(8)} {r.randint(8, 20)}"]

    # fight: many NPCs in cells that are being loaded and left

    def fight(self):
        r, who = self.rng, self.who()
        at = self.cell()
        out = [self.cross(who, at, r.choice((at, self.beside(at, 2), self.cell()))), self.wait(2, 9)]
        if r.random() < 0.6:
            out += [f"spawn {who} {r.choice(LEVELLED_BASES)} {r.randint(2, 6)}", self.wait(0.5, 3)]
        out += [f"fight {who} {r.randint(4, 16)}", self.wait(1, 10)]
        for _ in range(r.randint(0, 2)):
            out += [r.choice((f"blast {who} {r.choice(BREAKER_BLASTS)} {r.randint(1, 3)}", f"kill {self.who()} {r.randint(1, 4)}")),
                    self.wait(0.3, 4)]
        # one leaves in the middle of it, sometimes only for a moment
        out += [f"go {who} {self.place()}", self.wait(0.5, 8)]
        if r.random() < 0.5:
            out += [f"go {who} {at}", self.wait(1, 8)]
        return out

    # bodies: deaths, bodies and things dropped or dragged while their cells go

    def bodies(self):
        r, who = self.rng, self.who()
        at = self.cell()
        out = [self.cross(who, at, r.choice((at, self.beside(at, 1)))), self.wait(3, 9)]
        if r.random() < 0.5:
            out += [f"spawn {who} {r.choice(LEVELLED_BASES)} {r.randint(2, 6)}", self.wait(1, 3)]
        out += [f"kill {who} {r.randint(2, 8)}", self.wait(0.1, 3)]
        for _ in range(r.randint(1, 3)):
            out += [r.choice((f"blast {who} {r.choice(BREAKER_BLASTS)} {r.randint(1, 3)}", f"drop {self.who()} {r.randint(1, 5)}",
                              f"drag {self.who()} {r.randint(2, 8)} {r.choice(('letgo', 'keep'))}")), self.wait(0.1, 3)]
        out += [self.cross(who, self.place(), self.place()) if r.random() < 0.5 else f"go {who} {self.place()}", self.wait(0.5, 8)]
        if r.random() < 0.6:   # back to where the bodies were
            out += [f"go {who} {at}", self.wait(1, 8)]
        return out

    # saves: saving, loading, leaving and joining again, right after something else

    def saves(self):
        r = self.rng
        before = self.bodies() if r.random() < 0.5 else self.travel()
        return before + [r.choice(("saveload", "saveload", "rejoin " + self.cell()[5:].replace(" ", ",") + " " + self.cell()[5:].replace(" ", ","),
                                   "quitload")), self.wait(1, 8)]

    # tight: far areas with little memory left in the host's game

    def tight(self):
        r = self.rng
        out = [f"fill {r.choice((350, 450, 600))}"]
        for _ in range(r.randint(3, 5)):
            out += [f"go {self.who()} {self.place()}", self.wait(2, 12)]
        return out + (self.bodies() if r.random() < 0.5 else self.travel()) + ["fill 0"]

    # areas: the friend in another outdoor world (a build with SecondOutdoorArea; 3 for the tent, the villa and the Divide)

    def areas(self):
        r = self.rng
        there = "cell {} {} {}".format(*r.choice(BREAKER_AREAS))
        out = [f"cross friend {there} host {self.place()} {r.choice((0, 0.5, 2)):g}", self.wait(4, 15)]
        if r.random() < 0.5:
            out += [f"fight friend {r.randint(4, 12)}", self.wait(1, 6)]
        if r.random() < 0.6:   # the host walks in, and leaves again
            out += [f"go host {there}", self.wait(2, 12), f"go host {self.place()}", self.wait(1, 12)]
        return out

    # zion: players apart in Zion near water; people there parked and brought back, deaths, the host coming in, a save load

    def zion(self):
        r = self.rng
        at = "cell NVDLC02ZionCanyon {} {}".format(*r.choice(BREAKER_ZION))
        out = [self.cross("friend", at, self.place()), self.wait(4, 12)]
        for _ in range(r.randint(1, 3)):
            kind = r.choice(("away", "away", "out", "die", "fight", "host"))
            if kind == "away":   # the people around the friend are parked, and come back
                out += [f"go friend {self.beside(at, 6)}", self.wait(1, 7), f"go friend {at}", self.wait(1, 7)]
            elif kind == "out":
                out += [f"go friend {self.place()}", self.wait(1, 7), f"go friend {at}", self.wait(1, 7)]
            elif kind == "die":
                out += [f"kill friend {r.randint(1, 5)}", self.wait(0.1, 3), f"blast friend {r.choice(BREAKER_BLASTS)} {r.randint(1, 3)}",
                        self.wait(0.3, 4)]
            elif kind == "fight":
                out += [f"fight friend {r.randint(4, 12)}", self.wait(1, 8)]
            else:   # both in Zion, beside each other or far apart, and the host leaves
                out += [f"go host {r.choice((at, self.beside(at, 8)))}", self.wait(2, 10), f"go host {self.place()}", self.wait(1, 8)]
        if r.random() < 0.4:   # it brings the friend to the host, so back again
            out += ["saveload", self.wait(1, 6), f"go friend {at}", self.wait(2, 8)]
        return out

    # apart: 2 to 4 cells between them, so that the far cells around the friend and the host's own grid overlap; then one of
    # them goes far away

    def apart(self):
        r, who = self.rng, self.who()
        first, second, far = BREAKER_APART
        if r.random() < 0.3:
            if who == "host":   # the case that is known; else the same places the other way round
                first, second = second, first
        else:
            first = self.cell()
            _, world, x, y = first.split()
            dx, dy = r.choice([(a, b) for a in range(-4, 5) for b in range(-4, 5) if max(abs(a), abs(b)) >= 2])
            second = f"cell {world} {int(x) + dx} {int(y) + dy}"
            far = "cell WastelandNV {} {}".format(*r.choice(
                [c for c in BREAKER_CELLS if max(abs(c[0] - int(x)), abs(c[1] - int(y))) >= 12]))
        out = [f"go {self.other(who)} {second}", self.wait(1, 10), f"go {who} {first}", self.wait(4, 14), f"go {who} {far}",
               self.wait(2, 10)]
        if r.random() < 0.5:   # and back beside the one who stayed
            out += [f"go {who} {first}", self.wait(2, 10)]
        return out

    # tour: play at a player's pace, for hours: always on to a place not seen yet, together or apart, walking, a fight now and
    # then. After TOUR_STOPS the same places come again in the same order, so what the memory still loses then isn't what
    # new places bring. After the second time round the games let go of what they only keep in case it is needed again

    def tour(self):
        if not self.stops:
            places = [f"cell WastelandNV {x} {y}" for x, y in TOUR_CELLS] + [f"in {name}" for name in TOUR_INSIDE]
            self.rng.shuffle(places)
            self.stops = [self.tour_stop(place) for place in places[:TOUR_STOPS]]
        turn, n = divmod(self.stop, TOUR_STOPS)
        self.stop += 1
        out = list(self.stops[n])
        if n % TOUR_MEMORY == TOUR_MEMORY - 1:
            out.append(f"memory {turn + 1} {n + 1}")
        if (turn, n) == (1, TOUR_STOPS - 1):
            for what in ("models", "textures", "cells"):
                out += [f"purge {what}", "wait 5", f"memory {turn + 1} {what}"]
        return out

    def tour_stop(self, place):
        r = self.rng
        friend = place if place.startswith("in ") or r.random() < 0.7 else r.choice((self.beside(place, 8), self.cell()))
        out = [f"cross host {place} friend {friend} {r.choice((0, 0.5, 2)):g}", self.wait(8, 14)]
        if place.startswith("cell"):
            out += [f"walk both {r.randrange(8)} {r.randint(10, 20)}"]
        if r.random() < 0.4:
            out += [f"fight host {r.randint(3, 8)}", self.wait(5, 12)]
        return out + [self.wait(4, 14)]

    # console: what no player can do. Off by default, and a crash after one of these is marked

    def console(self):
        r, who = self.rng, self.who()
        at = self.cell()
        return [self.cross(who, at, r.choice((at, self.cell()))), self.wait(3, 8),
                r.choice((f"raise {who} {r.randint(1, 5)}", f"churn {r.randint(3, 8)}", f"fly host {r.randrange(len(SCRIPT_ROWS))}")),
                self.wait(0.5, 5)]


BREAKER_GROUPS = ("travel", "fight", "bodies", "saves", "tight", "areas", "zion", "apart", "tour", "console")


def breaker_mix(text):
    """'travel=6,fight=4' or 'travel,fight' -> {group: weight}."""
    mix = {}
    for part in text.split(","):
        name, _, weight = part.strip().partition("=")
        if name not in BREAKER_GROUPS:
            raise SystemExit(f"no breaker group {name!r}; there are {', '.join(BREAKER_GROUPS)}")
        mix[name] = int(weight or 1)
    return {g: mix[g] for g in BREAKER_GROUPS if mix.get(g)}   # always in one order: the seed's steps depend on it


def breaker_plan(seed, groups):
    """The seed's steps without end: (group, step)."""
    mix, draw = breaker_mix(groups), BreakerDraw(random.Random(f"breaker {seed}"))
    n = 0
    while True:
        n += 1
        if n % BREAKER_COMPARE == 0:
            yield "compare", f"compare {draw.cell()}"
        group = draw.rng.choices(list(mix), list(mix.values()))[0]
        for step in getattr(draw, group)():
            yield group, step


def breaker_moves(step):
    """Where a step puts each player: {who: place}."""
    w = step.split()
    if w[0] == "go":
        return {w[1]: " ".join(w[2:])}
    if w[0] == "compare":
        return {who: " ".join(w[1:]) for who in ("host", "friend")}
    if w[0] == "cross":
        cut = next(i for i in range(2, len(w)) if w[i] in ("host", "friend"))
        return {w[1]: " ".join(w[2:cut]), w[cut]: " ".join(w[cut + 1:-1])}
    return {}


def breaker_steps(seed, groups, only):
    """The numbered steps to run: (number, group, step). `only`: '' for all, '40-62' for a part of them, after putting
    each player where the steps before had left them, or a file with one step a line."""
    if not only:
        for n, (group, step) in enumerate(breaker_plan(seed, groups), 1):
            yield n, group, step
    elif m := re.fullmatch(r"(\d+)-(\d+)", only):
        first, last, at, fill = int(m[1]), int(m[2]), {}, None
        for n, (group, step) in enumerate(breaker_plan(seed, groups), 1):
            if n < first:
                at.update(breaker_moves(step))
                fill = step if step.startswith("fill") else fill
                continue
            if n == first:
                for who, place in at.items():
                    yield 0, "setup", f"go {who} {place}"
                yield 0, "setup", "wait 10"
                if fill and fill != "fill 0":
                    yield 0, "setup", fill
            if n > last:
                return
            yield n, group, step
    else:
        for n, line in enumerate(Path(only).read_text(encoding="utf-8").splitlines(), 1):
            if line.strip() and not line.startswith("#"):
                step = line.split("|")[-1].strip()   # the log's own lines work too
                yield n, "file", step


# seconds a step can take besides its wait, on a busy PC: a run ends before a step it has no time for
BREAKER_COST = {"rejoin": 150, "quitload": 210, "saveload": 60, "compare": 30, "fly": 45, "drag": 12, "churn": 25}


class Falls:
    """NPCs and players that drop through the ground in the host's game: a long way down between two looks, nearly
    straight, in the same place. Between looks too far apart for that (while a game loads), an NPC counts once it is far
    below where it was first seen (fell())."""

    def __init__(self):
        self.last, self.falls = {}, []
        self.falling = set()   # still in a fall that is counted
        self.first, self.under = {}, set()   # where each NPC was first seen; those counted as fallen since
        self.low = {}   # since when an NPC is seen far below that

    def add(self, state, now, step):
        found = []
        for key, v in state.items():
            if not key.startswith(("npc ", "me ")) or not v.get("pos"):
                continue
            if v.get("dead") == "1" and v.get("destroyed") == "1":
                continue   # a placeholder
            if spawned_nothing(v):
                continue
            at = tuple(float(n) for n in v["pos"].split(","))
            before = self.last.get(key)
            self.last[key] = (now, v.get("space"), at)
            if (key not in self.first or self.first[key][0] != v.get("space")   # through a door: other heights
                    or math.dist(self.first[key][1][:2], at[:2]) > FALL_ELSEWHERE):
                self.first[key] = (v.get("space"), at)
                self.under.discard(key)
            first = self.first[key][1]
            low = key.startswith("npc ") and key not in self.under and fell(first[2], at[2])
            since = self.low.setdefault(key, now) if low else self.low.pop(key, now)
            if low and now - since >= FALL_STAYS:
                self.under.add(key)
                if key not in self.falling:
                    self.falling.add(key)
                    found.append({"who": key, "name": v.get("name"), "dead": v.get("dead"), "space": v.get("space"),
                                  "from": [round(n) for n in first], "to": [round(n) for n in at],
                                  "t": round(now, 1), "step": step, "seen": "later"})
                continue
            if not before or before[1] != v.get("space") or now - before[0] > FALL_LOOKS:
                self.falling.discard(key)
                continue
            if before[2][2] - at[2] > FALL_STEP and math.hypot(at[0] - before[2][0], at[1] - before[2][1]) < FALL_ASIDE:
                if key not in self.falling and key not in self.under:
                    self.falling.add(key)
                    self.under.add(key)
                    found.append({"who": key, "name": v.get("name"), "dead": v.get("dead"), "space": v.get("space"),
                                  "from": [round(n) for n in before[2]], "to": [round(n) for n in at],
                                  "t": round(now, 1), "step": step})
            else:
                self.falling.discard(key)
        self.falls += found
        return found


def crash_of(copy):
    """The crash in this copy's log: its address and what the log says around it, or None."""
    text = copy.log_text()
    m = re.search(r"(?m)^(\S+) ERROR CRASH: (.*)$", text)
    if not m:
        return None
    at = re.search(r"\(.*?([^\\/]+\.(?:exe|dll)) \+ ([0-9A-F]+)\)", m[2])
    after = text[m.start():]
    return {"who": copy.role, "at": f"+{at[2]}" if at and at[1].lower() == "falloutnv.exe" else f"{at[1]}+{at[2]}" if at else m[2][:120],
            "time": m[1], "line": m[2], "stack": re.findall(r"Stack: (.*)", after)[:3],
            "objects": re.findall(r"Object near the crash: (.*)", after)[:6]}


def freeze_of(copy):
    """A game that stopped answering, in the form of crash_of: where its main thread stood, as the game's log says."""
    text = copy.log_text()
    looks = re.findall(r"(?m)^(\S+) WARN  Freeze: (.*)$", text)
    when, line = looks[-1] if looks else ("", "no freeze report in the log")
    last = text.rsplit("WARN  Freeze: ", 1)[-1] if looks else ""
    return {"who": copy.role, "at": "froze", "time": when, "line": line, "stack": re.findall(r"Freeze stack: (.*)", last)[:4],
            "objects": []}


def is_at(me, place):
    """Whether a player's own row (its "me" row) is in the place of a travel order ("in <cell>", "cell <world> <x> <y>")."""
    kind, name, *cell = place
    if int(me.get("space", "0"), 16) & 0xFFFFFF != BREAKER_SPACES[name]:
        return False
    x, y = (float(n) for n in me["pos"].split(",")[:2])   # beside it counts too: the game looks for a place to stand
    return kind == "in" or (abs(x // CELL - int(cell[0])) <= 1 and abs(y // CELL - int(cell[1])) <= 1)


class Breaker:
    """Carries out the steps. A step that finds nothing to act on (nobody near) says so and goes on."""

    def __init__(self, host, friend, args, watch):
        self.host, self.friend, self.args, self.watch = host, friend, args, watch
        self.falls, self.done, self.mismatches, self.memory = Falls(), [], [], []
        self.frozen = None   # the game that stopped answering
        self.trace = args.out_dir / "breaker-steps.txt"
        self.number, self.rejoins, self.held = 0, 0, 0
        self.guard = {}
        self.items = False
        self.orders = {}   # who: the last travel order, until the player is seen there
        self.travels = {"ordered": 0, "arrived": 0}
        self.missed = []   # orders after which the player was somewhere else
        self.books = []    # step_memory's readings

    def copy(self, who):
        return self.host if who == "host" else self.friend

    def alive(self):
        self.host.check_alive()
        self.friend.check_alive()

    def ask(self, copy, line):
        """A game that is loading answers late; one that never does has frozen."""
        for _ in range(FROZEN_ASKS):
            copy.check_alive()
            reply = copy.lab.ask(line)
            if not reply.startswith("timeout:"):
                return reply
        dump = hang_dump(copy)
        self.frozen = copy
        raise Failure(f"copy {copy.name} ({copy.role}) froze: {FROZEN_ASKS} times no answer to {line!r}; {dump}")

    def setup(self, copies=None):
        """After every start and load."""
        for c in copies or (self.host, self.friend):
            self.ask(c, "grouptravel off")
            # a player who dies with the level-up menu open stays dead behind it, and was then sent travelling (2026-12-23)
            no_level_ups(c)
            # god mode goes on at the start and changes with every load, so for about half of a run with loads a player can die
            print(f"    {c.role}: {self.ask(c, 'tgm')}", flush=True)
        self.ask(self.host, "farareas on")
        if self.args.physics_guard == "on" and not self.guard:   # the host's game is never started again in a run
            self.guard = {line: self.ask(self.host, line)[:120] for line in ("physicsguard on", "sweepcheck on")}
            print("   ", self.guard, flush=True)
        if self.args.heap_guard != "off":
            reply = self.ask(self.host, f"heapguard {self.args.heap_guard}") + ", " + self.ask(
                self.host, "planewatch unlist" if self.args.unlist_planes else "planewatch")
            print("   ", reply, flush=True)
            if " no" in reply:
                raise Failure(reply)

    def free(self):
        """(address space left in the host's game, its largest block), in MB."""
        m = re.search(r"free=([\d.]+).*?largest=([\d.]+)", self.ask(self.host, "labmem"))
        return (float(m[1]), float(m[2])) if m else None

    def state(self, copy):
        reply = self.ask(copy, "labstate npcs")
        state = parse_items(reply) if " pos=" in reply else {}
        self.seen(copy.role, state)
        return state

    def seen(self, who, state):
        """Settles this player's last travel order if they are where it sent them."""
        me = next((v for k, v in state.items() if k.startswith("me ")), None)
        order = self.orders.get(who)
        if me and order:
            order["at"] = f"{me.get('space')} {me.get('pos')}"
            if is_at(me, order["place"]):
                self.travels["arrived"] += 1
                del self.orders[who]

    def settle(self, who):
        """Did this player's last travel order take them there? Asked only when it must be known, before they go on: a
        question after every order would wait for the loading, and the hurry is what the steps are for."""
        if who not in self.orders:
            return
        self.state(self.copy(who))
        if order := self.orders.pop(who, None):
            order["seconds"] = round(time.time() - order.pop("since"), 1)
            order["place"] = " ".join(str(w) for w in order["place"])
            self.missed.append(order)
            print(f"    DID NOT ARRIVE: {order}", flush=True)

    def look(self, seconds):
        """Waits, and looks for falls and crashes meanwhile."""
        end = time.time() + seconds
        while True:
            self.alive()
            state = self.state(self.host)
            note_heights(self.watch, state)
            for f in self.falls.add(state, time.time(), self.number):
                print(f"    FELL: {f}", flush=True)
            if time.time() >= end:
                return state
            time.sleep(min(0.5, max(0, end - time.time())))

    def near(self, who, dead=None, most=99):
        """The host's NPCs near this player in the host's game, nearest first: [(ref, row)]."""
        rows = self.state(self.host)
        me = next((v for k, v in (rows if who == "host" else self.state(self.friend)).items() if k.startswith("me ")), None)
        if not me:
            return []
        at = [float(n) for n in me["pos"].split(",")]
        out = []
        for k, v in rows.items():
            if k.startswith("npc ") and v.get("space") == me.get("space") and v.get("pos") and v.get("destroyed") != "1":
                if dead is None or (v.get("dead") == "1") == dead:
                    out.append((apart(at, [float(n) for n in v["pos"].split(",")]), k.split(" ", 1)[1], v))
        return [(ref, v) for d, ref, v in sorted(out, key=lambda o: o[:2]) if d < 8000][:most]

    def end_talk(self, copy):
        """Nobody can travel in the middle of a talk in play, and the console can: the host crashed in
        RealTimeMenus.dll+2C27 that way (2026-12-23, seed 12700 step 183). So an open talk is closed first."""
        for n in range(20):
            if not self.ask(copy, "eval MenuMode 1009").startswith("1"):   # 1009: the dialogue menu
                return
            if n % 5 == 0:
                self.ask(copy, "closemenu")
                print(f"    the {copy.role} was in a talk: closed before the travel", flush=True)
            time.sleep(0.25)

    def end_box(self, copy):
        """A player who dies behind an open message box stays dead: the game loads the last save only once it is closed.
        Travelling dead crashed the host at +2296BF (2026-12-23, seed 202100 step 289). So a box is closed first, as a
        player would, and a dead player's load is waited for."""
        for _ in range(4):
            text = self.ask(copy, "gatemessage").removeprefix("message").strip()
            if not text:
                break
            print(f"    a box was open for the {copy.role}, closed before the travel: {text[:100]!r}", flush=True)
            self.ask(copy, "messagepress 0")
            time.sleep(0.5)
        end = time.time() + 40
        while time.time() < end and self.ask(copy, "eval player.GetDead").startswith(("1", "no world")):
            self.alive()
            time.sleep(0.5)

    def go(self, who, kind, *where):
        self.settle(who)
        self.end_box(self.copy(who))
        self.end_talk(self.copy(who))
        self.travels["ordered"] += 1
        if where[0] not in BREAKER_SPACES:   # an own list of steps
            print(f"    can't check whether the {who} arrives in {where[0]}: not in BREAKER_SPACES", flush=True)
        else:
            self.orders[who] = {"n": self.number, "who": who, "place": (kind, *where), "at": "", "since": time.time()}
        return self.ask(self.copy(who), f"coc {where[0]}" if kind == "in" else f"cow {where[0]} {where[1]} {where[2]}")

    # the steps

    def step_wait(self, seconds):
        self.look(float(seconds))

    def step_go(self, who, *place):
        return self.go(who, *place)

    def step_cross(self, who, *rest):
        cut = next(i for i, w in enumerate(rest) if w in ("host", "friend"))
        problems = []

        def second():
            try:
                time.sleep(float(rest[-1]))
                self.go(rest[cut], *rest[cut + 1:-1])
            except Failure as e:
                problems.append(e)
        t = threading.Thread(target=second)
        t.start()
        try:
            self.go(who, *rest[:cut])
        finally:
            t.join()
        if problems:
            raise problems[0]

    def step_walk(self, who, way, seconds):
        walkers = [self.host, self.friend] if who == "both" else [self.copy(who)]
        turn = math.radians(int(way) * 45)
        for c in walkers:
            self.settle(c.role)
        for c in walkers:
            m = re.search(r"pos=(-?\d+),(-?\d+)", self.ask(c, "labwalk"))
            if m:
                self.ask(c, f"labwalk {int(m[1]) + math.sin(turn) * 2 * CELL:.0f},{int(m[2]) + math.cos(turn) * 2 * CELL:.0f}")
        self.look(float(seconds))
        return "; ".join(self.ask(c, "labwalk stop") for c in walkers)

    def step_spawn(self, who, base, count):
        near = self.near(who, dead=False, most=1)
        if who == "friend" and near:   # beside someone near the friend: the host's game makes them
            return self.ask(self.host, f"on {near[0][0]} placeatme {base} {count}")
        return self.ask(self.host, f"player.placeatme {base} {count}")

    def step_fight(self, who, most):
        refs = [ref for ref, _ in self.near(who, dead=False, most=int(most))]
        for a, b in zip(refs, refs[1:] + refs[:1]):
            if a != b:
                self.ask(self.host, f"on {a} startcombat {b}")
        return f"{len(refs)} fight"

    def step_kill(self, who, count):
        refs = [ref for ref, _ in self.near(who, dead=False, most=int(count))]
        for ref in refs:   # the host's player as the killer, or the friend's, whose game then tells the host
            self.ask(self.copy(who), f"on {ref} kill player" if who == "host" else f"labkill {ref}")
        return f"{len(refs)} killed"

    def step_blast(self, who, what, count):
        near = self.near(who)
        near.sort(key=lambda n: n[1].get("dead") != "1")   # bodies first: they fly
        for ref, _ in near[:int(count)]:
            self.ask(self.host, f"on {ref} placeatme {what} 1")
        return f"at {[ref for ref, _ in near[:int(count)]]}"

    def step_drop(self, who, count):
        c = self.copy(who)
        for n in range(int(count)):
            kind = (ITEM,) + FLOOR_KINDS
            kind = kind[n % len(kind)]
            self.ask(c, f"player.additem {kind} 1")
            self.ask(c, f"player.drop {kind} 1")

    def step_drag(self, who, seconds, after):
        body = self.near(who, dead=True, most=1)
        if not body:
            return "no body near"
        ref, c = body[0][0], self.copy(who)
        if who == "friend":
            ref = self.state(c).get(f"npc {ref}", {}).get("local")
            if not ref:
                return "not in the friend's game"
        step_up_to_body(c, ref)
        got = take_hold(c, ref)
        end = time.time() + float(seconds)
        while time.time() < end and got == "carrying":
            self.ask(c, "labturn 20")
            self.look(0.3)
        if after == "letgo":
            self.ask(c, "labletgo")
        return f"{ref} {got}"

    def step_saveload(self):
        self.settle("friend")   # both are put where the save has them
        self.settle("host")
        self.ask(self.host, "labfill 0")
        self.held = 0
        soak_save_load(self.host, self.friend, self.args, self.watch, "nvtest-breaker")
        self.setup()

    def rejoin(self):
        """rejoin(), with the friend's log of before kept for each of them."""
        self.orders.pop("friend", None)   # its game is over, whether it had arrived or not
        self.rejoins += 1
        try:
            rejoin(self.host, self.friend, self.args)
        finally:
            with contextlib.suppress(OSError):
                (self.args.out_dir / "b-NVCoop-before-rejoin.log").replace(
                    self.args.out_dir / f"b-NVCoop-before-rejoin-{self.rejoins}.log")

    def step_rejoin(self, *places):
        """The friend leaves and joins again; the host goes on travelling meanwhile."""
        self.settle("friend")
        problems, over = [], threading.Event()

        def travels():
            try:
                for n in range(100):
                    if over.wait(6):
                        return
                    self.go("host", "cell", *places[n % len(places)].split(","))
                    self.host.check_alive()
            except Failure as e:
                problems.append(e)
        t = threading.Thread(target=travels)
        t.start()
        try:
            self.rejoin()
        finally:
            over.set()
            t.join()
        if problems:
            raise problems[0]
        self.setup([self.friend])

    def step_quitload(self):
        """The friend leaves while the host loads a save, and joins again."""
        self.settle("friend")
        self.settle("host")
        self.ask(self.host, 'save "nvtest-breaker"')
        self.look(2)
        self.ask(self.host, 'load "nvtest-breaker"')
        time.sleep(0.5)
        self.friend.leave()
        self.held = 0
        self.host.wait_status(r"world loaded.*co-op hosting", 240, "hosting after the load")
        self.rejoin()
        self.ask(self.host, "labfill 0")
        self.setup()

    def step_fill(self, left):
        if left == "0":
            self.held = 0
            return self.ask(self.host, "labfill 0")
        now = self.free()
        if not now:
            return "no memory figures"
        want = int(now[0] - int(left))
        self.held = max(0, self.held + want)
        return self.ask(self.host, f"labfill {self.held}")

    def step_compare(self, *place):
        """Both stand together until things are quiet: what then still differs is the co-op's."""
        for who in ("host", "friend"):
            self.go(who, *place)
        self.look(14)
        quiet = Watch()
        sample(self.host, self.friend, self.args, quiet, 8)
        self.watch.compared |= quiet.compared
        self.mismatches += [{"step": self.number, "what": k, "values": list(v)} for k, v in sorted(quiet.lasting.items())]
        return f"{len(quiet.compared)} compared, {len(quiet.lasting)} differ"

    def step_memory(self, turn, stop):
        """What both games hold now: the address space, what is in it, and who holds it."""
        book = {"t": round(time.time(), 1), "turn": int(turn), "stop": stop}
        for c in (self.host, self.friend):
            self.settle(c.role)
            book[c.role] = {"memory": memory_of(c), "counts": counts_of(c), "owners": owners_of(c)}
        self.books.append(book)
        with open(self.args.out_dir / "memory.jsonl", "a", encoding="utf-8") as t:
            t.write(json.dumps(book) + "\n")
        return ", ".join(f"{who} {book[who]['memory']['free']} MB free" for who in ("host", "friend"))

    def step_purge(self, what):
        return "; ".join(self.ask(c, f"labpurge {what}")[:60] for c in (self.host, self.friend))

    def step_raise(self, who, count):   # console only
        refs = [ref for ref, _ in self.near(who, most=int(count))]
        for ref in refs:
            self.ask(self.host, f"on {ref} resurrect 1")
        return f"{refs}"

    def step_churn(self, count):   # console only: made and taken away again at once, as copychurn
        before = set(self.state(self.host))
        for n in range(3):
            self.ask(self.host, f"player.placeatme {LEVELLED_BASES[n % 2]} {count}")
            self.look(1.5)
        new = [k.split(" ", 1)[1] for k in self.state(self.host) if k.startswith("npc FF") and k not in before]
        for ref in new:
            self.ask(self.host, f"on {ref} disable")
            self.ask(self.host, f"on {ref} markfordelete")
        return f"{len(new)} made and deleted"

    def step_fly(self, who, row):   # console only: along a row of cells far faster than running, as scriptload
        y, first, last = SCRIPT_ROWS[int(row)]
        c = self.copy(who)
        self.go(who, "cell", "WastelandNV", first, y)
        self.look(4)
        self.ask(c, "tcl")
        x, goal = (first + 0.5) * CELL, (last + 0.5) * CELL
        while abs(goal - x) > 1:
            x += max(-CELL / 4, min(CELL / 4, goal - x))
            self.ask(c, f"player.setpos x {x:.0f}")
            self.ask(c, f"player.setpos z {SCRIPT_HEIGHT}")
            time.sleep(0.4)
        self.ask(c, "tcl")
        self.go(who, "cell", "WastelandNV", last, y)   # down to the ground again

    def run(self, steps, seconds):
        begun = time.time()
        for self.number, group, step in steps:
            words = step.split()
            at = time.time() - begun
            if at + BREAKER_COST.get(words[0], 5) > seconds:
                break
            line = f"{self.number:4} {time.strftime('%H:%M:%S')} {at:6.1f} {group:8}| {step}"
            print(line, flush=True)
            with open(self.trace, "a", encoding="utf-8") as t:
                t.write(line + "\n")
            self.done.append({"n": self.number, "group": group, "step": step, "t": round(at, 1)})
            said = getattr(self, f"step_{words[0]}")(*words[1:])
            if words[0] != "wait":
                self.alive()
                if said:
                    print(f"         {str(said)[:160]}", flush=True)
            if words[0] in ("wait", "compare"):
                if m := self.free():
                    self.memory.append(m)
        for who in ("host", "friend"):
            self.settle(who)

    def guards(self, copy):
        """What each guard against a crash of the game has caught in this copy; {} if it can't answer any more."""
        said = {}
        if copy is self.frozen or crash_of(copy):
            return said
        try:
            for name in CRASH_GUARDS:
                copy.check_alive()
                reply = copy.lab.ask(name)
                if reply.startswith("timeout:"):
                    break
                if reply.startswith(name + "="):   # a build without the guard doesn't know the word
                    said[name] = reply[len(name) + 1:][:120]
        except (Failure, OSError):
            pass   # it went down meanwhile: the crash is counted, and the result must still be written
        return said

    def not_done(self):
        """The numbers of the steps that did not happen: a player they sent somewhere never got there."""
        travel = {s["n"] for s in self.done if breaker_moves(s["step"])}   # a rejoin happened, wherever the host was
        return sorted({m["n"] for m in self.missed} & travel)

    def heap_check(self):
        """What --heap-guard has seen so far, and how long it keeps a block back (heap_objects_ms, heap_rest_ms)."""
        if self.args.heap_guard == "off":
            return None
        try:
            return self.host.lab.ask("heapguard")
        except Exception as e:   # the host's game is gone
            return f"no answer: {e}"

    def result(self, seconds):
        groups, not_done = {}, self.not_done()
        for s, after in zip(self.done, self.done[1:] + [{"t": seconds}]):
            g = groups.setdefault(s["group"], {"steps": 0, "seconds": 0.0})
            g["steps"] += s["n"] not in not_done
            g["seconds"] = round(g["seconds"] + after["t"] - s["t"], 1)
        crashes = []
        for c in (self.host, self.friend):
            if crash := crash_of(c) or (freeze_of(c) if c is self.frozen else None):
                crash["group"] = self.done[-1]["group"] if self.done else None
                crash["console"] = any(s["group"] == "console" for s in self.done)
                crash["step"] = self.number
                crash["last_steps"] = [f"{s['n']} {s['step']}" for s in self.done[-BREAKER_LAST:]]
                crashes.append(crash)
        checks = [l[:300] for l in self.host.log_text().splitlines() if FREED_AGAIN.search(l)]
        free = [m[0] for m in self.memory]
        return {"seed": self.args.this_seed, "groups_asked": self.args.groups, "build": self.args.build, "minutes": round(seconds / 60, 1),
                "steps": len(self.done) - len(not_done), "not_done": not_done,
                "travels": {**self.travels, "missed": self.missed}, "groups": groups, "crashes": crashes, "falls": self.falls.falls,
                "mismatches": self.mismatches, "physics_check": self.guard, "heap_check": self.heap_check(), "physics_found": len(checks), "physics_lines": checks[:10],
                "freed_cells": freed_cells(self.host.log_text()), "grid_cells_kept": grid_cells_kept(self.host.log_text()),
                "guards": {c.role: self.guards(c) for c in (self.host, self.friend)},
                "memory": {"first": free[0], "least": min(free), "last": free[-1], "smallest_block": min(m[1] for m in self.memory)}
                if free else {}, "tour": tour_memory(self.books)}


def tour_memory(books):
    """Free memory at each reading of a tour, and what grew: the first time round from its second reading, when the games'
    own stores are begun, and the second time from the same stop as the first ended with. In MB; holders in KB."""
    out = {"free": [[b["turn"], b["stop"], b["host"]["memory"]["free"], b["friend"]["memory"]["free"]] for b in books]}
    for turn in sorted({b["turn"] for b in books}):
        mine = [b for b in books if b["turn"] == turn and b["stop"].isdigit()]
        before = [b for b in books if b["turn"] == turn - 1 and b["stop"].isdigit()]
        first = before[-1] if before else mine[1] if len(mine) > 1 else None
        if mine and first and first is not mine[-1]:
            last = mine[-1]
            out[f"grew_{turn}"] = {who: {"minutes": round((last["t"] - first["t"]) / 60, 1),
                                         "memory": biggest_growth(first[who]["memory"], last[who]["memory"], 12),
                                         "counts": what_grew(first[who]["counts"], last[who]["counts"], 15),
                                         "owners_kb": biggest_growth(first[who]["owners"], last[who]["owners"], 15)}
                                   for who in ("host", "friend")}
    return out


# the physics worker's checks (physics_guard.cpp, sweepcheck): freed memory used again, or a physics list left wrong
FREED_AGAIN = re.compile(r"Havok: (freed memory was written to|a block is freed twice|a block with a wrong size|"
                         r"a freed block isn't as just filled)|Heap: (freed memory was written to|a block is freed twice)|Planes: |Sweep: (the lists of|\"remove|\"update)")


CRASH_GUARDS = ("regionguard", "helmetguard", "moveguard", "purgeguard", "groupguard", "followerguard", "walkguard", "waterguard")   # the lab commands that answer with counters


def freed_cells(text):
    """How often the mod asked a far cell for its state and got one no cell has (they go to 6): the game had freed it."""
    return sum(int(n) > 10 for n in re.findall(r"Far cells: cell .* isn't attached any more \(state (\d+)\)", text))


def scenario_breaker(host, friend, args, watch):
    """Long play drawn at random from a seed, where every step pushes a place we suspect (BreakerDraw): both players
    travel while the other loads, fights and bodies in cells that come and go, saves and rejoins in the middle, little
    memory. --seed repeats a run, --steps a part of it, --groups picks and weighs the groups. Fails on a crash, a freeze,
    someone falling through the ground in the host's game, or a finding of --physics-guard."""
    args.this_seed = seed_of(args, args.run_number)
    b = Breaker(host, friend, args, watch)
    print(f"breaker: seed {args.this_seed}, groups {args.groups}, build {args.build}; again with --scenario breaker --seed "
          f"{args.this_seed} --groups {args.groups} --seconds {args.seconds:.0f}", flush=True)
    begun = time.time()
    try:
        b.setup()
        begun = time.time()
        b.run(breaker_steps(args.this_seed, args.groups, args.steps), args.seconds)
    except Failure:
        time.sleep(2)   # the other game may be going down with it
        raise
    finally:
        args.extra["breaker"] = b.result(time.time() - begun)
        args.extra["fell_through"] = fell_through(watch)
    watch.compared.add("breaker")
    r = args.extra["breaker"]
    if r["physics_found"]:
        raise Failure(f"the physics check found {r['physics_found']} things; the first: {r['physics_lines'][0]}")
    if r["falls"]:
        raise Failure(f"{len(r['falls'])} fell through the ground in the host's game: {[f['who'] for f in r['falls']][:8]}")


def seed_of(args, number):
    """The seed of a Breaker run. A seed somebody gives is played again in every run; without one each run has its own."""
    step = args.seed_step if args.seed_step is not None else 0 if args.seed is not None else 1
    return args.first_seed + (number - 1) * step


def breaker_report(rows):
    """Breaker results together: minutes, steps and crashes per hour, by build and mix."""
    out = []
    for key in sorted({(r["build"], r["groups_asked"], bool(r["physics_check"])) for r in rows}):
        mine = [r for r in rows if (r["build"], r["groups_asked"], bool(r["physics_check"])) == key]
        minutes = sum(r["minutes"] for r in mine)
        crashes = [(r, c) for r in mine for c in r["crashes"]]
        hours = max(minutes / 60, 1 / 60)
        out.append(f"build {key[0]}, groups {key[1]}{', physics check on' if key[2] else ''}: {len(mine)} runs, {minutes:.0f} minutes, "
                   f"{sum(r['steps'] for r in mine)} steps, {sum(len(r.get('not_done', [])) for r in mine)} not done, {len(crashes)} crashes and freezes ({len(crashes) / hours:.1f} an hour), "
                   f"{sum(len(r['falls']) for r in mine)} falls, {sum(r['physics_found'] for r in mine)} physics findings, "
                   f"{sum(bool(r.get('freed_cells')) for r in mine)} runs that used freed cells, "
                   f"{sum(bool(r.get('grid_cells_kept')) for r in mine)} that kept a grid cell from being pushed out, "
                   f"{sum(len(r['mismatches']) for r in mine)} mismatches")
        out.append("  seeds: " + ", ".join(f"{r['seed']} ({r['minutes']} min{', ' + ' '.join(c['at'] for c in r['crashes']) if r['crashes'] else ''})"
                                           for r in mine))
        spent = {}
        for r in mine:
            for g, v in r["groups"].items():
                s = spent.setdefault(g, [0, 0.0])
                s[0] += v["steps"]
                s[1] += v["seconds"] / 60
        out.append("  by group: " + ", ".join(f"{g} {s} steps {m:.0f} min {sum(c['group'] == g for _, c in crashes)} crashes"
                                              for g, (s, m) in sorted(spent.items())))
        missed = {}
        for m in (m for r in mine for m in r.get("travels", {}).get("missed", [])):
            n = missed.setdefault(f"{m['who']} {m['place'] if m['place'].startswith('in ') else 'outdoors'}", [0, 0])
            n[0] += 1
            n[1] += m["seconds"] < BREAKER_HURRY
        if missed:
            out.append("  did not arrive: " + ", ".join(f"{w} {n} times ({h} within {BREAKER_HURRY:.0f} s)"
                                                         for w, (n, h) in sorted(missed.items())))
        for r, c in crashes:
            out.append(f"  {c['who']} {c['at']} seed {r['seed']} step {c['step']} after {r['minutes']} min, group {c['group']}"
                       + (" (AFTER A CONSOLE STEP)" if c["console"] else ""))
            out += [f"      {s}" for s in c["last_steps"]]
        for r in mine:
            out += [f"  fell, seed {r['seed']} step {f['step']}: {f['who']} {f['name']} {'dead' if f['dead'] == '1' else 'alive'} "
                    f"{f['from']} to {f['to']}" for f in r["falls"][:10]]
    return "\n".join(out)



VULPES, VULPES_NAME = "00131F78", "VVulpesIncultaStripRef"
TOPS_DOOR_OUTSIDE = "0013BADE"


def scenario_vulpes(host, friend, args, watch):
    """Mark 10 of 2026-12-23: Benny has fled, both leave the Tops, the friend a moment earlier. The Strip's script moves
    Vulpes to the player once: he must come to someone on the Strip, not stay inside the Tops."""
    two_players(host, friend, args)
    trips, bad = args.extra.setdefault("vulpes", []), []
    host.lab.ask("cow WastelandNV 10 -7")
    friend.lab.ask("cow WastelandNV 10 -7")
    wait_quiet(host, friend, 6)
    for gap in (0.8, 4.0, 8.0):
        for c in (host, friend):
            print(f"  {c.role} in the Tops:", c.lab.ask("coc TOPSCasino"), flush=True)
        wait_quiet(host, friend, 10)
        for c in (host, friend):
            for line in ("set VStoryEventVulpesDead to 0", "set VStoryEventBennyFled to 1", f"on {VULPES} enable",
                         f"set VStripMQCodeBox.bMoveOnce to 0"):
                print(f"  {c.role}: {line}:", c.lab.ask(line), flush=True)
        for c in (host, friend):
            print(f"  {c.role}:", {what: number_from(c, what) for what in (
                "getstagedone VMQ02 110", "VStoryEventVulpesDead", "VStoryEventBennyFled", "VStripMQCodeBox.bMoveOnce")}, flush=True)
        host.lab.ask(f"on {VULPES} moveto VStripMark9")
        friend.lab.ask(f"player.moveto {TOPS_DOOR_OUTSIDE}")
        time.sleep(gap)
        host.lab.ask(f"player.moveto {TOPS_DOOR_OUTSIDE}")
        wait_quiet(host, friend, 12)
        at = {c.role: [round(number_from(c, f"{VULPES_NAME}.getpos {a}")) for a in "xyz"] for c in (host, friend)}
        me = [round(number_from(host, f"player.getpos {a}")) for a in "xyz"]
        moved = number_from(host, "VStripMQCodeBox.bMoveOnce") == 1
        away = max(abs(at["host"][i] - me[i]) for i in range(3))
        trips.append({"gap": gap, "vulpes": at, "host": me, "away": away, "moved": moved})
        print(f"  the host {gap} s after the friend: {trips[-1]}", flush=True)
        if not moved:
            bad.append(f"{gap} s: the script never moved him in the host's game: nothing was tested")
        elif away > 3000:
            bad.append(f"{gap} s: he is {away} from the host, who is on the Strip")
    watch.compared.add("vulpes")
    if bad:
        raise Failure("vulpes scenario: " + " | ".join(bad))


SCENARIOS = {"phantom": scenario_phantom, "condition": scenario_condition, "repeats": scenario_repeats,
             "vulpes": scenario_vulpes,
             "idle": scenario_idle, "batchquery": scenario_batchquery, "addloop": scenario_addloop, "listshrink": scenario_listshrink, "guarddoor": scenario_guarddoor, "bodydress": scenario_bodydress, "queueloop": scenario_queueloop, "breaker": scenario_breaker, "weaponclash": scenario_weaponclash, "farplanes": scenario_farplanes, "farreload": scenario_farreload, "farcompany": scenario_farcompany, "farbody": scenario_farbody, "copychurn": scenario_copychurn, "idlepair": scenario_idlepair, "leftbodies": scenario_leftbodies, "bodyswap": scenario_bodyswap, "lostwalk": scenario_lostwalk, "lightqueue": scenario_lightqueue, "putback": scenario_putback, "copyrace": scenario_copyrace, "deadgroup": scenario_deadgroup, "gonegroup": scenario_gonegroup, "lostgroup": scenario_lostgroup, "lostfollower": scenario_lostfollower, "latehelmet": scenario_latehelmet, "nocell": scenario_nocell, "freeditem": scenario_freeditem, "freeduser": scenario_freeduser, "stripgates": scenario_stripgates, "nobody": scenario_nobody, "mismatch": scenario_mismatch, "far": scenario_far, "arrivebeside": scenario_arrivebeside, "farground": scenario_farground, "damfloor": scenario_damfloor, "damledge": scenario_damledge, "bufferfail": scenario_bufferfail, "texturetable": scenario_texturetable, "purgeclash": scenario_purgeclash, "fargrid": scenario_fargrid, "gridpush": scenario_gridpush, "cellclash": scenario_cellclash,
             "friendstays": scenario_friendstays,
             "shortfollow": scenario_shortfollow, 
             "leavecopies": scenario_leavecopies,
             "companionsfollow": scenario_companionsfollow,
             "onlyhere": scenario_onlyhere,
             "edgecopies": scenario_edgecopies,
             "copydoor": scenario_copydoor,
             "leftcopies": scenario_leftcopies,
             "npcgap": scenario_npcgap,
             "npccopy": scenario_npccopy,
             "awaymessage": scenario_awaymessage,
             "secondarea": scenario_secondarea, "surgery": scenario_surgery,
             "boat": scenario_boat,
             "gatedeadmoney": scenario_gatedeadmoney, "gatebattle": scenario_gatebattle,
             "gateuse": scenario_gateuse, "gatejed": scenario_gatejed, "gatezion": scenario_gatezion,
             "secondlong": scenario_secondlong, "farlimit": scenario_farlimit, "otherground": scenario_otherground,
             "secondplaces": scenario_secondplaces, "secondspots": scenario_secondspots,
             "secondvisit": scenario_secondvisit,
             "secondmemory": scenario_secondmemory,
             "secondfight": scenario_secondfight, "secondtalk": scenario_secondtalk,
             "secondbox": scenario_secondbox, "secondsave": scenario_secondsave,
             "levelled": scenario_levelled, "deadhere": scenario_deadhere,
             "fightrevive": scenario_fightrevive, "progress": scenario_progress,
             "scriptkill": scenario_scriptkill, "hostdeaths": scenario_hostdeaths, "overlaycrash": scenario_overlaycrash,
             "overlaytable": functools.partial(scenario_overlaycrash, how="overlaytable"), "crashlog": scenario_crashlog, "loadreport": scenario_loadreport, "errorbox": scenario_errorbox,
             "copyhealth": scenario_copyhealth, "patrolgone": scenario_patrolgone,
             "dialogue": scenario_dialogue, "items": scenario_items, "locks": scenario_locks,
             "questtalk": scenario_questtalk, "talkbring": scenario_talkbring,
             "questitem": scenario_questitem, "cashout": scenario_cashout,
             "silverrush": scenario_silverrush, "soak": scenario_soak, "scriptload": scenario_scriptload,
             "followload": scenario_followload, "itemload": scenario_itemload,
             "itemloadold": functools.partial(scenario_itemload, ids="old"), "farinterior": scenario_farinterior, "halfloaded": scenario_halfloaded, "topsfloor": scenario_topsfloor,
             "topsfloorcold": functools.partial(scenario_topsfloor, cold=True),
             "nearbynumbers": scenario_nearbynumbers,
             "topsfloorlate": functools.partial(scenario_topsfloor, late=True), "downed": scenario_downed,
             "doorflag": scenario_doorflag, "itemmoves": scenario_itemmoves, "neckstretch": scenario_neckstretch, "fellout": scenario_fellout, "paladins": scenario_paladins, "doorahead": scenario_doorahead, "bodydrag": scenario_bodydrag,
             "darkening": scenario_darkening, "owneffects": scenario_owneffects, "artillery": scenario_artillery,
             "artillerylate": scenario_artillerylate,
             "stairs": scenario_stairs, "stairsplay": scenario_stairsplay, "stairspair": scenario_stairspair,
             "floorclip": scenario_floorclip, "floormany": scenario_floormany,
             "friendprogress": scenario_friendprogress, "hostscenes": scenario_hostscenes,
             **{f"areasweep{p}": functools.partial(scenario_areasweep, piece=p) for p in SWEEP},
             "friendtalks": scenario_friendtalks, "farleave": scenario_farleave, "rangerradio": scenario_rangerradio, "boxanswers": scenario_boxanswers, "swimmers": scenario_swimmers,
             "friendareas": scenario_friendareas, "globedrop": scenario_globedrop, "friendrooms": scenario_friendrooms,
             "mccarranroom": scenario_mccarranroom, "hiddenvalley": scenario_hiddenvalley,
             "arenaduel": scenario_arenaduel, "arenaduelhost": scenario_arenaduelhost,
             "roomfight": scenario_roomfight,
             "mark": scenario_mark,
             "markcrash": scenario_markcrash,
             "outofstep": scenario_outofstep,
             "instep": scenario_instep,
             "video": scenario_video,
             "leftbehind": scenario_leftbehind,
             "companion": scenario_companion,
             "healthbar": scenario_healthbar,
             "aggro": scenario_aggro,
             "farmem": scenario_farmem, "alttab": scenario_alttab, "fartight": scenario_fartight,
             "videotextures": scenario_videotextures, "devicelost": scenario_devicelost,
             "farahead": scenario_farahead,
             "deadgun": scenario_deadgun,
             "regard": scenario_regard,
             "disguise": scenario_disguise,
             "officers": scenario_officers,
             "caught": scenario_caught, "hiddenkill": scenario_hiddenkill, "reloads": scenario_reloads,
             "caught": scenario_caught, "shopstock": scenario_shopstock,
             "leftovers": scenario_leftovers,
             "doctor": scenario_doctor, "canteen": scenario_canteen, "bodyguard": scenario_bodyguard,
             "stealthsuit": scenario_stealthsuit, "orris": scenario_orris, "onlookers": scenario_onlookers, "groupquests": scenario_groupquests, "talkhit": scenario_talkhit,
             "implants": scenario_implants,
             **{name: scenario_casino(name) for name in CASINOS}}


def diffs_items(diffs):
    return {k.rsplit(" ", 1)[0] for k in diffs}


FELL_BY = 8000.0   # game units below where an NPC was first seen: under the ground, not down a hill
# an NPC with no ground under it in a far cell ends about here, at z -2304 (2026-12-22)
FELL_UNDER, FELL_UNDER_BY = -1500.0, 2500.0
FALL_DEATH = -1000.0   # health no weapon leaves an NPC with: the damage of a long fall (2026-12-22)


def spawned_nothing(v):
    """The game's own invisible creature for "nothing spawns here" (VCrILikeOblivionChancedSpawns, 00157B25): dead from
    the start, no name, no health. It sinks in the host's own area too."""
    return v.get("dead") == "1" and not v.get("name") and float(v.get("health") or 0) <= 0


def fell(first, low):
    return first - low > FELL_BY or low < FELL_UNDER and first - low > FELL_UNDER_BY


def note_heights(watch, state, now=None):
    now = time.time() if now is None else now
    me = next((v for k, v in state.items() if k.startswith("me ")), {})
    for key, v in state.items():
        if key.startswith("npc ") and v.get("pos") and not spawned_nothing(v):
            z = float(v["pos"].split(",")[2])
            if float(v.get("health") or 0) < FALL_DEATH:
                watch.fall_deaths.setdefault(key[4:], [v.get("name"), round(float(v["health"]))])
            if watch.last_seen.get(key, v).get("space") != v.get("space"):   # through a door: other heights
                if key in watch.heights and not fell(*watch.heights[key]):
                    watch.heights.pop(key), watch.lows.pop(key, None)
            seen = {"t": round(now, 1), "pos": v["pos"], "space": v.get("space")}
            first, low = watch.heights.setdefault(key, [z, z])
            if z < low or key not in watch.lows:
                watch.lows[key] = {"low": seen, "before": watch.last_seen.get(key),
                                   "host": {"pos": me.get("pos"), "space": me.get("space")}}
            watch.heights[key][1] = min(low, z)
            watch.last_seen[key] = seen


def fell_through(watch):
    """The host's NPCs that ended up far below where they were first seen."""
    return {k[4:]: [round(first), round(low)] for k, (first, low) in sorted(watch.heights.items())
            if fell(first, low)}


def fell_where(watch):
    """For each NPC that fell through: the sample where it was lowest, the sample before it and where the host was."""
    return {k[4:]: watch.lows.get(k) for k, (first, low) in sorted(watch.heights.items()) if fell(first, low)}


def reloads_without_weapon(host, friend):
    """NPCs that were in a looped reload with no weapon (reload_guard.cpp): each one would have crashed that game."""
    counts = {c.name: len(re.findall(r"reloading one round at a time with no weapon", c.log_text()))
              for c in (host, friend)}
    return {k: v for k, v in counts.items() if v}


def patrols_without_ref(host, friend):
    """NPCs that reached a patrol point that was gone (patrol_guard.cpp): each one would have crashed that game."""
    counts = {c.name: len(re.findall(r"was travelling to a patrol point that is gone", c.log_text()))
              for c in (host, friend)}
    return {k: v for k, v in counts.items() if v}


def far_land(log):
    """The host's far cells' land as its log reports it: at the attach, after the mod loaded it, and 1 s and 5 s
    later (far_cells.cpp). Not ready means the land had no collision in the physics world yet."""
    out = {"attached": 0, "not_ready_at_attach": 0, "loaded": 0, "not_ready_after_loading": 0,
           "looked_later": 0, "not_ready_later": 0}
    for m in re.finditer(r"Far cells: cell -?\d+, -?\d+ land (at attach|after loading|after \d+ ms): (\S+)", log):
        when, ready = m.group(1), m.group(2) in ("ready", "no")   # "no land" counts as ready: nothing to load
        key = {"at attach": "attached", "after loading": "loaded"}.get(when, "looked_later")
        out[key] += 1
        if not ready:
            out[{"attached": "not_ready_at_attach", "loaded": "not_ready_after_loading",
                 "looked_later": "not_ready_later"}[key]] += 1
    return out


def sample(host, friend, args, watch, seconds):
    end = time.time() + seconds
    while time.time() < end:
        host.check_alive()
        friend.check_alive()
        h = read_state(host, args.quests)
        f = read_state(friend, args.quests)
        diffs = differences(h, f)
        watch.add(diffs, {k for k in set(h) & set(f) if not k.startswith("me ")}, time.time())
        note_heights(watch, h)
        if diffs and watch.trace:
            with open(watch.trace, "a", encoding="utf-8") as t:
                t.write(json.dumps({"t": round(time.time(), 1), "diffs": {k: list(v) for k, v in diffs.items()},
                    "host": {k: h[k] for k in diffs_items(diffs) if k in h},
                    "friend": {k: f[k] for k in diffs_items(diffs) if k in f}}) + "\n")
        time.sleep(args.every)


# ---------------------------------------------------------------- other mods for one batch


class Overlay:
    """Files put into the test copies for this batch only (another mod to measure), taken out again after it."""

    def __init__(self, root, folders, copies=("a", "b")):
        self.placed = []   # (file in the copy, its original kept beside it or None)
        for name in copies:
            for folder in folders:
                for src in (f for f in folder.rglob("*") if f.is_file()):
                    target = root / f"game-{name}" / src.relative_to(folder)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    kept = None
                    if target.exists():
                        kept = target.with_name(target.name + ".before-overlay")
                        target.replace(kept)
                    self.placed.append((target, kept))
                    shutil.copy2(src, target)

    def remove(self):
        for target, kept in reversed(self.placed):
            for _ in range(60):   # a game that is still closing holds its DLLs
                try:
                    target.unlink(missing_ok=True)
                    if kept:
                        kept.replace(target)
                    break
                except OSError:
                    time.sleep(0.5)
            else:
                print(f"STOP: could not take {target} out again", file=sys.stderr)
        self.placed = []


SAVES_ASIDE = "Saves.before-save"   # the lab's own saves folder while a batch plays with another save


def saves_folder(root, name):
    return root / f"docs-{name}" / "My Games" / "FalloutNV" / "Saves"


def put_saves_back(root):
    """The lab's own saves again, and nothing left of the other one or of what was saved from it."""
    for name in ("a", "b"):
        folder = saves_folder(root, name)
        aside = folder.with_name(SAVES_ASIDE)
        if not aside.is_dir():
            continue
        for _ in range(60):   # a game that is still closing
            try:
                if folder.exists():
                    shutil.rmtree(folder)
                aside.replace(folder)
                break
            except OSError:
                time.sleep(0.5)
        else:
            print(f"STOP: could not put {folder} back", file=sys.stderr)


def use_save(root, save):
    """Both test copies get a copy of this save, under the lab's own save name, in an otherwise empty saves folder."""
    for name in ("a", "b"):
        folder = saves_folder(root, name)
        folder.replace(folder.with_name(SAVES_ASIDE))
        folder.mkdir()
        for end in (".fos", ".nvse"):
            if (source := save.with_suffix(end)).is_file():
                shutil.copy2(source, folder / (SAVE_NAME + end))


def start_boxes(copies, close=True):
    """The message boxes standing open when a run starts, {copy: [texts]}: a real save can bring one that nobody would
    close, and then the run isn't normal play. Closed with their first button, unless close is False."""
    found = {}
    for c in copies:
        for _ in range(4):
            text = c.lab.ask("gatemessage").removeprefix("message").strip()
            if not text:
                break
            found.setdefault(c.name, []).append(text)
            print(f"message box open at the start, {c.name}: {text!r}", flush=True)
            if not close:
                break
            print("closing it:", c.lab.ask("messagepress 0"), flush=True)
            time.sleep(1.5)
        else:
            raise Failure(f"a message box stays open in {c.name}: {text!r}")
    return found


# ---------------------------------------------------------------- one run


def freed_cells_used(log):
    """(x, y, state) of each far cell whose state can't be one of a cell (0 to 6): it was read from freed memory."""
    return [(int(x), int(y), int(s)) for x, y, s in re.findall(
        r"cell (-?\d+), (-?\d+)(?: \(kept while indoors\))? isn't attached any more \(state (-?\d+)\)", log)
        if not 0 <= int(s) <= 6]


def grid_cells_kept(log):
    """At least how often one of the player's grid cells was next to be pushed out of the cell buffer, and the mod kept it
    (the log says it the first time and every 100th)."""
    return max((int(n) for n in re.findall(r"an unused one goes instead \((\d+) times\)", log)), default=0)


def grid_cells_unloaded(log):
    """(x, y, state) of each cell the host's game unloaded while it was still in its grid: the next frame reads it."""
    return [(int(x), int(y), int(s)) for x, y, s in re.findall(
        r"cell (-?\d+), (-?\d+) is unloaded while in the player's grid \(state (-?\d+)\)", log)]


def one_run(args, number, out):
    host, friend = Copy(args.root, "a", "host"), Copy(args.root, "b", "friend")
    result = {"run": number, "scenario": args.scenario, "graphics": args.graphics, "build": args.build, "passed": False}
    args.run_number = number
    args.out_dir = out
    args.extra = {}
    t0 = time.time()
    joined = False
    try:
        for c in (host, friend):
            c.water_watch, c.water_lock = args.water_watch == "on", args.water_lock == "on"
            c.task_watch, c.child_fix, c.dumps = args.task_watch == "on", args.child_fix, out
        host.start()
        host.lab.connect(120)
        host.safe_to_load()
        host.wait_status(r"world not loaded", 180, "the main menu")
        host.lab.ask(f'load "{SAVE_NAME}"')
        host.wait_status(r"world loaded.*co-op hosting", 240, "hosting in a loaded world")

        friend.start()
        friend.lab.connect(120)
        friend.safe_to_load()
        friend.wait_status(r"world not loaded", 180, "the main menu")
        friend.lab.ask(f'load "{SAVE_NAME}"')
        friend.wait_status(r"world loaded.*co-op joined", 300, "joining the host")
        host.wait_status(r"\(1 others\)", 60, "the host seeing the friend")
        joined = True
        time.sleep(args.settle)
        if args.save:
            args.extra["start_boxes"] = start_boxes((host, friend), not args.leave_boxes)

        watch = Watch(out / "differences.jsonl")
        if args.frame_cost == "on":
            for c in (host, friend):
                print("frame cost:", c.lab.ask(f"raylock {args.ray_lock}"), "|", c.lab.ask("framecost reset"), flush=True)
                c.count_cost = True
        if PHYSICS_GUARD:
            print("host:", host.lab.ask("physicsguard on"), host.lab.ask("sweepcheck on"), flush=True)
        if args.group_guard == "off":
            for c in (host, friend):
                print(f"{c.role}:", c.lab.ask("groupguard off"), flush=True)
        if args.follower_guard == "off":
            for c in (host, friend):
                print(f"{c.role}:", c.lab.ask("followerguard off"), flush=True)
        if args.far_forget == "off":
            print("host:", host.lab.ask("farforget off"), flush=True)
        try:
            SCENARIOS[args.scenario](host, friend, args, watch)
        finally:
            result["far_cells_unloaded_by_game"] = len(re.findall(r"the game (?:unloads|frees) it", host.log_text()))
            result["freed_cells_used"] = freed_cells_used(host.log_text())
            result["grid_cells_unloaded"] = grid_cells_unloaded(host.log_text())
        check_still_running((host, friend))
        if result["freed_cells_used"]:
            raise Failure(f"the host used {len(result['freed_cells_used'])} far cells the game had freed: "
                          f"{result['freed_cells_used'][:5]}")
        if result["grid_cells_unloaded"]:
            raise Failure(f"the host's game unloaded cells of its own grid: {result['grid_cells_unloaded'][:5]}")
        if PHYSICS_GUARD and (seen := [l for l in host.log_text().splitlines() if FREED_AGAIN.search(l)]):
            raise Failure(f"freed physics memory used again, {len(seen)} times; the first: {seen[0][:400]}")
        if args.task_watch == "on":
            args.extra["tasks"] = {who: c.task_numbers() for who, c in (("host", host), ("friend", friend))}
        if args.frame_cost == "on":
            args.extra["cost"] = {who: c.cost or c.frame_cost() for who, c in (("host", host), ("friend", friend))}
        result["compared"] = len(watch.compared)
        result["lasting_differences"] = {k: list(v) for k, v in sorted(watch.lasting.items())}
        if not watch.compared:
            raise Failure("nothing to compare: no shared state seen in both games")
        if watch.lasting and args.scenario in REPORT_ONLY:
            result["differences_noted"] = result.pop("lasting_differences")
        elif watch.lasting:
            raise Failure(f"{len(watch.lasting)} differences lasted over {LAG_SECONDS:.0f} s")
        result["passed"] = True
        if args.overlay_host:   # another heap in the host's game: does the save guard still know a freed form? Last, it may crash
            for c in (host, friend):
                try:
                    print(f"freed forms, {c.name}:", c.lab.ask("freedforms"), flush=True)
                except Exception as e:
                    print(f"freed forms, {c.name}: no answer ({e})", flush=True)
    except Failure as e:
        result["failure"] = str(e)
        # a copy that crashes on its own before the two games meet: noted, and the run is tried again (--startup-tries)
        result["startup_crash"] = not joined and any(
            "ERROR CRASH:" in c.log_text() for c in (host, friend))
    finally:
        host.stop()
        friend.stop()
        result.update(args.extra)
        if reloads_without_weapon(host, friend):
            result["reloads_without_weapon"] = reloads_without_weapon(host, friend)
        if patrols_without_ref(host, friend):
            result["patrols_without_ref"] = patrols_without_ref(host, friend)
        result["seconds"] = round(time.time() - t0)
        result["folder"] = str(out)
        if not result["passed"] and (seen := [c for c in map(crash_of, (host, friend)) if c]):
            result["crashed"] = seen
        for c in (host, friend):
            for log in c.folder.glob("NVCoop*"):
                if log.suffix in (".log", ".dmp", ".walk"):
                    shutil.copy2(log, out / f"{c.name}-{log.name}")
                    if log.name.startswith("NVCoop-crash"):
                        log.unlink()   # kept in this run's folder only
            if c.marks.is_dir():
                shutil.move(c.marks, out / f"{c.name}-marks")
            if c.recent.is_dir():
                # what the recorder still had; state.txt holds the players' names and stays out
                shutil.move(c.recent, out / f"{c.name}-NVCoop-recent")
                (out / f"{c.name}-NVCoop-recent" / "state.txt").unlink(missing_ok=True)
        said = desync_lines(log.read_text(encoding="utf-8", errors="replace") for log in sorted(out.glob("?-NVCoop*.log")))
        if said:
            result["desync_reports"] = {"count": len(said), "first": said[:12]}
        if not result["passed"]:
            tool = Path(__file__).resolve().parent.parent / "timeline.py"
            made = subprocess.run([sys.executable, str(tool), "--run", str(out), "--out", str(out / "timeline.txt")],
                                  capture_output=True, text=True, encoding="utf-8", errors="replace")
            if made.returncode:
                result["timeline"] = "not made: " + (made.stderr.strip().splitlines() or ["?"])[-1]
        changed = real_changes(args)
        if changed:
            result["passed"] = False
            result["real_folder_changes"] = changed
    return result


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--root", type=Path, required=True)
    p.add_argument("--backup", type=Path, required=True, help="folder holding MyGames-FalloutNV and LocalAppData-FalloutNV")
    p.add_argument("--scenario", default="idle", choices=sorted(SCENARIOS))
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--first-run", type=int, default=1, help="the number of the first run: several scenarios play another "
                   "variant in each run, so a second batch goes on where the first ended")
    p.add_argument("--stop-file", type=Path, help="no further run begins once this file is there")
    p.add_argument("--seconds", type=float, default=30)
    p.add_argument("--physics-guard", nargs="?", const="on", choices=("on", "off"), default="off",
                   help="any scenario: the physics memory checks in the host's game (physicsguard, sweepcheck), to see who "
                   "still uses what Havok freed")
    p.add_argument("--heap-guard", nargs="?", const="on", choices=("on", "keep", "off"), default="off",
                   help="breaker: the host's game keeps back what it frees itself (heap_guard.cpp). on: filled with a pattern, "
                   "so whoever still uses it crashes at once and the log says who freed it; keep: only writes are reported")
    p.add_argument("--unlist-planes", action="store_true", help="with --heap-guard: an occlusion plane freed while the scene still "
                   "lists it is taken off the list, to see what else goes wrong")
    p.add_argument("--second-off", action="store_true", help="secondlong, secondvisit: the same without the second world")
    p.add_argument("--every", type=float, default=0.5)
    p.add_argument("--settle", type=float, default=10)
    p.add_argument("--quests", nargs="*", default=[])
    p.add_argument("--friend-progress", choices=("on", "off"), default="on",
                    help="friendprogress: off to run it as before the fix")
    p.add_argument("--battle", choices=BATTLES, default="moore", help="gatebattle: whose last line")
    p.add_argument("--ending", choices=("marys", "pine"), default="marys", help="gatezion: which of Zion's endings")
    p.add_argument("--through", action="store_true", help="gateuse, gatebattle: also say yes in the game's own box")
    p.add_argument("--leave", choices=("cut", "off", "wait"), help="gateuse: the host leaves after the last gate: at once, "
                   "with the second world off, or 10 s after the talk")
    p.add_argument("--gates", default="satellite,villa,zion,fountain,divide",
                   help="gateuse: which of GATE_USES, with commas between; the Divide last: a coyote waits at its way out, "
                        "and nobody can start a scene in a fight")
    p.add_argument("--places", default="north,mormon", help="secondplaces, secondspots: which of SECOND_PLACES, with commas between")
    p.add_argument("--keep-going", action="store_true")
    p.add_argument("--keep-only-here", choices=("on", "off"), default="off", help="onlyhere: on, as before the fix")
    p.add_argument("--copy-doors", choices=("on", "off"), default="off", help="copydoor: on, as before the fix")
    p.add_argument("--lose-copies", choices=("on", "off"), default="off", help="edgecopies, leftcopies: on, as before the fix")
    p.add_argument("--leave-hidden", choices=("on", "off"), default="off", help="companionsfollow: on, as before the fix")
    p.add_argument("--kill-by", choices=("friend", "host"), default="friend", help="levelled scenario: who kills")
    p.add_argument("--startup-tries", type=int, default=6, help="tries after a crash before the games meet")
    p.add_argument("--far-forget", choices=("on", "off"), default="on",
                   help="a far cell the game itself unloads stops being the mod's at once (off: as before the fix)")
    p.add_argument("--search-lock", choices=("on", "off"), default="on",
                   help="batchquery scenario: searches of the physics list and changes to it take turns (off: as before the fix)")
    p.add_argument("--load-guard", choices=("on", "off", "stall"), default="on",
                   help="cellclash scenario: far cells and the game's loading thread take turns (off: as before the fix)")
    p.add_argument("--cell-lock", choices=("on", "off"), default="on",
                   help="arrivebeside: off leaves the cell of an object that changes cell locked, as the game does")
    p.add_argument("--grid-guard", choices=("on", "off"), default="on",
                   help="gridpush scenario: the host's grid cells are never pushed out of the cell buffer (off: as before the fix)")
    p.add_argument("--area-warp", choices=("on", "off"), default="on",
                   help="farbody, farcompany: those near a far friend are left there when the host changes cell (off: as the game does)")
    p.add_argument("--built-cells", choices=("on", "off"), default="on",
                   help="farplanes: our cells go to the host's grid with their 3D as it is (off: attached twice, as before)")
    p.add_argument("--form-ids", choices=("on", "off"), default="on",
                   help="farreload: an object deleted late leaves a newer one with its ID listed (off: as the game does it)")
    p.add_argument("--reload-rounds", type=int, default=3, help="farreload: how many rounds")
    p.add_argument("--plane-trips", type=int, default=12, help="farplanes: how many times there and back")
    p.add_argument("--plane-areas", choices=("on", "off"), default="on", help="farplanes: areas around far friends or not")
    p.add_argument("--talk-travel", choices=("on", "off"), default="on",
                   help="talkbring: off moves a player out of an open conversation, as before the fix")
    p.add_argument("--body-jumps", action="store_true", help="farbody: only find what moves people to the host")
    p.add_argument("--body-rounds", type=int, default=2, help="farbody: times the host travels, goes in and comes out")
    p.add_argument("--fall-height", choices=("on", "off"), default="on",
                   help="farground, putback scenarios: an NPC put back keeps no fall height from beside the host")
    p.add_argument("--floor-visits", type=int, default=6, help="damfloor: visits to the dam")
    p.add_argument("--floor-seconds", type=float, default=16, help="damfloor: how long each visit is watched")
    p.add_argument("--hold-up", choices=("on", "off", "throwonly", "nothrow"), default="on",
                   help="damfloor: people with no navmesh and no floor loaded stay at their height, and a cell loaded again gets its navmesh "
                        "(off: as the game does; throwonly, nothrow: one of the two)")
    p.add_argument("--hold-inside", choices=("on", "off"), default="on",
                   help="topsfloor scenarios: people in a friend's interior stay up until their floor is loaded (off: as the game does)")
    p.add_argument("--far-by-place", choices=("on", "off"), default="on",
                   help="nearbynumbers: whoever isn't where the host is counts as far away (off: by the coordinates alone, as the game does)")
    p.add_argument("--floor-late", type=int, default=4500, help="topsfloorlate: ms from the attach to the floor being there")
    p.add_argument("--far-ground", choices=("on", "off"), default="on",
                   help="farground scenario: the far ground is put right when the physics area moves (off: as the game does)")
    p.add_argument("--far-land", choices=("on", "off"), default="on",
                   help="far scenario: the host loads a far cell's land when attaching it (off: left to the game)")
    p.add_argument("--shots", action="store_true",
                   help="farinterior, floorclip: the screenshot at each check; bodydrag: bursts of a dragged "
                        "body; stairspair: the other player's "
                        "character; friendstays: each player in the other's game (no multisampling in its FalloutPrefs.ini)")
    p.add_argument("--scene-keep", choices=("on", "off"), default="on",
                   help="farinterior: off attaches far cells as the mod did before 2026-12-21 (shows the bug)")
    p.add_argument("--areas", default="", help="areasweep scenarios: only these boxes, comma separated")
    p.add_argument("--script-guard", choices=("on", "off"), default="on", help="scriptload scenario: off as the game does it")
    p.add_argument("--cell-wait", choices=("on", "off"), default="on", help="scriptload scenario: off as the game does it")
    p.add_argument("--table-fix", choices=("on", "off"), default="on", help="texturetable scenario: off as the game does it")
    p.add_argument("--talk-fix", choices=("on", "off"), default="on", help="texturetable scenario: off as the game does it")
    p.add_argument("--trips", type=int, help="texturetable scenario: how often both move on (3)")
    p.add_argument("--purge-guard", choices=("on", "off"), default="on", help="purgeclash scenario: off as the game does it")
    p.add_argument("--buffer-fix", choices=("on", "off"), default="on", help="bufferfail scenario: off as the game does it")
    p.add_argument("--cancel-hold", choices=("on", "off"), default="on", help="scriptload scenario: off as the game does it")
    p.add_argument("--cancel-late", choices=("on", "off"), default="off",
                   help="scriptload scenario: distant land's loads are cancelled only once they have begun")
    p.add_argument("--region-guard", choices=("on", "off"), default="on",
                   help="scenario nocell: off lets the game ask a missing cell for its regions")
    p.add_argument("--empty-move", choices=("on", "off"), default="on",
                   help="scenario stripgates: off lets a script move its own object when the one it names isn't set")
    p.add_argument("--user-guard", choices=("on", "off"), default="on",
                   help="scenario freeduser: off lets a script ask for a user the game has freed")
    p.add_argument("--list-guard", choices=("on", "off"), default="on",
                   help="scenario freeditem: off uses a freed item that a cell still lists")
    p.add_argument("--group-guard", choices=("on", "off"), default="on",
                   help="off lets an NPC's fight use a combat group the game has deleted")
    p.add_argument("--group-case", default="target,end",
                   help="scenario deadgroup: a fight without its group loses a target, or ends")
    p.add_argument("--follower-guard", choices=("on", "off"), default="on",
                   help="off leaves followers that are gone in their leader's list, as the game does")
    p.add_argument("--follower-case", default="off,on,ai",
                   help="scenario lostfollower: the leader is switched off, left on, or left to the game's AI")
    p.add_argument("--light-queue", choices=("on", "off"), default="on",
                   help="scenario lightqueue: off deletes objects under the light list's lock, as the game does")
    p.add_argument("--helmet-guard", choices=("on", "off"), default="on",
                   help="scenario latehelmet: off puts on a helmet that came too late, as the game does")
    p.add_argument("--helmet-case", choices=("all", "empty", "cancelled", "gone"), default="all",
                   help="scenario latehelmet: what the next helmet to be put on finds")
    p.add_argument("--gear-wait", choices=("on", "off"), default="on",
                   help="scenario bodydress: off changes a body's things while its model is loading, as before")
    p.add_argument("--dress-turns", type=int, default=4, help="bodydress: how often a body loses its weapon")
    p.add_argument("--door-guards", choices=("on", "off"), default="on",
                   help="scenario guarddoor: off tells the guards of a door that nobody used, as the game does")
    p.add_argument("--door-first", choices=("host", "friend"), default="host", help="guarddoor: who uses the door first")
    p.add_argument("--door-turns", type=int, default=6, help="guarddoor: how often the door is used")
    p.add_argument("--shrink-guard", choices=("on", "off"), default="on",
                   help="scenario listshrink: off makes long lists smaller as the game does, past the end of the new buffer")
    p.add_argument("--add-guard", choices=("on", "off"), default="on",
                   help="scenario addloop: off adds a turret's body over and over while its world is locked, as the game does")
    p.add_argument("--add-trips", type=int, default=6, help="addloop: how often both go to a turret")
    p.add_argument("--queue-guard", choices=("on", "off"), default="on",
                   help="scenario queueloop: off tries waiting changes again and again while the world is locked, as the game does")
    p.add_argument("--queue-trips", type=int, default=6, help="queueloop: how often both go into the saloon")
    p.add_argument("--swap-guard", choices=("on", "off"), default="on",
                   help="scenario bodyswap: off lets a model be copied while its body is changed, as the game does")
    p.add_argument("--swap-slow", type=int, default=300, help="bodyswap: the first copy of each model takes this many ms more")
    p.add_argument("--swap-rounds", type=int, default=3, help="bodyswap: how often both go away and come back")
    p.add_argument("--weapon-guard", choices=("on", "off"), default="on",
                   help="scenario weaponclash: off lets two threads change one NPC's weapon at once, as the game does")
    p.add_argument("--weapon-slow", type=int, default=30, help="weaponclash: each weapon's files are asked for this many ms late")
    p.add_argument("--weapon-trips", type=int, default=4, help="weaponclash: how often both go in and out")
    p.add_argument("--idle-guard", choices=("on", "off"), default="on",
                   help="scenario idlepair: off lets a freed idle play on, as the game does")
    p.add_argument("--idle-trips", type=int, default=4, help="idlepair: how often the NPCs load again")
    p.add_argument("--body-guard", choices=("on", "off"), default="on",
                   help="scenario leftbodies: off frees models before the bodies that use them, as the game does")
    p.add_argument("--body-trips", type=int, default=6, help="leftbodies: how often both jump away from NPCs")
    p.add_argument("--copy-guard", choices=("on", "off"), default="on",
                   help="scenario copyrace: off lets a physics body be copied while it changes, as the game does")
    p.add_argument("--walk-guard", choices=("on", "off"), default="on",
                   help="scenario lostwalk: off lets an NPC step on a path that nothing walks, as the game does")
    p.add_argument("--move-guard", choices=("on", "off"), default="on",
                   help="scenario nobody: off moves an NPC with no body in the physics as the game does")
    p.add_argument("--child-fix", choices=("on", "off"), default="on",
                   help="with --task-watch on: off as the game does it (child_finished.cpp)")
    p.add_argument("--child-slow", type=int, default=0,
                   help="copychurn scenario: a load task takes this many ms to hear that a file under it is done")
    p.add_argument("--task-watch", choices=("on", "off"), default="off",
                   help="any scenario: both games log a load task freed while the loader still lists it (task_watch.cpp)")
    p.add_argument("--water-watch", choices=("on", "off"), default="off",
                   help="any scenario: both games log changes of the water listener's list of bodies (water_list.cpp)")
    p.add_argument("--water-lock", choices=("on", "off"), default="on",
                   help="any scenario: off as the game does it, such a change doesn't wait until the list has been read")
    p.add_argument("--cases", default="1,2,3,4,5",
                   help="surgery scenario: which of its cases, in this order (4,5: the last two; Caesar is dead after 5)")
    p.add_argument("--boat", choices=("friend", "host"), default="friend", help="boat scenario: who takes it")
    p.add_argument("--ray-lock", choices=("on", "off"), default="on",
                   help="scriptload scenario, and any with --frame-cost on: off as the game does it")
    p.add_argument("--frame-cost", choices=("on", "off"), default="off",
                   help="any scenario: frame times and the waits for the physics list in both games, with --ray-lock")
    p.add_argument("--phys-watch", choices=("on", "off"), default="off",
                   help="scriptload scenario: on logs what the physics world lists, and any entry that goes bad")
    p.add_argument("--rows", default="", help="scriptload scenario: only these of SCRIPT_ROWS, as 1,2 (from 0)")
    p.add_argument("--script-ms", type=int, default=10, help="scriptload scenario: ms of tiny scripts a frame, 0 for none")
    p.add_argument("--step", type=float, default=0.4, help="scriptload scenario: seconds for each quarter of a cell")
    p.add_argument("--old-npcs", choices=("on", "off"), default="off",
                   help="npcgap, npccopy: on leaves out the fixes of 2026-12-21 (shows the bugs)")
    p.add_argument("--seed", type=int, help="breaker: the seed of every run (default: the clock, and one higher for each next run)")
    p.add_argument("--seed-step", type=int, help="breaker: with --seed, how much higher each next run's seed is (default 0: "
                   "every run repeats the seed)")
    p.add_argument("--groups", default=BREAKER_MIX, help="breaker: groups and their weights, as travel=6,fight=4 "
                   f"(of {', '.join(BREAKER_GROUPS)}; default {BREAKER_MIX})")
    p.add_argument("--int-buffer", choices=("on", "off"), default="on",
                   help="halfloaded: off leaves a friend's interior in the game's buffer, as before 2026-12-23 (shows the bug)")
    p.add_argument("--half-way", choices=("both", "memory", "visits"), default="both", help="halfloaded: how the interior is unloaded")
    p.add_argument("--steps", default="", help="breaker: only these steps of the seed's, as 40-62 (each player is put where "
                   "the steps before left them), or a file with one step a line")
    p.add_argument("--budget-minutes", type=float, default=0, help="breaker: new runs after a crash (with --seed-step 1 of the next seed), "
                   "until this many minutes are used, start-up included; --runs and --seconds don't count then")
    p.add_argument("--mem-part", choices=("outdoors", "interiors"), default="outdoors", help="farmem scenario: which far areas")
    p.add_argument("--ini", action="append", default=[], help="a setting for both games' NVCoop.ini in this batch: Key=value")
    p.add_argument("--friend-screen", choices=("window", "full"), default=None,
                   help="alttab: the friend's copy on the whole screen for this batch (takes over the screen)")
    p.add_argument("--tight-mb", type=int, default=600, help="fartight: address space left free in the host's game")
    p.add_argument("--host-moves", action="store_true", help="fartight: the host travels too")
    p.add_argument("--far-room", choices=("new", "old"), default="new", help="fartight: which memory limit")
    p.add_argument("--overlay", type=Path, action="append", default=[],
                   help="folder laid over both game folders for this batch only, to measure another mod")
    p.add_argument("--save", type=Path, help="play this batch from a copy of this .fos save (its .nvse too) instead of the "
                   "lab's own; the lab's saves are put back after it. The original is only read")
    p.add_argument("--heap-watch", action="store_true", help="secondlong: note in the host's game who makes each block "
                   "of the Windows heaps, and list by DLL and place in the code what is still held each round")
    p.add_argument("--leave-boxes", action="store_true", help="with --save: leave a message box open that the save "
                   "brings, to see what an open box holds up")
    p.add_argument("--overlay-host", type=Path, action="append", default=[],
                   help="the same for the host's game folder only")
    p.add_argument("--graphics", choices=("own", "low"), default="own",
                   help="own: the test copies' own settings. low: 640x360 and plain, put back after the run; less graphics "
                        "memory, no processor time saved. Whether low hides a failure is unknown, so not for memory, "
                        "far-area, speed or picture tests")
    p.add_argument("--dll", type=Path, help="put this NVCoop.dll into both test copies first")
    p.add_argument("--textures", type=Path, help="put this folder's files (the mod's data/textures) into both test copies "
                   "first; --dll alone leaves them as they are")
    p.add_argument("--pair", type=int, default=1, help="which test pair: 1 is --root itself, N is --root/pairN")
    p.add_argument("--screen-off", action="store_true",
                   help="devicelost: turn this PC's screen off for 30 s and on again, only on a PC nobody is using")
    p.add_argument("--take-the-screen", action="store_true",
                   help="lets a test game come to the front and take the keyboard and mouse. Only when the person at the PC "
                        "has said yes")
    args = p.parse_args()
    global TAKE_SCREEN, PHYSICS_GUARD
    PHYSICS_GUARD = args.physics_guard == "on"
    TAKE_SCREEN = args.take_the_screen
    if args.friend_screen and not TAKE_SCREEN:
        sys.exit("--friend-screen takes the screen, the focus and the mouse: add --take-the-screen, only when the person at "
                 "the PC has said yes")
    args.root = pair_root(args.root, args.pair)
    if not (args.root / "game-a").is_dir():
        sys.exit(f"no test pair at {args.root} (make it with make_pair.py)")
    if args.scenario == "breaker":
        args.first_seed = args.seed if args.seed is not None else int(time.time())
        breaker_mix(args.groups)   # a wrong name stops here, not after the games have started
    args.build = build_name(args.dll or args.root / "game-a" / "Data" / "NVSE" / "Plugins" / "NVCoop.dll")
    lock_pair(args.root)
    put_graphics_back(args.root)   # if a runner was killed during a low run
    if args.graphics == "low":
        low_graphics(args.root)
    print(f"graphics: {args.graphics}", flush=True)

    if args.dll:
        for name in ("a", "b"):
            target = args.root / f"game-{name}" / "Data" / "NVSE" / "Plugins" / "NVCoop.dll"
            target.unlink(missing_ok=True)
            shutil.copy2(args.dll, target)
            recorder = args.dll.with_name(RECORDER)
            target.with_name(RECORDER).unlink(missing_ok=True)
            if recorder.is_file():
                shutil.copy2(recorder, target.with_name(RECORDER))
    if args.textures:
        for name in ("a", "b"):
            for source in args.textures.rglob("*.dds"):
                target = args.root / f"game-{name}" / "Data" / "Textures" / source.relative_to(args.textures)
                target.parent.mkdir(parents=True, exist_ok=True)
                target.unlink(missing_ok=True)   # it may be a hard link to another copy's
                shutil.copy2(source, target)

    before = check_real_folders(args.backup)
    args.snapshot = real_snapshot()
    if before:
        sys.exit("the real folders already differ from the backup; refusing to start: " + ", ".join(before[:5]))
    put_saves_back(args.root)   # if a runner was killed during such a batch
    if args.save:
        if not args.save.is_file():
            sys.exit("no such save")
        atexit.register(put_saves_back, args.root)
        use_save(args.root, args.save)
    overlay = Overlay(args.root, args.overlay)
    atexit.register(overlay.remove)
    host_overlay = Overlay(args.root, args.overlay_host, ("a",))
    atexit.register(host_overlay.remove)
    sets = {"game-a": list(args.ini), "game-b": list(args.ini)}
    if args.friend_screen:   # the mod makes full screen a borderless window unless Borderless=0
        sets["game-b"] += ["TestWindow=0", f"Borderless={0 if args.friend_screen == 'full' else 1}"]
    for copy, lines in sets.items():
        if lines:
            ini = args.root / copy / "Data" / "NVSE" / "Plugins" / "NVCoop.ini"
            before_ini = ini.read_bytes()
            atexit.register(ini.write_bytes, before_ini)
            ini.write_bytes(with_settings(before_ini, lines))
    if args.friend_screen:
        # at the desktop's own size: a mode switch would take the graphics device from other games on this screen
        prefs = args.root / "docs-b" / "My Games" / "FalloutNV" / "FalloutPrefs.ini"
        before_prefs = prefs.read_bytes()
        atexit.register(prefs.write_bytes, before_prefs)
        ctypes.windll.user32.SetProcessDPIAware()   # the screen's real size, not the scaled one
        size = ctypes.windll.user32.GetSystemMetrics
        prefs.write_bytes(re.sub(rb"(?m)^iSize H=\d+", b"iSize H=%d" % size(1),
                                 re.sub(rb"(?m)^iSize W=\d+", b"iSize W=%d" % size(0), before_prefs)))
    stamp = time.strftime("%Y%m%d-%H%M%S")
    results = []
    startup_crashes = 0
    begun, n, last = time.time(), args.first_run - 1, args.first_run - 1 + args.runs
    while not (args.stop_file and args.stop_file.exists()):
        n += 1
        if args.budget_minutes and args.scenario == "breaker":
            args.seconds = begun + args.budget_minutes * 60 - time.time() - BREAKER_OVERHEAD
            if n > args.first_run and args.seconds < BREAKER_SHORTEST:
                break
            args.runs = n - args.first_run + 1
        elif n > last:
            break
        out = args.root / "runs" / f"{stamp}-{args.scenario}-{n}"
        out.mkdir(parents=True, exist_ok=True)
        r = one_run(args, n, out)
        for again in range(1, args.startup_tries + 1):
            if not r.get("startup_crash") or r.get("real_folder_changes"):
                break
            print(json.dumps(r))
            startup_crashes += 1
            out = args.root / "runs" / f"{stamp}-{args.scenario}-{n}-again{again}"
            out.mkdir(parents=True, exist_ok=True)
            r = one_run(args, n, out)
        (out / "result.json").write_text(json.dumps(r, indent=1), encoding="utf-8")
        results.append(r)
        print(json.dumps(r))
        if r.get("real_folder_changes"):
            print("STOP: the real folders changed", file=sys.stderr)
            break
        if not r["passed"] and not args.keep_going:
            break
    if args.scenario == "breaker":
        print(breaker_report([r["breaker"] for r in results if "breaker" in r]), flush=True)
    passed = sum(r["passed"] for r in results)
    print(f"{passed} of {len(results)} runs passed ({startup_crashes} startup crashes tried again)")
    sys.exit(0 if passed == len(results) == args.runs else 1)


if __name__ == "__main__":
    main()
